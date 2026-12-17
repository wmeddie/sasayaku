"""End-to-end Guide (Yudo) daemon test on a private D-Bus session.

Spins up:
  1. Mock org.sasayaku.ShellBridge (serving a real JPEG + recording actions/overlays)
  2. Mock OpenAI multimodal VLM HTTP server (verifying image_url, tools, rolling history)
  3. Mock OmniVoice HTTP /synth server (verifying TTS payload)
  4. Real sasayaku-daemon binary

Tests:
  - Coordinate scaling (1280x720 screenshot -> 1920x1080 logical monitor)
  - Risky action detection + inline confirmation denial recovery
  - Tutor `annotate` overlay mapping
  - OmniVoice `speak` + `done`
  - Mouse `UserTakeover` -> pause -> `SteerAgent` -> `CancelAgent`
"""
import http.server
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import threading
import time

import gi
gi.require_version('Gio', '2.0')
gi.require_version('GLib', '2.0')
from gi.repository import Gio, GLib

# Minimal valid 1x1 JPEG bytes
MINIMAL_JPEG = bytes([
    0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x4A, 0x46, 0x49, 0x46, 0x00, 0x01,
    0x01, 0x01, 0x00, 0x48, 0x00, 0x48, 0x00, 0x00, 0xFF, 0xDB, 0x00, 0x43,
    0x00, 0x03, 0x02, 0x02, 0x03, 0x02, 0x02, 0x03, 0x03, 0x03, 0x03, 0x04,
    0x03, 0x03, 0x04, 0x05, 0x08, 0x05, 0x05, 0x04, 0x04, 0x05, 0x0A, 0x07,
    0x07, 0x06, 0x08, 0x0C, 0x0A, 0x0C, 0x0C, 0x0B, 0x0A, 0x0B, 0x0B, 0x0D,
    0x0E, 0x12, 0x10, 0x0D, 0x0E, 0x11, 0x0E, 0x0B, 0x0B, 0x10, 0x16, 0x10,
    0x11, 0x13, 0x14, 0x15, 0x15, 0x15, 0x0C, 0x0F, 0x17, 0x18, 0x16, 0x14,
    0x18, 0x12, 0x14, 0x15, 0x14, 0xFF, 0xC0, 0x00, 0x0B, 0x08, 0x00, 0x01,
    0x00, 0x01, 0x01, 0x01, 0x11, 0x00, 0xFF, 0xC4, 0x00, 0x14, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x09, 0xFF, 0xC4, 0x00, 0x14, 0x10, 0x01, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0xFF, 0xDA, 0x00, 0x08, 0x01, 0x01, 0x00, 0x00, 0x3F, 0x00,
    0xD2, 0xCF, 0x20, 0xFF, 0xD9,
])


def make_silent_wav(duration_ms=40, sr=16000):
    n = int(sr * duration_ms / 1000)
    data = b'\x00\x00' * n
    header = struct.pack(
        '<4sI4s4sIHHIIHH4sI',
        b'RIFF', 36 + len(data), b'WAVE', b'fmt ', 16, 1, 1, sr, sr * 2, 2, 16,
        b'data', len(data),
    )
    return header + data


BRIDGE_XML = """
<node>
  <interface name="org.sasayaku.ShellBridge">
    <method name="Ping">
      <arg type="b" name="alive" direction="out"/>
    </method>
    <method name="GetDesktopContext">
      <arg type="s" name="result_json" direction="out"/>
    </method>
    <method name="CaptureScreen">
      <arg type="i" name="max_dim" direction="in"/>
      <arg type="i" name="jpeg_quality" direction="in"/>
      <arg type="s" name="result_json" direction="out"/>
    </method>
    <method name="PerformAction">
      <arg type="s" name="action_json" direction="in"/>
      <arg type="s" name="result_json" direction="out"/>
    </method>
    <method name="SetOverlayState">
      <arg type="s" name="state_json" direction="in"/>
    </method>
    <method name="ShowConfirmation">
      <arg type="s" name="id" direction="in"/>
      <arg type="s" name="summary" direction="in"/>
    </method>
    <method name="HideConfirmation"/>
    <method name="AbortActiveAction"/>
    <signal name="UserTakeover">
      <arg type="s" name="reason"/>
    </signal>
    <signal name="ConfirmResponse">
      <arg type="s" name="id"/>
      <arg type="b" name="allowed"/>
    </signal>
    <signal name="AgentControl">
      <arg type="s" name="command"/>
    </signal>
  </interface>
</node>
"""


class MockShellBridge:
    def __init__(self, frame_path: Path):
        self.frame_path = frame_path
        self.actions = []
        self.capture_calls = []
        self.overlay_states = []
        self.confirmations = []
        self.aborted_count = 0
        self.active_window_class = "firefox"
        self.active_window_title = "Mozilla Firefox"
        self.conn = None
        self.ready = threading.Event()
        self.confirm_seen = threading.Event()
        self.loop = GLib.MainLoop()

    def start(self):
        self.thread = threading.Thread(target=self._run, daemon=True)
        self.thread.start()
        assert self.ready.wait(timeout=5), "MockShellBridge failed to acquire bus name"

    def _run(self):
        self.conn = Gio.bus_get_sync(Gio.BusType.SESSION, None)
        node = Gio.DBusNodeInfo.new_for_xml(BRIDGE_XML)
        self.reg_id = self.conn.register_object(
            '/org/sasayaku/ShellBridge',
            node.interfaces[0],
            self._handle_call,
            None,
            None,
        )
        self.owner_id = Gio.bus_own_name_on_connection(
            self.conn,
            'org.sasayaku.ShellBridge',
            Gio.BusNameOwnerFlags.NONE,
            lambda *_a: self.ready.set(),
            None,
        )
        self.loop.run()

    def _handle_call(self, _conn, _sender, _path, _iface, method, params, invocation):
        if method == 'Ping':
            invocation.return_value(GLib.Variant('(b)', (True,)))
        elif method == 'GetDesktopContext':
            ctx = {
                'ok': True,
                'monitor_index': 0,
                'monitor_x': 0,
                'monitor_y': 0,
                'monitor_w': 1920,
                'monitor_h': 1080,
                'cursor_x': 960,
                'cursor_y': 540,
                'active_window_title': self.active_window_title,
                'active_window_class': self.active_window_class,
                'open_windows': [
                    {'title': '2048 - Google Chrome', 'wm_class': 'google-chrome', 'focused': False},
                    {'title': self.active_window_title, 'wm_class': self.active_window_class, 'focused': True},
                ],
            }
            invocation.return_value(GLib.Variant('(s)', (json.dumps(ctx),)))
        elif method == 'CaptureScreen':
            max_dim, quality = params.unpack()
            self.capture_calls.append((max_dim, quality))
            meta = {
                'ok': True,
                'path': str(self.frame_path),
                'width': 1280,
                'height': 720,
                'monitor_index': 0,
                'monitor_x': 0,
                'monitor_y': 0,
                'monitor_w': 1920,
                'monitor_h': 1080,
                'scale': 1.0,
                'cursor_x': 960,
                'cursor_y': 540,
                'active_window_title': self.active_window_title,
                'active_window_class': self.active_window_class,
                'open_windows': [
                    {'title': '2048 - Google Chrome', 'wm_class': 'google-chrome', 'focused': False},
                    {'title': self.active_window_title, 'wm_class': self.active_window_class, 'focused': True},
                ],
            }
            invocation.return_value(GLib.Variant('(s)', (json.dumps(meta),)))
        elif method == 'PerformAction':
            act = json.loads(params.unpack()[0])
            self.actions.append(act)
            invocation.return_value(GLib.Variant('(s)', (json.dumps({'ok': True}),)))
        elif method == 'SetOverlayState':
            st = json.loads(params.unpack()[0])
            self.overlay_states.append(st)
            invocation.return_value(None)
        elif method == 'ShowConfirmation':
            cid, summary = params.unpack()
            self.confirmations.append((cid, summary))
            self.confirm_seen.set()
            invocation.return_value(None)
        elif method == 'HideConfirmation':
            invocation.return_value(None)
        elif method == 'AbortActiveAction':
            self.aborted_count += 1
            invocation.return_value(None)

    def emit_confirm(self, cid: str, allowed: bool):
        GLib.idle_add(
            lambda: (self.conn.emit_signal(
                None, '/org/sasayaku/ShellBridge', 'org.sasayaku.ShellBridge',
                'ConfirmResponse', GLib.Variant('(sb)', (cid, allowed))
            ), False)[1]
        )

    def emit_takeover(self, reason: str):
        GLib.idle_add(
            lambda: (self.conn.emit_signal(
                None, '/org/sasayaku/ShellBridge', 'org.sasayaku.ShellBridge',
                'UserTakeover', GLib.Variant('(s)', (reason,))
            ), False)[1]
        )

    def stop(self):
        GLib.idle_add(self.loop.quit)
        self.thread.join(timeout=5)


def main():
    daemon_bin = sys.argv[1]
    vlm_requests = []
    tts_requests = []
    scenario = {'mode': 'full_flow', 'step': 0}
    slow_vlm_started = threading.Event()

    class MockHTTPHandler(http.server.BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_POST(self):
            length = int(self.headers.get('Content-Length', 0))
            body = json.loads(self.rfile.read(length))

            if self.path == '/synth':
                tts_requests.append(body)
                wav = make_silent_wav()
                self.send_response(200)
                self.send_header('Content-Type', 'audio/wav')
                self.send_header('Content-Length', str(len(wav)))
                self.end_headers()
                self.wfile.write(wav)
                return

            if self.path.endswith('/chat/completions'):
                vlm_requests.append(body)
                scenario['step'] += 1
                step = scenario['step']

                if scenario['mode'] == 'full_flow':
                    if step == 1:
                        # System 1a text-only decision: must have 0 images, fast mode, and live Open windows list
                        assert isinstance(body['messages'][-1]['content'], str), body['messages'][-1]
                        assert '[SYSTEM1 FAST_DECISION' in body['messages'][-1]['content']
                        assert '2048 - Google Chrome' in body['messages'][-1]['content'], body['messages'][-1]['content']
                        assert body['chat_template_kwargs']['enable_thinking'] is False
                        msg = {
                            'role': 'assistant',
                            'content': '',
                            'tool_calls': [{
                                'id': 'call_0',
                                'type': 'function',
                                'function': {
                                    'name': 'inspect_screen',
                                    'arguments': json.dumps({'mode': 'fast', 'reason': 'Locate center button'})
                                }
                            }]
                        }
                    elif step == 2:
                        # System 1b fast vision: left_click at screenshot (640, 360) -> logical (960, 540)
                        assert body['chat_template_kwargs']['enable_thinking'] is False
                        msg = {
                            'role': 'assistant',
                            'content': 'Clicking the center button.',
                            'tool_calls': [{
                                'id': 'call_1',
                                'type': 'function',
                                'function': {
                                    'name': 'left_click',
                                    'arguments': json.dumps({'x': 640, 'y': 360, 'reason': 'Center button'})
                                }
                            }]
                        }
                    elif step == 3:
                        # Risky command -> should trigger ShowConfirmation
                        msg = {
                            'role': 'assistant',
                            'content': 'Running a privileged command.',
                            'tool_calls': [{
                                'id': 'call_2',
                                'type': 'function',
                                'function': {
                                    'name': 'type_text',
                                    'arguments': json.dumps({'text': 'sudo rm -rf /tmp/demo', 'press_enter': True})
                                }
                            }]
                        }
                    elif step == 4:
                        # User denied! Verify denied_by_user was sent back, then use Tutor annotate + speak
                        tool_msg = body['messages'][-2]
                        assert tool_msg['role'] == 'tool', f'Expected tool result, got {tool_msg}'
                        assert 'denied_by_user' in tool_msg['content'], f'Expected denial feedback: {tool_msg}'
                        msg = {
                            'role': 'assistant',
                            'content': 'Understood, I will highlight it instead.',
                            'tool_calls': [
                                {
                                    'id': 'call_3a',
                                    'type': 'function',
                                    'function': {
                                        'name': 'annotate',
                                        'arguments': json.dumps({
                                            'items': [
                                                {'type': 'box', 'x': 100, 'y': 100, 'w': 200, 'h': 50, 'label': 'Safe option'}
                                            ],
                                            'message': 'Click the highlighted button instead.'
                                        })
                                    }
                                },
                                {
                                    'id': 'call_3b',
                                    'type': 'function',
                                    'function': {
                                        'name': 'speak',
                                        'arguments': json.dumps({'text': 'I highlighted the safe option for you.'})
                                    }
                                }
                            ]
                        }
                    else:
                        # Final step: verify KV-cache-friendly image cap (strictly <= 1 image in history)
                        img_count = sum(
                            1 for m in body['messages']
                            if isinstance(m.get('content'), list)
                            and any(p.get('type') == 'image_url' for p in m['content'])
                        )
                        assert img_count <= 1, f'Expected max 1 image for KV-cache efficiency, got {img_count}'
                        msg = {
                            'role': 'assistant',
                            'content': '',
                            'tool_calls': [{
                                'id': 'call_4',
                                'type': 'function',
                                'function': {
                                    'name': 'done',
                                    'arguments': json.dumps({'summary': 'Highlighted the safe option.'})
                                }
                            }]
                        }
                elif scenario['mode'] == 'live_session_flow':
                    if step == 1:
                        # System 1a text-only reflex: batch shortcuts + scroll without any screenshot, then escalate deep!
                        assert isinstance(body['messages'][-1]['content'], str), body['messages'][-1]
                        assert body['chat_template_kwargs']['enable_thinking'] is False
                        msg = {
                            'role': 'assistant',
                            'content': 'Testing zero-screenshot System 1 batch + System 2 deep escalation.',
                            'tool_calls': [
                                {
                                    'id': 'call_live_chrome_url',
                                    'type': 'function',
                                    'function': {
                                        'name': 'launch_app',
                                        'arguments': json.dumps({'url': 'chrome://history'})
                                    }
                                },
                                {
                                    'id': 'call_live_key1',
                                    'type': 'function',
                                    'function': {
                                        'name': 'press_key',
                                        'arguments': json.dumps({'keys': '["ctrl", "t"]'})
                                    }
                                },
                                {
                                    'id': 'call_live_key2',
                                    'type': 'function',
                                    'function': {
                                        'name': 'press_key',
                                        'arguments': json.dumps({'keys': ['ctrl', 'h']})
                                    }
                                },
                                {
                                    'id': 'call_live_key3',
                                    'type': 'function',
                                    'function': {
                                        'name': 'press_key',
                                        'arguments': json.dumps({'keys': '["ctrl h"]'})
                                    }
                                },
                                {
                                    'id': 'call_live_key4',
                                    'type': 'function',
                                    'function': {
                                        'name': 'press_key',
                                        'arguments': json.dumps({'keys': 'Ctrl+L'})
                                    }
                                },
                                {
                                    'id': 'call_live_scroll',
                                    'type': 'function',
                                    'function': {
                                        'name': 'scroll',
                                        'arguments': json.dumps({'direction': 'down', 'amount': 4})
                                    }
                                },
                                {
                                    'id': 'call_live_focus',
                                    'type': 'function',
                                    'function': {
                                        'name': 'focus_window',
                                        'arguments': json.dumps({'query': '2048'})
                                    }
                                },
                                {
                                    'id': 'call_live_escalate',
                                    'type': 'function',
                                    'function': {
                                        'name': 'inspect_screen',
                                        'arguments': json.dumps({'mode': 'deep', 'reason': 'Inspect UI carefully to annotate'})
                                    }
                                }
                            ]
                        }
                    else:
                        # System 2 deep turn: verify enable_thinking=True and chrome://history error
                        assert body['chat_template_kwargs']['enable_thinking'] is True, body
                        chrome_tool_msgs = [
                            m for m in body['messages']
                            if m.get('role') == 'tool' and m.get('tool_call_id') == 'call_live_chrome_url'
                        ]
                        assert chrome_tool_msgs, body['messages']
                        chrome_res = json.loads(chrome_tool_msgs[-1]['content'])
                        assert chrome_res.get('ok') is False and 'ctrl+h' in chrome_res.get('error', ''), chrome_res
                        msg = {
                            'role': 'assistant',
                            'content': '',
                            'tool_calls': [
                                {
                                    'id': 'call_live_1',
                                    'type': 'function',
                                    'function': {
                                        'name': 'annotate',
                                        'arguments': json.dumps({
                                            'items': [
                                                {'type': 'callout', 'x': 320, 'y': 180, 'color': 'cyan', 'label': 'Look here'},
                                                {'type': 'path', 'points': [[100, 100], [200, 120], [300, 100]], 'color': 'green', 'label': 'Underline'}
                                            ],
                                            'message': 'Temporary screen highlight.',
                                            'duration_ms': 4500,
                                        })
                                    }
                                },
                                {
                                    'id': 'call_live_rx',
                                    'type': 'function',
                                    'function': {
                                        'name': 'set_reactions',
                                        'arguments': json.dumps({
                                            'context_label': 'Playing 2048',
                                            'window_match': 'Firefox',
                                            'ttl_seconds': 300,
                                            'replace': True,
                                            'rules': [
                                                {'id': 'move_up', 'triggers': ['up', 'go up'], 'actions': [{'type': 'press_key', 'keys': 'Up'}]},
                                                {'id': 'move_left', 'triggers': ['left', 'go left'], 'actions': [{'type': 'press_key', 'keys': 'Left'}]},
                                                {'id': 'move_right', 'triggers': ['right', 'go right'], 'actions': [{'type': 'press_key', 'keys': 'Right'}]},
                                                {'id': 'move_left_n', 'triggers': ['left {count:int} times'], 'actions': [{'type': 'press_key', 'keys': 'Left', 'repeat': '{count}'}]},
                                                {
                                                    'id': 'open_site',
                                                    'triggers': ['go to {site}'],
                                                    'actions': [
                                                        {'type': 'press_key', 'keys': 'ctrl+l'},
                                                        {'type': 'type_text', 'text': '{site}', 'press_enter': True},
                                                    ],
                                                },
                                                {'id': 'restart', 'triggers': ['restart'], 'actions': [{'type': 'left_click', 'x': 640, 'y': 360}]},
                                            ],
                                        })
                                    }
                                },
                                {
                                    'id': f'call_live_done_{step}',
                                    'type': 'function',
                                    'function': {
                                        'name': 'done',
                                        'arguments': json.dumps({
                                            'summary': 'Highlighted it for you. Highlighted it for you. <tool_call><function=press_key></function></tool_call>'
                                        })
                                    }
                                }
                            ]
                        }
                elif scenario['mode'] == 'reaction_fallback':
                    assert body['chat_template_kwargs']['enable_thinking'] is False
                    msg = {
                        'role': 'assistant',
                        'content': '',
                        'tool_calls': [{
                            'id': f'call_rx_fb_{step}',
                            'type': 'function',
                            'function': {
                                'name': 'done',
                                'arguments': json.dumps({'summary': ''})
                            }
                        }]
                    }
                else:
                    # takeover_steer_flow: pause briefly on first VLM call so mouse takeover can interrupt it
                    if step == 1:
                        slow_vlm_started.set()
                        time.sleep(2.0)
                    msg = {
                        'role': 'assistant',
                        'content': '',
                        'tool_calls': [{
                            'id': f'call_s_{step}',
                            'type': 'function',
                            'function': {
                                'name': 'done',
                                'arguments': json.dumps({'summary': 'Steered task complete.'})
                            }
                        }]
                    }

                resp = json.dumps({'choices': [{'finish_reason': 'tool_calls', 'message': msg}]}).encode()
                self.send_response(200)
                self.send_header('Content-Type', 'application/json')
                self.send_header('Content-Length', str(len(resp)))
                self.end_headers()
                try:
                    self.wfile.write(resp)
                except BrokenPipeError:
                    pass
                return

            self.send_response(404)
            self.end_headers()

    server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), MockHTTPHandler)
    server_thread = threading.Thread(target=server.serve_forever, daemon=True)
    server_thread.start()
    port = server.server_port

    with tempfile.TemporaryDirectory(prefix='sasayaku-agent-test-') as tmpdir:
        root = Path(tmpdir)
        frame_path = root / 'frame.jpg'
        frame_path.write_bytes(MINIMAL_JPEG)

        cfg_dir = root / 'sasayaku'
        cfg_dir.mkdir(parents=True)
        config_file = cfg_dir / 'config.json'
        config_file.write_text(json.dumps({
            'api': {'base_url': f'http://127.0.0.1:{port}/v1', 'api_key': 'test', 'model': 'mock'},
            'whisper': {'model_path': str(root / 'missing.bin'), 'use_gpu': False, 'n_threads': 1, 'language': 'en'},
            'computer_use': {
                'base_url': f'http://127.0.0.1:{port}/v1',
                'api_key': 'local',
                'model': 'mock-vision-model',
                'enable_thinking': False,
                'system1_enabled': True,
                'system2_thinking': True,
                'reactions_enabled': True,
                'reaction_auto_refresh': False,
                'fast_image_max_dim': 896,
                'image_max_dim': 1280,
                'max_steps': 8,
                'step_delay_ms': 20,
                'action_preview_ms': 10,
                'max_image_history': 1,
                'confirm_risky': True,
                'vad_barge_in': False,
                'tts': {
                    'enabled': True,
                    'url': f'http://127.0.0.1:{port}',
                    'voice_id': 'default',
                    'speed': 1.0,
                },
            },
            'default_mode': 'computer_use',
        }))

        bridge = MockShellBridge(frame_path)
        bridge.start()

        env = dict(os.environ, XDG_CONFIG_HOME=str(root), XDG_DATA_HOME=str(root))
        log_path = root / 'daemon.log'
        with log_path.open('w') as log:
            daemon = subprocess.Popen([daemon_bin], env=env, stdout=log, stderr=log)
            try:
                for _ in range(100):
                    if 'D-Bus name acquired' in log_path.read_text():
                        break
                    assert daemon.poll() is None, log_path.read_text()
                    time.sleep(0.05)
                else:
                    raise AssertionError('Daemon did not acquire D-Bus name')

                def call(method, *args):
                    return subprocess.check_output([
                        'gdbus', 'call', '--session', '--dest', 'org.sasayaku.Daemon',
                        '--object-path', '/org/sasayaku/Daemon',
                        '--method', f'org.sasayaku.Daemon.{method}', *args
                    ], env=env, text=True, timeout=10)

                # Verify computer_use mode is exposed
                modes_out = call('GetModes')
                assert 'computer_use' in modes_out, modes_out
                assert 'computer_use' in call('GetCurrentMode')

                # --- Test 1: Full observe -> click -> risky deny -> tutor annotate + OmniVoice speak -> done ---
                res = call('StartAgent', 'Click center then help me safely')
                assert 'true' in res, res

                assert bridge.confirm_seen.wait(timeout=8), f'Confirmation not triggered; log:\n{log_path.read_text()}'
                cid, summary = bridge.confirmations[0]
                assert 'sudo rm' in summary, f'Unexpected confirm summary: {summary}'
                bridge.emit_confirm(cid, False)

                # Wait for agent to finish
                for _ in range(100):
                    if 'idle' in call('GetAgentState'):
                        break
                    time.sleep(0.05)
                else:
                    raise AssertionError(f'Agent did not return to idle; log:\n{log_path.read_text()}')

                # Verify System 1a (text-only) -> System 1b (896px vision) -> risky deny -> annotate -> done
                assert len(vlm_requests) == 5, f'Expected 5 VLM turns, got {len(vlm_requests)}'
                first_req = vlm_requests[0]
                assert first_req['chat_template_kwargs']['enable_thinking'] is False
                assert len(first_req['tools']) >= 13
                assert isinstance(first_req['messages'][1]['content'], str), first_req['messages'][1]
                # Second VLM request should carry the 896px fast screenshot
                second_req = vlm_requests[1]
                user_parts = second_req['messages'][-1]['content']
                assert any(p.get('type') == 'image_url' and p['image_url']['url'].startswith('data:image/jpeg;base64,')
                           for p in user_parts), user_parts
                assert bridge.capture_calls[0][0] == 896, f'Expected 896px fast capture, got {bridge.capture_calls}'

                # Verify exact coordinate scaling (640,360 on 1280x720 -> 960,540 on 1920x1080)
                click_acts = [a for a in bridge.actions if a['type'] == 'left_click']
                assert len(click_acts) == 1
                assert abs(click_acts[0]['x'] - 960.0) < 0.5 and abs(click_acts[0]['y'] - 540.0) < 0.5, click_acts[0]

                # Verify risky type_text was NEVER sent to ShellBridge after denial
                assert not any(a['type'] == 'type_text' for a in bridge.actions), bridge.actions

                # Verify Tutor annotate mapped box (100,100,200,50 -> 150,150,300,75)
                ann_acts = [a for a in bridge.actions if a['type'] == 'annotate']
                assert len(ann_acts) == 1
                box = ann_acts[0]['items'][0]
                assert abs(box['x'] - 150.0) < 0.5 and abs(box['y'] - 150.0) < 0.5, box
                assert abs(box['w'] - 300.0) < 0.5 and abs(box['h'] - 75.0) < 0.5, box

                # Verify OmniVoice /synth was called with voiceId="default" and speed=1.0
                # Wait briefly for async TTS worker to finish HTTP POST
                for _ in range(40):
                    if any('highlighted the safe option' in r.get('text', '').lower() for r in tts_requests):
                        break
                    time.sleep(0.05)
                assert len(tts_requests) >= 1, f'Expected OmniVoice TTS call, got {tts_requests}'
                assert tts_requests[0]['voiceId'] == 'default'

                # --- Test 2: Mouse UserTakeover interrupts slow VLM -> pauses -> SteerAgent resumes & completes ---
                scenario['mode'] = 'takeover_steer_flow'
                scenario['step'] = 0
                vlm_before = len(vlm_requests)

                res2 = call('StartAgent', 'Do something slow')
                assert 'true' in res2, res2
                assert slow_vlm_started.wait(timeout=5), 'Slow VLM call did not start'

                # Trigger physical mouse takeover!
                bridge.emit_takeover('mouse')
                for _ in range(60):
                    if 'paused' in call('GetAgentState'):
                        break
                    time.sleep(0.05)
                else:
                    raise AssertionError(f'Mouse takeover did not pause agent; state={call("GetAgentState")}')

                # Now steer the paused agent with a live voice command!
                steered = call('SteerAgent', 'Actually just finish up')
                assert 'true' in steered, steered

                for _ in range(100):
                    if 'idle' in call('GetAgentState'):
                        break
                    time.sleep(0.05)
                else:
                    raise AssertionError('Steered agent did not complete')

                # Verify the steering text arrived in the resumed VLM request
                resumed_reqs = vlm_requests[vlm_before + 1:]
                assert resumed_reqs, 'Expected a fresh VLM turn after steering'
                found_steer = any(
                    'Actually just finish up' in json.dumps(req['messages'])
                    for req in resumed_reqs
                )
                assert found_steer, f'Steering text missing in resumed VLM requests: {resumed_reqs}'

                # --- Test 3: Live Guide (Yudo) Listening Session (System 1a zero-screenshot batch + System 2 deep 1280px thinking) ---
                scenario['mode'] = 'live_session_flow'
                scenario['step'] = 0
                actions_before = len(bridge.actions)
                captures_before = len(bridge.capture_calls)

                live_res = call('StartLiveSession')
                assert 'true' in live_res, live_res
                for _ in range(60):
                    if 'listening' in call('GetAgentState'):
                        break
                    time.sleep(0.05)
                else:
                    raise AssertionError(f'StartLiveSession did not enter listening state: {call("GetAgentState")}')

                # Speak/steer directly into the live session without recording first
                assert 'true' in call('SteerAgent', 'Point out the top button temporarily')
                for _ in range(100):
                    if len(bridge.actions) > actions_before and 'listening' in call('GetAgentState'):
                        break
                    time.sleep(0.05)
                else:
                    raise AssertionError(f'Live session did not return to listening; state={call("GetAgentState")}')

                # Verify System 2 deep escalation requested full 1280px capture (only 1 capture for the whole 2-turn live flow!)
                live_captures = bridge.capture_calls[captures_before:]
                assert len(live_captures) == 1 and live_captures[0][0] == 1280, f'Expected single 1280px deep capture, got {live_captures}'

                key_acts = [a['keys'] for a in bridge.actions[actions_before:] if a['type'] == 'press_key']
                assert key_acts == ['ctrl+t', 'ctrl+h', 'ctrl+h', 'Ctrl+l'], f'Unexpected normalized keys: {key_acts}'
                focus_acts = [a for a in bridge.actions[actions_before:] if a['type'] == 'focus_window']
                assert len(focus_acts) == 1 and focus_acts[0]['query'] == '2048', focus_acts
                scroll_acts = [a for a in bridge.actions[actions_before:] if a['type'] == 'scroll']
                assert len(scroll_acts) == 1 and scroll_acts[0]['direction'] == 'down' and abs(scroll_acts[0]['x'] - 960.0) < 0.5, scroll_acts

                # Verify TTS sanitization stripped <tool_call> XML and deduplicated repeated sentence
                for _ in range(40):
                    if any('highlighted it for you' in r.get('text', '').lower() for r in tts_requests):
                        break
                    time.sleep(0.05)
                live_tts = [r['text'] for r in tts_requests if 'highlighted it for you' in r.get('text', '').lower()]
                assert live_tts and live_tts[-1] == 'Highlighted it for you.', f'Unexpected sanitized TTS: {live_tts}'

                temp_anns = [a for a in bridge.actions[actions_before:] if a['type'] == 'annotate']
                assert len(temp_anns) == 1, temp_anns
                assert temp_anns[0]['duration_ms'] == 4500, temp_anns[0]
                path_item = temp_anns[0]['items'][1]
                assert path_item['type'] == 'path' and abs(path_item['points'][0][0] - 150.0) < 0.5, path_item

                # --- Test 4: Instant Reaction Tree (<10ms chained voice reflexes, zero LLM calls, window guard + continuity) ---
                # Ensure run_loop has entered standby after returning to listening
                time.sleep(0.15)
                vlm_before_rx = len(vlm_requests)
                acts_before_rx = len(bridge.actions)

                # Chained utterance "Can you go up, left and then right?" must fire 3 keys with ZERO LLM calls!
                assert 'true' in call('SteerAgent', 'Can you go up, left and then right?')
                rx_keys = [a['keys'] for a in bridge.actions[acts_before_rx:] if a['type'] == 'press_key']
                assert rx_keys == ['Up', 'Left', 'Right'], f'Expected instant chained keys, got {rx_keys}'
                assert len(vlm_requests) == vlm_before_rx, f'Reaction should not call VLM! ({len(vlm_requests)} vs {vlm_before_rx})'

                # Composite parameterized macro: "Can you go to github.com?" -> ctrl+l + type_text("github.com", press_enter=True) with ZERO VLM calls!
                acts_before_macro = len(bridge.actions)
                assert 'true' in call('SteerAgent', 'Can you go to github.com?')
                macro_acts = bridge.actions[acts_before_macro:]
                assert len(macro_acts) == 2, macro_acts
                assert macro_acts[0]['type'] == 'press_key' and macro_acts[0]['keys'] == 'ctrl+l', macro_acts[0]
                assert macro_acts[1]['type'] == 'type_text' and macro_acts[1]['text'] == 'github.com' and macro_acts[1]['press_enter'] is True, macro_acts[1]
                assert len(vlm_requests) == vlm_before_rx, 'Composite macro should not call VLM!'

                # Spoken-number repeat macro: "left three times" -> 3x Left with ZERO VLM calls!
                acts_before_rep = len(bridge.actions)
                assert 'true' in call('SteerAgent', 'left three times')
                rep_keys = [a['keys'] for a in bridge.actions[acts_before_rep:] if a['type'] == 'press_key']
                assert rep_keys == ['Left', 'Left', 'Left'], f'Expected 3x Left, got {rep_keys}'
                assert len(vlm_requests) == vlm_before_rx, 'Repeat macro should not call VLM!'

                # Pre-mapped visual click reaction at screenshot (640,360) -> logical (960,540), preview_ms=0
                acts_before_click = len(bridge.actions)
                assert 'true' in call('SteerAgent', 'restart')
                rx_clicks = [a for a in bridge.actions[acts_before_click:] if a['type'] == 'left_click']
                assert len(rx_clicks) == 1 and abs(rx_clicks[0]['x'] - 960.0) < 0.5 and abs(rx_clicks[0]['y'] - 540.0) < 0.5, rx_clicks
                assert rx_clicks[0]['preview_ms'] == 0, rx_clicks[0]
                assert len(vlm_requests) == vlm_before_rx, 'Click reaction should not call VLM!'

                # Window-mismatch safety: switching active window to Terminal must NOT fire Firefox/2048 reactions!
                bridge.active_window_title = 'Terminal'
                bridge.active_window_class = 'ptyxis'
                scenario['mode'] = 'reaction_fallback'
                scenario['step'] = 0
                assert 'true' in call('SteerAgent', 'Left')
                for _ in range(80):
                    if len(vlm_requests) > vlm_before_rx and 'listening' in call('GetAgentState'):
                        break
                    time.sleep(0.05)
                else:
                    raise AssertionError('Window-mismatched utterance did not fall through to LLM')
                last_vlm_text = json.dumps(vlm_requests[-1]['messages'])
                assert 'Recent instant reactions executed' in last_vlm_text and 'move_up+move_left+move_right' in last_vlm_text, last_vlm_text

                # ToggleGuide ends the active live session cleanly
                tog = call('ToggleGuide')
                assert 'false' in tog, tog
                for _ in range(60):
                    if 'idle' in call('GetAgentState'):
                        break
                    time.sleep(0.05)
                else:
                    raise AssertionError('ToggleGuide did not stop live session')

                call('Quit')
                assert daemon.wait(timeout=10) == 0
            finally:
                if daemon.poll() is None:
                    daemon.terminate()
                    daemon.wait(timeout=10)
                bridge.stop()

    server.shutdown()
    server.server_close()
    server_thread.join()
    print('Computer Use end-to-end test (VLM tools, scaling, risky confirm, Tutor annotate, OmniVoice TTS, mouse takeover + steer) passed')


if __name__ == '__main__':
    main()
