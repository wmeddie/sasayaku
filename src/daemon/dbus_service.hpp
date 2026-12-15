#pragma once

#include <gio/gio.h>
#include <functional>
#include <string>
#include <memory>
#include <vector>
#include <utility>

namespace sasayaku {

// D-Bus interface callbacks
using RecordingCommandCallback = std::function<void()>;
using StatusCallback = std::function<std::string()>;
using TranslationCompleteCallback = std::function<void(const std::string&, const std::string&)>;
using TranslateTextCallback = std::function<void(const std::string&, TranslationCompleteCallback)>;
using StartAgentCallback = std::function<bool(const std::string&, std::string*)>;
using StartLiveSessionCallback = std::function<bool(std::string*)>;
using SteerAgentCallback = std::function<bool(const std::string&)>;
using ApproveAgentCallback = std::function<void(const std::string&, bool)>;
using BusAcquiredCallback = std::function<void(GDBusConnection*)>;

class DBusService {
public:
    DBusService();
    ~DBusService();

    // Initialize and register D-Bus service
    bool initialize();

    // Set callbacks
    void set_start_recording_callback(RecordingCommandCallback cb) {
        start_recording_cb_ = cb;
    }

    void set_stop_recording_callback(RecordingCommandCallback cb) {
        stop_recording_cb_ = cb;
    }

    void set_toggle_recording_callback(RecordingCommandCallback cb) {
        toggle_recording_cb_ = cb;
    }

    void set_status_callback(StatusCallback cb) {
        status_cb_ = cb;
    }

    void set_quit_callback(std::function<void()> cb) {
        quit_callback_ = cb;
    }

    void set_get_modes_callback(
        std::function<std::vector<std::pair<std::string, std::string>>()> cb) {
        get_modes_cb_ = cb;
    }

    void set_get_current_mode_callback(std::function<std::string()> cb) {
        get_current_mode_cb_ = cb;
    }

    void set_set_mode_callback(std::function<void(const std::string&)> cb) {
        set_mode_cb_ = cb;
    }

    void set_translate_text_callback(TranslateTextCallback cb) {
        translate_text_cb_ = std::move(cb);
    }

    void set_bus_acquired_callback(BusAcquiredCallback cb) {
        bus_acquired_cb_ = std::move(cb);
    }

    void set_start_agent_callback(StartAgentCallback cb) {
        start_agent_cb_ = std::move(cb);
    }

    void set_start_live_session_callback(StartLiveSessionCallback cb) {
        start_live_session_cb_ = std::move(cb);
    }

    void set_toggle_guide_callback(StartLiveSessionCallback cb) {
        toggle_guide_cb_ = std::move(cb);
    }

    void set_steer_agent_callback(SteerAgentCallback cb) {
        steer_agent_cb_ = std::move(cb);
    }

    void set_pause_agent_callback(std::function<void()> cb) {
        pause_agent_cb_ = std::move(cb);
    }

    void set_resume_agent_callback(std::function<void()> cb) {
        resume_agent_cb_ = std::move(cb);
    }

    void set_cancel_agent_callback(std::function<void()> cb) {
        cancel_agent_cb_ = std::move(cb);
    }

    void set_approve_agent_callback(ApproveAgentCallback cb) {
        approve_agent_cb_ = std::move(cb);
    }

    void set_get_agent_state_callback(std::function<std::string()> cb) {
        get_agent_state_cb_ = std::move(cb);
    }

    GDBusConnection* get_connection() const { return connection_; }

    // Run the main loop (blocking)
    void run();

    // Quit the main loop
    void quit();

    // Emit signals
    void emit_recording_started();
    void emit_recording_stopped();
    void emit_transcription_complete(const std::string& text);
    void emit_state_changed(const std::string& state);
    void emit_audio_level(double level);
    void emit_error(const std::string& message);
    void emit_agent_state_changed(const std::string& state, const std::string& detail_json);
    void emit_agent_step(int step, int max_steps, const std::string& action_summary, const std::string& thought);
    void emit_agent_confirm_request(const std::string& confirm_id, const std::string& summary);
    void emit_agent_finished(bool success, const std::string& summary);

    // Public static callbacks for GDBus
    static void on_bus_acquired(GDBusConnection* connection, const gchar* name, gpointer user_data);
    static void on_name_acquired(GDBusConnection* connection, const gchar* name, gpointer user_data);
    static void on_name_lost(GDBusConnection* connection, const gchar* name, gpointer user_data);

    static void handle_method_call(
        GDBusConnection* connection,
        const gchar* sender,
        const gchar* object_path,
        const gchar* interface_name,
        const gchar* method_name,
        GVariant* parameters,
        GDBusMethodInvocation* invocation,
        gpointer user_data
    );

private:
    GDBusConnection* connection_ = nullptr;
    guint owner_id_ = 0;
    guint registration_id_ = 0;

    RecordingCommandCallback start_recording_cb_;
    RecordingCommandCallback stop_recording_cb_;
    RecordingCommandCallback toggle_recording_cb_;
    StatusCallback status_cb_;
    std::function<void()> quit_callback_;
    std::function<std::vector<std::pair<std::string, std::string>>()> get_modes_cb_;
    std::function<std::string()> get_current_mode_cb_;
    std::function<void(const std::string&)> set_mode_cb_;
    TranslateTextCallback translate_text_cb_;
    BusAcquiredCallback bus_acquired_cb_;
    StartAgentCallback start_agent_cb_;
    StartLiveSessionCallback start_live_session_cb_;
    StartLiveSessionCallback toggle_guide_cb_;
    SteerAgentCallback steer_agent_cb_;
    std::function<void()> pause_agent_cb_;
    std::function<void()> resume_agent_cb_;
    std::function<void()> cancel_agent_cb_;
    ApproveAgentCallback approve_agent_cb_;
    std::function<std::string()> get_agent_state_cb_;

    void register_object();
};

} // namespace sasayaku
