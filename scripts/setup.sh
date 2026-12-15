#!/usr/bin/env bash
# Interactive Linux installer & configurator for Sasayaku + Guide (Yudo).
#
# Usage:
#   ./scripts/setup.sh                     # Full interactive build + setup
#   ./scripts/setup.sh --configure-only    # Skip build, only configure models/AI/TTS
#   ./scripts/setup.sh --non-interactive   # Apply flags/defaults without prompting
#   ./scripts/setup.sh --help              # Show all options
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
UUID="sasayaku@wmeddie.github"

CONFIG_HOME="${XDG_CONFIG_HOME:-$HOME/.config}"
DATA_HOME="${XDG_DATA_HOME:-$HOME/.local/share}"
CONFIG_DIR="$CONFIG_HOME/sasayaku"
CONFIG_PATH="$CONFIG_DIR/config.json"
MODELS_DIR="$DATA_HOME/sasayaku/models"
OMNIVOICE_DIR="$DATA_HOME/sasayaku/omnivoice"
SYSTEMD_USER_DIR="$CONFIG_HOME/systemd/user"

# Defaults / CLI overrides
CONFIGURE_ONLY=0
NON_INTERACTIVE=0
WHISPER_BACKEND=""
WHISPER_MODEL_PATH=""
WHISPER_LANG=""
WHISPER_USE_GPU=""
API_BASE_URL=""
API_KEY=""
API_MODEL=""
VLM_BASE_URL=""
VLM_KEY=""
VLM_MODEL=""
MIC_DEVICE=""
ENABLE_TTS=""
TTS_URL=""
TTS_VOICE=""
INSTALL_OMNIVOICE=0
OMNIVOICE_BACKEND=""

# Terminal colors (disabled when non-TTY)
if [[ -t 1 ]]; then
    BOLD=$'\033[1m'
    DIM=$'\033[2m'
    CYAN=$'\033[36m'
    GREEN=$'\033[32m'
    YELLOW=$'\033[33m'
    RED=$'\033[31m'
    RESET=$'\033[0m'
else
    BOLD="" DIM="" CYAN="" GREEN="" YELLOW="" RED="" RESET=""
fi

usage() {
    cat <<'EOF'
Sasayaku + Guide (Yudo) Linux Setup Script

Usage:
  ./scripts/setup.sh [options]

Options:
  --configure-only             Skip building/installing binaries & extension; only configure
  --non-interactive            Run without interactive prompts (uses defaults + flags below)
  --whisper-backend <type>     Whisper build backend: vulkan, cuda, cpu, skip
  --whisper-model <path>       Path to a whisper.cpp .bin model file
  --language <code>            Whisper spoken language code (default: auto)
  --api-url <url>              Dictation LLM OpenAI-compatible base URL
  --api-key <key>              Dictation LLM API key
  --api-model <name>           Dictation LLM model name
  --vlm-url <url>              Guide (Yudo) Vision API base URL
  --vlm-key <key>              Guide (Yudo) Vision API key
  --vlm-model <name>           Guide (Yudo) Vision model name
  --mic <device_name>          PipeWire input device node name (empty = system default)
  --enable-tts                 Enable OmniVoice spoken feedback for Guide (Yudo)
  --disable-tts                Disable OmniVoice spoken feedback
  --tts-url <url>              OmniVoice HTTP server URL (default: http://localhost:8091)
  --tts-voice <name>           OmniVoice voice preset name (default: default)
  -h, --help                   Show this help message
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --configure-only) CONFIGURE_ONLY=1; shift ;;
        --non-interactive) NON_INTERACTIVE=1; shift ;;
        --whisper-backend) WHISPER_BACKEND="$2"; shift 2 ;;
        --whisper-model) WHISPER_MODEL_PATH="$2"; shift 2 ;;
        --language) WHISPER_LANG="$2"; shift 2 ;;
        --api-url) API_BASE_URL="$2"; shift 2 ;;
        --api-key) API_KEY="$2"; shift 2 ;;
        --api-model) API_MODEL="$2"; shift 2 ;;
        --vlm-url) VLM_BASE_URL="$2"; shift 2 ;;
        --vlm-key) VLM_KEY="$2"; shift 2 ;;
        --vlm-model) VLM_MODEL="$2"; shift 2 ;;
        --mic) MIC_DEVICE="$2"; shift 2 ;;
        --enable-tts) ENABLE_TTS="true"; shift ;;
        --disable-tts) ENABLE_TTS="false"; shift ;;
        --tts-url) TTS_URL="$2"; shift 2 ;;
        --tts-voice) TTS_VOICE="$2"; shift 2 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "${RED}Unknown option: $1${RESET}" >&2; usage >&2; exit 1 ;;
    esac
done

info()    { printf "%s==>%s %s\n" "$CYAN$BOLD" "$RESET" "$*"; }
success() { printf "%s✓%s %s\n" "$GREEN$BOLD" "$RESET" "$*"; }
warn()    { printf "%s!%s %s\n" "$YELLOW$BOLD" "$RESET" "$*"; }
err()     { printf "%s✗%s %s\n" "$RED$BOLD" "$RESET" "$*" >&2; }

section() {
    echo
    printf "%s────────────────────────────────────────────────────────────%s\n" "$DIM" "$RESET"
    printf "%s%s%s\n" "$BOLD$CYAN" "$*" "$RESET"
    printf "%s────────────────────────────────────────────────────────────%s\n" "$DIM" "$RESET"
}

ask() {
    local prompt="$1" default="${2:-}" reply=""
    if [[ "$NON_INTERACTIVE" -eq 1 ]]; then
        printf "%s" "$default"
        return
    fi
    if [[ -n "$default" ]]; then
        read -r -p "${BOLD}${prompt}${RESET} [${DIM}${default}${RESET}]: " reply || true
        printf "%s" "${reply:-$default}"
    else
        read -r -p "${BOLD}${prompt}${RESET}: " reply || true
        printf "%s" "$reply"
    fi
}

ask_yes_no() {
    local prompt="$1" default="${2:-y}" reply=""
    if [[ "$NON_INTERACTIVE" -eq 1 ]]; then
        [[ "$default" == "y" ]] && return 0 || return 1
    fi
    local hint="Y/n"
    [[ "$default" == "n" ]] && hint="y/N"
    read -r -p "${BOLD}${prompt}${RESET} [${DIM}${hint}${RESET}]: " reply || true
    reply="${reply:-$default}"
    [[ "${reply,,}" == y* ]]
}

detect_distro_family() {
    if command -v apt-get >/dev/null 2>&1; then
        echo "apt"
    elif command -v dnf >/dev/null 2>&1; then
        echo "dnf"
    elif command -v pacman >/dev/null 2>&1; then
        echo "pacman"
    else
        echo "unknown"
    fi
}

probe_openai_models() {
    local base_url="$1" api_key="${2:-}"
    local url="${base_url%/}/models"
    local auth_args=()
    [[ -n "$api_key" ]] && auth_args=(-H "Authorization: Bearer $api_key")
    curl -fsS --max-time 3 "${auth_args[@]}" "$url" 2>/dev/null | python3 -c '
import json, sys
try:
    data = json.load(sys.stdin)
    ids = [m.get("id", "") for m in data.get("data", []) if isinstance(m, dict) and m.get("id")]
    for mid in ids[:12]:
        print(mid)
except Exception:
    pass
' 2>/dev/null || true
}

check_platform_and_deps() {
    section "1. Platform & Dependency Check"
    if [[ "$(uname -s)" != "Linux" ]]; then
        err "Sasayaku Guide (Yudo) currently supports Linux (GNOME Shell Wayland) only."
        warn "macOS and Windows support for Guide (Yudo) is coming soon!"
        exit 1
    fi

    if [[ "${XDG_CURRENT_DESKTOP:-}" != *GNOME* ]]; then
        warn "Detected desktop '${XDG_CURRENT_DESKTOP:-unknown}'. Guide (Yudo) is designed for GNOME Shell (48-50) on Wayland."
    else
        local gs_ver=""
        gs_ver="$(gnome-shell --version 2>/dev/null || true)"
        success "Detected Linux desktop: ${gs_ver:-GNOME}"
    fi

    if [[ "$CONFIGURE_ONLY" -eq 1 ]]; then
        info "Skipping build dependency check (--configure-only)."
        return
    fi

    local missing_cmds=()
    for cmd in git cmake meson ninja g++ pkg-config curl python3; do
        command -v "$cmd" >/dev/null 2>&1 || missing_cmds+=("$cmd")
    done

    local missing_pkgs=()
    if command -v pkg-config >/dev/null 2>&1; then
        for pc in gtk4 gio-2.0 libpipewire-0.3 libspa-0.2 libcurl; do
            pkg-config --exists "$pc" 2>/dev/null || missing_pkgs+=("$pc")
        done
    fi

    if [[ ${#missing_cmds[@]} -eq 0 && ${#missing_pkgs[@]} -eq 0 ]]; then
        success "All required build tools and libraries are present."
        return
    fi

    warn "Missing tools: ${missing_cmds[*]:-none} | Missing pkg-config libs: ${missing_pkgs[*]:-none}"
    local family
    family="$(detect_distro_family)"
    local install_cmd=""
    case "$family" in
        apt)
            install_cmd="sudo apt-get update && sudo apt-get install -y build-essential git meson ninja-build pkg-config cmake curl python3 libgtk-4-dev libadwaita-1-dev libgio-2.0-dev libpipewire-0.3-dev libspa-0.2-dev libcurl4-openssl-dev nlohmann-json3-dev glslc libvulkan-dev"
            ;;
        dnf)
            install_cmd="sudo dnf install -y gcc-c++ git meson ninja-build pkgconf-pkg-config cmake curl python3 gtk4-devel libadwaita-devel glib2-devel pipewire-devel libcurl-devel json-devel glslc vulkan-loader-devel"
            ;;
        pacman)
            install_cmd="sudo pacman -S --needed base-devel git meson ninja pkgconf cmake curl python gtk4 libadwaita pipewire curl nlohmann-json shaderc vulkan-headers vulkan-icd-loader"
            ;;
    esac

    if [[ -n "$install_cmd" ]]; then
        echo "  Recommended install command:"
        echo "    $install_cmd"
        if ask_yes_no "Install missing system dependencies now?" "y"; then
            eval "$install_cmd"
            success "Dependencies installed."
        else
            warn "Continuing without installing system dependencies (build may fail if headers are missing)."
        fi
    else
        warn "Please install C++17 toolchain, cmake, meson, ninja, gtk4, pipewire, libcurl, and nlohmann-json."
    fi
}

build_and_install() {
    section "2. Build & Install Sasayaku"
    if [[ "$CONFIGURE_ONLY" -eq 1 ]]; then
        info "Skipping build & install (--configure-only)."
        return
    fi

    cd "$REPO_DIR"
    if [[ ! -f "$REPO_DIR/whisper.cpp/CMakeLists.txt" ]]; then
        info "Initializing whisper.cpp submodule..."
        git submodule update --init --recursive
    fi

    local whisper_built=0
    if [[ -f "$REPO_DIR/whisper.cpp/build/src/libwhisper.so" ]]; then
        whisper_built=1
    fi

    if [[ -z "$WHISPER_BACKEND" ]]; then
        if [[ "$whisper_built" -eq 1 && "$NON_INTERACTIVE" -eq 1 ]]; then
            WHISPER_BACKEND="skip"
        elif [[ "$NON_INTERACTIVE" -eq 1 ]]; then
            if command -v glslc >/dev/null 2>&1; then
                WHISPER_BACKEND="vulkan"
            else
                WHISPER_BACKEND="cpu"
            fi
        else
            echo "Choose whisper.cpp acceleration backend:"
            echo "  1) Vulkan GPU  ${DIM}(recommended — works on AMD, Intel, and NVIDIA GPUs)${RESET}"
            echo "  2) NVIDIA CUDA ${DIM}(requires nvcc / CUDA toolkit)${RESET}"
            echo "  3) CPU only    ${DIM}(works everywhere, no GPU SDK needed)${RESET}"
            if [[ "$whisper_built" -eq 1 ]]; then
                echo "  4) Skip        ${DIM}(keep existing whisper.cpp/build)${RESET}"
            fi
            local default_choice="1"
            [[ "$whisper_built" -eq 1 ]] && default_choice="4"
            local choice
            choice="$(ask "Select backend" "$default_choice")"
            case "$choice" in
                1) WHISPER_BACKEND="vulkan" ;;
                2) WHISPER_BACKEND="cuda" ;;
                3) WHISPER_BACKEND="cpu" ;;
                4) WHISPER_BACKEND="skip" ;;
                *) WHISPER_BACKEND="vulkan" ;;
            esac
        fi
    fi

    if [[ "$WHISPER_BACKEND" != "skip" ]]; then
        local cmake_flags=(-DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON)
        case "$WHISPER_BACKEND" in
            vulkan)
                cmake_flags+=(-DGGML_VULKAN=ON)
                WHISPER_USE_GPU="true"
                ;;
            cuda)
                cmake_flags+=(-DGGML_CUDA=ON)
                WHISPER_USE_GPU="true"
                ;;
            cpu)
                WHISPER_USE_GPU="false"
                ;;
            *)
                err "Unknown whisper backend: $WHISPER_BACKEND"
                exit 1
                ;;
        esac
        info "Building whisper.cpp ($WHISPER_BACKEND)..."
        cmake -S "$REPO_DIR/whisper.cpp" -B "$REPO_DIR/whisper.cpp/build" "${cmake_flags[@]}"
        cmake --build "$REPO_DIR/whisper.cpp/build" -j"$(nproc)"
        success "whisper.cpp built."
    else
        info "Keeping existing whisper.cpp build."
    fi

    info "Building Sasayaku daemon & CLI..."
    if [[ ! -d "$REPO_DIR/build" ]]; then
        meson setup "$REPO_DIR/build" --prefix="$HOME/.local"
    else
        meson configure "$REPO_DIR/build" -Dprefix="$HOME/.local"
    fi
    meson compile -C "$REPO_DIR/build"
    meson install -C "$REPO_DIR/build"
    success "Installed sasayaku-daemon and sasayaku-cli to $HOME/.local/bin"

    info "Installing GNOME Shell extension ($UUID)..."
    "$REPO_DIR/gnome-extension/install.sh" >/dev/null
    success "Installed GNOME Shell extension to $DATA_HOME/gnome-shell/extensions/$UUID"
}

configure_whisper_model() {
    section "3. Speech Recognition (Whisper Model)"
    mkdir -p "$MODELS_DIR"

    local existing_models=()
    while IFS= read -r -d '' f; do
        existing_models+=("$f")
    done < <(find "$MODELS_DIR" -maxdepth 1 -name 'ggml-*.bin' -print0 2>/dev/null | sort -z)

    if [[ -z "$WHISPER_MODEL_PATH" ]]; then
        if [[ ${#existing_models[@]} -gt 0 ]]; then
            info "Found existing Whisper model(s) in $MODELS_DIR:"
            local i=1
            for m in "${existing_models[@]}"; do
                echo "  $i) $(basename "$m") ($(du -h "$m" | cut -f1))"
                i=$((i + 1))
            done
        fi

        if [[ "$NON_INTERACTIVE" -eq 1 ]]; then
            if [[ ${#existing_models[@]} -gt 0 ]]; then
                WHISPER_MODEL_PATH="${existing_models[0]}"
            else
                WHISPER_MODEL_PATH="$MODELS_DIR/ggml-large-v3-turbo.bin"
            fi
        else
            local pick_existing=0
            if [[ ${#existing_models[@]} -gt 0 ]] && ask_yes_no "Use existing model ($(basename "${existing_models[0]}"))?" "y"; then
                WHISPER_MODEL_PATH="${existing_models[0]}"
                pick_existing=1
            fi

            if [[ "$pick_existing" -eq 0 ]]; then
                echo "Choose a Whisper model to download from Hugging Face:"
                echo "  1) ggml-large-v3-turbo.bin  ${DIM}(1.6 GB — multilingual, best accuracy & speed — recommended)${RESET}"
                echo "  2) ggml-small.bin           ${DIM}(466 MB — multilingual, balanced)${RESET}"
                echo "  3) ggml-base.en.bin         ${DIM}(142 MB — English-only, very fast)${RESET}"
                echo "  4) ggml-tiny.en.bin         ${DIM}(75 MB  — English-only, fastest)${RESET}"
                echo "  5) Enter a custom path      ${DIM}(skip download)${RESET}"
                local choice model_name=""
                choice="$(ask "Select model" "1")"
                case "$choice" in
                    1) model_name="ggml-large-v3-turbo.bin" ;;
                    2) model_name="ggml-small.bin" ;;
                    3) model_name="ggml-base.en.bin" ;;
                    4) model_name="ggml-tiny.en.bin" ;;
                    5) WHISPER_MODEL_PATH="$(ask "Full path to .bin model" "$MODELS_DIR/ggml-large-v3-turbo.bin")" ;;
                    *) model_name="ggml-large-v3-turbo.bin" ;;
                esac

                if [[ -n "$model_name" ]]; then
                    WHISPER_MODEL_PATH="$MODELS_DIR/$model_name"
                    if [[ ! -f "$WHISPER_MODEL_PATH" ]]; then
                        local url="https://huggingface.co/ggerganov/whisper.cpp/resolve/main/$model_name"
                        info "Downloading $model_name..."
                        curl -fL --progress-bar "$url" -o "${WHISPER_MODEL_PATH}.part"
                        mv "${WHISPER_MODEL_PATH}.part" "$WHISPER_MODEL_PATH"
                        success "Downloaded $WHISPER_MODEL_PATH"
                    else
                        success "Already present: $WHISPER_MODEL_PATH"
                    fi
                fi
            fi
        fi
    fi

    if [[ -z "$WHISPER_LANG" ]]; then
        WHISPER_LANG="$(ask "Spoken language code ('auto', 'en', 'ja', etc.)" "auto")"
    fi
    if [[ -z "$WHISPER_USE_GPU" ]]; then
        if [[ "$NON_INTERACTIVE" -eq 1 ]]; then
            WHISPER_USE_GPU="true"
        elif ask_yes_no "Enable GPU acceleration for Whisper?" "y"; then
            WHISPER_USE_GPU="true"
        else
            WHISPER_USE_GPU="false"
        fi
    fi
}

configure_ai_backends() {
    section "4. Vision & AI Model (Guide / Yudo + Dictation Modes)"
    echo "Guide (Yudo) works with any OpenAI-compatible Vision model (Ollama, llama.cpp, vLLM, LM Studio, or OpenAI)."

    if [[ -z "$VLM_BASE_URL" && "$NON_INTERACTIVE" -eq 0 ]]; then
        echo
        echo "Choose your Vision model provider for Guide (Yudo):"
        echo "  1) Ollama (Local — recommended)     ${DIM}http://localhost:11434/v1${RESET}"
        echo "  2) llama.cpp / llama-server (Local) ${DIM}http://localhost:8080/v1${RESET}"
        echo "  3) Local OpenAI-compatible server   ${DIM}(vLLM, LM Studio, custom port)${RESET}"
        echo "  4) OpenAI / Cloud API               ${DIM}https://api.openai.com/v1${RESET}"
        local choice
        choice="$(ask "Select provider" "1")"
        case "$choice" in
            1)
                VLM_BASE_URL="http://localhost:11434/v1"
                VLM_KEY="ollama"
                ;;
            2)
                VLM_BASE_URL="$(ask "llama-server base URL" "http://localhost:8080/v1")"
                VLM_KEY="$(ask "API key (leave 'local' if none)" "local")"
                ;;
            3)
                VLM_BASE_URL="$(ask "Server base URL (ending in /v1)" "http://localhost:8000/v1")"
                VLM_KEY="$(ask "API key (leave 'local' if none)" "local")"
                ;;
            4)
                VLM_BASE_URL="$(ask "API base URL" "https://api.openai.com/v1")"
                VLM_KEY="$(ask "API key" "")"
                ;;
            *)
                VLM_BASE_URL="http://localhost:11434/v1"
                VLM_KEY="ollama"
                ;;
        esac
    fi

    VLM_BASE_URL="${VLM_BASE_URL:-http://localhost:11434/v1}"
    VLM_KEY="${VLM_KEY:-ollama}"

    # Probe running server for available models
    local detected_models=""
    detected_models="$(probe_openai_models "$VLM_BASE_URL" "$VLM_KEY")"
    local suggested_vlm="qwen2.5vl:7b"
    if [[ "$VLM_BASE_URL" == *"api.openai.com"* ]]; then
        suggested_vlm="gpt-4o-mini"
    elif [[ -n "$detected_models" ]]; then
        success "Connected to $VLM_BASE_URL! Available model(s):"
        while IFS= read -r m; do
            echo "    - $m"
        done <<< "$detected_models"
        suggested_vlm="$(printf "%s\n" "$detected_models" | head -n 1)"
    else
        warn "Could not reach $VLM_BASE_URL right now (you can start your model server afterwards)."
    fi

    if [[ -z "$VLM_MODEL" ]]; then
        VLM_MODEL="$(ask "Vision model name for Guide (Yudo)" "$suggested_vlm")"
    fi

    # Offer to pull Ollama model automatically if Ollama is installed & model isn't pulled
    if [[ "$NON_INTERACTIVE" -eq 0 && "$VLM_BASE_URL" == *"11434"* ]] && command -v ollama >/dev/null 2>&1; then
        if ! printf "%s\n" "$detected_models" | grep -Fxq "$VLM_MODEL"; then
            if ask_yes_no "Pull '$VLM_MODEL' with Ollama now?" "n"; then
                ollama pull "$VLM_MODEL" || warn "ollama pull failed — you can run 'ollama pull $VLM_MODEL' later."
            fi
        fi
    fi

    # Dictation modes LLM (Email, Note, Code, Translation)
    if [[ -z "$API_BASE_URL" ]]; then
        if [[ "$NON_INTERACTIVE" -eq 1 ]] || ask_yes_no "Use the same endpoint ($VLM_BASE_URL) for dictation AI modes (Email/Note/Code/Translation)?" "y"; then
            API_BASE_URL="$VLM_BASE_URL"
            API_KEY="${API_KEY:-$VLM_KEY}"
            if [[ -z "$API_MODEL" ]]; then
                API_MODEL="$(ask "Text model for dictation modes" "$VLM_MODEL")"
            fi
        else
            API_BASE_URL="$(ask "Dictation API base URL" "http://localhost:11434/v1/")"
            API_KEY="$(ask "Dictation API key" "ollama")"
            API_MODEL="$(ask "Dictation text model" "qwen3:0.6b")"
        fi
    fi
    API_KEY="${API_KEY:-$VLM_KEY}"
    API_MODEL="${API_MODEL:-$VLM_MODEL}"
}

configure_microphone() {
    section "5. Microphone Selection"
    if [[ -n "$MIC_DEVICE" || "$NON_INTERACTIVE" -eq 1 ]]; then
        info "Microphone: ${MIC_DEVICE:-System default}"
        return
    fi

    local mics=()
    if command -v pw-dump >/dev/null 2>&1; then
        while IFS= read -r line; do
            [[ -n "$line" ]] && mics+=("$line")
        done < <(pw-dump 2>/dev/null | python3 -c '
import json, sys
try:
    for n in json.load(sys.stdin):
        p = (n.get("info") or {}).get("props") or {}
        if n.get("type") == "PipeWire:Interface:Node" and p.get("media.class") == "Audio/Source" and p.get("node.name"):
            print(f"{p[\"node.name\"]}\t{p.get(\"node.description\", p[\"node.name\"])}")
except Exception:
    pass
' 2>/dev/null || true)
    fi

    if [[ ${#mics[@]} -eq 0 ]]; then
        info "Using GNOME System Default microphone (you can change it anytime in Preferences)."
        MIC_DEVICE=""
        return
    fi

    echo "Available PipeWire microphones:"
    echo "  0) System default (follows GNOME Sound settings)"
    local idx=1
    for entry in "${mics[@]}"; do
        local desc="${entry#*$'\t'}"
        echo "  $idx) $desc"
        idx=$((idx + 1))
    done
    local choice
    choice="$(ask "Select microphone" "0")"
    if [[ "$choice" =~ ^[0-9]+$ && "$choice" -ge 1 && "$choice" -le ${#mics[@]} ]]; then
        local selected="${mics[$((choice - 1))]}"
        MIC_DEVICE="${selected%%$'\t'*}"
        success "Selected microphone: ${selected#*$'\t'}"
    else
        MIC_DEVICE=""
        info "Using System default microphone."
    fi
}

configure_omnivoice_tts() {
    section "6. Spoken Voice Feedback (Optional Local OmniVoice TTS)"
    echo "Guide (Yudo) can optionally speak back using local OmniVoice TTS (~2.5 GB VRAM on GPU, or CPU)."

    if [[ -z "$ENABLE_TTS" ]]; then
        if [[ "$NON_INTERACTIVE" -eq 1 ]]; then
            ENABLE_TTS="false"
        elif ask_yes_no "Enable local spoken responses (OmniVoice TTS)?" "n"; then
            ENABLE_TTS="true"
        else
            ENABLE_TTS="false"
        fi
    fi

    TTS_URL="${TTS_URL:-http://localhost:8091}"
    TTS_VOICE="${TTS_VOICE:-default}"

    if [[ "$ENABLE_TTS" != "true" ]]; then
        info "Spoken TTS disabled (you can enable it later in GNOME Preferences or by re-running setup)."
        return
    fi

    if [[ "$NON_INTERACTIVE" -eq 0 ]]; then
        TTS_URL="$(ask "OmniVoice HTTP server URL" "$TTS_URL")"
        TTS_VOICE="$(ask "Voice preset name" "$TTS_VOICE")"
        if curl -fsS --max-time 2 "${TTS_URL%/}/health" >/dev/null 2>&1; then
            success "OmniVoice server is already running at $TTS_URL!"
            return
        fi
        if ask_yes_no "Install local OmniVoice Python environment + user systemd service now?" "y"; then
            INSTALL_OMNIVOICE=1
            echo "Choose PyTorch accelerator for OmniVoice:"
            echo "  1) NVIDIA CUDA (cu124)"
            echo "  2) AMD ROCm (rocm6.2+)"
            echo "  3) CPU only"
            local bchoice
            bchoice="$(ask "Select PyTorch backend" "1")"
            case "$bchoice" in
                1) OMNIVOICE_BACKEND="cuda" ;;
                2) OMNIVOICE_BACKEND="rocm" ;;
                *) OMNIVOICE_BACKEND="cpu" ;;
            esac
        fi
    fi

    if [[ "$INSTALL_OMNIVOICE" -eq 1 ]]; then
        mkdir -p "$OMNIVOICE_DIR/presets"
        cp "$REPO_DIR/scripts/omnivoice_server.py" "$OMNIVOICE_DIR/omnivoice_server.py"
        chmod +x "$OMNIVOICE_DIR/omnivoice_server.py"

        info "Creating OmniVoice venv at $OMNIVOICE_DIR/.venv..."
        if command -v uv >/dev/null 2>&1; then
            uv venv --python 3.12 "$OMNIVOICE_DIR/.venv" 2>/dev/null || uv venv "$OMNIVOICE_DIR/.venv"
            case "$OMNIVOICE_BACKEND" in
                cuda)
                    uv pip install --python "$OMNIVOICE_DIR/.venv/bin/python" torch torchaudio --index-url https://download.pytorch.org/whl/cu124
                    ;;
                rocm)
                    uv pip install --python "$OMNIVOICE_DIR/.venv/bin/python" torch torchaudio --index-url https://download.pytorch.org/whl/rocm6.2.4
                    ;;
                *)
                    uv pip install --python "$OMNIVOICE_DIR/.venv/bin/python" torch torchaudio --index-url https://download.pytorch.org/whl/cpu
                    ;;
            esac
            uv pip install --python "$OMNIVOICE_DIR/.venv/bin/python" omnivoice fastapi uvicorn soundfile numpy
        else
            python3 -m venv "$OMNIVOICE_DIR/.venv"
            "$OMNIVOICE_DIR/.venv/bin/pip" install --upgrade pip
            case "$OMNIVOICE_BACKEND" in
                cuda)
                    "$OMNIVOICE_DIR/.venv/bin/pip" install torch torchaudio --index-url https://download.pytorch.org/whl/cu124
                    ;;
                rocm)
                    "$OMNIVOICE_DIR/.venv/bin/pip" install torch torchaudio --index-url https://download.pytorch.org/whl/rocm6.2.4
                    ;;
                *)
                    "$OMNIVOICE_DIR/.venv/bin/pip" install torch torchaudio --index-url https://download.pytorch.org/whl/cpu
                    ;;
            esac
            "$OMNIVOICE_DIR/.venv/bin/pip" install omnivoice fastapi uvicorn soundfile numpy
        fi

        local instruct
        instruct="$(ask "Voice style description for '$TTS_VOICE'" "female, young adult, warm, clear, moderate pitch")"
        info "Baking voice preset '$TTS_VOICE' (first run downloads OmniVoice weights)..."
        "$OMNIVOICE_DIR/.venv/bin/python" "$OMNIVOICE_DIR/omnivoice_server.py" \
            --bake "$TTS_VOICE" --instruct "$instruct"

        mkdir -p "$SYSTEMD_USER_DIR"
        cat > "$SYSTEMD_USER_DIR/omnivoice-tts.service" <<EOF
[Unit]
Description=Sasayaku Local OmniVoice TTS Server
After=network.target

[Service]
Type=simple
Environment=OMNIVOICE_DEFAULT_VOICE=$TTS_VOICE
Environment=OMNIVOICE_DEVICE=auto
Environment=OMNIVOICE_DTYPE=fp16
Environment=OMNIVOICE_EAGER_LOAD=1
ExecStart=$OMNIVOICE_DIR/.venv/bin/python $OMNIVOICE_DIR/omnivoice_server.py --host 127.0.0.1 --port 8091
Restart=on-failure
RestartSec=3

[Install]
WantedBy=default.target
EOF
        if command -v systemctl >/dev/null 2>&1; then
            systemctl --user daemon-reload
            systemctl --user enable --now omnivoice-tts.service
            success "Enabled and started omnivoice-tts.service on $TTS_URL"
        else
            success "Wrote $SYSTEMD_USER_DIR/omnivoice-tts.service"
        fi
    fi
}

write_config() {
    section "7. Writing Configuration"
    mkdir -p "$CONFIG_DIR"

    SASAYAKU_CFG_PATH="$CONFIG_PATH" \
    SASAYAKU_API_URL="$API_BASE_URL" \
    SASAYAKU_API_KEY="$API_KEY" \
    SASAYAKU_API_MODEL="$API_MODEL" \
    SASAYAKU_VLM_URL="$VLM_BASE_URL" \
    SASAYAKU_VLM_KEY="$VLM_KEY" \
    SASAYAKU_VLM_MODEL="$VLM_MODEL" \
    SASAYAKU_WHISPER_MODEL="$WHISPER_MODEL_PATH" \
    SASAYAKU_WHISPER_LANG="$WHISPER_LANG" \
    SASAYAKU_WHISPER_GPU="$WHISPER_USE_GPU" \
    SASAYAKU_MIC="$MIC_DEVICE" \
    SASAYAKU_TTS_ENABLED="$ENABLE_TTS" \
    SASAYAKU_TTS_URL="$TTS_URL" \
    SASAYAKU_TTS_VOICE="$TTS_VOICE" \
    python3 - <<'PY'
import json, os
from pathlib import Path

cfg_path = Path(os.environ["SASAYAKU_CFG_PATH"])
if cfg_path.exists():
    try:
        cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
        if not isinstance(cfg, dict):
            cfg = {}
    except Exception:
        cfg = {}
else:
    cfg = {}

api = cfg.setdefault("api", {})
api["base_url"] = os.environ["SASAYAKU_API_URL"]
api["api_key"] = os.environ["SASAYAKU_API_KEY"]
api["model"] = os.environ["SASAYAKU_API_MODEL"]
api.setdefault("temperature", 0.7)
api.setdefault("max_tokens", 2048)
api.setdefault("timeout_seconds", 30)

whisper = cfg.setdefault("whisper", {})
whisper["model_path"] = os.environ["SASAYAKU_WHISPER_MODEL"]
whisper["use_gpu"] = os.environ["SASAYAKU_WHISPER_GPU"].lower() == "true"
whisper.setdefault("gpu_device", 0)
whisper.setdefault("n_threads", 4)
whisper["language"] = os.environ["SASAYAKU_WHISPER_LANG"]

audio = cfg.setdefault("audio", {})
audio["device_name"] = os.environ["SASAYAKU_MIC"]

translation = cfg.setdefault("translation", {})
translation.setdefault("enabled", False)
translation.setdefault("target_language", "")

cu = cfg.setdefault("computer_use", {})
cu["base_url"] = os.environ["SASAYAKU_VLM_URL"]
cu["api_key"] = os.environ["SASAYAKU_VLM_KEY"]
cu["model"] = os.environ["SASAYAKU_VLM_MODEL"]
cu.setdefault("temperature", 0.4)
cu.setdefault("max_tokens", 1024)
cu.setdefault("timeout_seconds", 90)
cu.setdefault("enable_thinking", False)
cu.setdefault("max_steps", 25)
cu.setdefault("step_delay_ms", 350)
cu.setdefault("image_max_dim", 1280)
cu.setdefault("jpeg_quality", 80)
cu.setdefault("action_preview_ms", 200)
cu.setdefault("max_image_history", 2)
cu.setdefault("confirm_risky", True)
cu.setdefault("vad_barge_in", True)
cu.setdefault("vad_threshold", 0.014)
cu.setdefault("vad_silence_ms", 900)

tts = cu.setdefault("tts", {})
tts["enabled"] = os.environ["SASAYAKU_TTS_ENABLED"].lower() == "true"
tts["url"] = os.environ["SASAYAKU_TTS_URL"]
tts["voice_id"] = os.environ["SASAYAKU_TTS_VOICE"]
tts.setdefault("speed", 1.0)
tts.setdefault("timeout_seconds", 15)

cfg.setdefault("default_mode", "voice_to_text")

tmp = cfg_path.with_suffix(".json.tmp")
tmp.write_text(json.dumps(cfg, indent=2) + "\n", encoding="utf-8")
os.chmod(tmp, 0o600)
tmp.replace(cfg_path)
PY
    success "Saved configuration to $CONFIG_PATH (mode 0600; existing custom modes & vocabulary preserved)"
}

finish_summary() {
    section "Setup Complete!"
    if [[ "$CONFIGURE_ONLY" -eq 0 && "$NON_INTERACTIVE" -eq 0 ]] && command -v gdbus >/dev/null 2>&1; then
        # Restart running daemon cleanly so new config/binary takes effect
        gdbus call --session --dest org.sasayaku.Daemon \
            --object-path /org/sasayaku/Daemon \
            --method org.sasayaku.Daemon.Quit >/dev/null 2>&1 || true
    fi

    echo "  Config file : $CONFIG_PATH"
    echo "  Whisper     : $WHISPER_MODEL_PATH (lang=$WHISPER_LANG, gpu=$WHISPER_USE_GPU)"
    echo "  Guide (Yudo): $VLM_MODEL @ $VLM_BASE_URL"
    echo "  TTS Voice   : enabled=$ENABLE_TTS ($TTS_VOICE @ $TTS_URL)"
    echo

    if [[ ":$PATH:" != *":$HOME/.local/bin:"* ]]; then
        warn "$HOME/.local/bin is not in your PATH. Add this to ~/.bashrc or ~/.zshrc:"
        echo "    export PATH=\"\$HOME/.local/bin:\$PATH\""
        echo
    fi

    echo "${BOLD}Next steps:${RESET}"
    echo "  1) If this is a fresh install (or extension upgrade) on Wayland:"
    echo "       Log out and log back in, then run:"
    echo "       ${CYAN}gnome-extensions enable $UUID${RESET}"
    echo "  2) Click the Sasayaku mic icon in the GNOME top bar:"
    echo "       • ${BOLD}Start Recording${RESET} (or ${BOLD}Ctrl+Alt+Space${RESET}) — voice dictation & AI modes"
    echo "       • ${BOLD}Start Guide (Yudo)${RESET} (or ${CYAN}sasayaku-cli guide${RESET}) — live hands-free voice + vision assistant"
    echo "  3) Safety controls during Guide (Yudo):"
    echo "       • Move your mouse anytime to take over immediately"
    echo "       • Press ${BOLD}Escape${RESET} twice (or ${BOLD}Ctrl+Alt+Esc${RESET}) to stop instantly"
}

main() {
    printf "%s%sSasayaku + Guide (Yudo) — Linux Setup%s\n" "$BOLD" "$CYAN" "$RESET"
    check_platform_and_deps
    build_and_install
    configure_whisper_model
    configure_ai_backends
    configure_microphone
    configure_omnivoice_tts
    write_config
    finish_summary
}

main
