#include "mode_manager.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>

using namespace sasayaku;

int main(int argc, char** argv) {
    assert(argc == 2);
    ConfigManager config;
    assert(!config.get_config().translation.enabled);
    assert(config.get_config().translation.target_language.empty());

    // Old and partial configurations inherit defaults. Invalid reloads must
    // leave the previous snapshot intact, not partially apply new settings.
    std::filesystem::create_directories(std::filesystem::path(config.get_config_path()).parent_path());
    auto write = [&](const std::string& value) {
        std::ofstream(config.get_config_path()) << value;
    };
    write(R"({"api":{"model":"legacy"},"modes":{"email":{"name":"Work email"}}})");
    assert(config.load());
    assert(!config.get_config().translation.enabled);
    assert(config.get_config().api.model == "legacy");
    assert(config.get_config().modes.at("email").use_ai);
    assert(!config.get_config().modes.at("email").prompt.empty());
    config.get_mutable_config().translation = {true, "Japanese"};
    config.get_mutable_config().audio.device_name = "test-microphone";
    config.get_mutable_config().api.timeout_seconds = 75;
    assert(config.save());
    ConfigManager roundtrip;
    assert(roundtrip.load());
    assert(roundtrip.get_config().translation.enabled);
    assert(roundtrip.get_config().translation.target_language == "Japanese");
    assert(roundtrip.get_config().audio.device_name == "test-microphone");
    assert(roundtrip.get_config().api.timeout_seconds == 75);
    write(R"({"translation":{"enabled":true,"target_language":"  "}})");
    assert(!roundtrip.load());
    assert(roundtrip.get_config().translation.target_language == "Japanese");
    write(R"({"api":{"model":42}})");
    assert(!roundtrip.load());
    assert(roundtrip.get_config().api.model == "legacy");
    write("{}");
    assert(roundtrip.load());
    assert(!roundtrip.get_config().translation.enabled);
    assert(roundtrip.get_config().audio.device_name.empty());

    config.initialize_defaults();
    auto& data = config.get_mutable_config();
    data.api.base_url = argv[1];
    data.api.api_key = "test-key";
    data.api.model = "test-model";
    data.vocabulary = {{"", "ignored"}, {"sasa", "Sasayaku"}};
    ModeManager manager;
    manager.initialize(&config);
    std::string error;
    assert(manager.process_transcript("sasa", "", &error) == "Sasayaku");
    assert(error.empty());

    manager.set_current_mode("email");
    assert(manager.process_transcript("sasa", "", &error) == "Original email");
    data.translation = {true, "Japanese"};
    assert(manager.process_transcript("sasa", "", &error) == "日本語のメール");
    assert(error.empty());
    manager.set_current_mode("note");
    data.translation.target_language = "Portuguese";
    assert(manager.process_transcript("sasa", "", &error) == "- Notas em português");
    manager.set_current_mode("voice_to_text");
    assert(manager.process_transcript("sasa", "", &error) == "Texto traduzido");

    ModeConfig custom;
    custom.use_ai = true;
    custom.prompt = "Process {transcript} in {target_language}";
    custom.requires_clipboard = true;
    custom.user_template = "Context: {clipboard}\nText: {transcript}";
    config.set_mode("custom", custom);
    manager.set_current_mode("custom");
    assert(manager.process_transcript("sasa", "Original clipboard", &error) == "Custom result");

    manager.set_current_mode("email");
    assert(manager.process_transcript("sasa", "", &error).empty());
    assert(error.find("Translation failed") != std::string::npos);
    assert(manager.process_transcript("sasa", "", &error).empty());
    assert(error.find("returned no text") != std::string::npos);
    assert(manager.process_transcript("sasa", "", &error).empty());
    assert(error.find("Mode processing failed after translation") != std::string::npos);
    data.translation.target_language = " ";
    assert(manager.process_transcript("sasa", "", &error).empty());
    assert(error.find("Choose a target language") != std::string::npos);
    data.translation.enabled = false;
    manager.set_current_mode("voice_to_text");
    assert(manager.process_transcript("sasa", "", &error) == "Sasayaku");
    assert(error.empty());
    std::cout << "Configuration and translation pipeline tests passed\n";
}
