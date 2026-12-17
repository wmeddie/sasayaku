# Sasayaku (囁く)

A local-first voice dictation and **Guide (Yudo)** desktop assistant. Runs entirely on your own hardware — speech recognition via [whisper.cpp](https://github.com/ggerganov/whisper.cpp), AI formatting and vision via [llama.cpp](https://github.com/ggml-org/llama.cpp) (`llama-server`) or any OpenAI-compatible server, and optional local voice replies via [OmniVoice](https://github.com/k2-fsa/OmniVoice). No cloud services required. *"Sasayaku"* means *"to whisper"* in Japanese, and *"Yudo"* (誘導) means *"guide"*.

## Platform Status

| Platform | Voice Dictation & AI Modes | Guide (Yudo) Live Desktop Assistant |
|----------|----------------------------|-------------------------------------|
| **Linux (GNOME Shell 48–50 / Wayland)** | ✅ Supported | ✅ Supported *(first release)* |
| **macOS** | ✅ Supported | 🚧 Coming soon |
| **Windows** | ✅ Supported | 🚧 Coming soon |

> **Note:** This first Guide (Yudo) release targets **Linux (GNOME Shell on Wayland)**. Native macOS and Windows support for Guide (Yudo) is coming soon.

## Features

### Voice Dictation & Translation
- **Fully local speech-to-text** via `whisper.cpp` (Vulkan GPU, CUDA, OpenVINO, Metal, or CPU)
- **AI-enhanced modes** — Voice to Text, Email, Note, Prompt, Super (clipboard context), Code, and custom user modes
- **Translate before formatting** — choose a target language, toggle translation from the panel menu, or click **Translate once** on any result
- **Floating HUD overlay** — live waveform visualization and editable transcription results before pasting
- **App-aware mode switching & custom vocabulary**
- **Global hotkey** — toggle recording from anywhere (`Ctrl+Alt+Space` on Linux GNOME, `Option+Space` on macOS, `Alt+Space` on Windows)

### Guide (Yudo) — Live Voice & Vision Desktop Assistant *(Linux GNOME)*
- **Hands-free live listening** — starts listening immediately with adaptive voice activity detection (VAD); speak naturally to give instructions or interrupt/steer mid-task
- **Temporary screen annotations** — highlights UI elements with auto-fading boxes, circles, arrows, callouts, and freehand paths to *show* you where things are without taking over
- **Instant Voice Reaction Trees & Parameterized Macros (`set_reactions`)** — the model dynamically pre-compiles context-aware voice-to-action reaction trees (including multi-step composite macros with `{slot}` / `{count:int}` speech capture like `"go to {site}"` → `Ctrl+L` + type + Enter, `"left {count:int} times"`, game arrows, media controls, and nested `next_rules` branches) and quietly refreshes them when you switch windows, executing matching & chained voice cues locally in **<10 ms** with zero LLM latency
- **Fast System 1 / System 2 loop** — handles direct actions, shortcuts, URLs, and typing immediately without image prefill (~0.4–1.0s), uses compact fast vision + atomic action batching for clicks/highlights, and escalates to full-resolution mode only when needed
- **Built-in safety & instant takeover** — move your mouse anytime to immediately pause/take back control, double-tap `Escape` (or press `Ctrl+Alt+Esc`) as a kill switch, and approve or deny terminal commands and destructive shortcuts inline
- **Works with llama.cpp and any OpenAI-compatible Vision model** — `llama.cpp` (`llama-server`), vLLM, LM Studio, or OpenAI API
- **Optional local spoken feedback** — bundled interruptible [OmniVoice](https://github.com/k2-fsa/OmniVoice) HTTP TTS server ([`scripts/omnivoice_server.py`](scripts/omnivoice_server.py)) that cuts off the instant you speak

## Quick Start (Linux — Recommended)

Clone the repository and run the interactive setup script:

```bash
git clone --recurse-submodules https://github.com/wmeddie/sasayaku.git
cd sasayaku
./scripts/setup.sh
```

The setup script walks you through everything interactively:
1. Checks (and optionally installs) required build packages (`apt`, `dnf`, or `pacman`)
2. Builds `whisper.cpp` (Vulkan GPU, CUDA, or CPU), installs `sasayaku-daemon` + `sasayaku-cli` to `~/.local/bin`, and installs the GNOME Shell extension
3. Downloads a Whisper `.bin` speech recognition model to `~/.local/share/sasayaku/models/`
4. Configures your Vision & AI provider (`llama.cpp` `llama-server`, vLLM/LM Studio, or OpenAI) and auto-detects running models
5. Lets you pick your PipeWire microphone
6. Optionally installs local **OmniVoice TTS** + a user `systemd` service for spoken replies
7. Safely writes `~/.config/sasayaku/config.json` (preserving any custom modes or vocabulary)

Then **log out and log back in** (Wayland loads new GNOME Shell extensions at login) and enable the extension:

```bash
gnome-extensions enable sasayaku@wmeddie.github
```

> **Tip:** To change models, endpoints, microphone, or TTS later without rebuilding, run `./scripts/setup.sh --configure-only` or open **Preferences** from the top-bar mic menu.

## Using Guide (Yudo)

Once the extension is enabled (the daemon auto-starts automatically over D-Bus):

- **Dictation**: Click the top-bar mic icon → **Start Recording**, or press **Ctrl+Alt+Space**
- **Live Guide (Yudo)**: Click the top-bar mic icon → **Start Guide (Yudo)**, or run:
  ```bash
  sasayaku-cli guide          # Toggle live hands-free listening session
  sasayaku-cli agent "Open Chrome and search for GNOME 50 features"   # One-shot task
  sasayaku-cli steer "Highlight the settings button instead"          # Steer active session
  sasayaku-cli cancel-agent   # Stop immediately
  ```
- **Voice commands while Guide (Yudo) is listening**:
  - Ask it to do things: *"Open Firefox and look up..."*, *"Open my Downloads folder"*, *"Turn the volume down"*
  - Ask it to show you: *"Show me where the notification settings are"*, *"Highlight the search bar"* (draws temporary glowing annotations that fade out cleanly)
  - Control it hands-free: say *"stop"*, *"pause"*, *"resume"*, or *"exit guide"*
- **Physical safety controls**:
  - **Move your mouse** at any time to immediately take back control
  - Press **Escape twice** (or **Ctrl+Alt+Esc**) to stop immediately
  - Terminal input and destructive shortcuts (e.g. `Alt+F4`, `Ctrl+Q`, `sudo`, `rm`) prompt for inline **Allow / Deny** confirmation (you can also say *"yes"* or *"no"* aloud)

### Running a Local Vision Model with llama.cpp

Any OpenAI-compatible vision model with tool-calling works. The recommended local backend is [llama.cpp](https://github.com/ggml-org/llama.cpp) (`llama-server`), which serves an OpenAI-compatible API on `http://localhost:8080/v1` and can pull multimodal GGUF models + vision projectors (`mmproj`) straight from Hugging Face:

```bash
# Example: serve a local vision model with tool calling on http://localhost:8080/v1
llama-server -hf ggml-org/Qwen2.5-VL-7B-Instruct-GGUF --port 8080 --jinja
```

You can also point **Vision API base URL** at any other multimodal GGUF model served by `llama-server` (including multi-model `--models-preset` configs), vLLM, LM Studio, or any OpenAI-compatible endpoint.

### Optional Local Spoken Voice (OmniVoice TTS)

`./scripts/setup.sh` can set this up automatically, or you can run [`scripts/omnivoice_server.py`](scripts/omnivoice_server.py) manually:

```bash
python3 -m venv ~/.local/share/sasayaku/omnivoice/.venv
~/.local/share/sasayaku/omnivoice/.venv/bin/pip install torch torchaudio omnivoice fastapi uvicorn soundfile numpy

# Bake a reusable voice preset (downloads k2-fsa/OmniVoice on first run)
~/.local/share/sasayaku/omnivoice/.venv/bin/python scripts/omnivoice_server.py \
  --bake default --instruct "female, young adult, warm, clear, moderate pitch"

# Start the local TTS server (http://127.0.0.1:8091)
~/.local/share/sasayaku/omnivoice/.venv/bin/python scripts/omnivoice_server.py
```

Then enable **Speak replies via OmniVoice** in **Preferences → Daemon Settings → Agent Voice (OmniVoice TTS)**.

## Manual Platform Setup

### Linux (GNOME Shell / Wayland)

**Prerequisites**: GTK4, libadwaita, PipeWire, Meson, Ninja, CMake, libcurl, nlohmann-json, Vulkan (recommended for GPU-accelerated Whisper)

```bash
# Ubuntu / Debian dependencies
sudo apt install build-essential git meson ninja-build pkg-config cmake curl python3 \
  libgtk-4-dev libadwaita-1-dev libgio-2.0-dev \
  libpipewire-0.3-dev libspa-0.2-dev \
  libcurl4-openssl-dev nlohmann-json3-dev \
  glslc libvulkan-dev mesa-vulkan-drivers

# Build whisper.cpp with Vulkan GPU support (or omit -DGGML_VULKAN=ON for CPU)
git submodule update --init --recursive
cmake -S whisper.cpp -B whisper.cpp/build -DGGML_VULKAN=ON -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON
cmake --build whisper.cpp/build -j"$(nproc)"

# Build and install Sasayaku to ~/.local
meson setup build --prefix="$HOME/.local"
meson compile -C build
meson install -C build

# Install the GNOME Shell extension
./gnome-extension/install.sh
```

Log out and back in, then enable the extension:

```bash
gnome-extensions enable sasayaku@wmeddie.github
```

Download a Whisper model from the [whisper.cpp Hugging Face repo](https://huggingface.co/ggerganov/whisper.cpp/tree/main) into `~/.local/share/sasayaku/models/`, or run `./scripts/setup.sh --configure-only`.

| Model | Size | Speed | Quality |
|-------|------|-------|---------|
| `ggml-tiny.en.bin` | 75 MB | Fastest | Basic (English) |
| `ggml-base.en.bin` | 142 MB | Fast | Good (English) |
| `ggml-small.bin` | 466 MB | Moderate | Better (Multilingual) |
| `ggml-large-v3-turbo.bin` | 1.6 GB | Fast–Moderate | Excellent (Multilingual, recommended) |
| `ggml-large-v3.bin` | 3.1 GB | Slowest | Best (Multilingual) |

Config location: `$XDG_CONFIG_HOME/sasayaku/config.json` (default `~/.config/sasayaku/config.json`).

### macOS *(Dictation available; Guide / Yudo coming soon)*

**Prerequisites**: Xcode, Homebrew

```bash
brew install xcodegen
git submodule update --init --recursive
cd macos && ./build.sh
```

The app runs as a menu bar icon. Press **Option+Space** to toggle recording.
Config location: `~/Library/Application Support/Sasayaku/config.json`

### Windows *(Dictation available; Guide / Yudo coming soon)*

**Prerequisites**: Visual Studio with C++ workload, CMake, curl

```bash
git submodule update --init --recursive
cmake -S whisper.cpp -B whisper.cpp/build -DCMAKE_BUILD_TYPE=Release
cmake --build whisper.cpp/build --config Release
windows\build.bat
```

Press **Alt+Space** to toggle recording. The app lives in the system tray.
Config location: `%APPDATA%\Sasayaku\config.json`

## Modes & Translation

Sasayaku processes transcriptions through configurable AI modes. Each mode has a **system prompt** and a **user message template** (default `{transcript}`).

| Mode | Description |
|------|-------------|
| **Voice to Text** | Raw transcription, no AI processing |
| **Email** | Formats speech as a professional email |
| **Note** | Converts speech to organized bullet-point notes |
| **Prompt** | Turns speech into a well-structured AI prompt |
| **Super** | Uses clipboard content as context (`{clipboard}`) |
| **Code** | Generates or explains code from speech |
| **Guide (Yudo)** | Live hands-free voice-and-vision desktop assistant *(Linux GNOME)* |

### Translation before mode processing (GNOME)

Set **Translate to** in **Preferences → Daemon Settings → Translation** (e.g., `Japanese` or `Spanish`), then toggle **Translate to …** directly from the panel menu, or click **Translate once** on any transcription result.

Pipeline: Whisper transcription → vocabulary replacements → LLM translation → selected mode.

## Architecture

```
┌──────────────────────────────────────────────────────────┐
│                     Shared C++17 Core                    │
│  whisper.cpp │ PipeWire Audio │ OpenAI VLM/LLM Client    │
│  Guide (Yudo) Agent + VAD │ OmniVoice TTS │ Config       │
└──────────────────────────┬───────────────────────────────┘
                           │
        ┌──────────────────┼──────────────────┐
        │                  │                  │
┌───────┴───────┐   ┌──────┴──────┐    ┌──────┴──────┐
│ Linux (GNOME) │   │    macOS    │    │   Windows   │
│  GNOME Shell  │   │   SwiftUI   │    │    Win32    │
│  Extension    │   │   AVAudio   │    │   WASAPI    │
│  ShellBridge  │   │  (Yudo soon)│    │ (Yudo soon) │
│  Overlay/HUD  │   │             │    │             │
└───────────────┘   └─────────────┘    └─────────────┘
```

On Linux GNOME Wayland, the extension provides a native `org.sasayaku.ShellBridge` D-Bus bridge inside GNOME Shell using `Shell.Screenshot`, `Clutter.Seat` virtual pointer/keyboard devices, and click-through `St.DrawingArea` overlays for glowing indicators, reticles, inline confirmations, and temporary visual annotations.

## Configuration

Example `~/.config/sasayaku/config.json`:

```json
{
  "api": {
    "base_url": "http://localhost:8080/v1",
    "api_key": "local",
    "model": "local",
    "temperature": 0.7,
    "max_tokens": 2048,
    "timeout_seconds": 30
  },
  "whisper": {
    "model_path": "/home/user/.local/share/sasayaku/models/ggml-large-v3-turbo.bin",
    "use_gpu": true,
    "gpu_device": 0,
    "n_threads": 4,
    "language": "auto"
  },
  "audio": {
    "device_name": ""
  },
  "translation": {
    "enabled": false,
    "target_language": "Japanese"
  },
  "computer_use": {
    "base_url": "http://localhost:8080/v1",
    "api_key": "local",
    "model": "local",
    "temperature": 0.4,
    "max_tokens": 1024,
    "timeout_seconds": 90,
    "enable_thinking": false,
    "system1_enabled": true,
    "system2_thinking": false,
    "reactions_enabled": true,
    "reaction_auto_refresh": true,
    "fast_image_max_dim": 896,
    "max_steps": 25,
    "image_max_dim": 1280,
    "max_image_history": 1,
    "confirm_risky": true,
    "vad_barge_in": true,
    "vad_threshold": 0.014,
    "vad_silence_ms": 600,
    "tts": {
      "enabled": false,
      "url": "http://localhost:8091",
      "voice_id": "default",
      "speed": 1.0,
      "timeout_seconds": 15
    }
  },
  "vocabulary": {
    "API": "API",
    "Kubernetes": "Kubernetes"
  },
  "default_mode": "voice_to_text"
}
```

### Template Variables

- `{transcript}` — transcribed speech (or translated text when translation is enabled)
- `{target_language}` — translation language when enabled
- `{clipboard}` — current clipboard content (for modes with `requires_clipboard: true`)

## Running Tests

```bash
meson test -C build --print-errorlogs
python3 tests/shell_ui_smoke/run.py   # Headless GNOME Shell UI smoke test
```

## License

GPL-3.0 — see [LICENSE](LICENSE) for details.

## Credits

- [whisper.cpp](https://github.com/ggerganov/whisper.cpp) by Georgi Gerganov
- [llama.cpp](https://github.com/ggml-org/llama.cpp) for local LLM & vision inference
- [OmniVoice](https://github.com/k2-fsa/OmniVoice) for local neural TTS
