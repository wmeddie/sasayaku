"""Run on a private D-Bus session with an intentionally absent Whisper model.

Checks startup/config reload without opening a microphone or using an LLM.
"""
import json
import http.server
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import threading

requests = []
started = threading.Event()
release = threading.Event()
class Handler(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        requests.append(request)
        text = request['messages'][-1]['content']
        if text == 'Slow request':
            started.set()
            release.wait(timeout=10)
        self.send_response(503 if text == 'Fail request' else 200)
        self.end_headers()
        self.wfile.write(json.dumps({'choices': [{'message': {'content': 'Translated draft'}}]}).encode())

    def log_message(self, *args):
        pass

server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
server_thread = threading.Thread(target=server.serve_forever, daemon=True)
server_thread.start()


with tempfile.TemporaryDirectory(prefix="sasayaku-daemon-test-") as directory:
    root = Path(directory)
    env = dict(os.environ, XDG_CONFIG_HOME=directory, XDG_DATA_HOME=directory)
    config_file = root / "sasayaku" / "config.json"
    log_path = root / "daemon.log"
    with log_path.open("w") as log:
        daemon = subprocess.Popen([sys.argv[1]], env=env, stdout=log, stderr=log)
        try:
            def command(method, *args):
                return [
                    'gdbus', 'call', '--session', '--dest', 'org.sasayaku.Daemon',
                    '--object-path', '/org/sasayaku/Daemon', '--method',
                    f'org.sasayaku.Daemon.{method}', *args]

            def call(method, *args):
                return subprocess.check_output([
                    "gdbus", "call", "--session", "--dest", "org.sasayaku.Daemon",
                    "--object-path", "/org/sasayaku/Daemon", "--method",
                    f"org.sasayaku.Daemon.{method}", *args], env=env, text=True, timeout=10)

            def fails(method, text, message):
                result = subprocess.run(command(method, text), env=env, capture_output=True, text=True, timeout=10)
                assert result.returncode != 0 and message in result.stderr, result

            for _ in range(100):
                if "D-Bus name acquired" in log_path.read_text():
                    break
                assert daemon.poll() is None, log_path.read_text()
                time.sleep(0.05)
            else:
                raise AssertionError("Daemon did not acquire its bus name")
            assert "stopped" in call("GetStatus")
            assert "voice_to_text" in call("GetCurrentMode")
            # There is no model, but preferences and the bus must be available.
            config = json.loads(config_file.read_text())
            assert not Path(config["whisper"]["model_path"]).exists()
            config.update(default_mode="note", translation={"enabled": True, "target_language": "Japanese"})
            config["whisper"]["use_gpu"] = False
            config_file.write_text(json.dumps(config))
            call("StartRecording")  # Fails to load the absent model before opening audio.
            assert "note" in call("GetCurrentMode"), "Updated default was not loaded"
            assert "stopped" in call("GetStatus")
            assert "Failed to initialize transcription engine" in log_path.read_text()

            config['translation']['enabled'] = False
            config['api']['base_url'] = f'http://127.0.0.1:{server.server_port}/v1/'
            config_file.write_text(json.dumps(config))
            before = config_file.read_text()
            edited = 'Hi Aki,\n\nEdited email draft.\n\nThanks!'
            assert 'Translated draft' in call('TranslateText', edited)
            assert config_file.read_text() == before, 'One-shot translation must not enable the switch'
            assert 'note' in call('GetCurrentMode'), 'One-shot translation must not change modes'
            assert len(requests) == 1, 'One-shot translation must not rerun mode formatting'
            assert requests[0]['messages'][-1]['content'] == edited, 'Edited draft must be used verbatim'
            assert 'into Japanese' in requests[0]['messages'][0]['content']
            assert 'Markdown formatting' in requests[0]['messages'][0]['content']
            fails('TranslateText', '', 'no text')
            fails('TranslateText', 'Fail request', 'Translation failed')

            slow = subprocess.Popen(command('TranslateText', 'Slow request'), env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            assert started.wait(timeout=5)
            assert 'processing' in call('GetStatus'), 'Translation must not block the D-Bus main loop'
            fails('TranslateText', 'Second request', 'Finish the current recording or translation')
            release.set()
            output, error = slow.communicate(timeout=10)
            assert slow.returncode == 0 and 'Translated draft' in output, error
            assert 'stopped' in call('GetStatus')
            assert config_file.read_text() == before

            config['translation']['target_language'] = ''
            config_file.write_text(json.dumps(config))
            fails('TranslateText', 'Hello', 'Choose a target language')

            # Invalid edits must neither replace the file nor reset live settings.
            config_file.write_text('{"translation":{"enabled":true,"target_language":""}}')
            call("StartRecording")
            assert "note" in call("GetCurrentMode")
            assert json.loads(config_file.read_text())["translation"]["target_language"] == ""
            call("Quit")
            assert daemon.wait(timeout=10) == 0
        finally:
            if daemon.poll() is None:
                daemon.terminate()
                daemon.wait(timeout=10)
server.shutdown()
server.server_close()
server_thread.join()
print("Settings reload, one-shot translation, busy/error handling and unchanged menu state passed")
