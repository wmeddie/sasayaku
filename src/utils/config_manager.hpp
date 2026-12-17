#pragma once

#include "../core/common.hpp"
#include "../core/whisper_wrapper.hpp"
#include "../core/audio_capture.hpp"
#include "../ai/openai_client.hpp"
#include "../ai/tts_client.hpp"
#include <string>
#include <map>
#include <optional>

namespace sasayaku {

struct ModeConfig {
    std::string name;
    std::string description;
    bool use_ai = false;
    std::string prompt;              // System message
    std::string user_template = "{transcript}";  // User message template
    std::vector<std::string> auto_apps;  // App IDs/class names
    bool requires_clipboard = false;
};

struct TranslationConfig {
    bool enabled = false;
    std::string target_language;
};

struct ComputerUseConfig {
    std::string base_url = "http://localhost:8080/v1";
    std::string api_key = "local";
    std::string model = "local";
    float temperature = 0.4f;
    int max_tokens = 1024;
    int timeout_seconds = 90;
    bool enable_thinking = false;
    bool system1_enabled = true;      // Fast text-first decision & compact vision reflex
    bool system2_thinking = false;    // Optional thinking on System 2 deep mode (off by default to preserve KV cache)
    bool reactions_enabled = true;    // Instant model-authored Reaction Trees (<10ms voice reflexes)
    bool reaction_auto_refresh = true; // Quietly refresh reaction tree in background when focused window changes
    int fast_image_max_dim = 896;     // Compact screenshot max dim for System 1 fast vision
    int max_steps = 25;
    int step_delay_ms = 350;
    int image_max_dim = 1280;
    int jpeg_quality = 80;
    int action_preview_ms = 200;
    int max_image_history = 1;        // 1 keeps llama.cpp prefix KV cache hot (no mid-history mutation)
    bool confirm_risky = true;
    bool vad_barge_in = true;
    float vad_threshold = 0.014f;
    int vad_silence_ms = 600;
    TtsConfig tts;
};

struct Config {
    OpenAIConfig api;
    WhisperConfig whisper;
    AudioCaptureConfig audio;
    TranslationConfig translation;
    ComputerUseConfig computer_use;
    std::map<std::string, ModeConfig> modes;
    std::map<std::string, std::string> vocabulary;  // word -> replacement
    std::string default_mode = "voice_to_text";
};

class ConfigManager {
public:
    ConfigManager();
    ~ConfigManager();

    // Load configuration from file
    bool load();

    // Save configuration to file
    bool save();

    // Get configuration
    const Config& get_config() const { return config_; }
    Config& get_mutable_config() { return config_; }

    // Get specific mode
    std::optional<ModeConfig> get_mode(const std::string& mode_id) const;

    // Update mode
    void set_mode(const std::string& mode_id, const ModeConfig& mode);

    // Delete mode
    void delete_mode(const std::string& mode_id);

    // Get config file path
    std::string get_config_path() const;

    // Get data directory
    std::string get_data_dir() const;

    // Initialize default config if it doesn't exist
    void initialize_defaults();

private:
    Config config_;
    std::string config_path_;

    bool load_json(const std::string& path);
    bool save_json(const std::string& path);
};

} // namespace sasayaku
