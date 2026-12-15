# Sasayaku Quick Start Guide (Linux / GNOME)

> **Platform note:** This guide covers **Linux (GNOME Shell 48–50 on Wayland)**, which is the first supported platform for **Guide (Yudo)**. macOS and Windows support for Guide (Yudo) is coming soon (see [README.md](README.md) for macOS/Windows dictation setup).

## 1. Run the Setup Script

```bash
git clone --recurse-submodules https://github.com/wmeddie/sasayaku.git
cd sasayaku
./scripts/setup.sh
```

`./scripts/setup.sh` installs dependencies (with your permission), builds `whisper.cpp` and Sasayaku, installs the GNOME Shell extension, downloads a Whisper model, configures your Vision/AI provider (`llama.cpp` `llama-server`, vLLM, LM Studio, or OpenAI), picks your microphone, and optionally sets up local **OmniVoice TTS**.

You can re-run configuration anytime without rebuilding:

```bash
./scripts/setup.sh --configure-only
```

## 2. Enable the GNOME Shell Extension

On Wayland, GNOME Shell loads newly installed extensions on login:

1. **Log out and log back in**
2. Enable the extension:
   ```bash
   gnome-extensions enable sasayaku@wmeddie.github
   ```

A microphone icon will appear in the GNOME top bar. The daemon starts automatically over D-Bus whenever you trigger recording, Guide (Yudo), or `sasayaku-cli`.

## 3. Start Using Sasayaku

### Voice Dictation
- Click the top-bar mic icon → **Start Recording**, or press **Ctrl+Alt+Space**
- Speak, then press **Ctrl+Alt+Space** again to transcribe
- Edit the transcription in the floating HUD if needed and paste straight into your active window

### Guide (Yudo) — Live Voice & Vision Assistant
- Click the top-bar mic icon → **Start Guide (Yudo)** (or run `sasayaku-cli guide`)
- Guide enters live listening immediately — just speak naturally:
  - *"Open Firefox and search for..."*
  - *"Show me where the sound settings are"* (draws temporary glowing screen annotations)
  - *"Open my Downloads folder"*
- **Instant takeover & safety**:
  - **Move your mouse** anytime to take back control immediately
  - Press **Escape twice** (or **Ctrl+Alt+Esc**) to stop immediately
  - Say *"stop"*, *"pause"*, *"resume"*, or *"exit guide"*
  - Terminal input and destructive shortcuts ask for inline **Allow / Deny** confirmation

## 4. Useful CLI Commands

```bash
sasayaku-cli toggle-recording     # Start/stop voice dictation
sasayaku-cli status               # Check dictation daemon state
sasayaku-cli guide                # Toggle live hands-free Guide (Yudo)
sasayaku-cli agent "<task>"       # Run a one-shot Guide (Yudo) task
sasayaku-cli steer "<update>"     # Send a live steering instruction
sasayaku-cli cancel-agent         # Stop Guide (Yudo) immediately
sasayaku-cli agent-status         # Check Guide (Yudo) state
```

## 5. Troubleshooting

- **Daemon logs**: `journalctl --user -g sasayaku -f` (or run `~/.local/bin/sasayaku-daemon` in a terminal after quitting the existing instance with `gdbus call --session --dest org.sasayaku.Daemon --object-path /org/sasayaku/Daemon --method org.sasayaku.Daemon.Quit`)
- **GNOME Shell extension logs**: `journalctl --user -u org.gnome.Shell@wayland.service -g sasayaku -f`
- **Verify ShellBridge**: `gdbus call --session --dest org.sasayaku.ShellBridge --object-path /org/sasayaku/ShellBridge --method org.sasayaku.ShellBridge.Ping` (should return `(true,)`)
- **Verify Microphone**: `pw-dump | grep -i Audio/Source` and check GNOME Settings → Sound → Input
- **Configuration file**: `~/.config/sasayaku/config.json` (editable via **Preferences → Daemon Settings** in the top-bar mic menu or `./scripts/setup.sh --configure-only`)
