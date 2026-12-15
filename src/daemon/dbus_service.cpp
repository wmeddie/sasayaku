#include "dbus_service.hpp"
#include <iostream>

namespace sasayaku {

static const char* DBUS_INTROSPECTION_XML =
    "<node>"
    "  <interface name='org.sasayaku.Daemon'>"
    "    <method name='StartRecording'/>"
    "    <method name='StopRecording'/>"
    "    <method name='ToggleRecording'/>"
    "    <method name='Quit'/>"
    "    <method name='TranslateText'>"
    "      <arg type='s' name='text' direction='in'/>"
    "      <arg type='s' name='translation' direction='out'/>"
    "    </method>"
    "    <method name='GetStatus'>"
    "      <arg type='s' name='status' direction='out'/>"
    "    </method>"
    "    <method name='GetModes'>"
    "      <arg type='a(ss)' name='modes' direction='out'/>"
    "    </method>"
    "    <method name='GetCurrentMode'>"
    "      <arg type='s' name='mode_id' direction='out'/>"
    "    </method>"
    "    <method name='SetMode'>"
    "      <arg type='s' name='mode_id' direction='in'/>"
    "    </method>"
    "    <method name='StartAgent'>"
    "      <arg type='s' name='instruction' direction='in'/>"
    "      <arg type='b' name='started' direction='out'/>"
    "      <arg type='s' name='error' direction='out'/>"
    "    </method>"
    "    <method name='StartLiveSession'>"
    "      <arg type='b' name='started' direction='out'/>"
    "      <arg type='s' name='error' direction='out'/>"
    "    </method>"
    "    <method name='ToggleGuide'>"
    "      <arg type='b' name='active' direction='out'/>"
    "      <arg type='s' name='error' direction='out'/>"
    "    </method>"
    "    <method name='SteerAgent'>"
    "      <arg type='s' name='instruction' direction='in'/>"
    "      <arg type='b' name='accepted' direction='out'/>"
    "    </method>"
    "    <method name='PauseAgent'/>"
    "    <method name='ResumeAgent'/>"
    "    <method name='CancelAgent'/>"
    "    <method name='ApproveAgentAction'>"
    "      <arg type='s' name='confirm_id' direction='in'/>"
    "      <arg type='b' name='allowed' direction='in'/>"
    "    </method>"
    "    <method name='GetAgentState'>"
    "      <arg type='s' name='state' direction='out'/>"
    "    </method>"
    "    <signal name='RecordingStarted'/>"
    "    <signal name='RecordingStopped'/>"
    "    <signal name='TranscriptionComplete'>"
    "      <arg type='s' name='text'/>"
    "    </signal>"
    "    <signal name='StateChanged'>"
    "      <arg type='s' name='state'/>"
    "    </signal>"
    "    <signal name='AudioLevel'>"
    "      <arg type='d' name='level'/>"
    "    </signal>"
    "    <signal name='Error'>"
    "      <arg type='s' name='message'/>"
    "    </signal>"
    "    <signal name='AgentStateChanged'>"
    "      <arg type='s' name='state'/>"
    "      <arg type='s' name='detail_json'/>"
    "    </signal>"
    "    <signal name='AgentStep'>"
    "      <arg type='i' name='step'/>"
    "      <arg type='i' name='max_steps'/>"
    "      <arg type='s' name='action_summary'/>"
    "      <arg type='s' name='thought'/>"
    "    </signal>"
    "    <signal name='AgentConfirmRequest'>"
    "      <arg type='s' name='confirm_id'/>"
    "      <arg type='s' name='summary'/>"
    "    </signal>"
    "    <signal name='AgentFinished'>"
    "      <arg type='b' name='success'/>"
    "      <arg type='s' name='summary'/>"
    "    </signal>"
    "  </interface>"
    "</node>";

static const GDBusInterfaceVTable interface_vtable = {
    DBusService::handle_method_call,
    nullptr,  // get_property
    nullptr   // set_property
};

DBusService::DBusService() {
}

DBusService::~DBusService() {
    if (registration_id_ > 0) {
        g_dbus_connection_unregister_object(connection_, registration_id_);
    }

    if (owner_id_ > 0) {
        g_bus_unown_name(owner_id_);
    }
}

bool DBusService::initialize() {
    owner_id_ = g_bus_own_name(
        G_BUS_TYPE_SESSION,
        "org.sasayaku.Daemon",
        G_BUS_NAME_OWNER_FLAGS_NONE,
        on_bus_acquired,
        on_name_acquired,
        on_name_lost,
        this,
        nullptr
    );

    return owner_id_ > 0;
}

void DBusService::on_bus_acquired(GDBusConnection* connection, const gchar* name, gpointer user_data) {
    auto* service = static_cast<DBusService*>(user_data);
    service->connection_ = connection;
    service->register_object();
    if (service->bus_acquired_cb_) {
        service->bus_acquired_cb_(connection);
    }
    std::cout << "D-Bus acquired: " << name << std::endl;
}

void DBusService::on_name_acquired(GDBusConnection* connection, const gchar* name, gpointer user_data) {
    std::cout << "D-Bus name acquired: " << name << std::endl;
}

void DBusService::on_name_lost(GDBusConnection* connection, const gchar* name, gpointer user_data) {
    std::cerr << "D-Bus name lost: " << name << std::endl;
}

void DBusService::register_object() {
    GError* error = nullptr;

    GDBusNodeInfo* introspection_data = g_dbus_node_info_new_for_xml(DBUS_INTROSPECTION_XML, &error);
    if (error) {
        std::cerr << "Error parsing introspection XML: " << error->message << std::endl;
        g_error_free(error);
        return;
    }

    registration_id_ = g_dbus_connection_register_object(
        connection_,
        "/org/sasayaku/Daemon",
        introspection_data->interfaces[0],
        &interface_vtable,
        this,
        nullptr,
        &error
    );

    if (error) {
        std::cerr << "Error registering object: " << error->message << std::endl;
        g_error_free(error);
    }

    g_dbus_node_info_unref(introspection_data);
}

void DBusService::handle_method_call(
    GDBusConnection* connection,
    const gchar* sender,
    const gchar* object_path,
    const gchar* interface_name,
    const gchar* method_name,
    GVariant* parameters,
    GDBusMethodInvocation* invocation,
    gpointer user_data
) {
    auto* service = static_cast<DBusService*>(user_data);

    if (g_strcmp0(method_name, "StartRecording") == 0) {
        if (service->start_recording_cb_) {
            service->start_recording_cb_();
        }
        g_dbus_method_invocation_return_value(invocation, nullptr);
    }
    else if (g_strcmp0(method_name, "StopRecording") == 0) {
        if (service->stop_recording_cb_) {
            service->stop_recording_cb_();
        }
        g_dbus_method_invocation_return_value(invocation, nullptr);
    }
    else if (g_strcmp0(method_name, "ToggleRecording") == 0) {
        if (service->toggle_recording_cb_) {
            service->toggle_recording_cb_();
        }
        g_dbus_method_invocation_return_value(invocation, nullptr);
    }
    else if (g_strcmp0(method_name, "GetModes") == 0) {
        GVariantBuilder builder;
        g_variant_builder_init(&builder, G_VARIANT_TYPE("a(ss)"));
        if (service->get_modes_cb_) {
            for (const auto& [id, name] : service->get_modes_cb_()) {
                g_variant_builder_add(&builder, "(ss)", id.c_str(), name.c_str());
            }
        }
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(a(ss))", &builder));
    }
    else if (g_strcmp0(method_name, "GetCurrentMode") == 0) {
        std::string mode_id;
        if (service->get_current_mode_cb_) {
            mode_id = service->get_current_mode_cb_();
        }
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(s)", mode_id.c_str()));
    }
    else if (g_strcmp0(method_name, "SetMode") == 0) {
        const gchar* mode_id = nullptr;
        g_variant_get(parameters, "(&s)", &mode_id);
        if (service->set_mode_cb_ && mode_id) {
            service->set_mode_cb_(mode_id);
        }
        g_dbus_method_invocation_return_value(invocation, nullptr);
    }
    else if (g_strcmp0(method_name, "TranslateText") == 0) {
        const gchar* text = nullptr;
        g_variant_get(parameters, "(&s)", &text);
        if (!service->translate_text_cb_) {
            g_dbus_method_invocation_return_dbus_error(invocation,
                "org.sasayaku.Daemon.TranslationFailed", "Translation is unavailable.");
            return;
        }
        // GDBus method invocations can be completed asynchronously from a
        // worker; retain this one until the LLM request has finished.
        g_object_ref(invocation);
        service->translate_text_cb_(text, [invocation](const std::string& result, const std::string& error) {
            if (error.empty())
                g_dbus_method_invocation_return_value(invocation, g_variant_new("(s)", result.c_str()));
            else
                g_dbus_method_invocation_return_dbus_error(invocation,
                    "org.sasayaku.Daemon.TranslationFailed", error.c_str());
            g_object_unref(invocation);
        });
    }
    else if (g_strcmp0(method_name, "Quit") == 0) {
        if (service->quit_callback_) {
            service->quit_callback_();
        }
        g_dbus_method_invocation_return_value(invocation, nullptr);
    }
    else if (g_strcmp0(method_name, "GetStatus") == 0) {
        std::string status = "stopped";
        if (service->status_cb_) {
            status = service->status_cb_();
        }
        g_dbus_method_invocation_return_value(
            invocation,
            g_variant_new("(s)", status.c_str())
        );
    }
    else if (g_strcmp0(method_name, "StartAgent") == 0) {
        const gchar* instruction = nullptr;
        g_variant_get(parameters, "(&s)", &instruction);
        std::string err;
        bool ok = false;
        if (service->start_agent_cb_ && instruction) {
            ok = service->start_agent_cb_(instruction, &err);
        } else {
            err = "Computer Use agent unavailable";
        }
        g_dbus_method_invocation_return_value(
            invocation,
            g_variant_new("(bs)", ok ? TRUE : FALSE, err.c_str())
        );
    }
    else if (g_strcmp0(method_name, "StartLiveSession") == 0) {
        std::string err;
        bool ok = false;
        if (service->start_live_session_cb_) {
            ok = service->start_live_session_cb_(&err);
        } else {
            err = "Guide (Yudo) live session unavailable";
        }
        g_dbus_method_invocation_return_value(
            invocation,
            g_variant_new("(bs)", ok ? TRUE : FALSE, err.c_str())
        );
    }
    else if (g_strcmp0(method_name, "ToggleGuide") == 0) {
        std::string err;
        bool active = false;
        if (service->toggle_guide_cb_) {
            active = service->toggle_guide_cb_(&err);
        } else {
            err = "Guide (Yudo) live session unavailable";
        }
        g_dbus_method_invocation_return_value(
            invocation,
            g_variant_new("(bs)", active ? TRUE : FALSE, err.c_str())
        );
    }
    else if (g_strcmp0(method_name, "SteerAgent") == 0) {
        const gchar* instruction = nullptr;
        g_variant_get(parameters, "(&s)", &instruction);
        bool ok = service->steer_agent_cb_ && instruction && service->steer_agent_cb_(instruction);
        g_dbus_method_invocation_return_value(
            invocation,
            g_variant_new("(b)", ok ? TRUE : FALSE)
        );
    }
    else if (g_strcmp0(method_name, "PauseAgent") == 0) {
        if (service->pause_agent_cb_) service->pause_agent_cb_();
        g_dbus_method_invocation_return_value(invocation, nullptr);
    }
    else if (g_strcmp0(method_name, "ResumeAgent") == 0) {
        if (service->resume_agent_cb_) service->resume_agent_cb_();
        g_dbus_method_invocation_return_value(invocation, nullptr);
    }
    else if (g_strcmp0(method_name, "CancelAgent") == 0) {
        if (service->cancel_agent_cb_) service->cancel_agent_cb_();
        g_dbus_method_invocation_return_value(invocation, nullptr);
    }
    else if (g_strcmp0(method_name, "ApproveAgentAction") == 0) {
        const gchar* confirm_id = nullptr;
        gboolean allowed = FALSE;
        g_variant_get(parameters, "(&sb)", &confirm_id, &allowed);
        if (service->approve_agent_cb_ && confirm_id) {
            service->approve_agent_cb_(confirm_id, allowed == TRUE);
        }
        g_dbus_method_invocation_return_value(invocation, nullptr);
    }
    else if (g_strcmp0(method_name, "GetAgentState") == 0) {
        std::string state = "idle";
        if (service->get_agent_state_cb_) {
            state = service->get_agent_state_cb_();
        }
        g_dbus_method_invocation_return_value(
            invocation,
            g_variant_new("(s)", state.c_str())
        );
    }
}

void DBusService::emit_recording_started() {
    if (!connection_) return;

    GError* error = nullptr;
    g_dbus_connection_emit_signal(
        connection_,
        nullptr,
        "/org/sasayaku/Daemon",
        "org.sasayaku.Daemon",
        "RecordingStarted",
        nullptr,
        &error
    );

    if (error) {
        std::cerr << "Error emitting signal: " << error->message << std::endl;
        g_error_free(error);
    }
}

void DBusService::emit_recording_stopped() {
    if (!connection_) return;

    GError* error = nullptr;
    g_dbus_connection_emit_signal(
        connection_,
        nullptr,
        "/org/sasayaku/Daemon",
        "org.sasayaku.Daemon",
        "RecordingStopped",
        nullptr,
        &error
    );

    if (error) {
        std::cerr << "Error emitting signal: " << error->message << std::endl;
        g_error_free(error);
    }
}

void DBusService::emit_transcription_complete(const std::string& text) {
    if (!connection_) return;

    GError* error = nullptr;
    g_dbus_connection_emit_signal(
        connection_,
        nullptr,
        "/org/sasayaku/Daemon",
        "org.sasayaku.Daemon",
        "TranscriptionComplete",
        g_variant_new("(s)", text.c_str()),
        &error
    );

    if (error) {
        std::cerr << "Error emitting signal: " << error->message << std::endl;
        g_error_free(error);
    }
}

void DBusService::emit_state_changed(const std::string& state) {
    if (!connection_) return;
    GError* error = nullptr;
    g_dbus_connection_emit_signal(
        connection_, nullptr, "/org/sasayaku/Daemon", "org.sasayaku.Daemon",
        "StateChanged", g_variant_new("(s)", state.c_str()), &error);
    if (error) { std::cerr << "Error emitting StateChanged: " << error->message << std::endl; g_error_free(error); }
}

void DBusService::emit_audio_level(double level) {
    if (!connection_) return;
    GError* error = nullptr;
    g_dbus_connection_emit_signal(
        connection_, nullptr, "/org/sasayaku/Daemon", "org.sasayaku.Daemon",
        "AudioLevel", g_variant_new("(d)", level), &error);
    if (error) { std::cerr << "Error emitting AudioLevel: " << error->message << std::endl; g_error_free(error); }
}

void DBusService::emit_error(const std::string& message) {
    if (!connection_) return;
    GError* error = nullptr;
    g_dbus_connection_emit_signal(
        connection_, nullptr, "/org/sasayaku/Daemon", "org.sasayaku.Daemon",
        "Error", g_variant_new("(s)", message.c_str()), &error);
    if (error) { std::cerr << "Error emitting Error: " << error->message << std::endl; g_error_free(error); }
}

void DBusService::emit_agent_state_changed(const std::string& state, const std::string& detail_json) {
    if (!connection_) return;
    GError* error = nullptr;
    g_dbus_connection_emit_signal(
        connection_, nullptr, "/org/sasayaku/Daemon", "org.sasayaku.Daemon",
        "AgentStateChanged", g_variant_new("(ss)", state.c_str(), detail_json.c_str()), &error);
    if (error) { std::cerr << "Error emitting AgentStateChanged: " << error->message << std::endl; g_error_free(error); }
}

void DBusService::emit_agent_step(int step, int max_steps, const std::string& action_summary, const std::string& thought) {
    if (!connection_) return;
    GError* error = nullptr;
    g_dbus_connection_emit_signal(
        connection_, nullptr, "/org/sasayaku/Daemon", "org.sasayaku.Daemon",
        "AgentStep", g_variant_new("(iiss)", step, max_steps, action_summary.c_str(), thought.c_str()), &error);
    if (error) { std::cerr << "Error emitting AgentStep: " << error->message << std::endl; g_error_free(error); }
}

void DBusService::emit_agent_confirm_request(const std::string& confirm_id, const std::string& summary) {
    if (!connection_) return;
    GError* error = nullptr;
    g_dbus_connection_emit_signal(
        connection_, nullptr, "/org/sasayaku/Daemon", "org.sasayaku.Daemon",
        "AgentConfirmRequest", g_variant_new("(ss)", confirm_id.c_str(), summary.c_str()), &error);
    if (error) { std::cerr << "Error emitting AgentConfirmRequest: " << error->message << std::endl; g_error_free(error); }
}

void DBusService::emit_agent_finished(bool success, const std::string& summary) {
    if (!connection_) return;
    GError* error = nullptr;
    g_dbus_connection_emit_signal(
        connection_, nullptr, "/org/sasayaku/Daemon", "org.sasayaku.Daemon",
        "AgentFinished", g_variant_new("(bs)", success ? TRUE : FALSE, summary.c_str()), &error);
    if (error) { std::cerr << "Error emitting AgentFinished: " << error->message << std::endl; g_error_free(error); }
}

} // namespace sasayaku
