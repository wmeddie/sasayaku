#include "dbus_service.hpp"
#include "dbus_helpers.hpp"
#include "computer_use_agent.hpp"
#include "mode_manager.hpp"
#include "window_tracker.hpp"
#include "recording_coordinator.hpp"
#include "../utils/config_manager.hpp"
#include <glib.h>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include <filesystem>
#include <atomic>
#include <thread>

using namespace sasayaku;

// Headless daemon: all UI is provided by the GNOME Shell extension over D-Bus.
class SasayakuDaemon {
public:
    SasayakuDaemon() = default;
    ~SasayakuDaemon() {
        computer_use_agent_.reset();
        if (translation_thread_.joinable()) translation_thread_.join();
        // Join processing before destroying its config, mode manager or bus.
        recording_coordinator_.reset();
    }

    bool initialize() {
        config_manager_ = std::make_unique<ConfigManager>();
        if (!config_manager_->load()) {
            if (std::filesystem::exists(config_manager_->get_config_path())) {
                std::cerr << "Cannot load configuration; fix config.json before starting." << std::endl;
                return false;
            }
            std::cout << "Creating default configuration..." << std::endl;
            config_manager_->initialize_defaults();
            auto& config = config_manager_->get_mutable_config();
            config.whisper.model_path =
                config_manager_->get_data_dir() + "/models/ggml-large-v3-turbo.bin";
            config_manager_->save();
        }
        std::cout << "Configuration loaded from: " << config_manager_->get_config_path() << std::endl;

        if (config_manager_->get_config().whisper.model_path.empty()) {
            std::cerr << "Error: Whisper model path not configured!" << std::endl;
            return false;
        }

        mode_manager_ = std::make_unique<ModeManager>();
        mode_manager_->initialize(config_manager_.get());

        recording_coordinator_ = std::make_unique<RecordingCoordinator>();
        if (!recording_coordinator_->initialize(config_manager_.get(), mode_manager_.get())) {
            std::cerr << "Failed to initialize recording coordinator" << std::endl;
            return false;
        }

        window_tracker_ = std::make_unique<WindowTracker>();
        window_tracker_->initialize();

        computer_use_agent_ = std::make_unique<ComputerUseAgent>();
        AgentCallbacks agent_cbs;
        agent_cbs.on_state_changed = [this](const std::string& state, const std::string& detail_json) {
            if (dbus_service_) dbus_service_->emit_agent_state_changed(state, detail_json);
        };
        agent_cbs.on_step = [this](int step, int max_steps, const std::string& action_summary, const std::string& thought) {
            if (dbus_service_) dbus_service_->emit_agent_step(step, max_steps, action_summary, thought);
        };
        agent_cbs.on_confirm_request = [this](const std::string& id, const std::string& summary) {
            if (dbus_service_) dbus_service_->emit_agent_confirm_request(id, summary);
        };
        agent_cbs.on_finished = [this](bool success, const std::string& summary) {
            if (dbus_service_) dbus_service_->emit_agent_finished(success, summary);
        };
        agent_cbs.transcribe_audio = [this](const AudioBuffer& buf) {
            return recording_coordinator_->transcribe_audio_buffer(buf);
        };
        agent_cbs.on_manual_speak_requested = [this]() {
            g_idle_add(+[](gpointer data) -> gboolean {
                static_cast<SasayakuDaemon*>(data)->toggle_recording();
                return G_SOURCE_REMOVE;
            }, this);
        };
        computer_use_agent_->set_callbacks(std::move(agent_cbs));

        dbus_service_ = std::make_unique<DBusService>();
        dbus_service_->set_bus_acquired_callback([this](GDBusConnection* conn) {
            if (computer_use_agent_) computer_use_agent_->attach_dbus(conn);
        });
        dbus_service_->set_start_recording_callback([this]() { this->start_recording(); });
        dbus_service_->set_stop_recording_callback([this]() { this->stop_recording(); });
        dbus_service_->set_toggle_recording_callback([this]() { this->toggle_recording(); });
        dbus_service_->set_status_callback([this]() { return this->get_status(); });
        dbus_service_->set_get_modes_callback([this]() { return this->get_modes(); });
        dbus_service_->set_get_current_mode_callback(
            [this]() { return mode_manager_->get_current_mode(); });
        dbus_service_->set_set_mode_callback(
            [this](const std::string& id) { mode_manager_->set_current_mode(id); });
        dbus_service_->set_quit_callback([this]() { this->quit(); });
        dbus_service_->set_translate_text_callback(
            [this](const std::string& text, TranslationCompleteCallback done) {
                this->translate_text(text, std::move(done));
            });
        dbus_service_->set_start_agent_callback(
            [this](const std::string& instruction, std::string* err) {
                return this->start_agent(instruction, err);
            });
        dbus_service_->set_start_live_session_callback(
            [this](std::string* err) {
                return this->start_live_session(err);
            });
        dbus_service_->set_toggle_guide_callback(
            [this](std::string* err) {
                return this->toggle_guide(err);
            });
        dbus_service_->set_steer_agent_callback(
            [this](const std::string& instruction) {
                return computer_use_agent_ && computer_use_agent_->steer(instruction);
            });
        dbus_service_->set_pause_agent_callback([this]() {
            if (computer_use_agent_) computer_use_agent_->pause();
        });
        dbus_service_->set_resume_agent_callback([this]() {
            if (computer_use_agent_) computer_use_agent_->resume();
        });
        dbus_service_->set_cancel_agent_callback([this]() {
            if (computer_use_agent_) computer_use_agent_->cancel("Cancelled via D-Bus");
        });
        dbus_service_->set_approve_agent_callback([this](const std::string& id, bool allowed) {
            if (computer_use_agent_) computer_use_agent_->approve_action(id, allowed);
        });
        dbus_service_->set_get_agent_state_callback([this]() {
            return computer_use_agent_ ? computer_use_agent_->get_state_string() : "idle";
        });

        if (!dbus_service_->initialize()) {
            std::cerr << "Failed to initialize D-Bus service" << std::endl;
            return false;
        }

        // Emit AudioLevel while recording (100ms cadence) for the HUD waveform.
        g_timeout_add(100, &SasayakuDaemon::on_level_timer, this);

        std::cout << "Sasayaku daemon ready (headless). "
                     "Drive via org.sasayaku.Daemon or sasayaku-cli." << std::endl;
        return true;
    }

    void run() {
        main_loop_ = g_main_loop_new(nullptr, FALSE);
        g_main_loop_run(main_loop_);
        g_main_loop_unref(main_loop_);
    }

private:
    std::unique_ptr<ConfigManager> config_manager_;
    std::unique_ptr<ModeManager> mode_manager_;
    std::unique_ptr<RecordingCoordinator> recording_coordinator_;
    std::unique_ptr<WindowTracker> window_tracker_;
    std::unique_ptr<ComputerUseAgent> computer_use_agent_;
    std::unique_ptr<DBusService> dbus_service_;
    GMainLoop* main_loop_ = nullptr;
    std::atomic<bool> translating_{false};
    std::thread translation_thread_;

    static gboolean on_level_timer(gpointer data) {
        auto* self = static_cast<SasayakuDaemon*>(data);
        if (self->recording_coordinator_->get_state() == RecordingState::RECORDING) {
            self->dbus_service_->emit_audio_level(self->recording_coordinator_->get_audio_level());
        }
        return G_SOURCE_CONTINUE;
    }

    std::vector<std::pair<std::string, std::string>> get_modes() const {
        std::vector<std::pair<std::string, std::string>> result;
        for (const auto& [id, mode] : config_manager_->get_config().modes) {
            result.emplace_back(id, mode.name);
        }
        return result;
    }

    void start_recording() {
        if (translating_ || recording_coordinator_->get_state() != RecordingState::STOPPED) return;

        // Preferences writes atomically. Read only between complete recordings,
        // so API, translation, modes and audio form one consistent snapshot.
        const auto previous_mode = mode_manager_->get_current_mode();
        const auto previous_default = config_manager_->get_config().default_mode;
        if (!config_manager_->load()) {
            dbus_service_->emit_error("Could not read settings. Check config.json and try again.");
            return;
        }
        mode_manager_->initialize(config_manager_.get());
        if (previous_default == config_manager_->get_config().default_mode)
            mode_manager_->set_current_mode(previous_mode);

        // StartRecording always performs dictation (even if Guide mode is selected);
        // ToggleRecording / ToggleGuide launches hands-free Guide (Yudo).
        if (computer_use_agent_ && computer_use_agent_->is_active()) {
            computer_use_agent_->pause("Listening for voice command…");
        }
        if (recording_coordinator_->start_recording()) {
            std::cout << "Recording started" << std::endl;
            dbus_service_->emit_recording_started();
            dbus_service_->emit_state_changed("recording");
        } else {
            std::cerr << "Failed to start recording" << std::endl;
            dbus_service_->emit_error("Failed to start recording: " + recording_coordinator_->get_last_error());
            dbus_service_->emit_state_changed("idle");
        }
    }

    void stop_recording() {
        if (recording_coordinator_->get_state() != RecordingState::RECORDING) {
            return;
        }
        std::cout << "Stopping recording..." << std::endl;
        dbus_service_->emit_state_changed("processing");

        recording_coordinator_->stop_recording([this](const std::string& text, bool success) {
            if (success && !text.empty()) {
                std::cout << "Final text: " << text << std::endl;
                if (computer_use_agent_ && computer_use_agent_->is_active()) {
                    computer_use_agent_->steer(text);
                    dbus_service_->emit_state_changed("idle");
                } else {
                    dbus_service_->emit_transcription_complete(text);
                    dbus_service_->emit_state_changed("done");
                }
            } else {
                dbus_service_->emit_error(text.empty() ? "Transcription failed" : text);
                dbus_service_->emit_state_changed("idle");
            }
            dbus_service_->emit_recording_stopped();
        });
    }

    void toggle_recording() {
        if (recording_coordinator_->get_state() == RecordingState::RECORDING) {
            stop_recording();
            return;
        }
        // In Guide (Yudo) mode, the hotkey directly toggles the live
        // listening session on/off without recording dictation first.
        if (mode_manager_->get_current_mode() == "computer_use") {
            std::string err;
            toggle_guide(&err);
            if (!err.empty()) {
                dbus_service_->emit_error(err);
            }
            return;
        }
        start_recording();
    }

    std::string get_status() const {
        if (translating_) return "processing";
        return recording_state_to_string(recording_coordinator_->get_state());
    }

    void translate_text(const std::string& text, TranslationCompleteCallback done) {
        if (translating_ || recording_coordinator_->get_state() != RecordingState::STOPPED) {
            done("", "Finish the current recording or translation first.");
            return;
        }
        if (text.find_first_not_of(" \t\r\n") == std::string::npos) {
            done("", "There is no text to translate.");
            return;
        }
        // Read the latest target and API settings without changing the active
        // mode or the translation switch used for subsequent recordings.
        ConfigManager settings;
        if (!settings.load()) {
            done("", "Could not read settings. Check config.json and try again.");
            return;
        }
        if (translation_thread_.joinable()) translation_thread_.join();
        translating_ = true;
        translation_thread_ = std::thread([this, text, settings, done = std::move(done)]() mutable {
            std::string result, error;
            try {
                ModeManager translator;
                translator.initialize(&settings);
                result = translator.translate_text(text, &error);
            } catch (const std::exception& e) {
                error = std::string("Translation failed: ") + e.what();
            }
            translating_ = false;
            done(result, error);
        });
    }

    bool start_agent(const std::string& instruction, std::string* error) {
        if (!computer_use_agent_) {
            if (error) *error = "Computer Use agent not initialized.";
            return false;
        }
        // Snapshot the latest settings from config.json before starting.
        ConfigManager latest;
        const Config& cfg = latest.load() ? latest.get_config() : config_manager_->get_config();
        return computer_use_agent_->start(instruction, cfg, error);
    }

    bool start_live_session(std::string* error) {
        if (!computer_use_agent_) {
            if (error) *error = "Computer Use agent not initialized.";
            return false;
        }
        ConfigManager latest;
        const Config& cfg = latest.load() ? latest.get_config() : config_manager_->get_config();
        return computer_use_agent_->start_live_session(cfg, error);
    }

    bool toggle_guide(std::string* error) {
        if (!computer_use_agent_) {
            if (error) *error = "Guide (Yudo) agent not initialized.";
            return false;
        }
        if (computer_use_agent_->is_active()) {
            computer_use_agent_->cancel("Ended Guide (Yudo) session");
            return false;
        }
        return start_live_session(error);
    }

    void quit() {
        std::cout << "Quitting..." << std::endl;
        if (computer_use_agent_) {
            computer_use_agent_->cancel("Daemon quitting");
        }
        if (main_loop_) {
            g_main_loop_quit(main_loop_);
        }
    }
};

int main(int /*argc*/, char** /*argv*/) {
    std::cout << "Sasayaku daemon starting..." << std::endl;

    SasayakuDaemon daemon;
    if (!daemon.initialize()) {
        std::cerr << "Failed to initialize daemon" << std::endl;
        return 1;
    }

    daemon.run();
    std::cout << "Daemon exiting" << std::endl;
    return 0;
}
