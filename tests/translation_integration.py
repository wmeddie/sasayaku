"""Exercise the actual HTTP client and mode pipeline without an external LLM."""
import http.server
import json
import os
import subprocess
import sys
import tempfile
import threading


responses = [
    "Original email",
    "翻訳した発言", "日本語のメール",
    "Fala traduzida", "- Notas em português",
    "Texto traduzido",
    "Pedido traduzido", "Custom result",
    None, "  \n", "Texto traduzido", None,
]
requests = []


class Handler(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        requests.append((self.path, self.headers.get("Authorization"), request))
        result = responses[len(requests) - 1] if len(requests) <= len(responses) else None
        self.send_response(500 if result is None else 200)
        self.send_header("Content-Type", "application/json")
        self.end_headers()
        payload = {"error": {"message": "Test service failure"}} if result is None else {
            "choices": [{"message": {"content": result}}]}
        self.wfile.write(json.dumps(payload).encode())

    def log_message(self, *args):
        pass


with tempfile.TemporaryDirectory(prefix="sasayaku-test-") as directory:
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    worker = threading.Thread(target=server.serve_forever, daemon=True)
    worker.start()
    try:
        env = dict(os.environ, XDG_CONFIG_HOME=directory, XDG_DATA_HOME=directory)
        subprocess.run([sys.argv[1], f"http://127.0.0.1:{server.server_port}/v1/"],
                       env=env, check=True, timeout=30)
    finally:
        server.shutdown()
        server.server_close()
        worker.join()

assert len(requests) == len(responses), "Unexpected request count or failure did not stop the pipeline"
for path, auth, request in requests:
    assert path == "/v1/chat/completions", path
    assert auth == "Bearer test-key"
    assert request["model"] == "test-model"

messages = [request["messages"] for _, _, request in requests]
assert messages[0][-1]["content"] == "Sasayaku"
for index, language in [(1, "Japanese"), (3, "Portuguese"), (5, "Portuguese"), (6, "Portuguese")]:
    assert messages[index][-1]["content"] == "Sasayaku", "Vocabulary must run before translation"
    assert f"into {language}" in messages[index][0]["content"]
assert messages[2][-1]["content"] == "翻訳した発言"
assert "professional email" in messages[2][0]["content"]
assert "Keep all natural-language output in Japanese" in messages[2][0]["content"]
assert messages[4][-1]["content"] == "Fala traduzida"
assert "note-taking assistant" in messages[4][0]["content"]
assert "Process Pedido traduzido in Portuguese" in messages[7][0]["content"]
assert messages[7][-1]["content"] == "Context: Original clipboard\nText: Pedido traduzido"
print("HTTP request order, translated templates and failure handling verified")
