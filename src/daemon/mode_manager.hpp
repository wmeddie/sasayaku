#pragma once

#include "../utils/config_manager.hpp"
#include "../ai/openai_client.hpp"
#include "../ai/prompt_templates.hpp"
#include <string>
#include <memory>
#include <mutex>

namespace sasayaku {

class ModeManager {
public:
    ModeManager();
    ~ModeManager();

    // Initialize with config
    void initialize(ConfigManager* config_manager);

    // Get current mode
    std::string get_current_mode() const;

    // Set current mode
    void set_current_mode(const std::string& mode_id);

    // Get mode for application
    std::string get_mode_for_app(const std::string& app_id);

    // Process transcript with current mode
    std::string process_transcript(
        const std::string& transcript,
        const std::string& clipboard_content = "",
        std::string* error = nullptr
    );

    // Apply vocabulary replacements
    std::string apply_vocabulary(const std::string& text);

    // Translate an existing draft once, preserving its formatting and edits.
    // Does not enable translation or run the selected mode a second time.
    std::string translate_text(const std::string& text, std::string* error = nullptr);

private:
    ConfigManager* config_manager_ = nullptr;
    std::unique_ptr<OpenAIClient> ai_client_;
    std::string current_mode_;
    mutable std::mutex mode_mutex_;
};

} // namespace sasayaku
