#include "config_manager.hpp"
#include <nlohmann/json.hpp>
#include <fstream>
#include <iostream>
#include <filesystem>

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#include <pwd.h>
#endif

using json = nlohmann::json;

namespace sasayaku {

ConfigManager::ConfigManager() {
#ifdef _WIN32
    // Use %APPDATA%\Sasayaku
    const char* appdata = getenv("APPDATA");
    if (appdata) {
        config_path_ = std::string(appdata) + "\\Sasayaku\\config.json";
    }
#else
    const char* home_env = getenv("HOME");
    std::string home;

    if (home_env) {
        home = home_env;
    } else {
        struct passwd* pw = getpwuid(getuid());
        if (pw) {
            home = pw->pw_dir;
        }
    }

    if (!home.empty()) {
#ifdef __APPLE__
        config_path_ = home + "/Library/Application Support/Sasayaku/config.json";
#else
        const char* config_home = getenv("XDG_CONFIG_HOME");
        config_path_ = (config_home && config_home[0] == '/' ? std::string(config_home) : home + "/.config")
            + "/sasayaku/config.json";
#endif
    }
#endif
    initialize_defaults();
}

ConfigManager::~ConfigManager() {
}

std::string ConfigManager::get_config_path() const {
    return config_path_;
}

std::string ConfigManager::get_data_dir() const {
#ifdef _WIN32
    const char* appdata = getenv("APPDATA");
    if (appdata) {
        return std::string(appdata) + "\\Sasayaku";
    }
#else
    const char* home_env = getenv("HOME");
    if (home_env) {
#ifdef __APPLE__
        return std::string(home_env) + "/Library/Application Support/Sasayaku";
#else
        const char* data_home = getenv("XDG_DATA_HOME");
        return (data_home && data_home[0] == '/' ? std::string(data_home) : std::string(home_env) + "/.local/share")
            + "/sasayaku";
#endif
    }
#endif
    return "";
}

void ConfigManager::initialize_defaults() {
    config_ = Config{};
    // Set default API config (llama.cpp llama-server default)
    config_.api.base_url = "http://localhost:8080/v1";
    config_.api.api_key = "local";
    config_.api.model = "local";
    config_.api.temperature = 0.7f;
    config_.api.max_tokens = 2048;
    config_.api.timeout_seconds = 30;

    // Set default whisper config
    config_.whisper.model_path = get_data_dir() + "/models/ggml-large-v3-turbo.bin";
    config_.whisper.use_gpu = true;
    config_.whisper.gpu_device = 0;
    config_.whisper.n_threads = 4;
    config_.whisper.translate = false;
    config_.whisper.language = "en";
    config_.whisper.temperature = 0.0f;

    // Set default audio config
    config_.audio.source = AudioSource::MICROPHONE;
    config_.audio.sample_rate = WHISPER_SAMPLE_RATE;
    config_.audio.channels = CHANNELS;

    // Set default mode
    config_.default_mode = "voice_to_text";

    // Default modes — system prompt + user_template pattern

    // Voice to text (no AI)
    ModeConfig voice_mode;
    voice_mode.name = "Voice to Text";
    voice_mode.description = "Simple transcription without formatting";
    voice_mode.use_ai = false;
    config_.modes["voice_to_text"] = voice_mode;

    // Email mode
    ModeConfig email_mode;
    email_mode.name = "Email Mode";
    email_mode.description = "Format speech as a professional email";
    email_mode.use_ai = true;
    email_mode.prompt = "You are a professional email writing assistant. Take the user's spoken words and convert them into a well-formatted, professional email. Fix grammar, add appropriate greeting and closing, and maintain a professional tone. Output only the formatted email.";
#if defined(__APPLE__)
    email_mode.auto_apps = {"com.apple.mail", "com.microsoft.Outlook", "com.readdle.smartemail"};
#elif defined(_WIN32)
    email_mode.auto_apps = {"outlook.exe", "thunderbird.exe"};
#else
    email_mode.auto_apps = {"thunderbird", "evolution", "geary"};
#endif
    config_.modes["email"] = email_mode;

    // Note mode
    ModeConfig note_mode;
    note_mode.name = "Note Mode";
    note_mode.description = "Format speech as organized bullet-point notes";
    note_mode.use_ai = true;
    note_mode.prompt = "You are a note-taking assistant. Convert the user's spoken words into well-organized bullet-point notes. Group related ideas, fix grammar, and use markdown formatting. Output only the formatted notes.";
#if defined(__APPLE__)
    note_mode.auto_apps = {"com.apple.Notes", "net.shinyfrog.bear"};
#elif defined(_WIN32)
    note_mode.auto_apps = {"notepad.exe", "onenote.exe"};
#else
    note_mode.auto_apps = {"org.gnome.Notes", "gnote"};
#endif
    config_.modes["note"] = note_mode;

    // Prompt mode
    ModeConfig prompt_mode;
    prompt_mode.name = "Prompt Mode";
    prompt_mode.description = "Create a detailed AI prompt from your speech";
    prompt_mode.use_ai = true;
    prompt_mode.prompt = "You are an AI prompt engineering expert. Convert the user's spoken description into a clear, detailed, well-structured prompt for an AI assistant. Output only the refined prompt.";
    config_.modes["prompt"] = prompt_mode;

    // Super mode (uses clipboard)
    ModeConfig super_mode;
    super_mode.name = "Super Mode";
    super_mode.description = "Process speech using clipboard content as context";
    super_mode.use_ai = true;
    super_mode.prompt = "You are a versatile AI assistant. The user will provide clipboard content and a voice command. Use the clipboard content as context to fulfill their request. Be concise and output only what was requested.";
    super_mode.user_template = "Clipboard content:\n{clipboard}\n\nRequest:\n{transcript}";
    super_mode.requires_clipboard = true;
    config_.modes["super"] = super_mode;

    // Code mode
    ModeConfig code_mode;
    code_mode.name = "Code Mode";
    code_mode.description = "Generate or explain code from speech";
    code_mode.use_ai = true;
    code_mode.prompt = "You are a coding assistant. Convert the user's spoken description into clean, well-commented code or a clear technical explanation. Use proper formatting and best practices. Output only the code or explanation.";
#if defined(__APPLE__)
    code_mode.auto_apps = {"com.microsoft.VSCode", "dev.zed.Zed", "com.todesktop.230313mzl4w4u92"};
#elif defined(_WIN32)
    code_mode.auto_apps = {"code.exe", "cursor.exe", "devenv.exe"};
#else
    code_mode.auto_apps = {"code", "cursor", "vscode", "codium", "vim", "neovim", "emacs"};
#endif
    config_.modes["code"] = code_mode;

    // Guide (Yudo) mode — drives the local multimodal desktop agent
    ModeConfig computer_use_mode;
    computer_use_mode.name = "Guide (Yudo)";
    computer_use_mode.description = "Voice-driven local desktop guide and visual assistant";
    computer_use_mode.use_ai = false;
    config_.modes["computer_use"] = computer_use_mode;
}

bool ConfigManager::load() {
    if (config_path_.empty()) {
        return false;
    }

    return load_json(config_path_);
}

bool ConfigManager::save() {
    if (config_path_.empty()) {
        return false;
    }

    return save_json(config_path_);
}

bool ConfigManager::load_json(const std::string& path) {
    std::ifstream file(path);
    if (!file.is_open()) {
        return false;
    }

    const Config previous = config_;
    try {
        json j;
        file >> j;
        if (!j.is_object()) return false;
        // Loading is a fresh snapshot, not an overlay on the previous recording.
        initialize_defaults();

        // Load API config
        if (j.contains("api")) {
            auto& api = j["api"];
            if (api.contains("base_url")) config_.api.base_url = api["base_url"];
            if (api.contains("api_key")) config_.api.api_key = api["api_key"];
            if (api.contains("model")) config_.api.model = api["model"];
            if (api.contains("temperature")) config_.api.temperature = api["temperature"];
            if (api.contains("max_tokens")) config_.api.max_tokens = api["max_tokens"];
            if (api.contains("timeout_seconds")) config_.api.timeout_seconds = api["timeout_seconds"];
        }

        if (j.contains("audio")) {
            const auto& audio = j["audio"];
            if (audio.contains("device_name")) config_.audio.device_name = audio["device_name"];
        }

        if (j.contains("translation")) {
            const auto& translation = j["translation"];
            if (translation.contains("enabled")) config_.translation.enabled = translation["enabled"];
            if (translation.contains("target_language"))
                config_.translation.target_language = translation["target_language"];
        }

        if (j.contains("computer_use")) {
            const auto& cu = j["computer_use"];
            if (!cu.is_object()) {
                config_ = previous;
                return false;
            }
            if (cu.contains("base_url")) config_.computer_use.base_url = cu["base_url"];
            if (cu.contains("api_key")) config_.computer_use.api_key = cu["api_key"];
            if (cu.contains("model")) config_.computer_use.model = cu["model"];
            if (cu.contains("temperature")) config_.computer_use.temperature = cu["temperature"];
            if (cu.contains("max_tokens")) config_.computer_use.max_tokens = cu["max_tokens"];
            if (cu.contains("timeout_seconds")) config_.computer_use.timeout_seconds = cu["timeout_seconds"];
            if (cu.contains("enable_thinking")) config_.computer_use.enable_thinking = cu["enable_thinking"];
            if (cu.contains("system1_enabled")) config_.computer_use.system1_enabled = cu["system1_enabled"];
            if (cu.contains("system2_thinking")) config_.computer_use.system2_thinking = cu["system2_thinking"];
            if (cu.contains("reactions_enabled")) config_.computer_use.reactions_enabled = cu["reactions_enabled"];
            if (cu.contains("reaction_auto_refresh")) config_.computer_use.reaction_auto_refresh = cu["reaction_auto_refresh"];
            if (cu.contains("fast_image_max_dim")) config_.computer_use.fast_image_max_dim = cu["fast_image_max_dim"];
            if (cu.contains("max_steps")) config_.computer_use.max_steps = cu["max_steps"];
            if (cu.contains("step_delay_ms")) config_.computer_use.step_delay_ms = cu["step_delay_ms"];
            if (cu.contains("image_max_dim")) config_.computer_use.image_max_dim = cu["image_max_dim"];
            if (cu.contains("jpeg_quality")) config_.computer_use.jpeg_quality = cu["jpeg_quality"];
            if (cu.contains("action_preview_ms")) config_.computer_use.action_preview_ms = cu["action_preview_ms"];
            if (cu.contains("max_image_history")) config_.computer_use.max_image_history = cu["max_image_history"];
            if (cu.contains("confirm_risky")) config_.computer_use.confirm_risky = cu["confirm_risky"];
            if (cu.contains("vad_barge_in")) config_.computer_use.vad_barge_in = cu["vad_barge_in"];
            if (cu.contains("vad_threshold")) config_.computer_use.vad_threshold = cu["vad_threshold"];
            if (cu.contains("vad_silence_ms")) config_.computer_use.vad_silence_ms = cu["vad_silence_ms"];
            if (cu.contains("tts")) {
                const auto& tts = cu["tts"];
                if (!tts.is_object()) {
                    config_ = previous;
                    return false;
                }
                if (tts.contains("enabled")) config_.computer_use.tts.enabled = tts["enabled"];
                if (tts.contains("url")) config_.computer_use.tts.url = tts["url"];
                if (tts.contains("voice_id")) config_.computer_use.tts.voice_id = tts["voice_id"];
                if (tts.contains("speed")) config_.computer_use.tts.speed = tts["speed"];
                if (tts.contains("timeout_seconds")) config_.computer_use.tts.timeout_seconds = tts["timeout_seconds"];
            }
        }

        // Load whisper config
        if (j.contains("whisper")) {
            auto& whisper = j["whisper"];
            if (whisper.contains("model_path")) config_.whisper.model_path = whisper["model_path"];
            if (whisper.contains("use_gpu")) config_.whisper.use_gpu = whisper["use_gpu"];
            if (whisper.contains("gpu_device")) config_.whisper.gpu_device = whisper["gpu_device"];
            if (whisper.contains("n_threads")) config_.whisper.n_threads = whisper["n_threads"];
            if (whisper.contains("language")) config_.whisper.language = whisper["language"];
            if (whisper.contains("openvino_device")) config_.whisper.openvino_device = whisper["openvino_device"];
            if (whisper.contains("openvino_cache_dir")) config_.whisper.openvino_cache_dir = whisper["openvino_cache_dir"];
        }

        // Load modes
        if (j.contains("modes")) {
            auto& modes = j["modes"];
            for (auto& [key, value] : modes.items()) {
                ModeConfig mode = config_.modes.count(key) ? config_.modes.at(key) : ModeConfig{};
                if (value.contains("name")) mode.name = value["name"];
                if (value.contains("description")) mode.description = value["description"];
                if (value.contains("use_ai")) mode.use_ai = value["use_ai"];
                if (value.contains("prompt")) mode.prompt = value["prompt"];
                if (value.contains("user_template")) mode.user_template = value["user_template"];
                if (value.contains("requires_clipboard")) mode.requires_clipboard = value["requires_clipboard"];

                if (value.contains("auto_apps")) {
                    mode.auto_apps = value["auto_apps"].get<std::vector<std::string>>();
                }

                config_.modes[key] = mode;
            }
        }

        // Load vocabulary
        if (j.contains("vocabulary")) {
            config_.vocabulary = j["vocabulary"].get<std::map<std::string, std::string>>();
        }

        if (j.contains("default_mode")) {
            config_.default_mode = j["default_mode"];
        }

        if ((config_.translation.enabled &&
             config_.translation.target_language.find_first_not_of(" \t\r\n") == std::string::npos) ||
            config_.translation.target_language.size() > 100 ||
            config_.whisper.n_threads < 1 || config_.whisper.gpu_device < 0 ||
            config_.api.max_tokens < 1 || config_.api.timeout_seconds < 1 ||
            config_.computer_use.max_steps < 1 || config_.computer_use.image_max_dim < 320 ||
            config_.computer_use.fast_image_max_dim < 320 ||
            config_.computer_use.timeout_seconds < 1 ||
            !config_.modes.count(config_.default_mode)) {
            std::cerr << "Invalid configuration settings" << std::endl;
            config_ = previous;
            return false;
        }

        return true;

    } catch (const json::exception& e) {
        std::cerr << "Error parsing config: " << e.what() << std::endl;
        config_ = previous;
        return false;
    }
}

bool ConfigManager::save_json(const std::string& path) {
    // Create directory if it doesn't exist
    std::string dir = path.substr(0, path.find_last_of('/'));
    std::filesystem::create_directories(dir);

    std::ofstream file(path);
    if (!file.is_open()) {
        return false;
    }

    try {
        json j;

        // Save API config
        j["api"]["base_url"] = config_.api.base_url;
        j["api"]["api_key"] = config_.api.api_key;
        j["api"]["model"] = config_.api.model;
        j["api"]["temperature"] = config_.api.temperature;
        j["api"]["max_tokens"] = config_.api.max_tokens;
        j["api"]["timeout_seconds"] = config_.api.timeout_seconds;

        // Save whisper config
        j["whisper"]["model_path"] = config_.whisper.model_path;
        j["whisper"]["use_gpu"] = config_.whisper.use_gpu;
        j["whisper"]["gpu_device"] = config_.whisper.gpu_device;
        j["whisper"]["n_threads"] = config_.whisper.n_threads;
        j["whisper"]["language"] = config_.whisper.language;
        if (!config_.whisper.openvino_device.empty()) {
            j["whisper"]["openvino_device"] = config_.whisper.openvino_device;
        }
        if (!config_.whisper.openvino_cache_dir.empty()) {
            j["whisper"]["openvino_cache_dir"] = config_.whisper.openvino_cache_dir;
        }
        j["audio"]["device_name"] = config_.audio.device_name;
        j["translation"]["enabled"] = config_.translation.enabled;
        j["translation"]["target_language"] = config_.translation.target_language;

        j["computer_use"]["base_url"] = config_.computer_use.base_url;
        j["computer_use"]["api_key"] = config_.computer_use.api_key;
        j["computer_use"]["model"] = config_.computer_use.model;
        j["computer_use"]["temperature"] = config_.computer_use.temperature;
        j["computer_use"]["max_tokens"] = config_.computer_use.max_tokens;
        j["computer_use"]["timeout_seconds"] = config_.computer_use.timeout_seconds;
        j["computer_use"]["enable_thinking"] = config_.computer_use.enable_thinking;
        j["computer_use"]["system1_enabled"] = config_.computer_use.system1_enabled;
        j["computer_use"]["system2_thinking"] = config_.computer_use.system2_thinking;
        j["computer_use"]["reactions_enabled"] = config_.computer_use.reactions_enabled;
        j["computer_use"]["reaction_auto_refresh"] = config_.computer_use.reaction_auto_refresh;
        j["computer_use"]["fast_image_max_dim"] = config_.computer_use.fast_image_max_dim;
        j["computer_use"]["max_steps"] = config_.computer_use.max_steps;
        j["computer_use"]["step_delay_ms"] = config_.computer_use.step_delay_ms;
        j["computer_use"]["image_max_dim"] = config_.computer_use.image_max_dim;
        j["computer_use"]["jpeg_quality"] = config_.computer_use.jpeg_quality;
        j["computer_use"]["action_preview_ms"] = config_.computer_use.action_preview_ms;
        j["computer_use"]["max_image_history"] = config_.computer_use.max_image_history;
        j["computer_use"]["confirm_risky"] = config_.computer_use.confirm_risky;
        j["computer_use"]["vad_barge_in"] = config_.computer_use.vad_barge_in;
        j["computer_use"]["vad_threshold"] = config_.computer_use.vad_threshold;
        j["computer_use"]["vad_silence_ms"] = config_.computer_use.vad_silence_ms;
        j["computer_use"]["tts"]["enabled"] = config_.computer_use.tts.enabled;
        j["computer_use"]["tts"]["url"] = config_.computer_use.tts.url;
        j["computer_use"]["tts"]["voice_id"] = config_.computer_use.tts.voice_id;
        j["computer_use"]["tts"]["speed"] = config_.computer_use.tts.speed;
        j["computer_use"]["tts"]["timeout_seconds"] = config_.computer_use.tts.timeout_seconds;

        // Save modes
        json modes_json = json::object();
        for (const auto& [key, mode] : config_.modes) {
            json mode_json;
            mode_json["name"] = mode.name;
            mode_json["description"] = mode.description;
            mode_json["use_ai"] = mode.use_ai;
            mode_json["prompt"] = mode.prompt;
            mode_json["user_template"] = mode.user_template;
            mode_json["auto_apps"] = mode.auto_apps;
            mode_json["requires_clipboard"] = mode.requires_clipboard;
            modes_json[key] = mode_json;
        }
        j["modes"] = modes_json;

        // Save vocabulary
        j["vocabulary"] = config_.vocabulary;
        j["default_mode"] = config_.default_mode;

        file << j.dump(2);
        return true;

    } catch (const json::exception& e) {
        std::cerr << "Error saving config: " << e.what() << std::endl;
        return false;
    }
}

std::optional<ModeConfig> ConfigManager::get_mode(const std::string& mode_id) const {
    auto it = config_.modes.find(mode_id);
    if (it != config_.modes.end()) {
        return it->second;
    }
    return std::nullopt;
}

void ConfigManager::set_mode(const std::string& mode_id, const ModeConfig& mode) {
    config_.modes[mode_id] = mode;
}

void ConfigManager::delete_mode(const std::string& mode_id) {
    config_.modes.erase(mode_id);
}

} // namespace sasayaku
