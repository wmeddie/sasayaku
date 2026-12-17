#pragma once

#include "../ai/openai_client.hpp"
#include "../ai/tts_client.hpp"
#include "../core/audio_capture.hpp"
#include "../core/common.hpp"
#include "../utils/config_manager.hpp"
#include "reaction_tree.hpp"
#include <gio/gio.h>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace sasayaku {

enum class AgentState {
    IDLE,
    LISTENING,
    OBSERVING,
    PLANNING,
    CONFIRMING,
    ACTING,
    PAUSED,
    BARGE_IN,
    STOPPING
};

std::string agent_state_to_string(AgentState state);

struct AgentCallbacks {
    std::function<void(const std::string& state, const std::string& detail_json)> on_state_changed;
    std::function<void(int step, int max_steps, const std::string& action_summary, const std::string& thought)> on_step;
    std::function<void(const std::string& confirm_id, const std::string& summary)> on_confirm_request;
    std::function<void(bool success, const std::string& summary)> on_finished;
    // Synchronous NPU Whisper transcription callback for hands-free VAD barge-in.
    std::function<TranscriptionResult(const AudioBuffer&)> transcribe_audio;
    // Manual "Speak" button from floating Guide (Yudo) bar.
    std::function<void()> on_manual_speak_requested;
};

struct ScreenFrameMeta {
    bool ok = false;
    std::string error;
    std::string path;
    int width = 0;
    int height = 0;
    int monitor_index = 0;
    int monitor_x = 0;
    int monitor_y = 0;
    int monitor_w = 0;
    int monitor_h = 0;
    double scale = 1.0;
    int cursor_x = 0;
    int cursor_y = 0;
    std::string active_window_title;
    std::string active_window_class;
    bool context_live = false;
    std::vector<std::string> open_windows;
};

class ComputerUseAgent {
public:
    ComputerUseAgent();
    ~ComputerUseAgent();

    // Must be called once after D-Bus connection is available (or lazily initializes session bus).
    void set_callbacks(AgentCallbacks callbacks);
    void attach_dbus(GDBusConnection* connection);

    // Start a one-shot Computer Use run with an initial instruction.
    bool start(const std::string& instruction, const Config& config, std::string* error = nullptr);

    // Start a live Guide (Yudo) session that immediately listens hands-free (no record-first step).
    bool start_live_session(const Config& config, std::string* error = nullptr);

    // Inject a live steering instruction (from hotkey speech or VAD barge-in).
    bool steer(const std::string& instruction);

    // Pause / resume / cancel the active run (or cancel current task in a live session).
    void pause(const std::string& reason = "Paused by user");
    void resume();
    void cancel(const std::string& reason = "Cancelled by user");
    void cancel_current_task(const std::string& reason = "Stopped current task");

    // Respond to a pending risky-action confirmation prompt.
    void approve_action(const std::string& confirm_id, bool allowed);

    bool is_active() const;
    AgentState get_state() const { return state_.load(std::memory_order_relaxed); }
    std::string get_state_string() const { return agent_state_to_string(get_state()); }

    // Pure helpers exposed for testing
    static bool is_risky_action(
        const std::string& tool_name,
        const std::string& arguments_json,
        const ScreenFrameMeta& frame,
        std::string& out_summary
    );

private:
    AgentCallbacks callbacks_;
    GDBusConnection* dbus_conn_ = nullptr;
    bool owns_dbus_ref_ = false;
    guint bridge_sub_id_ = 0;

    Config config_;
    OpenAIClient vlm_client_;
    TtsClient tts_client_;

    std::atomic<AgentState> state_{AgentState::IDLE};
    std::atomic<bool> live_session_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> task_abort_requested_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> vlm_cancel_flag_{false};
    std::atomic<bool> barge_in_active_{false};
    std::atomic<bool> takeover_triggered_{false};
    std::atomic<bool> in_standby_{false};
    std::atomic<bool> reactions_armed_{false};

    std::mutex state_mutex_;
    std::condition_variable control_cv_;
    std::deque<std::string> pending_steers_;
    std::string stop_reason_;
    std::string current_goal_;
    int current_step_ = 0;
    ScreenFrameMeta last_frame_meta_;

    // Dynamic model-authored Reaction Tree for <10ms local voice reflexes
    std::mutex reaction_mutex_;
    ReactionTreeManager reaction_tree_;
    std::vector<std::string> pending_reaction_log_;
    std::string observed_window_sig_;
    std::string last_refreshed_window_sig_;
    int window_stable_ticks_ = 0;

    // Confirmation synchronization
    std::mutex confirm_mutex_;
    std::condition_variable confirm_cv_;
    std::string pending_confirm_id_;
    bool confirm_answered_ = false;
    bool confirm_allowed_ = false;
    uint64_t confirm_seq_ = 0;

    // Worker thread
    std::mutex worker_mutex_;
    std::thread worker_thread_;

    // Hands-free VAD barge-in
    std::unique_ptr<AudioCapture> vad_capture_;
    std::atomic<bool> vad_running_{false};
    std::mutex vad_mutex_;
    AudioBuffer vad_preroll_;
    AudioBuffer vad_utterance_;
    bool vad_in_speech_ = false;
    int vad_speech_samples_ = 0;
    int vad_silence_samples_ = 0;
    float vad_noise_floor_ = 0.0025f;
    std::mutex vad_transcribe_mutex_;
    std::thread vad_transcribe_thread_;

    // Main loop
    bool start_internal(const std::string& initial_instruction, bool live_session, const Config& config, std::string* error);
    void run_loop(std::string initial_instruction, bool live_session);
    void set_state(AgentState new_state, const std::string& detail = "", bool push_overlay = true);

    // ShellBridge D-Bus RPC helpers (called from worker thread)
    bool ping_shell_bridge();
    ScreenFrameMeta get_desktop_context();
    ScreenFrameMeta capture_screen(int max_dim_override = 0);
    std::string perform_shell_action(const std::string& action_json);
    void set_overlay_state(const std::string& state_str, const std::string& detail = "");
    void show_overlay_confirmation(const std::string& id, const std::string& summary);
    void hide_overlay_confirmation();
    void abort_shell_action();

    // ShellBridge D-Bus signal callback (GLib main thread)
    static void on_bridge_signal(
        GDBusConnection* connection,
        const gchar* sender_name,
        const gchar* object_path,
        const gchar* interface_name,
        const gchar* signal_name,
        GVariant* parameters,
        gpointer user_data
    );
    void handle_user_takeover(const std::string& reason);
    void handle_agent_control(const std::string& command);

    // VAD barge-in helpers
    void start_vad_monitor(bool force_enable = false);
    void stop_vad_monitor();
    void on_vad_audio(const float* samples, size_t count);
    void process_vad_utterance(AudioBuffer audio);

    // Prompting & history management
    static std::string build_system_prompt();
    static std::string build_tools_json();
    std::vector<RichMessage> build_pruned_messages(const std::vector<RichMessage>& history) const;
    bool wait_if_paused_or_barge_in();
    bool wait_for_confirmation(const std::string& summary);

    // Reaction Tree helpers
    static uint64_t now_monotonic_ms();
    std::string apply_set_reactions(const std::string& args_json, const ScreenFrameMeta& frame, bool has_screenshot);
    bool try_execute_reaction(const std::string& transcript);
    void maybe_refresh_reactions_in_background(const RichMessage& sys_msg, const std::string& tools_json);
    std::string drain_reaction_log();
    std::string describe_active_reactions();
};

} // namespace sasayaku
