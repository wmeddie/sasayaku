#include "computer_use_agent.hpp"
#include "../core/audio_processor.hpp"
#include <sys/wait.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <sstream>

using json = nlohmann::json;

namespace sasayaku {

namespace {

constexpr const char* BRIDGE_BUS_NAME = "org.sasayaku.ShellBridge";
constexpr const char* BRIDGE_OBJECT_PATH = "/org/sasayaku/ShellBridge";
constexpr const char* BRIDGE_INTERFACE = "org.sasayaku.ShellBridge";

std::string to_lower_ascii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string trim_whitespace(const std::string& s) {
    auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return "";
    auto last = s.find_last_not_of(" \t\r\n");
    return s.substr(first, last - first + 1);
}

std::string strip_punctuation(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (std::isalnum(c) || std::isspace(c)) {
            out.push_back(static_cast<char>(std::tolower(c)));
        }
    }
    return trim_whitespace(out);
}

std::string base64_encode_file(const std::string& path, std::string* error) {
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        if (error) *error = "Failed to open screenshot file: " + path;
        return "";
    }
    std::vector<unsigned char> data((std::istreambuf_iterator<char>(file)),
                                    std::istreambuf_iterator<char>());
    if (data.empty()) {
        if (error) *error = "Screenshot file is empty: " + path;
        return "";
    }

    static constexpr char kTable[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string encoded;
    encoded.reserve(((data.size() + 2) / 3) * 4);

    size_t i = 0;
    while (i + 3 <= data.size()) {
        uint32_t triple = (static_cast<uint32_t>(data[i]) << 16) |
                          (static_cast<uint32_t>(data[i + 1]) << 8) |
                          static_cast<uint32_t>(data[i + 2]);
        encoded.push_back(kTable[(triple >> 18) & 0x3F]);
        encoded.push_back(kTable[(triple >> 12) & 0x3F]);
        encoded.push_back(kTable[(triple >> 6) & 0x3F]);
        encoded.push_back(kTable[triple & 0x3F]);
        i += 3;
    }

    if (i < data.size()) {
        uint32_t triple = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < data.size()) {
            triple |= static_cast<uint32_t>(data[i + 1]) << 8;
        }
        encoded.push_back(kTable[(triple >> 18) & 0x3F]);
        encoded.push_back(kTable[(triple >> 12) & 0x3F]);
        encoded.push_back((i + 1 < data.size()) ? kTable[(triple >> 6) & 0x3F] : '=');
        encoded.push_back('=');
    }

    return encoded;
}

bool is_terminal_class(const std::string& wm_class) {
    if (wm_class.empty()) return false;
    const std::string lower = to_lower_ascii(wm_class);
    static const char* kTerminals[] = {
        "gnome-terminal", "ptyxis", "kgx", "console", "kitty", "alacritty",
        "wezterm", "foot", "konsole", "tilix", "terminator", "xterm", "urxvt", "ghostty"
    };
    for (const char* t : kTerminals) {
        if (lower.find(t) != std::string::npos) return true;
    }
    return false;
}

double map_x(double img_x, const ScreenFrameMeta& frame) {
    if (frame.width <= 0 || frame.monitor_w <= 0) return img_x;
    double lx = frame.monitor_x + (img_x * static_cast<double>(frame.monitor_w) / frame.width);
    return std::max(static_cast<double>(frame.monitor_x),
                    std::min(static_cast<double>(frame.monitor_x + frame.monitor_w - 1), lx));
}

double map_y(double img_y, const ScreenFrameMeta& frame) {
    if (frame.height <= 0 || frame.monitor_h <= 0) return img_y;
    double ly = frame.monitor_y + (img_y * static_cast<double>(frame.monitor_h) / frame.height);
    return std::max(static_cast<double>(frame.monitor_y),
                    std::min(static_cast<double>(frame.monitor_y + frame.monitor_h - 1), ly));
}

double scale_dx(double img_dx, const ScreenFrameMeta& frame) {
    if (frame.width <= 0 || frame.monitor_w <= 0) return std::max(1.0, std::min(3840.0, img_dx));
    double scaled = img_dx * static_cast<double>(frame.monitor_w) / frame.width;
    return std::max(1.0, std::min(static_cast<double>(frame.monitor_w), scaled));
}

double scale_dy(double img_dy, const ScreenFrameMeta& frame) {
    if (frame.height <= 0 || frame.monitor_h <= 0) return std::max(1.0, std::min(2160.0, img_dy));
    double scaled = img_dy * static_cast<double>(frame.monitor_h) / frame.height;
    return std::max(1.0, std::min(static_cast<double>(frame.monitor_h), scaled));
}

bool is_modifier_token(const std::string& tok) {
    const std::string lower = to_lower_ascii(tok);
    return lower == "ctrl" || lower == "control" || lower == "control_l" || lower == "control_r" ||
           lower == "alt" || lower == "alt_l" || lower == "alt_r" ||
           lower == "shift" || lower == "shift_l" || lower == "shift_r" ||
           lower == "super" || lower == "super_l" || lower == "super_r" ||
           lower == "meta" || lower == "win" || lower == "cmd";
}

std::string strip_wrapping_quotes(const std::string& s) {
    std::string t = trim_whitespace(s);
    while (t.size() >= 2 &&
           ((t.front() == '"' && t.back() == '"') ||
            (t.front() == '\'' && t.back() == '\''))) {
        t = trim_whitespace(t.substr(1, t.size() - 2));
    }
    return t;
}

std::string normalize_single_key_token(const std::string& raw) {
    if (raw == " ") return "space";
    std::string t = strip_wrapping_quotes(raw);
    if (t == "+") return "plus";
    if (t == "-") return "minus";
    if (t == ",") return "comma";
    return t;
}

void split_key_item(const std::string& raw_item, std::vector<std::string>& out) {
    if (raw_item == " ") {
        out.push_back("space");
        return;
    }
    std::string t = strip_wrapping_quotes(raw_item);
    if (t.empty()) return;
    if (t == "+" || t == "-" || t == ",") {
        out.push_back(normalize_single_key_token(t));
        return;
    }

    auto push_part = [&](const std::string& part) {
        std::string p = normalize_single_key_token(part);
        if (p.empty()) return;
        // Handle hyphen-delimited modifier combos like "ctrl-t", "Ctrl-Shift-T", "ctrl--".
        auto dash = p.find('-');
        if (dash != std::string::npos && p.size() > 1 && is_modifier_token(p.substr(0, dash))) {
            bool trailing_minus = false;
            std::string body = p;
            if (body.size() >= 2 && body.back() == '-' && body[body.size() - 2] == '-') {
                body.erase(body.size() - 2);
                trailing_minus = true;
            }
            std::stringstream ss(body);
            std::string seg;
            while (std::getline(ss, seg, '-')) {
                std::string n = normalize_single_key_token(seg);
                if (!n.empty()) out.push_back(n);
            }
            if (trailing_minus) out.push_back("minus");
            return;
        }
        out.push_back(p);
    };

    if (t.find('+') != std::string::npos) {
        bool trailing_plus = false;
        std::string body = t;
        if (body.back() == '+') {
            std::string without_last = trim_whitespace(body.substr(0, body.size() - 1));
            if (!without_last.empty() && without_last.back() == '+') {
                trailing_plus = true;
                body = trim_whitespace(without_last.substr(0, without_last.size() - 1));
            }
        }
        std::stringstream ss(body);
        std::string seg;
        while (std::getline(ss, seg, '+')) {
            std::string trimmed_seg = trim_whitespace(seg);
            if (!trimmed_seg.empty()) {
                std::istringstream ws(trimmed_seg);
                std::string w;
                while (ws >> w) push_part(w);
            }
        }
        if (trailing_plus) out.push_back("plus");
        return;
    }

    if (t.find(',') != std::string::npos) {
        std::stringstream ss(t);
        std::string seg;
        while (std::getline(ss, seg, ',')) {
            split_key_item(seg, out);
        }
        return;
    }

    std::istringstream ws(t);
    std::string w;
    while (ws >> w) {
        push_part(w);
    }
}

std::string normalize_key_combo(const json& keys_val) {
    std::vector<std::string> items;
    if (keys_val.is_array()) {
        for (const auto& el : keys_val) {
            if (el.is_string()) items.push_back(el.get<std::string>());
        }
    } else if (keys_val.is_string()) {
        const std::string raw = keys_val.get<std::string>();
        if (raw == " ") return "space";
        const std::string s = trim_whitespace(raw);
        if (s.empty()) return "";
        if (s.size() >= 2 && s.front() == '[' && s.back() == ']') {
            bool parsed_arr = false;
            try {
                json parsed = json::parse(s);
                if (parsed.is_array()) {
                    for (const auto& el : parsed) {
                        if (el.is_string()) items.push_back(el.get<std::string>());
                    }
                    parsed_arr = true;
                }
            } catch (...) {}
            if (!parsed_arr) {
                std::string inner = s.substr(1, s.size() - 2);
                std::stringstream ss(inner);
                std::string seg;
                while (std::getline(ss, seg, ',')) {
                    std::string clean = strip_wrapping_quotes(seg);
                    if (!clean.empty()) items.push_back(clean);
                }
            }
        } else {
            items.push_back(s);
        }
    } else {
        return "";
    }

    std::vector<std::string> tokens;
    for (const auto& item : items) {
        split_key_item(item, tokens);
    }
    if (tokens.empty()) return "";

    if (tokens.size() >= 2) {
        bool has_non_shift_mod = false;
        bool has_shift = false;
        for (size_t i = 0; i + 1 < tokens.size(); ++i) {
            const std::string m = to_lower_ascii(tokens[i]);
            if (m == "shift" || m == "shift_l" || m == "shift_r") {
                has_shift = true;
            } else if (is_modifier_token(m)) {
                has_non_shift_mod = true;
            }
        }
        std::string& last = tokens.back();
        if (has_non_shift_mod && !has_shift && last.size() == 1 &&
            std::isupper(static_cast<unsigned char>(last[0]))) {
            last[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(last[0])));
        }
    }

    std::string joined;
    for (size_t i = 0; i < tokens.size(); ++i) {
        if (i > 0) joined += '+';
        joined += tokens[i];
    }
    return joined;
}

std::string sanitize_spoken_text(const std::string& raw) {
    if (raw.empty()) return "";
    std::string s = raw;

    // Cut off any leaked model XML / tool-call / thinking markup immediately
    static const char* kCutMarkers[] = {
        "<tool_call", "</tool_call", "<function=", "</function",
        "<parameter=", "</parameter", "<think>", "</think>", "```"
    };
    size_t cut_pos = std::string::npos;
    for (const char* marker : kCutMarkers) {
        size_t pos = s.find(marker);
        if (pos != std::string::npos && (cut_pos == std::string::npos || pos < cut_pos)) {
            cut_pos = pos;
        }
    }
    if (cut_pos != std::string::npos) {
        s = s.substr(0, cut_pos);
    }

    // Strip any stray <...> tags and collapse whitespace
    std::string cleaned;
    cleaned.reserve(s.size());
    bool in_tag = false;
    bool prev_space = true;
    for (unsigned char c : s) {
        if (c == '<') {
            in_tag = true;
            continue;
        }
        if (c == '>') {
            in_tag = false;
            continue;
        }
        if (in_tag) continue;
        if (std::isspace(c)) {
            if (!prev_space) {
                cleaned.push_back(' ');
                prev_space = true;
            }
        } else {
            cleaned.push_back(static_cast<char>(c));
            prev_space = false;
        }
    }
    cleaned = trim_whitespace(cleaned);
    if (cleaned.empty()) return "";

    // Deduplicate verbatim repeated sentences (e.g. "Done. Done.")
    std::vector<std::string> sentences;
    std::string cur;
    for (size_t i = 0; i < cleaned.size(); ++i) {
        cur.push_back(cleaned[i]);
        if ((cleaned[i] == '.' || cleaned[i] == '!' || cleaned[i] == '?') &&
            (i + 1 == cleaned.size() || std::isspace(static_cast<unsigned char>(cleaned[i + 1])))) {
            std::string trimmed_sent = trim_whitespace(cur);
            if (!trimmed_sent.empty()) {
                bool dup = false;
                const std::string norm_s = strip_punctuation(trimmed_sent);
                for (const auto& prev : sentences) {
                    if (strip_punctuation(prev) == norm_s) {
                        dup = true;
                        break;
                    }
                }
                if (!dup) sentences.push_back(std::move(trimmed_sent));
            }
            cur.clear();
        }
    }
    std::string tail = trim_whitespace(cur);
    if (!tail.empty()) {
        const std::string norm_t = strip_punctuation(tail);
        bool dup = false;
        for (const auto& prev : sentences) {
            if (strip_punctuation(prev) == norm_t) {
                dup = true;
                break;
            }
        }
        if (!dup) sentences.push_back(std::move(tail));
    }

    std::string out;
    for (const auto& sent : sentences) {
        if (!out.empty() && out.size() + 1 + sent.size() > 260) break;
        if (!out.empty()) out += ' ';
        out += sent;
    }
    if (out.size() > 260) {
        size_t sp = out.rfind(' ', 260);
        out = out.substr(0, sp != std::string::npos ? sp : 260);
    }
    return trim_whitespace(out);
}

json launch_desktop_app(const std::string& app_name, const std::string& url, bool new_window) {
    std::string q = to_lower_ascii(trim_whitespace(app_name));
    std::string clean_url = trim_whitespace(url);

    // If the model passed a URL/domain in app_name (e.g. app_name="twitter.com"),
    // promote it to clean_url so it opens directly in the default browser.
    if (clean_url.empty() && !q.empty() && q.find(' ') == std::string::npos) {
        const bool has_scheme = (q.rfind("http://", 0) == 0 || q.rfind("https://", 0) == 0);
        const bool has_tld4 = q.size() >= 4 &&
            (q.rfind(".com") == q.size() - 4 || q.rfind(".org") == q.size() - 4 ||
             q.rfind(".net") == q.size() - 4 || q.rfind(".dev") == q.size() - 4 ||
             q.rfind(".edu") == q.size() - 4 || q.rfind(".gov") == q.size() - 4);
        const bool has_tld3 = q.size() >= 3 &&
            (q.rfind(".io") == q.size() - 3 || q.rfind(".ai") == q.size() - 3 ||
             q.rfind(".jp") == q.size() - 3 || q.rfind(".co") == q.size() - 3);
        const bool looks_like_domain = (q.rfind("www.", 0) == 0) ||
            (q.find('.') != std::string::npos && (has_tld4 || has_tld3));
        if (has_scheme) {
            clean_url = trim_whitespace(app_name);
            q.clear();
        } else if (looks_like_domain) {
            clean_url = "https://" + trim_whitespace(app_name);
            q.clear();
        }
    }

    const std::string lower_url = to_lower_ascii(clean_url);

    // Internal browser schemes cannot be opened via external XDG / CLI launchers
    if (lower_url.rfind("chrome://", 0) == 0 ||
        lower_url.rfind("edge://", 0) == 0 ||
        lower_url.rfind("brave://", 0) == 0 ||
        lower_url.rfind("about:", 0) == 0) {
        return {
            {"ok", false},
            {"error", "Internal browser URLs (" + clean_url + ") cannot be opened via launch_app. "
                      "Focus the browser and use press_key (e.g. 'ctrl+h' for history, 'ctrl+j' for downloads, "
                      "'ctrl+t' for new tab) or press_key('ctrl+l') then type_text."}
        };
    }

    // Direct URL launch if no specific app was requested
    if (q.empty() && !clean_url.empty()) {
        GError* err = nullptr;
        gboolean ok = g_app_info_launch_default_for_uri(clean_url.c_str(), nullptr, &err);
        if (ok) {
            return {{"ok", true}, {"launched", clean_url}};
        }
        std::string msg = err ? err->message : "Failed to launch URL";
        if (err) g_error_free(err);
        return {{"ok", false}, {"error", msg}};
    }

    // Fast path for browsers requesting a fresh window (e.g. Chrome/Firefox)
    if (new_window && (q.find("chrome") != std::string::npos || q.find("chromium") != std::string::npos ||
                       q.find("firefox") != std::string::npos || q.find("brave") != std::string::npos)) {
        std::vector<const char*> candidates;
        if (q.find("firefox") != std::string::npos) {
            candidates = {"firefox"};
        } else if (q.find("brave") != std::string::npos) {
            candidates = {"brave-browser", "brave"};
        } else if (q.find("chromium") != std::string::npos) {
            candidates = {"chromium-browser", "chromium"};
        } else {
            candidates = {"google-chrome", "google-chrome-stable", "chromium-browser", "chromium"};
        }
        for (const char* bin : candidates) {
            gchar* path = g_find_program_in_path(bin);
            if (!path) continue;
            std::vector<const char*> argv = {path, "--new-window"};
            if (!clean_url.empty()) argv.push_back(clean_url.c_str());
            argv.push_back(nullptr);
            GError* err = nullptr;
            gboolean ok = g_spawn_async(
                nullptr,
                const_cast<gchar**>(argv.data()),
                nullptr,
                static_cast<GSpawnFlags>(G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL),
                nullptr, nullptr, nullptr, &err);
            g_free(path);
            if (ok) {
                return {{"ok", true}, {"launched", std::string(bin) + " --new-window"}};
            }
            if (err) g_error_free(err);
        }
    }

    // Search installed .desktop applications via GIO
    GList* all_apps = g_app_info_get_all();
    GAppInfo* best = nullptr;
    int best_score = 0;

    for (GList* l = all_apps; l != nullptr; l = l->next) {
        GAppInfo* info = G_APP_INFO(l->data);
        if (!g_app_info_should_show(info)) continue;
        const char* name_c = g_app_info_get_name(info);
        const char* id_c = g_app_info_get_id(info);
        const char* exec_c = g_app_info_get_executable(info);
        std::string name = to_lower_ascii(name_c ? name_c : "");
        std::string id = to_lower_ascii(id_c ? id_c : "");
        std::string exec = to_lower_ascii(exec_c ? exec_c : "");

        int score = 0;
        if (name == q || exec == q || id == q || id == q + ".desktop") score = 100;
        else if (!q.empty() && name.find(q) != std::string::npos) score = 70;
        else if (!q.empty() && exec.find(q) != std::string::npos) score = 60;
        else if (!q.empty() && id.find(q) != std::string::npos) score = 50;

        if (score > best_score) {
            best_score = score;
            best = info;
        }
    }

    json res;
    if (best) {
        GError* err = nullptr;
        gboolean ok = FALSE;
        const std::string launched_name = g_app_info_get_name(best) ? g_app_info_get_name(best) : app_name;
        if (!clean_url.empty()) {
            GList* uris = g_list_append(nullptr, const_cast<char*>(clean_url.c_str()));
            ok = g_app_info_launch_uris(best, uris, nullptr, &err);
            g_list_free(uris);
        } else {
            ok = g_app_info_launch(best, nullptr, nullptr, &err);
        }
        if (ok) {
            res = {{"ok", true}, {"launched", launched_name}};
        } else {
            res = {{"ok", false}, {"error", err ? err->message : "Launch failed"}};
            if (err) g_error_free(err);
        }
    } else {
        res = {{"ok", false}, {"error", "No installed desktop app matching: " + app_name}};
    }

    g_list_free_full(all_apps, g_object_unref);
    return res;
}

std::string url_encode(const std::string& value) {
    std::ostringstream escaped;
    escaped << std::hex << std::uppercase;
    for (unsigned char c : value) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            escaped << c;
        } else if (c == ' ') {
            escaped << '+';
        } else {
            escaped << '%' << (c < 16 ? "0" : "") << static_cast<int>(c);
        }
    }
    return escaped.str();
}

json open_local_path(const std::string& raw_path) {
    std::string p = trim_whitespace(raw_path);
    if (p.empty()) return {{"ok", false}, {"error", "Empty path"}};
    if (p[0] == '~') {
        const char* home = std::getenv("HOME");
        if (home) p = std::string(home) + p.substr(1);
    }
    gchar* uri = g_filename_to_uri(p.c_str(), nullptr, nullptr);
    if (!uri) {
        return {{"ok", false}, {"error", "Invalid path: " + p}};
    }
    GError* err = nullptr;
    gboolean ok = g_app_info_launch_default_for_uri(uri, nullptr, &err);
    g_free(uri);
    if (ok) {
        return {{"ok", true}, {"opened", p}};
    }
    std::string msg = err ? err->message : "Failed to open path";
    if (err) g_error_free(err);
    return {{"ok", false}, {"error", msg}};
}

json run_system_control(const std::string& action, int percent_step) {
    const std::string act = to_lower_ascii(trim_whitespace(action));
    int step = std::max(1, std::min(50, percent_step > 0 ? percent_step : 10));
    std::vector<std::string> argv;

    if (act == "volume_up") {
        argv = {"wpctl", "set-volume", "-l", "1.5", "@DEFAULT_AUDIO_SINK@", std::to_string(step) + "%+"};
    } else if (act == "volume_down") {
        argv = {"wpctl", "set-volume", "@DEFAULT_AUDIO_SINK@", std::to_string(step) + "%-"};
    } else if (act == "mute_toggle" || act == "mute") {
        argv = {"wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", "toggle"};
    } else if (act == "set_volume") {
        int vol = std::max(0, std::min(150, percent_step));
        argv = {"wpctl", "set-volume", "@DEFAULT_AUDIO_SINK@", std::to_string(vol) + "%"};
    } else if (act == "get_volume") {
        argv = {"wpctl", "get-volume", "@DEFAULT_AUDIO_SINK@"};
    } else {
        return {{"ok", false}, {"error", "Unknown system_control action: " + action}};
    }

    std::vector<gchar*> c_argv;
    for (auto& s : argv) c_argv.push_back(const_cast<gchar*>(s.c_str()));
    c_argv.push_back(nullptr);

    gchar* out = nullptr;
    gchar* err_out = nullptr;
    gint exit_status = 0;
    GError* gerr = nullptr;
    gboolean ok = g_spawn_sync(
        nullptr, c_argv.data(), nullptr, G_SPAWN_SEARCH_PATH,
        nullptr, nullptr, &out, &err_out, &exit_status, &gerr);
    std::string stdout_str = out ? trim_whitespace(out) : "";
    std::string stderr_str = err_out ? trim_whitespace(err_out) : "";
    g_free(out);
    g_free(err_out);
    if (!ok) {
        std::string msg = gerr ? gerr->message : "Command failed";
        if (gerr) g_error_free(gerr);
        return {{"ok", false}, {"error", msg}};
    }
    return {{"ok", exit_status == 0}, {"output", stdout_str}, {"stderr", stderr_str}};
}

json run_shell_command_captured(const std::string& command) {
    const std::string cmd = trim_whitespace(command);
    if (cmd.empty()) return {{"ok", false}, {"error", "Empty command"}};

    // Run under timeout 15s so a hanging command can never wedge the agent.
    std::vector<std::string> argv = {"timeout", "15s", "bash", "-lc", cmd};
    std::vector<gchar*> c_argv;
    for (auto& s : argv) c_argv.push_back(const_cast<gchar*>(s.c_str()));
    c_argv.push_back(nullptr);

    gchar* out = nullptr;
    gchar* err_out = nullptr;
    gint exit_status = 0;
    GError* gerr = nullptr;
    gboolean ok = g_spawn_sync(
        nullptr, c_argv.data(), nullptr, G_SPAWN_SEARCH_PATH,
        nullptr, nullptr, &out, &err_out, &exit_status, &gerr);

    std::string stdout_str = out ? std::string(out) : "";
    std::string stderr_str = err_out ? std::string(err_out) : "";
    g_free(out);
    g_free(err_out);

    constexpr size_t kMaxOut = 2048;
    if (stdout_str.size() > kMaxOut) stdout_str = stdout_str.substr(0, kMaxOut) + "\n...[truncated]";
    if (stderr_str.size() > kMaxOut) stderr_str = stderr_str.substr(0, kMaxOut) + "\n...[truncated]";

    if (!ok) {
        std::string msg = gerr ? gerr->message : "Failed to spawn shell";
        if (gerr) g_error_free(gerr);
        return {{"ok", false}, {"error", msg}};
    }
    int code = WIFEXITED(exit_status) ? WEXITSTATUS(exit_status) : -1;
    return {{"ok", code == 0}, {"exit_code", code}, {"stdout", stdout_str}, {"stderr", stderr_str}};
}

} // namespace

std::string agent_state_to_string(AgentState state) {
    switch (state) {
        case AgentState::IDLE:       return "idle";
        case AgentState::LISTENING:  return "listening";
        case AgentState::OBSERVING:  return "observing";
        case AgentState::PLANNING:   return "planning";
        case AgentState::CONFIRMING: return "confirming";
        case AgentState::ACTING:     return "acting";
        case AgentState::PAUSED:     return "paused";
        case AgentState::BARGE_IN:   return "barge_in";
        case AgentState::STOPPING:   return "stopping";
    }
    return "idle";
}

ComputerUseAgent::ComputerUseAgent() = default;

ComputerUseAgent::~ComputerUseAgent() {
    cancel("Daemon shutting down");
    {
        std::lock_guard<std::mutex> lock(worker_mutex_);
        if (worker_thread_.joinable()) {
            worker_thread_.join();
        }
    }
    stop_vad_monitor();
    if (dbus_conn_ && bridge_sub_id_ > 0) {
        g_dbus_connection_signal_unsubscribe(dbus_conn_, bridge_sub_id_);
        bridge_sub_id_ = 0;
    }
    if (dbus_conn_ && owns_dbus_ref_) {
        g_object_unref(dbus_conn_);
        dbus_conn_ = nullptr;
    }
}

void ComputerUseAgent::set_callbacks(AgentCallbacks callbacks) {
    callbacks_ = std::move(callbacks);
}

void ComputerUseAgent::attach_dbus(GDBusConnection* connection) {
    if (dbus_conn_ == connection) return;

    if (dbus_conn_ && bridge_sub_id_ > 0) {
        g_dbus_connection_signal_unsubscribe(dbus_conn_, bridge_sub_id_);
        bridge_sub_id_ = 0;
    }
    if (dbus_conn_ && owns_dbus_ref_) {
        g_object_unref(dbus_conn_);
    }

    dbus_conn_ = connection;
    owns_dbus_ref_ = false;
    if (dbus_conn_) {
        g_object_ref(dbus_conn_);
        owns_dbus_ref_ = true;
        bridge_sub_id_ = g_dbus_connection_signal_subscribe(
            dbus_conn_,
            nullptr,  // sender=null so extension reloads still match
            BRIDGE_INTERFACE,
            nullptr,
            BRIDGE_OBJECT_PATH,
            nullptr,
            G_DBUS_SIGNAL_FLAGS_NONE,
            &ComputerUseAgent::on_bridge_signal,
            this,
            nullptr
        );
    }
}

void ComputerUseAgent::on_bridge_signal(
    GDBusConnection* /*connection*/,
    const gchar* /*sender_name*/,
    const gchar* /*object_path*/,
    const gchar* /*interface_name*/,
    const gchar* signal_name,
    GVariant* parameters,
    gpointer user_data
) {
    auto* self = static_cast<ComputerUseAgent*>(user_data);
    if (!self || !signal_name) return;

    if (g_strcmp0(signal_name, "UserTakeover") == 0) {
        const gchar* reason = nullptr;
        g_variant_get(parameters, "(&s)", &reason);
        self->handle_user_takeover(reason ? reason : "user");
    } else if (g_strcmp0(signal_name, "ConfirmResponse") == 0) {
        const gchar* id = nullptr;
        gboolean allowed = FALSE;
        g_variant_get(parameters, "(&sb)", &id, &allowed);
        if (id) {
            self->approve_action(id, allowed == TRUE);
        }
    } else if (g_strcmp0(signal_name, "AgentControl") == 0) {
        const gchar* cmd = nullptr;
        g_variant_get(parameters, "(&s)", &cmd);
        if (cmd) {
            self->handle_agent_control(cmd);
        }
    }
}

void ComputerUseAgent::handle_user_takeover(const std::string& reason) {
    if (!is_active()) return;
    std::cout << "[computer_use] User takeover (" << reason << ")" << std::endl;
    takeover_triggered_.store(true, std::memory_order_release);
    tts_client_.stop_playback();

    if (reason == "double_escape" || reason == "hotkey" || reason == "stop_button") {
        cancel("Stopped by user (" + reason + ")");
    } else if (live_session_.load(std::memory_order_relaxed)) {
        // Mark window focus uncertain for window-scoped reactions if live context isn't available
        {
            std::lock_guard<std::mutex> lock(reaction_mutex_);
            reaction_tree_.mark_window_changed(now_monotonic_ms());
        }
        // In live Guide (Yudo) mode, taking over with the mouse cancels the active task
        // and smoothly returns to hands-free Listening standby.
        if (!in_standby_.load(std::memory_order_relaxed)) {
            cancel_current_task("You took control — listening for your next cue");
        }
    } else {
        // One-shot run: immediate handoff -> pause & abort in-flight VLM/action!
        vlm_cancel_flag_.store(true, std::memory_order_release);
        abort_shell_action();
        pause("You took control (" + reason + ") — click Resume or speak to continue");
    }
}

void ComputerUseAgent::handle_agent_control(const std::string& command) {
    if (command == "pause") {
        pause("Paused");
    } else if (command == "resume") {
        resume();
    } else if (command == "stop") {
        cancel("Stopped by user");
    } else if (command == "speak") {
        tts_client_.stop_playback();
        if (callbacks_.on_manual_speak_requested) {
            callbacks_.on_manual_speak_requested();
        }
    }
}

bool ComputerUseAgent::is_active() const {
    return state_.load(std::memory_order_relaxed) != AgentState::IDLE;
}

bool ComputerUseAgent::start(const std::string& instruction, const Config& config, std::string* error) {
    std::string trimmed = trim_whitespace(instruction);
    if (trimmed.empty()) {
        if (error) *error = "Empty instruction.";
        return false;
    }
    return start_internal(trimmed, false, config, error);
}

bool ComputerUseAgent::start_live_session(const Config& config, std::string* error) {
    return start_internal("", true, config, error);
}

bool ComputerUseAgent::start_internal(
    const std::string& initial_instruction,
    bool live_session,
    const Config& config,
    std::string* error
) {
    // Cancel any existing run and join its thread cleanly.
    if (is_active()) {
        cancel("Superseded by new session");
    }
    {
        std::lock_guard<std::mutex> lock(worker_mutex_);
        if (worker_thread_.joinable()) {
            worker_thread_.join();
        }
    }

    if (!dbus_conn_) {
        GError* gerr = nullptr;
        GDBusConnection* conn = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &gerr);
        if (gerr) {
            if (error) *error = std::string("D-Bus unavailable: ") + gerr->message;
            g_error_free(gerr);
            return false;
        }
        attach_dbus(conn);
        g_object_unref(conn);
    }

    config_ = config;

    OpenAIConfig vlm_cfg;
    vlm_cfg.base_url = config_.computer_use.base_url;
    vlm_cfg.api_key = config_.computer_use.api_key;
    vlm_cfg.model = config_.computer_use.model;
    vlm_cfg.temperature = config_.computer_use.temperature;
    vlm_cfg.max_tokens = config_.computer_use.max_tokens;
    vlm_cfg.timeout_seconds = config_.computer_use.timeout_seconds;
    vlm_client_.configure(vlm_cfg);
    tts_client_.configure(config_.computer_use.tts);

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        pending_steers_.clear();
        stop_reason_.clear();
        current_goal_ = live_session ? "" : initial_instruction;
        current_step_ = 0;
    }
    {
        std::lock_guard<std::mutex> lock(reaction_mutex_);
        reaction_tree_.clear();
        pending_reaction_log_.clear();
        observed_window_sig_.clear();
        last_refreshed_window_sig_.clear();
        window_stable_ticks_ = 0;
    }
    reactions_armed_.store(false, std::memory_order_release);
    in_standby_.store(false, std::memory_order_release);
    live_session_.store(live_session, std::memory_order_release);
    stop_requested_.store(false, std::memory_order_release);
    task_abort_requested_.store(false, std::memory_order_release);
    paused_.store(false, std::memory_order_release);
    vlm_cancel_flag_.store(false, std::memory_order_release);
    barge_in_active_.store(false, std::memory_order_release);
    takeover_triggered_.store(false, std::memory_order_release);

    if (live_session) {
        set_state(AgentState::LISTENING, "", true);
    } else {
        set_state(AgentState::OBSERVING, "Starting: " + initial_instruction, true);
    }

    std::lock_guard<std::mutex> lock(worker_mutex_);
    worker_thread_ = std::thread(&ComputerUseAgent::run_loop, this, initial_instruction, live_session);
    return true;
}

bool ComputerUseAgent::steer(const std::string& instruction) {
    std::string trimmed = trim_whitespace(instruction);
    if (trimmed.empty() || !is_active()) {
        return false;
    }

    std::cout << "[computer_use] Steering instruction: " << trimmed << std::endl;
    tts_client_.stop_playback();
    vlm_cancel_flag_.store(true, std::memory_order_release);

    // Fast-path Reaction Tree: when standing by in live listening mode, execute matching
    // voice reflexes immediately (<10ms) with ZERO LLM round-trip!
    if (config_.computer_use.reactions_enabled &&
        in_standby_.load(std::memory_order_acquire) &&
        reactions_armed_.load(std::memory_order_relaxed)) {
        if (try_execute_reaction(trimmed)) {
            barge_in_active_.store(false, std::memory_order_release);
            vlm_cancel_flag_.store(false, std::memory_order_release);
            control_cv_.notify_all();
            return true;
        }
    }

    abort_shell_action();

    // If waiting for confirmation, let natural language answer it directly.
    if (state_.load(std::memory_order_relaxed) == AgentState::CONFIRMING) {
        const std::string norm = strip_punctuation(trimmed);
        if (norm == "yes" || norm == "allow" || norm == "approve" || norm == "confirm" ||
            norm == "go ahead" || norm == "proceed" || norm == "ok" || norm == "okay" || norm == "do it") {
            std::string cid;
            {
                std::lock_guard<std::mutex> lock(confirm_mutex_);
                cid = pending_confirm_id_;
            }
            if (!cid.empty()) {
                approve_action(cid, true);
                return true;
            }
        } else if (norm == "no" || norm == "deny" || norm == "reject" || norm == "dont" || norm == "do not") {
            std::string cid;
            {
                std::lock_guard<std::mutex> lock(confirm_mutex_);
                cid = pending_confirm_id_;
            }
            if (!cid.empty()) {
                approve_action(cid, false);
                return true;
            }
        }
    }

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        pending_steers_.push_back(trimmed);
        current_goal_ = trimmed;
    }
    paused_.store(false, std::memory_order_release);
    barge_in_active_.store(false, std::memory_order_release);
    control_cv_.notify_all();
    return true;
}

void ComputerUseAgent::pause(const std::string& reason) {
    if (!is_active()) return;
    paused_.store(true, std::memory_order_release);
    vlm_cancel_flag_.store(true, std::memory_order_release);
    tts_client_.stop_playback();
    set_state(AgentState::PAUSED, reason, true);
    control_cv_.notify_all();
}

void ComputerUseAgent::resume() {
    if (!is_active()) return;
    paused_.store(false, std::memory_order_release);
    vlm_cancel_flag_.store(false, std::memory_order_release);
    takeover_triggered_.store(false, std::memory_order_release);
    set_state(AgentState::OBSERVING, "Resuming…", true);
    control_cv_.notify_all();
}

void ComputerUseAgent::cancel(const std::string& reason) {
    stop_requested_.store(true, std::memory_order_release);
    task_abort_requested_.store(true, std::memory_order_release);
    vlm_cancel_flag_.store(true, std::memory_order_release);
    paused_.store(false, std::memory_order_release);
    barge_in_active_.store(false, std::memory_order_release);
    tts_client_.stop_playback();
    abort_shell_action();

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (stop_reason_.empty()) stop_reason_ = reason;
    }
    {
        std::lock_guard<std::mutex> lock(confirm_mutex_);
        confirm_answered_ = true;
        confirm_allowed_ = false;
    }
    confirm_cv_.notify_all();
    control_cv_.notify_all();
}

void ComputerUseAgent::cancel_current_task(const std::string& reason) {
    if (!is_active()) return;
    task_abort_requested_.store(true, std::memory_order_release);
    vlm_cancel_flag_.store(true, std::memory_order_release);
    paused_.store(false, std::memory_order_release);
    barge_in_active_.store(false, std::memory_order_release);
    tts_client_.stop_playback();
    abort_shell_action();
    {
        std::lock_guard<std::mutex> lock(confirm_mutex_);
        confirm_answered_ = true;
        confirm_allowed_ = false;
    }
    confirm_cv_.notify_all();
    set_state(AgentState::LISTENING, reason, true);
    control_cv_.notify_all();
}

void ComputerUseAgent::approve_action(const std::string& confirm_id, bool allowed) {
    {
        std::lock_guard<std::mutex> lock(confirm_mutex_);
        if (!pending_confirm_id_.empty() && confirm_id != pending_confirm_id_) {
            return;
        }
        confirm_answered_ = true;
        confirm_allowed_ = allowed;
    }
    hide_overlay_confirmation();
    confirm_cv_.notify_all();
}

void ComputerUseAgent::set_state(AgentState new_state, const std::string& detail, bool push_overlay) {
    state_.store(new_state, std::memory_order_release);
    const std::string state_str = agent_state_to_string(new_state);

    std::string goal;
    int step = 0;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        goal = current_goal_;
        step = current_step_;
    }

    json detail_obj = {
        {"state", state_str},
        {"step", step},
        {"max_steps", config_.computer_use.max_steps},
        {"goal", goal},
        {"detail", detail},
        {"vad_armed", vad_running_.load(std::memory_order_relaxed)}
    };

    if (push_overlay) {
        set_overlay_state(state_str, detail);
    }
    if (callbacks_.on_state_changed) {
        callbacks_.on_state_changed(state_str, detail_obj.dump());
    }
}

// --- ShellBridge RPC Helpers ---

bool ComputerUseAgent::ping_shell_bridge() {
    if (!dbus_conn_) return false;
    GError* err = nullptr;
    GVariant* res = g_dbus_connection_call_sync(
        dbus_conn_, BRIDGE_BUS_NAME, BRIDGE_OBJECT_PATH, BRIDGE_INTERFACE,
        "Ping", nullptr, G_VARIANT_TYPE("(b)"),
        G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, &err);
    if (err) {
        g_error_free(err);
        return false;
    }
    gboolean alive = FALSE;
    g_variant_get(res, "(b)", &alive);
    g_variant_unref(res);
    return alive == TRUE;
}

ScreenFrameMeta ComputerUseAgent::get_desktop_context() {
    ScreenFrameMeta meta;
    if (!dbus_conn_) {
        meta.error = "D-Bus not connected";
        return meta;
    }
    GError* err = nullptr;
    GVariant* res = g_dbus_connection_call_sync(
        dbus_conn_, BRIDGE_BUS_NAME, BRIDGE_OBJECT_PATH, BRIDGE_INTERFACE,
        "GetDesktopContext",
        nullptr,
        G_VARIANT_TYPE("(s)"),
        G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, &err);
    if (err) {
        // Graceful fallback when running against an older ShellBridge session (pre-relogin):
        // keep monitor/cursor geometry only — NEVER copy stale active_window_title!
        g_error_free(err);
        meta.ok = true;
        meta.context_live = false;
        if (last_frame_meta_.monitor_w > 0) {
            meta.monitor_index = last_frame_meta_.monitor_index;
            meta.monitor_x = last_frame_meta_.monitor_x;
            meta.monitor_y = last_frame_meta_.monitor_y;
            meta.monitor_w = last_frame_meta_.monitor_w;
            meta.monitor_h = last_frame_meta_.monitor_h;
            meta.cursor_x = last_frame_meta_.cursor_x;
            meta.cursor_y = last_frame_meta_.cursor_y;
        }
        return meta;
    }
    const gchar* json_str = nullptr;
    g_variant_get(res, "(&s)", &json_str);
    std::string payload = json_str ? json_str : "";
    g_variant_unref(res);

    try {
        json j = json::parse(payload);
        meta.ok = j.value("ok", true);
        meta.context_live = true;
        meta.monitor_index = j.value("monitor_index", 0);
        meta.monitor_x = j.value("monitor_x", 0);
        meta.monitor_y = j.value("monitor_y", 0);
        meta.monitor_w = j.value("monitor_w", 0);
        meta.monitor_h = j.value("monitor_h", 0);
        meta.cursor_x = j.value("cursor_x", 0);
        meta.cursor_y = j.value("cursor_y", 0);
        meta.active_window_title = j.value("active_window_title", "");
        meta.active_window_class = j.value("active_window_class", "");
        if (j.contains("open_windows") && j["open_windows"].is_array()) {
            for (const auto& w : j["open_windows"]) {
                if (!w.is_object()) continue;
                std::string t = w.value("title", "");
                std::string c = w.value("wm_class", "");
                bool foc = w.value("focused", false);
                if (t.size() > 56) t = t.substr(0, 56) + "...";
                std::string entry = "\"" + t + "\"";
                if (!c.empty()) entry += " (" + c + ")";
                if (foc) entry += " [FOCUSED]";
                meta.open_windows.push_back(std::move(entry));
            }
        }
    } catch (const json::exception& e) {
        meta.ok = false;
        meta.error = std::string("Invalid GetDesktopContext JSON: ") + e.what();
    }
    return meta;
}

ScreenFrameMeta ComputerUseAgent::capture_screen(int max_dim_override) {
    ScreenFrameMeta meta;
    if (!dbus_conn_) {
        meta.error = "D-Bus not connected";
        return meta;
    }
    const int target_dim = max_dim_override > 0 ? max_dim_override : config_.computer_use.image_max_dim;
    GError* err = nullptr;
    GVariant* res = g_dbus_connection_call_sync(
        dbus_conn_, BRIDGE_BUS_NAME, BRIDGE_OBJECT_PATH, BRIDGE_INTERFACE,
        "CaptureScreen",
        g_variant_new("(ii)", target_dim, config_.computer_use.jpeg_quality),
        G_VARIANT_TYPE("(s)"),
        G_DBUS_CALL_FLAGS_NONE, 10000, nullptr, &err);
    if (err) {
        meta.error = std::string("ShellBridge.CaptureScreen failed: ") + err->message;
        g_error_free(err);
        return meta;
    }
    const gchar* json_str = nullptr;
    g_variant_get(res, "(&s)", &json_str);
    std::string payload = json_str ? json_str : "";
    g_variant_unref(res);

    try {
        json j = json::parse(payload);
        meta.ok = j.value("ok", false);
        meta.error = j.value("error", "");
        meta.path = j.value("path", "");
        meta.width = j.value("width", 0);
        meta.height = j.value("height", 0);
        meta.monitor_index = j.value("monitor_index", 0);
        meta.monitor_x = j.value("monitor_x", 0);
        meta.monitor_y = j.value("monitor_y", 0);
        meta.monitor_w = j.value("monitor_w", 0);
        meta.monitor_h = j.value("monitor_h", 0);
        meta.scale = j.value("scale", 1.0);
        meta.cursor_x = j.value("cursor_x", 0);
        meta.cursor_y = j.value("cursor_y", 0);
        meta.active_window_title = j.value("active_window_title", "");
        meta.active_window_class = j.value("active_window_class", "");
        meta.context_live = true;
    } catch (const json::exception& e) {
        meta.ok = false;
        meta.error = std::string("Invalid CaptureScreen JSON: ") + e.what();
    }
    return meta;
}

std::string ComputerUseAgent::perform_shell_action(const std::string& action_json) {
    if (!dbus_conn_) {
        return R"({"ok":false,"error":"D-Bus not connected"})";
    }
    GError* err = nullptr;
    GVariant* res = g_dbus_connection_call_sync(
        dbus_conn_, BRIDGE_BUS_NAME, BRIDGE_OBJECT_PATH, BRIDGE_INTERFACE,
        "PerformAction",
        g_variant_new("(s)", action_json.c_str()),
        G_VARIANT_TYPE("(s)"),
        G_DBUS_CALL_FLAGS_NONE, 20000, nullptr, &err);
    if (err) {
        json out = {{"ok", false}, {"error", std::string("PerformAction D-Bus error: ") + err->message}};
        g_error_free(err);
        return out.dump();
    }
    const gchar* result_str = nullptr;
    g_variant_get(res, "(&s)", &result_str);
    std::string payload = result_str ? result_str : R"({"ok":false,"error":"empty reply"})";
    g_variant_unref(res);
    return payload;
}

void ComputerUseAgent::set_overlay_state(const std::string& state_str, const std::string& detail) {
    if (!dbus_conn_) return;
    std::string goal;
    int step = 0;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        goal = current_goal_;
        step = current_step_;
    }
    json payload = {
        {"state", state_str},
        {"step", step},
        {"max_steps", config_.computer_use.max_steps},
        {"goal", goal},
        {"detail", detail},
        {"vad_armed", vad_running_.load(std::memory_order_relaxed)}
    };
    const std::string dumped = payload.dump();
    g_dbus_connection_call(
        dbus_conn_, BRIDGE_BUS_NAME, BRIDGE_OBJECT_PATH, BRIDGE_INTERFACE,
        "SetOverlayState", g_variant_new("(s)", dumped.c_str()),
        nullptr, G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, nullptr, nullptr);
}

void ComputerUseAgent::show_overlay_confirmation(const std::string& id, const std::string& summary) {
    if (!dbus_conn_) return;
    g_dbus_connection_call(
        dbus_conn_, BRIDGE_BUS_NAME, BRIDGE_OBJECT_PATH, BRIDGE_INTERFACE,
        "ShowConfirmation", g_variant_new("(ss)", id.c_str(), summary.c_str()),
        nullptr, G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, nullptr, nullptr);
}

void ComputerUseAgent::hide_overlay_confirmation() {
    if (!dbus_conn_) return;
    g_dbus_connection_call(
        dbus_conn_, BRIDGE_BUS_NAME, BRIDGE_OBJECT_PATH, BRIDGE_INTERFACE,
        "HideConfirmation", nullptr,
        nullptr, G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, nullptr, nullptr);
}

void ComputerUseAgent::abort_shell_action() {
    if (!dbus_conn_) return;
    g_dbus_connection_call(
        dbus_conn_, BRIDGE_BUS_NAME, BRIDGE_OBJECT_PATH, BRIDGE_INTERFACE,
        "AbortActiveAction", nullptr,
        nullptr, G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, nullptr, nullptr);
}

// --- Risk Classifier ---

bool ComputerUseAgent::is_risky_action(
    const std::string& tool_name,
    const std::string& arguments_json,
    const ScreenFrameMeta& frame,
    std::string& out_summary
) {
    json args;
    try {
        args = arguments_json.empty() ? json::object() : json::parse(arguments_json);
    } catch (...) {
        return false;
    }

    const bool in_terminal = is_terminal_class(frame.active_window_class) ||
                             to_lower_ascii(frame.active_window_title).find("terminal") != std::string::npos;

    if (tool_name == "type_text") {
        const std::string text = args.value("text", "");
        const bool press_enter = args.value("press_enter", false);
        const std::string lower = to_lower_ascii(text);

        static const char* kDangerousPatterns[] = {
            "sudo ", "rm -", "rm ", "dd if=", "mkfs", "fdisk", "parted",
            "chmod ", "chown ", "shutdown", "reboot", "poweroff",
            "kill -9", "pkill", "systemctl stop", "systemctl disable",
            "| sh", "| bash", "> /dev/", "passwd"
        };
        for (const char* pat : kDangerousPatterns) {
            if (lower.find(pat) != std::string::npos) {
                out_summary = "Type sensitive command: \"" + text.substr(0, 72) + "\"";
                return true;
            }
        }
        if (in_terminal && (press_enter || text.find('\n') != std::string::npos)) {
            out_summary = "Run in terminal (" +
                          (frame.active_window_class.empty() ? "terminal" : frame.active_window_class) +
                          "): \"" + text.substr(0, 72) + "\"";
            return true;
        }
    } else if (tool_name == "press_key") {
        const std::string keys = args.contains("keys") ? normalize_key_combo(args["keys"]) : "";
        const std::string lower = to_lower_ascii(keys);
        if (lower == "alt+f4" || lower == "ctrl+alt+delete" || lower == "ctrl+alt+del" ||
            lower == "ctrl+q" || lower == "ctrl+w" || lower == "shift+delete" ||
            lower == "super+l" || lower == "ctrl+shift+q") {
            out_summary = "Press destructive shortcut: " + keys;
            return true;
        }
        if (in_terminal && (lower == "return" || lower == "enter" || lower == "kp_enter")) {
            out_summary = "Press Enter in terminal (" +
                          (frame.active_window_class.empty() ? "terminal" : frame.active_window_class) + ")";
            return true;
        }
    }

    return false;
}

// --- Hands-Free VAD Barge-In ---

void ComputerUseAgent::start_vad_monitor(bool force_enable) {
    if ((!force_enable && !config_.computer_use.vad_barge_in) || !callbacks_.transcribe_audio) {
        return;
    }
    if (vad_running_.load(std::memory_order_relaxed)) {
        return;
    }

    vad_capture_ = std::make_unique<AudioCapture>();
    vad_capture_->set_retain_buffer(false);
    AudioCaptureConfig acfg = config_.audio;
    acfg.sample_rate = WHISPER_SAMPLE_RATE;
    acfg.channels = CHANNELS;
    if (!vad_capture_->initialize(acfg)) {
        std::cerr << "[computer_use] VAD AudioCapture init failed: " << vad_capture_->get_last_error() << std::endl;
        vad_capture_.reset();
        return;
    }

    {
        std::lock_guard<std::mutex> lock(vad_mutex_);
        vad_preroll_.clear();
        vad_utterance_.clear();
        vad_in_speech_ = false;
        vad_speech_samples_ = 0;
        vad_silence_samples_ = 0;
        vad_noise_floor_ = 0.0025f;
    }

    bool ok = vad_capture_->start_recording([this](const float* samples, size_t count) {
        this->on_vad_audio(samples, count);
    });
    if (!ok) {
        std::cerr << "[computer_use] VAD AudioCapture start failed: " << vad_capture_->get_last_error() << std::endl;
        vad_capture_.reset();
        return;
    }
    vad_running_.store(true, std::memory_order_release);
    std::cout << "[computer_use] Hands-free VAD barge-in armed (threshold="
              << config_.computer_use.vad_threshold << ")" << std::endl;
}

void ComputerUseAgent::stop_vad_monitor() {
    vad_running_.store(false, std::memory_order_release);
    if (vad_capture_) {
        vad_capture_->stop_recording();
        vad_capture_.reset();
    }
    std::lock_guard<std::mutex> lock(vad_transcribe_mutex_);
    if (vad_transcribe_thread_.joinable()) {
        vad_transcribe_thread_.join();
    }
}

void ComputerUseAgent::on_vad_audio(const float* samples, size_t count) {
    if (!vad_running_.load(std::memory_order_relaxed) || count == 0) {
        return;
    }

    // Compute RMS energy of chunk
    double sum = 0.0;
    for (size_t i = 0; i < count; ++i) {
        sum += static_cast<double>(samples[i]) * static_cast<double>(samples[i]);
    }
    float rms = static_cast<float>(std::sqrt(sum / static_cast<double>(count)));

    // Adaptive noise-floor threshold; raised during TTS playback to prevent speaker echo triggers.
    const float base_thresh = std::max(0.004f, config_.computer_use.vad_threshold);

    constexpr size_t kPreRollMax = WHISPER_SAMPLE_RATE * 5 / 10;    // 500 ms pre-roll
    constexpr int kTriggerSamples = WHISPER_SAMPLE_RATE * 16 / 100; // 160 ms speech onset
    constexpr size_t kMaxUtterance = WHISPER_SAMPLE_RATE * 12;      // 12 s cap
    const int base_silence_limit = std::max(WHISPER_SAMPLE_RATE / 3,
                                            (config_.computer_use.vad_silence_ms * WHISPER_SAMPLE_RATE) / 1000);
    const int reaction_silence_limit = std::min(base_silence_limit, (350 * WHISPER_SAMPLE_RATE) / 1000);
    constexpr size_t kShortReactionMaxSamples = WHISPER_SAMPLE_RATE * 14 / 10; // <= 0.9s speech + 0.5s pre-roll

    AudioBuffer finished_utterance;
    bool newly_triggered = false;
    float active_thresh = base_thresh;

    {
        std::lock_guard<std::mutex> lock(vad_mutex_);

        const float adaptive_thresh = std::max(base_thresh, vad_noise_floor_ * 3.2f);
        active_thresh = tts_client_.is_speaking() ? (adaptive_thresh * 2.5f) : adaptive_thresh;
        const float continue_thresh = adaptive_thresh * 0.60f;

        if (!vad_in_speech_) {
            // Maintain rolling pre-roll buffer
            vad_preroll_.insert(vad_preroll_.end(), samples, samples + count);
            if (vad_preroll_.size() > kPreRollMax) {
                vad_preroll_.erase(vad_preroll_.begin(),
                                   vad_preroll_.begin() + (vad_preroll_.size() - kPreRollMax));
            }

            if (rms >= active_thresh) {
                vad_speech_samples_ += static_cast<int>(count);
                if (vad_speech_samples_ >= kTriggerSamples) {
                    vad_in_speech_ = true;
                    vad_silence_samples_ = 0;
                    vad_utterance_ = vad_preroll_;
                    newly_triggered = true;
                }
            } else {
                // Leaky decay so brief 20ms consonant dips don't discard speech onset
                vad_speech_samples_ = std::max(0, vad_speech_samples_ - static_cast<int>(count) / 2);
                // Slowly track ambient noise floor when silent
                if (!tts_client_.is_speaking() && rms < active_thresh) {
                    vad_noise_floor_ = vad_noise_floor_ * 0.96f + rms * 0.04f;
                    vad_noise_floor_ = std::max(0.0008f, std::min(0.015f, vad_noise_floor_));
                }
            }
        } else {
            vad_utterance_.insert(vad_utterance_.end(), samples, samples + count);
            if (rms >= continue_thresh) {
                vad_silence_samples_ = 0;
            } else {
                vad_silence_samples_ += static_cast<int>(count);
            }

            const bool snappy_reaction = reactions_armed_.load(std::memory_order_relaxed) &&
                                         in_standby_.load(std::memory_order_relaxed) &&
                                         vad_utterance_.size() <= kShortReactionMaxSamples;
            const int silence_limit = snappy_reaction ? reaction_silence_limit : base_silence_limit;

            if (vad_silence_samples_ >= silence_limit || vad_utterance_.size() >= kMaxUtterance) {
                finished_utterance = std::move(vad_utterance_);
                vad_utterance_.clear();
                vad_preroll_.clear();
                vad_in_speech_ = false;
                vad_speech_samples_ = 0;
                vad_silence_samples_ = 0;
            }
        }
    }

    if (newly_triggered) {
        std::cout << "[computer_use] VAD speech detected (rms=" << rms
                  << " thresh=" << active_thresh << ")" << std::endl;
        tts_client_.stop_playback();
        barge_in_active_.store(true, std::memory_order_release);
        vlm_cancel_flag_.store(true, std::memory_order_release);
        abort_shell_action();
        if (state_.load(std::memory_order_relaxed) != AgentState::CONFIRMING) {
            set_state(AgentState::BARGE_IN, "", true);
        }
    }

    if (!finished_utterance.empty()) {
        std::lock_guard<std::mutex> lock(vad_transcribe_mutex_);
        if (vad_transcribe_thread_.joinable()) {
            vad_transcribe_thread_.join();
        }
        vad_transcribe_thread_ = std::thread(
            &ComputerUseAgent::process_vad_utterance, this, std::move(finished_utterance));
    }
}

void ComputerUseAgent::process_vad_utterance(AudioBuffer audio) {
    if (stop_requested_.load(std::memory_order_relaxed) || !callbacks_.transcribe_audio) {
        barge_in_active_.store(false, std::memory_order_release);
        control_cv_.notify_all();
        return;
    }

    TranscriptionResult tr = callbacks_.transcribe_audio(audio);
    std::string text = trim_whitespace(tr.full_text);
    const std::string norm = strip_punctuation(text);

    // Filter empty / common Whisper silence artifacts
    if (!tr.success || norm.size() < 2 ||
        norm == "blank audio" || norm == "thank you" || norm == "you" || norm == "thanks for watching") {
        std::cout << "[computer_use] VAD barge-in ignored empty/artifact transcript: '" << text << "'" << std::endl;
        barge_in_active_.store(false, std::memory_order_release);
        vlm_cancel_flag_.store(false, std::memory_order_release);
        if (live_session_.load(std::memory_order_relaxed) &&
            state_.load(std::memory_order_relaxed) == AgentState::BARGE_IN) {
            set_state(AgentState::LISTENING, "", true);
        }
        control_cv_.notify_all();
        return;
    }

    std::cout << "[computer_use] VAD barge-in transcript: \"" << text << "\"" << std::endl;

    // Explicit session exit commands
    if (norm == "exit guide" || norm == "stop guide" || norm == "close guide" ||
        norm == "exit yudo" || norm == "stop yudo" || norm == "close yudo" ||
        norm == "stop listening" || norm == "goodbye" || norm == "bye") {
        cancel("Exited Guide (Yudo) by voice: \"" + text + "\"");
        return;
    }

    // Fast local stop/cancel routing
    if (norm == "stop" || norm == "cancel" || norm == "abort" || norm == "quit" ||
        norm == "stop it" || norm == "never mind" || norm == "nevermind" || norm == "halt") {
        const AgentState cur = state_.load(std::memory_order_relaxed);
        if (live_session_.load(std::memory_order_relaxed) &&
            cur != AgentState::LISTENING && cur != AgentState::BARGE_IN) {
            cancel_current_task("Stopped — listening for your next instruction");
        } else {
            cancel("Stopped by voice command: \"" + text + "\"");
        }
        return;
    }
    if (norm == "pause" || norm == "hold on" || norm == "wait a second") {
        barge_in_active_.store(false, std::memory_order_release);
        pause("Paused by voice");
        return;
    }
    if (norm == "resume" || norm == "continue" || norm == "keep going") {
        barge_in_active_.store(false, std::memory_order_release);
        resume();
        return;
    }

    steer(text);
}

// --- Prompting & Rolling Context ---

std::string ComputerUseAgent::build_system_prompt() {
    return
        "You are Sasayaku Yudo (Guide), a 100% local voice-driven desktop guide and assistant running on Linux (GNOME Wayland).\n"
        "You operate in a fast System-1 / System-2 loop:\n"
        "- On `[SYSTEM1 FAST_DECISION]` turns, NO screenshot is attached yet (only the focused window and cursor) so you can respond in milliseconds.\n"
        "- On `[SYSTEM1 FAST_VISION]` turns, a compact screenshot is attached for fast clicks, typing, or quick highlights.\n"
        "- On `[SYSTEM2 DEEP_VISION]` turns, a full-resolution screenshot is attached for complex, detailed, or teaching tasks.\n\n"
        "RULES:\n"
        "1. FAST SYSTEM-1 DECISIONS (on `[SYSTEM1 FAST_DECISION]` turns with no screenshot):\n"
        "   - ACT IMMEDIATELY without requesting a screenshot whenever pixel coordinates are NOT needed: switching windows (`focus_window`), launching apps/URLs (`launch_app`), web searches (`web_search`), opening files/folders (`open_path`), volume/mute (`system_control`), keyboard shortcuts (`press_key`), typing into an already-focused input (`type_text`), scrolling (`scroll`), or answering pure non-visual questions via `done(summary='...')`.\n"
        "   - NEVER claim the user is already on a window/app unless `Active window` explicitly shows it on THIS turn! If `Active window` is `(unknown)` or shows a different window, call `focus_window(query='...')` or `inspect_screen(mode='fast')`.\n"
        "   - Call `inspect_screen(mode='fast')` when you need to see the screen to click a UI element, read the current screen state (e.g. a game board), or draw a quick highlight.\n"
        "   - Call `inspect_screen(mode='deep')` whenever the user asks a complex, ambiguous, troubleshooting, or app/UI how-to question (e.g. 'how do I...', 'help me understand...', 'explain...'). NEVER answer app/UI how-to questions from memory without looking — call `inspect_screen(mode='deep')` first.\n"
        "   - NEVER guess pixel coordinates for `left_click`, `double_click`, `right_click`, `left_click_drag`, or `annotate` before calling `inspect_screen`.\n"
        "2. BATCH ATOMIC ACTIONS + SILENT COMPLETION:\n"
        "   - Whenever 1-3 actions already complete the user's request, emit them TOGETHER with `done` in the SAME turn so no extra screenshot turn is wasted.\n"
        "   - For quick reflex commands (like 'up', 'down', 'left', 'right', 'scroll down', 'new tab', 'switch to Chrome'), call `done(summary='')` with an EMPTY summary so you return to listening immediately and silently without unnecessary narration.\n"
        "   - Use a brief 1-sentence `done(summary='...')` only when reporting an answer, explaining an annotation, or finishing a larger multi-step task.\n"
        "   - Always set `press_enter=true` inside `type_text` when submitting a URL, search box, or single-line prompt.\n"
        "3. PREFER DIRECT TOOLS FIRST:\n"
        "   - Switch to an already-open window: `focus_window(query='2048')` or `focus_window(query='chrome')`.\n"
        "   - Open apps/URLs: `launch_app(app_name='chrome', new_window=true)`, `launch_app(app_name='settings')`, `launch_app(url='https://...')`.\n"
        "   - Web search: `web_search(query='...')`.\n"
        "   - Local files/folders: `open_path(path='~/Downloads')`.\n"
        "   - Audio volume/mute: `system_control`.\n"
        "   - Shell commands: `run_shell_command(command='...')` (never type shell commands into an existing terminal window unless explicitly asked).\n"
        "4. KEYBOARD SHORTCUTS (prefer `press_key` over hunting small icons):\n"
        "   - GNOME / Windows: `Super_L` (Activities), `alt+Tab` (switch apps), `alt+grave` (switch app windows), `Super_L+Up` (maximize), `Super_L+Left` / `Super_L+Right` (snap half-screen), `Super_L+Page_Up` / `Super_L+Page_Down` (workspace), `Escape` (close menu/dialog).\n"
        "   - Browsers (Chrome/Firefox): `ctrl+n` (new window), `ctrl+t` (new tab), `ctrl+Shift+t` (reopen tab), `ctrl+h` (history), `ctrl+j` (downloads), `ctrl+l` (address bar), `ctrl+f` (find), `ctrl+r` (reload), `ctrl+Tab` / `ctrl+Shift+Tab` (next/prev tab), `alt+Left` / `alt+Right` (back/forward), `ctrl+plus` / `ctrl+minus` / `ctrl+0` (zoom).\n"
        "   - Editing: `ctrl+a` (select all), `ctrl+c` / `ctrl+x` / `ctrl+v` (copy/cut/paste), `ctrl+z` / `ctrl+Shift+z` (undo/redo), `ctrl+s` (save), `ctrl+Shift+c` / `ctrl+Shift+v` (terminal copy/paste).\n"
        "5. COORDINATES: All (x, y) coordinates MUST be exact integer pixel coordinates within the provided screenshot image (0 <= x < width, 0 <= y < height), pointing at the center of the target UI element.\n"
        "6. INSTANT VOICE REACTION TREES & COMPOSITE MACROS (`set_reactions` / `clear_reactions`):\n"
        "   - Whenever the user enters an interactive app, game, media player, slide deck, or browsing session, proactively call `set_reactions(...)` alongside your action!\n"
        "   - Each reaction rule can execute a **composite multi-step macro** (e.g. `[left_click, wait, type_text]` or `[press_key('ctrl+l'), wait(60), type_text('{site}', press_enter=true)]`), and triggers can capture spoken parameters with `{slot}` or `{count:int}` placeholders (e.g. `'go to {site}'`, `'find {term}'`, `'tweet {message}'`, `'left {count:int} times'` with `repeat: '{count}'`).\n"
        "   - Matching utterances (and chained literal phrases like `'up, left, down'`) execute LOCALLY in <10ms with ZERO LLM latency while staying safely scoped to `window_match`.\n"
        "   - You can also nest `next_rules` inside a rule to create hierarchical reaction trees (e.g. opening a menu transitions to child reaction choices), or clear stale trees with `clear_reactions`.\n"
        "7. TEMPORARY SCREEN ANNOTATIONS & VISUAL GUIDANCE:\n"
        "   - Use `annotate` freely to draw **temporary** on-screen highlights (`box`, `circle`, `arrow`, `callout`, or freehand `path`) that fade out automatically after `duration_ms` (default 6000 ms; `0` = pinned).\n"
        "   - When asked to SHOW something ('where is...', 'show me...', 'highlight...', 'teach me...'), draw clean temporary annotations with `annotate`, explain briefly with `done(summary)`, and do NOT click unless asked.\n"
        "8. VOICE FEEDBACK & SAFETY: Keep spoken responses (`speak`, `done`, `ask_user`) brief and conversational (1-2 sentences). Never enter passwords or run destructive commands without confirmation. Call `done(summary)` as soon as the user's goal is achieved.";
}

std::string ComputerUseAgent::build_tools_json() {
    static const json tools = json::array({
        {
            {"type", "function"},
            {"function", {
                {"name", "inspect_screen"},
                {"description", "Capture the screen when you need visual coordinates or want to escalate to full-resolution deep reasoning. Use mode='fast' for quick visual clicks/highlights, or mode='deep' for complex multi-step troubleshooting, small text, or teaching."},
                {"parameters", {
                    {"type", "object"},
                    {"properties", {
                        {"mode", {{"type", "string"}, {"enum", json::array({"fast", "deep"})}, {"description", "'fast' for compact quick vision; 'deep' for full-resolution vision with deeper thinking"}}},
                        {"reason", {{"type", "string"}, {"description", "Short reason why vision or deeper thinking is needed"}}}
                    }},
                    {"required", json::array({"mode"})}
                }}
            }}
        },
        {
            {"type", "function"},
            {"function", {
                {"name", "focus_window"},
                {"description", "Switch focus directly to an already-open desktop window matching a title or app name substring (e.g. '2048', 'chrome', 'obs', 'terminal')."},
                {"parameters", {
                    {"type", "object"},
                    {"properties", {
                        {"query", {{"type", "string"}, {"description", "Substring of the target window title or app class"}}}
                    }},
                    {"required", json::array({"query"})}
                }}
            }}
        },
        {
            {"type", "function"},
            {"function", {
                {"name", "launch_app"},
                {"description", "Launch a desktop application (e.g. 'Google Chrome', 'Firefox', 'Settings', 'Files', 'Calculator') or open a URL directly without using a terminal."},
                {"parameters", {
                    {"type", "object"},
                    {"properties", {
                        {"app_name", {{"type", "string"}, {"description", "Application name (e.g. 'chrome', 'firefox', 'settings', 'files')"}}},
                        {"url", {{"type", "string"}, {"description", "Optional URL to open (e.g. 'https://github.com')"}}},
                        {"new_window", {{"type", "boolean"}, {"description", "Open a new browser window (default true for browsers)"}}}
                    }}
                }}
            }}
        },
        {
            {"type", "function"},
            {"function", {
                {"name", "web_search"},
                {"description", "Open a web search in the browser immediately in one step."},
                {"parameters", {
                    {"type", "object"},
                    {"properties", {
                        {"query", {{"type", "string"}, {"description", "Search query text"}}},
                        {"browser", {{"type", "string"}, {"description", "Optional browser name (default: system default or Chrome)"}}},
                        {"new_window", {{"type", "boolean"}, {"description", "Open in a new browser window (default false)"}}}
                    }},
                    {"required", json::array({"query"})}
                }}
            }}
        },
        {
            {"type", "function"},
            {"function", {
                {"name", "open_path"},
                {"description", "Open a local file or folder (supports ~ expansion) in GNOME Files or its default app."},
                {"parameters", {
                    {"type", "object"},
                    {"properties", {
                        {"path", {{"type", "string"}, {"description", "File or directory path (e.g. '~/Downloads')"}}}
                    }},
                    {"required", json::array({"path"})}
                }}
            }}
        },
        {
            {"type", "function"},
            {"function", {
                {"name", "system_control"},
                {"description", "Control system audio volume or mute directly via PipeWire."},
                {"parameters", {
                    {"type", "object"},
                    {"properties", {
                        {"action", {{"type", "string"}, {"enum", json::array({"volume_up", "volume_down", "mute_toggle", "set_volume", "get_volume"})}}},
                        {"percent", {{"type", "integer"}, {"description", "Volume step or target percentage (default 10)"}}}
                    }},
                    {"required", json::array({"action"})}
                }}
            }}
        },
        {
            {"type", "function"},
            {"function", {
                {"name", "run_shell_command"},
                {"description", "Run a shell command in the background and return its stdout/stderr (asks the user for confirmation first). Prefer this over typing into an open terminal."},
                {"parameters", {
                    {"type", "object"},
                    {"properties", {
                        {"command", {{"type", "string"}, {"description", "Bash command to execute"}}}
                    }},
                    {"required", json::array({"command"})}
                }}
            }}
        },
        {
            {"type", "function"},
            {"function", {
                {"name", "left_click"},
                {"description", "Left-click at exact screenshot pixel coordinates (x, y)."},
                {"parameters", {
                    {"type", "object"},
                    {"properties", {
                        {"x", {{"type", "integer"}, {"description", "X pixel coordinate in the screenshot"}}},
                        {"y", {{"type", "integer"}, {"description", "Y pixel coordinate in the screenshot"}}},
                        {"reason", {{"type", "string"}, {"description", "Short label of what you are clicking"}}}
                    }},
                    {"required", json::array({"x", "y"})}
                }}
            }}
        },
        {
            {"type", "function"},
            {"function", {
                {"name", "double_click"},
                {"description", "Double left-click at screenshot pixel coordinates (x, y)."},
                {"parameters", {
                    {"type", "object"},
                    {"properties", {
                        {"x", {{"type", "number"}}},
                        {"y", {{"type", "number"}}},
                        {"reason", {{"type", "string"}}}
                    }},
                    {"required", json::array({"x", "y"})}
                }}
            }}
        },
        {
            {"type", "function"},
            {"function", {
                {"name", "right_click"},
                {"description", "Right-click at screenshot pixel coordinates (x, y) to open a context menu."},
                {"parameters", {
                    {"type", "object"},
                    {"properties", {
                        {"x", {{"type", "number"}}},
                        {"y", {{"type", "number"}}},
                        {"reason", {{"type", "string"}}}
                    }},
                    {"required", json::array({"x", "y"})}
                }}
            }}
        },
        {
            {"type", "function"},
            {"function", {
                {"name", "mouse_move"},
                {"description", "Move mouse cursor to screenshot pixel coordinates (x, y) without clicking (e.g. to hover)."},
                {"parameters", {
                    {"type", "object"},
                    {"properties", {
                        {"x", {{"type", "number"}}},
                        {"y", {{"type", "number"}}}
                    }},
                    {"required", json::array({"x", "y"})}
                }}
            }}
        },
        {
            {"type", "function"},
            {"function", {
                {"name", "left_click_drag"},
                {"description", "Drag with the left mouse button from (from_x, from_y) to (to_x, to_y)."},
                {"parameters", {
                    {"type", "object"},
                    {"properties", {
                        {"from_x", {{"type", "number"}}},
                        {"from_y", {{"type", "number"}}},
                        {"to_x", {{"type", "number"}}},
                        {"to_y", {{"type", "number"}}},
                        {"reason", {{"type", "string"}}}
                    }},
                    {"required", json::array({"from_x", "from_y", "to_x", "to_y"})}
                }}
            }}
        },
        {
            {"type", "function"},
            {"function", {
                {"name", "scroll"},
                {"description", "Scroll the mouse wheel (at screenshot pixel coordinates x, y, or at the current cursor position if x/y are omitted)."},
                {"parameters", {
                    {"type", "object"},
                    {"properties", {
                        {"x", {{"type", "number"}}},
                        {"y", {{"type", "number"}}},
                        {"direction", {{"type", "string"}, {"enum", json::array({"up", "down", "left", "right"})}}},
                        {"amount", {{"type", "integer"}, {"description", "Number of scroll notches (default 3)"}}}
                    }},
                    {"required", json::array({"direction"})}
                }}
            }}
        },
        {
            {"type", "function"},
            {"function", {
                {"name", "type_text"},
                {"description", "Type text into the currently focused field or window."},
                {"parameters", {
                    {"type", "object"},
                    {"properties", {
                        {"text", {{"type", "string"}}},
                        {"press_enter", {{"type", "boolean"}, {"description", "Whether to press Enter after typing"}}}
                    }},
                    {"required", json::array({"text"})}
                }}
            }}
        },
        {
            {"type", "function"},
            {"function", {
                {"name", "press_key"},
                {"description", "Press a key or keyboard shortcut. Pass a single '+'-separated string (NOT a JSON array), e.g. 'ctrl+t', 'ctrl+h', 'ctrl+l', 'ctrl+Shift+t', 'alt+Tab', 'Return', 'Escape', 'Super_L'."},
                {"parameters", {
                    {"type", "object"},
                    {"properties", {
                        {"keys", {{"type", "string"}, {"description", "Single key or '+'-separated shortcut string, e.g. 'ctrl+t', 'ctrl+h', 'Return'"}}}
                    }},
                    {"required", json::array({"keys"})}
                }}
            }}
        },
        {
            {"type", "function"},
            {"function", {
                {"name", "wait"},
                {"description", "Wait briefly for an app, page, or animation to finish loading."},
                {"parameters", {
                    {"type", "object"},
                    {"properties", {
                        {"ms", {{"type", "integer"}, {"description", "Milliseconds to wait (100-5000)"}}}
                    }},
                    {"required", json::array({"ms"})}
                }}
            }}
        },
        {
            {"type", "function"},
            {"function", {
                {"name", "annotate"},
                {"description", "Draw temporary on-screen visual annotations (boxes, circles, arrows, callout badges, or freehand pen paths) that smoothly fade out automatically after duration_ms (default 6000ms; 0 = keep until cleared)."},
                {"parameters", {
                    {"type", "object"},
                    {"properties", {
                        {"items", {
                            {"type", "array"},
                            {"items", {
                                {"type", "object"},
                                {"properties", {
                                    {"type", {{"type", "string"}, {"enum", json::array({"box", "circle", "arrow", "callout", "path"})}}},
                                    {"x", {{"type", "integer"}, {"description", "X pixel coordinate"}}},
                                    {"y", {{"type", "integer"}, {"description", "Y pixel coordinate"}}},
                                    {"w", {{"type", "integer"}, {"description", "Box width in pixels (for box)"}}},
                                    {"h", {{"type", "integer"}, {"description", "Box height in pixels (for box)"}}},
                                    {"r", {{"type", "integer"}, {"description", "Circle radius in pixels (for circle)"}}},
                                    {"from_x", {{"type", "integer"}, {"description", "Arrow tail X pixel (for arrow)"}}},
                                    {"from_y", {{"type", "integer"}, {"description", "Arrow tail Y pixel (for arrow)"}}},
                                    {"points", {
                                        {"type", "array"},
                                        {"description", "Polyline [[x,y], ...] for freehand path/underline"},
                                        {"items", {{"type", "array"}, {"items", {{"type", "integer"}}}}}
                                    }},
                                    {"color", {{"type", "string"}, {"enum", json::array({"amber", "cyan", "green", "red", "purple"})}}},
                                    {"label", {{"type", "string"}}}
                                }},
                                {"required", json::array({"type"})}
                            }}
                        }},
                        {"message", {{"type", "string"}, {"description", "Concise explanation displayed in the overlay bar"}}},
                        {"duration_ms", {{"type", "integer"}, {"description", "Auto-fade duration in ms (default 6000; 0 = stay until cleared)"}}},
                        {"replace", {{"type", "boolean"}, {"description", "Replace existing annotations (default true)"}}}
                    }},
                    {"required", json::array({"items", "message"})}
                }}
            }}
        },
        {
            {"type", "function"},
            {"function", {
                {"name", "clear_annotations"},
                {"description", "Clear all Tutor annotations currently drawn on the screen."},
                {"parameters", {{"type", "object"}, {"properties", json::object()}}}
            }}
        },
        {
            {"type", "function"},
            {"function", {
                {"name", "speak"},
                {"description", "Speak a brief voice update to the user via local TTS while continuing the task."},
                {"parameters", {
                    {"type", "object"},
                    {"properties", {
                        {"text", {{"type", "string"}}}
                    }},
                    {"required", json::array({"text"})}
                }}
            }}
        },
        {
            {"type", "function"},
            {"function", {
                {"name", "ask_user"},
                {"description", "Pause and ask the user a clarifying question; waits for their spoken reply or resume."},
                {"parameters", {
                    {"type", "object"},
                    {"properties", {
                        {"question", {{"type", "string"}}}
                    }},
                    {"required", json::array({"question"})}
                }}
            }}
        },
        {
            {"type", "function"},
            {"function", {
                {"name", "set_reactions"},
                {"description", "Install or update an instant local voice-to-action Reaction Tree for the current app/game/context. Each rule can be a multi-step composite macro and capture spoken parameters via {slot} or {count:int} (e.g. 'go to {site}' -> [press_key('ctrl+l'), wait(60), type_text('{site}', press_enter=true)], or 'left {count:int} times' -> [press_key('Left', repeat='{count}')]). Fires locally in <10ms with ZERO LLM delay."},
                {"parameters", {
                    {"type", "object"},
                    {"properties", {
                        {"context_label", {{"type", "string"}, {"description", "Short label, e.g. 'Playing 2048', 'YouTube video', 'Browsing Chrome'"}}},
                        {"window_match", {{"type", "string"}, {"description", "Case-insensitive window title/class substring required to fire (e.g. '2048', 'YouTube', 'chrome'). Empty = any window."}}},
                        {"ttl_seconds", {{"type", "integer"}, {"description", "Auto-expire timeout in seconds (default 300)"}}},
                        {"replace", {{"type", "boolean"}, {"description", "Replace active tree (default true) or merge by rule id (false)"}}},
                        {"rules", {
                            {"type", "array"},
                            {"items", {
                                {"type", "object"},
                                {"properties", {
                                    {"id", {{"type", "string"}}},
                                    {"triggers", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "Spoken phrases or {slot}/{count:int} templates, e.g. ['up', 'go up'], ['go to {site}'], ['left {count:int} times']"}}},
                                    {"actions", {
                                        {"type", "array"},
                                        {"description", "Ordered composite macro of 1+ actions executed sequentially; any string field may reference '{slot}' captures"},
                                        {"items", {
                                            {"type", "object"},
                                            {"properties", {
                                                {"type", {{"type", "string"}, {"enum", json::array({"press_key", "type_text", "left_click", "double_click", "right_click", "scroll", "focus_window", "launch_app", "web_search", "open_path", "system_control", "wait"})}}},
                                                {"keys", {{"type", "string"}}},
                                                {"text", {{"type", "string"}}},
                                                {"press_enter", {{"type", "boolean"}}},
                                                {"x", {{"type", "integer"}}},
                                                {"y", {{"type", "integer"}}},
                                                {"direction", {{"type", "string"}}},
                                                {"amount", {{"type", "integer"}}},
                                                {"repeat", {{"description", "Repeat count (integer 1-20 or '{count}' capture slot)"}}},
                                                {"query", {{"type", "string"}}},
                                                {"app_name", {{"type", "string"}}},
                                                {"url", {{"type", "string"}}},
                                                {"path", {{"type", "string"}}},
                                                {"action", {{"type", "string"}}},
                                                {"percent", {{"type", "integer"}}},
                                                {"ms", {{"type", "integer"}}}
                                            }},
                                            {"required", json::array({"type"})}
                                        }}
                                    }},
                                    {"speak", {{"type", "string"}, {"description", "Optional brief spoken confirmation supporting '{slot}' (omit or '' for silent instant reflex)"}}},
                                    {"cooldown_ms", {{"type", "integer"}}},
                                    {"clear_after_match", {{"type", "boolean"}}},
                                    {"escalate_after", {{"type", "boolean"}}},
                                    {"next_rules", {{"type", "array"}, {"description", "Optional child ReactionRule branch activated after this rule matches"}}}
                                }},
                                {"required", json::array({"triggers", "actions"})}
                            }}
                        }}
                    }},
                    {"required", json::array({"context_label", "rules"})}
                }}
            }}
        },
        {
            {"type", "function"},
            {"function", {
                {"name", "clear_reactions"},
                {"description", "Clear the active instant voice Reaction Tree."},
                {"parameters", {{"type", "object"}, {"properties", json::object()}}}
            }}
        },
        {
            {"type", "function"},
            {"function", {
                {"name", "done"},
                {"description", "Mark the task complete. Pass an empty string '' for silent completion on quick single-step commands (e.g. arrow keys, scrolling), or a concise 1-sentence spoken summary."},
                {"parameters", {
                    {"type", "object"},
                    {"properties", {
                        {"summary", {{"type", "string"}, {"description", "Optional brief spoken summary ('' for silent completion)"}}}
                    }}
                }}
            }}
        }
    });
    return tools.dump();
}

std::vector<RichMessage> ComputerUseAgent::build_pruned_messages(
    const std::vector<RichMessage>& history
) const {
    const int keep_images = std::max(1, config_.computer_use.max_image_history);
    std::vector<size_t> image_msg_indices;
    for (size_t i = 0; i < history.size(); ++i) {
        for (const auto& part : history[i].parts) {
            if (part.type == ContentPart::Type::IMAGE_URL) {
                image_msg_indices.push_back(i);
                break;
            }
        }
    }

    size_t cutoff = 0;
    if (static_cast<int>(image_msg_indices.size()) > keep_images) {
        cutoff = image_msg_indices[image_msg_indices.size() - static_cast<size_t>(keep_images)];
    }

    std::vector<RichMessage> pruned;
    pruned.reserve(history.size());
    for (size_t i = 0; i < history.size(); ++i) {
        if (i < cutoff && !history[i].parts.empty()) {
            RichMessage compact = history[i];
            compact.parts.clear();
            std::string combined;
            for (const auto& p : history[i].parts) {
                if (p.type == ContentPart::Type::TEXT) {
                    if (!combined.empty()) combined += "\n";
                    combined += p.text;
                } else {
                    if (!combined.empty()) combined += "\n";
                    combined += "[Earlier screenshot omitted to save context]";
                }
            }
            compact.content = std::move(combined);
            pruned.push_back(std::move(compact));
        } else {
            pruned.push_back(history[i]);
        }
    }
    return pruned;
}

bool ComputerUseAgent::wait_if_paused_or_barge_in() {
    std::unique_lock<std::mutex> lock(state_mutex_);
    control_cv_.wait(lock, [this]() {
        return stop_requested_.load(std::memory_order_relaxed) ||
               (!paused_.load(std::memory_order_relaxed) &&
                !barge_in_active_.load(std::memory_order_relaxed));
    });
    return !stop_requested_.load(std::memory_order_relaxed);
}

bool ComputerUseAgent::wait_for_confirmation(const std::string& summary) {
    std::string cid;
    {
        std::lock_guard<std::mutex> lock(confirm_mutex_);
        cid = "confirm_" + std::to_string(++confirm_seq_);
        pending_confirm_id_ = cid;
        confirm_answered_ = false;
        confirm_allowed_ = false;
    }

    set_state(AgentState::CONFIRMING, summary, false);
    show_overlay_confirmation(cid, summary);
    if (callbacks_.on_confirm_request) {
        callbacks_.on_confirm_request(cid, summary);
    }
    tts_client_.speak_async("Please confirm: " + summary);

    std::unique_lock<std::mutex> lock(confirm_mutex_);
    confirm_cv_.wait(lock, [this]() {
        return confirm_answered_ || stop_requested_.load(std::memory_order_relaxed);
    });
    bool allowed = confirm_allowed_ && !stop_requested_.load(std::memory_order_relaxed);
    pending_confirm_id_.clear();
    hide_overlay_confirmation();
    return allowed;
}

// --- Dynamic Model-Authored Reaction Tree ---

uint64_t ComputerUseAgent::now_monotonic_ms() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

namespace {

bool parse_reaction_rule_json(
    const json& jrule,
    const ScreenFrameMeta& frame,
    bool has_screenshot,
    int depth,
    ReactionRule& out_rule
) {
    if (!jrule.is_object() || depth > 4) return false;
    out_rule = ReactionRule{};
    out_rule.id = jrule.value("id", "");
    out_rule.speak = jrule.value("speak", "");
    out_rule.cooldown_ms = std::max(0, std::min(5000, jrule.value("cooldown_ms", 120)));
    out_rule.clear_after_match = jrule.value("clear_after_match", false);
    out_rule.escalate_after = jrule.value("escalate_after", false);

    if (jrule.contains("triggers") && jrule["triggers"].is_array()) {
        for (const auto& t : jrule["triggers"]) {
            if (t.is_string()) {
                std::string s = trim_whitespace(t.get<std::string>());
                if (!s.empty()) out_rule.triggers.push_back(std::move(s));
            }
        }
    }
    if (out_rule.triggers.empty()) return false;

    if (jrule.contains("actions") && jrule["actions"].is_array()) {
        for (const auto& ja : jrule["actions"]) {
            if (!ja.is_object()) continue;
            std::string type = ja.value("type", "");
            if (type.empty()) continue;

            // Block blind pixel click registrations if no screenshot is currently available
            const bool needs_coords = (type == "left_click" || type == "double_click" || type == "right_click");
            if (needs_coords && !has_screenshot) {
                continue;
            }

            json norm = ja;
            if (type == "press_key" && ja.contains("keys")) {
                // Only pre-normalize literal keys; preserve '{slot}' placeholders for runtime substitution
                if (ja["keys"].is_string() && ja["keys"].get<std::string>().find('{') != std::string::npos) {
                    norm["keys"] = ja["keys"];
                } else {
                    norm["keys"] = normalize_key_combo(ja["keys"]);
                }
            } else if (needs_coords) {
                norm["x"] = map_x(ja.value("x", 0.0), frame);
                norm["y"] = map_y(ja.value("y", 0.0), frame);
                norm["logical_coords"] = true;
            } else if (type == "scroll" && has_screenshot && ja.contains("x") && ja.contains("y")) {
                norm["x"] = map_x(ja.value("x", frame.width / 2.0), frame);
                norm["y"] = map_y(ja.value("y", frame.height / 2.0), frame);
                norm["logical_coords"] = true;
            }

            ReactionAction ract;
            ract.type = type;
            if (ja.contains("repeat")) {
                if (ja["repeat"].is_number_integer()) {
                    ract.repeat = std::max(1, std::min(20, ja["repeat"].get<int>()));
                } else if (ja["repeat"].is_string()) {
                    std::string rstr = trim_whitespace(ja["repeat"].get<std::string>());
                    if (rstr.size() >= 3 && rstr.front() == '{' && rstr.back() == '}') {
                        std::string spec = trim_whitespace(rstr.substr(1, rstr.size() - 2));
                        auto colon = spec.find(':');
                        ract.repeat_slot = trim_whitespace(colon == std::string::npos ? spec : spec.substr(0, colon));
                    } else {
                        int parsed = 1;
                        if (ReactionTreeManager::parse_spoken_int(rstr, parsed)) {
                            ract.repeat = std::max(1, std::min(20, parsed));
                        }
                    }
                }
            }
            ract.args_json = norm.dump();
            out_rule.actions.push_back(std::move(ract));
        }
    }
    if (out_rule.actions.empty()) return false;

    if (jrule.contains("next_rules") && jrule["next_rules"].is_array()) {
        for (const auto& jc : jrule["next_rules"]) {
            ReactionRule child;
            if (parse_reaction_rule_json(jc, frame, has_screenshot, depth + 1, child)) {
                out_rule.next_rules.push_back(std::move(child));
            }
        }
    }
    return true;
}

} // namespace

std::string ComputerUseAgent::apply_set_reactions(
    const std::string& args_json,
    const ScreenFrameMeta& frame,
    bool has_screenshot
) {
    json args;
    try {
        args = args_json.empty() ? json::object() : json::parse(args_json);
    } catch (const json::exception& e) {
        return json({{"ok", false}, {"error", std::string("Invalid set_reactions JSON: ") + e.what()}}).dump();
    }

    const std::string label = args.value("context_label", "");
    const std::string win_match = args.value("window_match", "");
    const int ttl = args.value("ttl_seconds", 300);
    const bool replace = args.value("replace", true);

    std::vector<ReactionRule> parsed;
    if (args.contains("rules") && args["rules"].is_array()) {
        for (const auto& jr : args["rules"]) {
            ReactionRule rule;
            if (parse_reaction_rule_json(jr, frame, has_screenshot, 0, rule)) {
                parsed.push_back(std::move(rule));
            }
        }
    }

    if (parsed.empty() && !replace) {
        return json({{"ok", false}, {"error", "No valid reaction rules provided"}}).dump();
    }

    size_t active_count = 0;
    std::string summary;
    {
        std::lock_guard<std::mutex> lock(reaction_mutex_);
        reaction_tree_.set_tree(label, win_match, ttl, replace, std::move(parsed), now_monotonic_ms());
        active_count = reaction_tree_.rule_count();
        summary = reaction_tree_.describe_for_prompt();
        if (frame.context_live && (!frame.active_window_class.empty() || !frame.active_window_title.empty())) {
            last_refreshed_window_sig_ = frame.active_window_class + "|" + frame.active_window_title;
        }
    }
    reactions_armed_.store(active_count > 0, std::memory_order_release);

    std::cout << "[computer_use] Reaction tree armed (" << active_count << " rules): " << summary << std::endl;
    return json({{"ok", true}, {"active_rules", active_count}, {"summary", summary}}).dump();
}

std::string ComputerUseAgent::drain_reaction_log() {
    std::lock_guard<std::mutex> lock(reaction_mutex_);
    if (pending_reaction_log_.empty()) return "";
    std::ostringstream out;
    for (size_t i = 0; i < pending_reaction_log_.size(); ++i) {
        if (i > 0) out << "; ";
        out << pending_reaction_log_[i];
    }
    pending_reaction_log_.clear();
    return out.str();
}

std::string ComputerUseAgent::describe_active_reactions() {
    std::lock_guard<std::mutex> lock(reaction_mutex_);
    return reaction_tree_.describe_for_prompt();
}

bool ComputerUseAgent::try_execute_reaction(const std::string& transcript) {
    const auto t0 = std::chrono::steady_clock::now();
    const uint64_t now_ms = now_monotonic_ms();

    // Verify live window context (<1ms) so window-scoped reactions never misfire in another app
    ScreenFrameMeta ctx = get_desktop_context();

    ReactionMatch match;
    {
        std::lock_guard<std::mutex> lock(reaction_mutex_);
        if (!reaction_tree_.is_armed_for(ctx.active_window_title, ctx.active_window_class, ctx.context_live, now_ms)) {
            if (!reaction_tree_.has_rules()) {
                reactions_armed_.store(false, std::memory_order_release);
            }
            return false;
        }
        match = reaction_tree_.match_utterance(
            transcript, ctx.active_window_title, ctx.active_window_class, ctx.context_live, now_ms);
        if (!reaction_tree_.has_rules()) {
            reactions_armed_.store(false, std::memory_order_release);
        }
    }

    if (!match.matched || match.actions.empty()) {
        return false;
    }

    // Safety check: NEVER bypass risky-action confirmation inside a reaction tree!
    if (config_.computer_use.confirm_risky) {
        for (const auto& act : match.actions) {
            std::string risk_summary;
            if (is_risky_action(act.type, act.args_json, ctx, risk_summary)) {
                std::cout << "[computer_use] Reaction deferred to LLM for confirmation (" << risk_summary << ")" << std::endl;
                return false;
            }
        }
    }

    // Execute every matched action immediately (<10ms!)
    for (size_t i = 0; i < match.actions.size(); ++i) {
        const auto& act = match.actions[i];
        json aargs;
        try {
            aargs = act.args_json.empty() ? json::object() : json::parse(act.args_json);
        } catch (...) {
            continue;
        }

        if (act.type == "launch_app") {
            launch_desktop_app(aargs.value("app_name", ""), aargs.value("url", ""), aargs.value("new_window", true));
        } else if (act.type == "web_search") {
            const std::string q = aargs.value("query", "");
            launch_desktop_app(aargs.value("browser", ""), "https://www.google.com/search?q=" + url_encode(q),
                               aargs.value("new_window", false));
        } else if (act.type == "open_path") {
            open_local_path(aargs.value("path", ""));
        } else if (act.type == "system_control") {
            run_system_control(aargs.value("action", ""), aargs.value("percent", 10));
        } else {
            json shell_act;
            shell_act["type"] = act.type;
            shell_act["preview_ms"] = 0;  // Zero preview delay for instant reflexes!
            if (act.type == "press_key") {
                shell_act["keys"] = aargs.contains("keys") ? normalize_key_combo(aargs["keys"]) : "";
            } else if (act.type == "type_text") {
                shell_act["text"] = aargs.value("text", "");
                shell_act["press_enter"] = aargs.value("press_enter", false);
            } else if (act.type == "left_click" || act.type == "double_click" || act.type == "right_click") {
                shell_act["x"] = aargs.value("x", 0.0);
                shell_act["y"] = aargs.value("y", 0.0);
            } else if (act.type == "scroll") {
                double sx = aargs.value("logical_coords", false)
                    ? aargs.value("x", static_cast<double>(ctx.cursor_x))
                    : (ctx.cursor_x > 2 ? ctx.cursor_x : (ctx.monitor_w > 0 ? ctx.monitor_x + ctx.monitor_w / 2.0 : 640.0));
                double sy = aargs.value("logical_coords", false)
                    ? aargs.value("y", static_cast<double>(ctx.cursor_y))
                    : (ctx.cursor_y > 2 ? ctx.cursor_y : (ctx.monitor_h > 0 ? ctx.monitor_y + ctx.monitor_h / 2.0 : 360.0));
                shell_act["x"] = sx;
                shell_act["y"] = sy;
                shell_act["direction"] = aargs.value("direction", "down");
                shell_act["amount"] = aargs.value("amount", 3);
            } else if (act.type == "focus_window") {
                shell_act["query"] = aargs.value("query", "");
            } else if (act.type == "wait") {
                shell_act["ms"] = aargs.value("ms", 100);
            }
            perform_shell_action(shell_act.dump());
        }

        if (i + 1 < match.actions.size()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(55));
        }
    }

    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();

    std::string ids_joined;
    for (size_t i = 0; i < match.matched_rule_ids.size(); ++i) {
        if (i > 0) ids_joined += "+";
        ids_joined += match.matched_rule_ids[i];
    }

    std::cout << "[computer_use] Reaction hit [" << match.context_label << " / " << ids_joined
              << "] (" << elapsed_ms << "ms): \"" << transcript << "\"" << std::endl;

    {
        std::lock_guard<std::mutex> lock(reaction_mutex_);
        pending_reaction_log_.push_back("\"" + transcript + "\" -> " + ids_joined);
        if (pending_reaction_log_.size() > 12) {
            pending_reaction_log_.erase(pending_reaction_log_.begin());
        }
    }

    const std::string spoken = sanitize_spoken_text(match.speak);
    if (!spoken.empty()) {
        tts_client_.speak_async(spoken);
    }

    if (!match.escalate_after) {
        set_state(AgentState::LISTENING, "⚡ " + transcript, true);
        return true;
    }
    return false;
}

void ComputerUseAgent::maybe_refresh_reactions_in_background(
    const RichMessage& sys_msg,
    const std::string& tools_json
) {
    if (!config_.computer_use.reactions_enabled) return;

    ScreenFrameMeta ctx = get_desktop_context();
    if (!ctx.context_live) return;

    const uint64_t now_ms = now_monotonic_ms();
    const std::string sig = ctx.active_window_class + "|" + ctx.active_window_title;
    if (sig == "|") return;

    bool need_refresh = false;
    std::string current_desc;
    {
        std::lock_guard<std::mutex> lock(reaction_mutex_);
        const bool still_valid = reaction_tree_.is_armed_for(
            ctx.active_window_title, ctx.active_window_class, true, now_ms);
        reactions_armed_.store(still_valid, std::memory_order_release);

        if (sig != observed_window_sig_) {
            observed_window_sig_ = sig;
            window_stable_ticks_ = 1;
            return;
        }
        if (window_stable_ticks_ < 2) {
            ++window_stable_ticks_;
        }
        if (config_.computer_use.reaction_auto_refresh &&
            window_stable_ticks_ >= 2 &&
            sig != last_refreshed_window_sig_ &&
            !still_valid) {
            last_refreshed_window_sig_ = sig;
            current_desc = reaction_tree_.describe_for_prompt();
            need_refresh = true;
        }
    }

    if (!need_refresh) return;

    // Quiet, cancellable, KV-prefix-friendly background reaction refresh (0 image tokens!)
    std::ostringstream prompt;
    prompt << "[BACKGROUND REACTION_TREE_REFRESH — user has not spoken; DO NOT execute desktop actions or speak]\n"
           << "Focused window changed to: \"" << ctx.active_window_title << "\" (" << ctx.active_window_class << ")\n"
           << "Current reaction tree: " << current_desc << "\n"
           << "If this window/app benefits from instant local voice reflexes (e.g. a game like 2048 with arrow keys, "
           << "a video/media player with play/pause/mute/fullscreen/seek, slides with next/previous, or a browser/document with scroll/back/new tab), "
           << "call ONLY `set_reactions(...)` scoped with `window_match` (and empty `speak`). "
           << "Otherwise call `clear_reactions()` or reply briefly with no tool calls. NEVER press keys, click, or launch apps here.";

    RichMessage user_msg;
    user_msg.role = "user";
    user_msg.content = prompt.str();

    ChatOptions opts;
    opts.tools_json = tools_json;
    opts.tool_choice = "auto";
    opts.enable_thinking = config_.computer_use.enable_thinking;
    opts.max_tokens_override = 384;
    opts.temperature_override = 0.2f;
    opts.cancel_flag = &vlm_cancel_flag_;

    vlm_cancel_flag_.store(false, std::memory_order_release);
    const auto t0 = std::chrono::steady_clock::now();
    ChatResponse resp = vlm_client_.chat_complete_rich({sys_msg, user_msg}, opts);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();

    if (resp.cancelled || !resp.ok || stop_requested_.load(std::memory_order_relaxed)) {
        return;
    }

    bool updated = false;
    for (const auto& tc : resp.tool_calls) {
        if (tc.name == "set_reactions") {
            apply_set_reactions(tc.arguments_json, ctx, false);
            updated = true;
        } else if (tc.name == "clear_reactions") {
            {
                std::lock_guard<std::mutex> lock(reaction_mutex_);
                reaction_tree_.clear();
            }
            reactions_armed_.store(false, std::memory_order_release);
            updated = true;
        }
    }
    if (updated) {
        std::cout << "[computer_use] Background reaction refresh completed in " << ms
                  << "ms for \"" << ctx.active_window_title << "\"" << std::endl;
    }
}

// --- Main Observe -> Plan -> Act Loop (supports both one-shot and persistent live listening) ---

void ComputerUseAgent::run_loop(std::string initial_instruction, bool live_session) {
    bool finished_ok = false;
    std::string final_summary;

    auto finish_session = [&](bool ok, const std::string& summary, const std::string& terminal_overlay_state) {
        in_standby_.store(false, std::memory_order_release);
        reactions_armed_.store(false, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock(reaction_mutex_);
            reaction_tree_.clear();
            pending_reaction_log_.clear();
        }
        stop_vad_monitor();
        live_session_.store(false, std::memory_order_release);
        set_overlay_state(terminal_overlay_state, summary);
        state_.store(AgentState::IDLE, std::memory_order_release);
        if (callbacks_.on_state_changed) {
            json d = {{"state", "idle"}, {"summary", summary}, {"success", ok}};
            callbacks_.on_state_changed("idle", d.dump());
        }
        if (callbacks_.on_finished) {
            callbacks_.on_finished(ok, summary);
        }
    };

    if (!ping_shell_bridge()) {
        std::string err = "GNOME ShellBridge (org.sasayaku.ShellBridge) is unavailable. "
                          "Enable/reload the Sasayaku GNOME Shell extension first.";
        std::cerr << "[computer_use] " << err << std::endl;
        finish_session(false, err, "error");
        return;
    }

    start_vad_monitor(live_session);

    // Pre-load NPU Whisper right away in live sessions so the very first spoken command is instant.
    if (live_session && callbacks_.transcribe_audio) {
        callbacks_.transcribe_audio(AudioBuffer{});
    }

    std::vector<RichMessage> history;
    RichMessage sys_msg;
    sys_msg.role = "system";
    sys_msg.content = build_system_prompt();
    history.push_back(std::move(sys_msg));

    const std::string tools_json = build_tools_json();
    const int max_steps = std::max(1, config_.computer_use.max_steps);

    // Outer loop: runs once for one-shot StartAgent(instruction), or repeats across
    // multiple spoken turns in a persistent live Guide (Yudo) session.
    std::string active_instruction = initial_instruction;
    while (!stop_requested_.load(std::memory_order_relaxed)) {
        if (active_instruction.empty()) {
            // Live standby: wait silently until user speaks (VAD) or steers over D-Bus!
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                current_step_ = 0;
                current_goal_.clear();
            }
            if (!barge_in_active_.load(std::memory_order_relaxed)) {
                set_state(AgentState::LISTENING, "", true);
            }
            in_standby_.store(true, std::memory_order_release);
            {
                std::unique_lock<std::mutex> lock(state_mutex_);
                while (!stop_requested_.load(std::memory_order_relaxed) && pending_steers_.empty()) {
                    bool woke = control_cv_.wait_for(
                        lock, std::chrono::milliseconds(1500), [this]() {
                            return stop_requested_.load(std::memory_order_relaxed) || !pending_steers_.empty();
                        });
                    if (woke) break;
                    lock.unlock();
                    if (!barge_in_active_.load(std::memory_order_relaxed) &&
                        !tts_client_.is_speaking() &&
                        config_.computer_use.reactions_enabled) {
                        maybe_refresh_reactions_in_background(history.front(), tools_json);
                    }
                    lock.lock();
                }
                if (stop_requested_.load(std::memory_order_relaxed)) {
                    in_standby_.store(false, std::memory_order_release);
                    break;
                }
                while (!pending_steers_.empty()) {
                    if (!active_instruction.empty()) active_instruction += "\n";
                    active_instruction += pending_steers_.front();
                    pending_steers_.pop_front();
                }
                current_goal_ = active_instruction;
            }
            in_standby_.store(false, std::memory_order_release);
        }

        task_abort_requested_.store(false, std::memory_order_release);
        bool first_turn = true;
        bool task_completed = false;
        std::string task_summary;

        enum class TurnTier { SYSTEM1_TEXT, SYSTEM1_VISION, SYSTEM2_DEEP };
        const bool s1_enabled = config_.computer_use.system1_enabled;
        TurnTier tier = s1_enabled
            ? TurnTier::SYSTEM1_TEXT
            : (config_.computer_use.enable_thinking ? TurnTier::SYSTEM2_DEEP : TurnTier::SYSTEM1_VISION);
        int route_hops = 0;

        // Keep conversation history long enough that normal multi-turn sessions stay 100% KV-cached
        if (history.size() > 80) {
            std::vector<RichMessage> trimmed;
            trimmed.push_back(history.front());
            size_t start_idx = history.size() > 40 ? history.size() - 40 : 1;
            while (start_idx < history.size() && history[start_idx].role != "user") {
                ++start_idx;
            }
            for (size_t k = start_idx; k < history.size(); ++k) {
                trimmed.push_back(std::move(history[k]));
            }
            history = std::move(trimmed);
        }

        for (int step = 1; step <= max_steps; ++step) {
            if (!wait_if_paused_or_barge_in()) {
                break;
            }
            if (stop_requested_.load(std::memory_order_relaxed) ||
                task_abort_requested_.load(std::memory_order_relaxed)) {
                break;
            }

            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                current_step_ = step;
            }

            // Drain any steering instructions queued while paused or via barge-in.
            std::string extra_steer;
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                while (!pending_steers_.empty()) {
                    if (!extra_steer.empty()) extra_steer += "\n";
                    extra_steer += pending_steers_.front();
                    pending_steers_.pop_front();
                }
            }
            if (!extra_steer.empty() && s1_enabled) {
                // Fresh voice steer can often be handled immediately in System 1 text reflex!
                tier = TurnTier::SYSTEM1_TEXT;
                route_hops = 0;
            }

            // 1. OBSERVE (System 1a skips screenshot completely; System 1b uses compact dim; System 2 uses full dim)
            ScreenFrameMeta frame;
            bool has_screenshot = false;
            RichMessage obs_msg;
            obs_msg.role = "user";

            const std::string reaction_log = drain_reaction_log();
            const std::string active_reactions_desc = config_.computer_use.reactions_enabled
                ? describe_active_reactions()
                : "";

            if (tier == TurnTier::SYSTEM1_TEXT) {
                frame = get_desktop_context();
                std::ostringstream obs_text;
                obs_text << "[SYSTEM1 FAST_DECISION — no screenshot attached]\n";
                if (first_turn) {
                    obs_text << "User goal: " << active_instruction << "\n";
                    first_turn = false;
                } else if (!extra_steer.empty()) {
                    obs_text << "User live update / steering: " << extra_steer << "\n";
                }
                if (!reaction_log.empty()) {
                    obs_text << "Recent instant reactions executed: " << reaction_log << "\n";
                }
                obs_text << "Step " << step << "/" << max_steps;
                if (frame.context_live) {
                    obs_text << " | Active window: \"" << frame.active_window_title << "\" ("
                             << frame.active_window_class << ")"
                             << " | Cursor: (" << frame.cursor_x << ", " << frame.cursor_y << ")";
                    if (!frame.open_windows.empty()) {
                        obs_text << "\nOpen windows: ";
                        for (size_t wi = 0; wi < frame.open_windows.size(); ++wi) {
                            if (wi > 0) obs_text << ", ";
                            obs_text << frame.open_windows[wi];
                        }
                    }
                } else {
                    obs_text << " | Active window: (unknown — call inspect_screen if you need to check what window is focused)";
                }
                if (!active_reactions_desc.empty() && active_reactions_desc != "none") {
                    obs_text << "\nActive reactions: " << active_reactions_desc;
                }
                obs_msg.content = obs_text.str();
            } else {
                const int target_dim = (tier == TurnTier::SYSTEM1_VISION && s1_enabled)
                    ? config_.computer_use.fast_image_max_dim
                    : config_.computer_use.image_max_dim;
                set_state(AgentState::OBSERVING,
                          tier == TurnTier::SYSTEM2_DEEP ? "Capturing full screen…" : "Looking…",
                          true);
                frame = capture_screen(target_dim);
                if (!frame.ok) {
                    final_summary = "Screen capture failed: " + frame.error;
                    std::cerr << "[computer_use] " << final_summary << std::endl;
                    finish_session(false, final_summary, "error");
                    return;
                }
                last_frame_meta_ = frame;
                has_screenshot = true;

                std::string b64_err;
                std::string jpeg_b64 = base64_encode_file(frame.path, &b64_err);
                if (jpeg_b64.empty()) {
                    final_summary = b64_err;
                    finish_session(false, final_summary, "error");
                    return;
                }

                std::ostringstream obs_text;
                obs_text << (tier == TurnTier::SYSTEM2_DEEP ? "[SYSTEM2 DEEP_VISION]\n" : "[SYSTEM1 FAST_VISION]\n");
                if (first_turn) {
                    obs_text << "User goal: " << active_instruction << "\n";
                    first_turn = false;
                } else if (!extra_steer.empty()) {
                    obs_text << "User live update / steering: " << extra_steer << "\n";
                }
                if (!reaction_log.empty()) {
                    obs_text << "Recent instant reactions executed: " << reaction_log << "\n";
                }
                obs_text << "Step " << step << "/" << max_steps
                         << " | Screenshot: " << frame.width << "x" << frame.height << " px"
                         << " | Active window: \"" << frame.active_window_title << "\" ("
                         << frame.active_window_class << ")"
                         << " | Cursor: ("
                         << std::round((frame.cursor_x - frame.monitor_x) *
                                       static_cast<double>(frame.width) / std::max(1, frame.monitor_w))
                         << ", "
                         << std::round((frame.cursor_y - frame.monitor_y) *
                                       static_cast<double>(frame.height) / std::max(1, frame.monitor_h))
                         << ")";
                if (!active_reactions_desc.empty() && active_reactions_desc != "none") {
                    obs_text << "\nActive reactions: " << active_reactions_desc;
                }

                obs_msg.parts.push_back(ContentPart::make_text(obs_text.str()));
                obs_msg.parts.push_back(ContentPart::make_image_data_url("image/jpeg", jpeg_b64));
            }
            history.push_back(std::move(obs_msg));

            // 2. PLAN (VLM call, cancellable by mouse takeover / VAD barge-in / Esc)
            vlm_cancel_flag_.store(false, std::memory_order_release);

            ChatOptions opts;
            opts.tools_json = tools_json;
            opts.tool_choice = "auto";
            opts.cancel_flag = &vlm_cancel_flag_;

            const char* tier_tag = "S1-vision";
            if (tier == TurnTier::SYSTEM1_TEXT) {
                tier_tag = "S1-text";
                opts.enable_thinking = config_.computer_use.enable_thinking;
                opts.max_tokens_override = std::min(config_.computer_use.max_tokens, 256);
                opts.temperature_override = std::min(config_.computer_use.temperature, 0.25f);
                set_state(AgentState::PLANNING, "Deciding…", true);
            } else if (tier == TurnTier::SYSTEM1_VISION) {
                tier_tag = "S1-vision";
                opts.enable_thinking = config_.computer_use.enable_thinking;
                opts.max_tokens_override = std::min(config_.computer_use.max_tokens, 512);
                opts.temperature_override = std::min(config_.computer_use.temperature, 0.35f);
                set_state(AgentState::PLANNING, "Thinking…", true);
            } else {
                tier_tag = "S2-deep";
                const bool deep_think = config_.computer_use.system2_thinking || config_.computer_use.enable_thinking;
                opts.enable_thinking = deep_think;
                if (deep_think) {
                    opts.max_tokens_override = std::max(config_.computer_use.max_tokens, 1536);
                }
                set_state(AgentState::PLANNING, deep_think ? "Deep thinking…" : "Planning…", true);
            }

            const auto t_vlm_start = std::chrono::steady_clock::now();
            ChatResponse resp = vlm_client_.chat_complete_rich(build_pruned_messages(history), opts);
            const auto vlm_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t_vlm_start).count();

            if (stop_requested_.load(std::memory_order_relaxed) ||
                task_abort_requested_.load(std::memory_order_relaxed)) {
                history.pop_back();
                break;
            }
            if (resp.cancelled) {
                // Cancelled because of VAD barge-in, steering, or pause/takeover!
                history.pop_back();
                --step;
                continue;
            }
            if (!resp.ok) {
                final_summary = "Vision model error: " + resp.error;
                std::cerr << "[computer_use] " << final_summary << std::endl;
                if (live_session) {
                    tts_client_.speak_async("Sorry, I hit a model error. Ready whenever you want to try again.");
                    history.pop_back();
                    break;
                }
                finish_session(false, final_summary, "error");
                return;
            }

            std::cout << "[computer_use] Step " << step << " [" << tier_tag
                      << (has_screenshot ? (" " + std::to_string(frame.width) + "x" + std::to_string(frame.height)) : "")
                      << "] VLM " << vlm_ms << "ms (" << resp.tool_calls.size() << " tool call"
                      << (resp.tool_calls.size() == 1 ? "" : "s") << ")" << std::endl;

            // KV-cache prefix optimization: when max_image_history <= 1, strip the consumed
            // image from the just-processed observation immediately (leaving its exact text
            // prefix untouched). On subsequent turns, llama.cpp keeps 100% of prior text
            // turns cached instead of invalidating the middle of the KV cache.
            if (config_.computer_use.max_image_history <= 1 && !history.empty() && !history.back().parts.empty()) {
                auto& last_obs = history.back();
                std::string text_only;
                for (const auto& p : last_obs.parts) {
                    if (p.type == ContentPart::Type::TEXT) {
                        if (!text_only.empty()) text_only += "\n";
                        text_only += p.text;
                    }
                }
                last_obs.parts.clear();
                last_obs.content = std::move(text_only);
            }

            // Record assistant reply
            RichMessage assistant_msg;
            assistant_msg.role = "assistant";
            assistant_msg.content = resp.content;
            assistant_msg.tool_calls = resp.tool_calls;
            history.push_back(std::move(assistant_msg));

            // If the model replied with plain text and no tool calls, treat this request as done!
            if (resp.tool_calls.empty()) {
                task_summary = sanitize_spoken_text(resp.content);
                if (task_summary.empty()) task_summary = "Completed.";
                task_completed = true;
                tts_client_.speak_async(task_summary);
                break;
            }

            // 3. ACT on each returned tool call
            bool step_aborted = false;
            bool skip_step_delay = false;
            bool any_action_failed = false;
            bool routed_to_vision = false;
            TurnTier next_tier = (tier == TurnTier::SYSTEM2_DEEP) ? TurnTier::SYSTEM2_DEEP : TurnTier::SYSTEM1_VISION;
            size_t executed_count = 0;

            for (size_t tc_idx = 0; tc_idx < resp.tool_calls.size(); ++tc_idx) {
                const auto& tc = resp.tool_calls[tc_idx];
                if (stop_requested_.load(std::memory_order_relaxed) ||
                    task_abort_requested_.load(std::memory_order_relaxed)) {
                    step_aborted = true;
                    break;
                }
                if (paused_.load(std::memory_order_relaxed) || barge_in_active_.load(std::memory_order_relaxed)) {
                    step_aborted = true;
                    break;
                }
                executed_count = tc_idx + 1;

                json args;
                try {
                    args = tc.arguments_json.empty() ? json::object() : json::parse(tc.arguments_json);
                } catch (const json::exception& e) {
                    any_action_failed = true;
                    RichMessage tr_msg;
                    tr_msg.role = "tool";
                    tr_msg.tool_call_id = tc.id;
                    tr_msg.name = tc.name;
                    tr_msg.content = json({{"ok", false}, {"error", std::string("Invalid JSON args: ") + e.what()}}).dump();
                    history.push_back(std::move(tr_msg));
                    continue;
                }

                // Dynamic Reaction Tree management tools
                if (tc.name == "set_reactions") {
                    std::string rres = apply_set_reactions(tc.arguments_json, frame, has_screenshot);
                    RichMessage tr_msg;
                    tr_msg.role = "tool";
                    tr_msg.tool_call_id = tc.id;
                    tr_msg.name = tc.name;
                    tr_msg.content = std::move(rres);
                    history.push_back(std::move(tr_msg));
                    continue;
                }

                if (tc.name == "clear_reactions") {
                    {
                        std::lock_guard<std::mutex> lock(reaction_mutex_);
                        reaction_tree_.clear();
                    }
                    reactions_armed_.store(false, std::memory_order_release);
                    std::cout << "[computer_use] Reaction tree cleared" << std::endl;
                    RichMessage tr_msg;
                    tr_msg.role = "tool";
                    tr_msg.tool_call_id = tc.id;
                    tr_msg.name = tc.name;
                    tr_msg.content = R"({"ok":true})";
                    history.push_back(std::move(tr_msg));
                    continue;
                }

                // System-1 -> Vision / System-2 routing tool
                if (tc.name == "inspect_screen") {
                    const std::string mode = to_lower_ascii(args.value("mode", "fast"));
                    const std::string reason = args.value("reason", "");
                    std::cout << "[computer_use] Step " << step << ": inspect_screen(" << mode
                              << (reason.empty() ? "" : ", " + reason) << ")" << std::endl;
                    next_tier = (mode == "deep") ? TurnTier::SYSTEM2_DEEP : TurnTier::SYSTEM1_VISION;
                    routed_to_vision = true;
                    skip_step_delay = true;
                    RichMessage tr_msg;
                    tr_msg.role = "tool";
                    tr_msg.tool_call_id = tc.id;
                    tr_msg.name = tc.name;
                    tr_msg.content = json({
                        {"ok", true},
                        {"mode", mode},
                        {"message", mode == "deep" ? "Capturing full-resolution screen for deep reasoning." : "Capturing compact screen."}
                    }).dump();
                    history.push_back(std::move(tr_msg));
                    continue;
                }

                // Terminal / conversational tools handled directly in daemon
                if (tc.name == "done") {
                    const std::string raw_sum = args.contains("summary") && args["summary"].is_string()
                        ? args["summary"].get<std::string>()
                        : "";
                    task_summary = sanitize_spoken_text(raw_sum);
                    task_completed = true;
                    RichMessage tr_msg;
                    tr_msg.role = "tool";
                    tr_msg.tool_call_id = tc.id;
                    tr_msg.name = tc.name;
                    tr_msg.content = R"({"ok":true})";
                    history.push_back(std::move(tr_msg));
                    if (callbacks_.on_step) {
                        callbacks_.on_step(step, max_steps,
                                           task_summary.empty() ? "Done" : ("Done: " + task_summary),
                                           resp.content);
                    }
                    if (!task_summary.empty()) {
                        tts_client_.speak_async(task_summary);
                    }
                    step_aborted = true;
                    break;
                }

                const bool followed_by_done = (tc_idx + 1 < resp.tool_calls.size() &&
                                               resp.tool_calls[tc_idx + 1].name == "done");

                if (tc.name == "launch_app") {
                    const std::string app_name = args.value("app_name", "");
                    const std::string url = args.value("url", "");
                    const bool new_window = args.value("new_window", true);
                    const std::string summary = "Launch " + (app_name.empty() ? url : app_name);
                    std::cout << "[computer_use] Step " << step << ": launch_app(" << app_name
                              << (url.empty() ? "" : ", " + url) << ")" << std::endl;
                    set_state(AgentState::ACTING, summary, true);
                    if (callbacks_.on_step) {
                        callbacks_.on_step(step, max_steps, summary, resp.content);
                    }
                    json launch_res = launch_desktop_app(app_name, url, new_window);
                    std::cout << "[computer_use]   -> " << launch_res.dump() << std::endl;
                    if (!launch_res.value("ok", false)) any_action_failed = true;
                    RichMessage tr_msg;
                    tr_msg.role = "tool";
                    tr_msg.tool_call_id = tc.id;
                    tr_msg.name = tc.name;
                    tr_msg.content = launch_res.dump();
                    history.push_back(std::move(tr_msg));
                    if (launch_res.value("ok", false) && !followed_by_done) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(550));
                    }
                    continue;
                }

                if (tc.name == "web_search") {
                    const std::string query = args.value("query", "");
                    const std::string browser = args.value("browser", "");
                    const bool new_window = args.value("new_window", false);
                    const std::string search_url = "https://www.google.com/search?q=" + url_encode(query);
                    const std::string summary = "Search web: " + query;
                    std::cout << "[computer_use] Step " << step << ": web_search(" << query << ")" << std::endl;
                    set_state(AgentState::ACTING, summary, true);
                    if (callbacks_.on_step) {
                        callbacks_.on_step(step, max_steps, summary, resp.content);
                    }
                    json res = launch_desktop_app(browser, search_url, new_window);
                    std::cout << "[computer_use]   -> " << res.dump() << std::endl;
                    if (!res.value("ok", false)) any_action_failed = true;
                    RichMessage tr_msg;
                    tr_msg.role = "tool";
                    tr_msg.tool_call_id = tc.id;
                    tr_msg.name = tc.name;
                    tr_msg.content = res.dump();
                    history.push_back(std::move(tr_msg));
                    if (res.value("ok", false) && !followed_by_done) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(550));
                    }
                    continue;
                }

                if (tc.name == "open_path") {
                    const std::string path = args.value("path", "");
                    const std::string summary = "Open " + path;
                    std::cout << "[computer_use] Step " << step << ": open_path(" << path << ")" << std::endl;
                    set_state(AgentState::ACTING, summary, true);
                    if (callbacks_.on_step) {
                        callbacks_.on_step(step, max_steps, summary, resp.content);
                    }
                    json res = open_local_path(path);
                    std::cout << "[computer_use]   -> " << res.dump() << std::endl;
                    if (!res.value("ok", false)) any_action_failed = true;
                    RichMessage tr_msg;
                    tr_msg.role = "tool";
                    tr_msg.tool_call_id = tc.id;
                    tr_msg.name = tc.name;
                    tr_msg.content = res.dump();
                    history.push_back(std::move(tr_msg));
                    if (res.value("ok", false) && !followed_by_done) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(450));
                    }
                    continue;
                }

                if (tc.name == "system_control") {
                    const std::string action = args.value("action", "");
                    const int percent = args.value("percent", 10);
                    const std::string summary = "System: " + action;
                    std::cout << "[computer_use] Step " << step << ": system_control(" << action << ")" << std::endl;
                    set_state(AgentState::ACTING, summary, true);
                    if (callbacks_.on_step) {
                        callbacks_.on_step(step, max_steps, summary, resp.content);
                    }
                    json res = run_system_control(action, percent);
                    std::cout << "[computer_use]   -> " << res.dump() << std::endl;
                    if (!res.value("ok", false)) any_action_failed = true;
                    RichMessage tr_msg;
                    tr_msg.role = "tool";
                    tr_msg.tool_call_id = tc.id;
                    tr_msg.name = tc.name;
                    tr_msg.content = res.dump();
                    history.push_back(std::move(tr_msg));
                    continue;
                }

                if (tc.name == "run_shell_command") {
                    const std::string cmd = args.value("command", "");
                    if (config_.computer_use.confirm_risky) {
                        bool allowed = wait_for_confirmation("Run command: " + cmd.substr(0, 80));
                        if (stop_requested_.load(std::memory_order_relaxed) ||
                            task_abort_requested_.load(std::memory_order_relaxed)) {
                            step_aborted = true;
                            break;
                        }
                        if (!allowed) {
                            RichMessage tr_msg;
                            tr_msg.role = "tool";
                            tr_msg.tool_call_id = tc.id;
                            tr_msg.name = tc.name;
                            tr_msg.content = json({
                                {"ok", false},
                                {"denied_by_user", true},
                                {"message", "User denied running this shell command."}
                            }).dump();
                            history.push_back(std::move(tr_msg));
                            continue;
                        }
                    }
                    const std::string summary = "Run: " + cmd.substr(0, 48);
                    std::cout << "[computer_use] Step " << step << ": run_shell_command(" << cmd << ")" << std::endl;
                    set_state(AgentState::ACTING, summary, true);
                    if (callbacks_.on_step) {
                        callbacks_.on_step(step, max_steps, summary, resp.content);
                    }
                    json res = run_shell_command_captured(cmd);
                    std::cout << "[computer_use]   -> exit=" << res.value("exit_code", -1) << std::endl;
                    if (!res.value("ok", false)) any_action_failed = true;
                    RichMessage tr_msg;
                    tr_msg.role = "tool";
                    tr_msg.tool_call_id = tc.id;
                    tr_msg.name = tc.name;
                    tr_msg.content = res.dump();
                    history.push_back(std::move(tr_msg));
                    continue;
                }

                if (tc.name == "speak") {
                    const std::string say = sanitize_spoken_text(args.value("text", ""));
                    if (!say.empty()) {
                        set_state(AgentState::ACTING, say, true);
                        tts_client_.speak_async(say);
                    }
                    RichMessage tr_msg;
                    tr_msg.role = "tool";
                    tr_msg.tool_call_id = tc.id;
                    tr_msg.name = tc.name;
                    tr_msg.content = R"({"ok":true})";
                    history.push_back(std::move(tr_msg));
                    continue;
                }

                if (tc.name == "ask_user") {
                    const std::string question = sanitize_spoken_text(
                        args.value("question", "How would you like to proceed?"));
                    if (callbacks_.on_step) {
                        callbacks_.on_step(step, max_steps, "Asking: " + question, resp.content);
                    }
                    RichMessage tr_msg;
                    tr_msg.role = "tool";
                    tr_msg.tool_call_id = tc.id;
                    tr_msg.name = tc.name;
                    tr_msg.content = json({{"ok", true}, {"waiting_for_user", true}}).dump();
                    history.push_back(std::move(tr_msg));

                    tts_client_.speak_async(question);
                    if (live_session) {
                        set_state(AgentState::LISTENING, question, true);
                        task_completed = true;
                        task_summary = question;
                    } else {
                        pause(question);
                    }
                    step_aborted = true;
                    break;
                }

                // Guard against blind pixel actions on a System 1 text-only turn (before a screenshot)
                if (!has_screenshot &&
                    (tc.name == "left_click" || tc.name == "double_click" || tc.name == "right_click" ||
                     tc.name == "mouse_move" || tc.name == "left_click_drag" || tc.name == "annotate")) {
                    std::cout << "[computer_use] Step " << step << ": deferred blind " << tc.name
                              << " -> capturing screen first" << std::endl;
                    next_tier = TurnTier::SYSTEM1_VISION;
                    routed_to_vision = true;
                    skip_step_delay = true;
                    RichMessage tr_msg;
                    tr_msg.role = "tool";
                    tr_msg.tool_call_id = tc.id;
                    tr_msg.name = tc.name;
                    tr_msg.content = json({
                        {"ok", false},
                        {"error", "No screenshot has been captured yet. A screenshot is being captured next so you can use exact pixel coordinates."}
                    }).dump();
                    history.push_back(std::move(tr_msg));
                    continue;
                }

                // Risk check before executing desktop actions
                std::string risk_summary;
                if (config_.computer_use.confirm_risky &&
                    is_risky_action(tc.name, tc.arguments_json, frame, risk_summary)) {
                    bool allowed = wait_for_confirmation(risk_summary);
                    if (stop_requested_.load(std::memory_order_relaxed) ||
                        task_abort_requested_.load(std::memory_order_relaxed)) {
                        step_aborted = true;
                        break;
                    }
                    if (!allowed) {
                        RichMessage tr_msg;
                        tr_msg.role = "tool";
                        tr_msg.tool_call_id = tc.id;
                        tr_msg.name = tc.name;
                        tr_msg.content = json({
                            {"ok", false},
                            {"denied_by_user", true},
                            {"message", "User denied this risky action. Choose a safer alternative or ask the user."}
                        }).dump();
                        history.push_back(std::move(tr_msg));
                        continue;
                    }
                }

                // Translate screenshot pixel coordinates -> logical GNOME stage coordinates
                json shell_act;
                shell_act["type"] = tc.name;
                shell_act["preview_ms"] = config_.computer_use.action_preview_ms;

                std::string summary = tc.name;
                if (tc.name == "left_click" || tc.name == "double_click" ||
                    tc.name == "right_click" || tc.name == "mouse_move") {
                    double ix = args.value("x", 0.0);
                    double iy = args.value("y", 0.0);
                    shell_act["x"] = map_x(ix, frame);
                    shell_act["y"] = map_y(iy, frame);
                    std::string reason = args.value("reason", "");
                    summary = reason.empty()
                        ? (tc.name + " (" + std::to_string(static_cast<int>(ix)) + ", " +
                           std::to_string(static_cast<int>(iy)) + ")")
                        : (tc.name + ": " + reason);
                } else if (tc.name == "left_click_drag") {
                    shell_act["from_x"] = map_x(args.value("from_x", 0.0), frame);
                    shell_act["from_y"] = map_y(args.value("from_y", 0.0), frame);
                    shell_act["to_x"] = map_x(args.value("to_x", 0.0), frame);
                    shell_act["to_y"] = map_y(args.value("to_y", 0.0), frame);
                    summary = "Drag " + args.value("reason", "");
                } else if (tc.name == "scroll") {
                    if (has_screenshot) {
                        shell_act["x"] = map_x(args.value("x", frame.width / 2.0), frame);
                        shell_act["y"] = map_y(args.value("y", frame.height / 2.0), frame);
                    } else {
                        double sx = frame.cursor_x > 2 ? frame.cursor_x
                            : (frame.monitor_w > 0 ? frame.monitor_x + frame.monitor_w / 2.0 : 640.0);
                        double sy = frame.cursor_y > 2 ? frame.cursor_y
                            : (frame.monitor_h > 0 ? frame.monitor_y + frame.monitor_h / 2.0 : 360.0);
                        shell_act["x"] = sx;
                        shell_act["y"] = sy;
                    }
                    shell_act["direction"] = args.value("direction", "down");
                    shell_act["amount"] = args.value("amount", 3);
                    summary = "Scroll " + args.value("direction", "down");
                } else if (tc.name == "type_text") {
                    std::string txt = args.value("text", "");
                    shell_act["text"] = txt;
                    shell_act["press_enter"] = args.value("press_enter", false);
                    summary = "Type \"" + txt.substr(0, 48) + (txt.size() > 48 ? "…" : "\"");
                } else if (tc.name == "press_key") {
                    std::string k = args.contains("keys") ? normalize_key_combo(args["keys"]) : "";
                    shell_act["keys"] = k;
                    summary = "Press " + k;
                } else if (tc.name == "wait") {
                    int ms = args.value("ms", 500);
                    shell_act["ms"] = ms;
                    summary = "Wait " + std::to_string(ms) + "ms";
                } else if (tc.name == "annotate") {
                    json mapped_items = json::array();
                    if (args.contains("items") && args["items"].is_array()) {
                        for (const auto& item : args["items"]) {
                            json m = item;
                            if (item.contains("x") && item["x"].is_number())
                                m["x"] = map_x(item["x"].get<double>(), frame);
                            if (item.contains("y") && item["y"].is_number())
                                m["y"] = map_y(item["y"].get<double>(), frame);
                            if (item.contains("w") && item["w"].is_number())
                                m["w"] = scale_dx(item["w"].get<double>(), frame);
                            if (item.contains("h") && item["h"].is_number())
                                m["h"] = scale_dy(item["h"].get<double>(), frame);
                            if (item.contains("r") && item["r"].is_number())
                                m["r"] = scale_dx(item["r"].get<double>(), frame);
                            if (item.contains("from_x") && item["from_x"].is_number())
                                m["from_x"] = map_x(item["from_x"].get<double>(), frame);
                            if (item.contains("from_y") && item["from_y"].is_number())
                                m["from_y"] = map_y(item["from_y"].get<double>(), frame);
                            if (item.contains("points") && item["points"].is_array()) {
                                json pts = json::array();
                                for (const auto& pt : item["points"]) {
                                    if (pt.is_array() && pt.size() >= 2 &&
                                        pt[0].is_number() && pt[1].is_number()) {
                                        pts.push_back(json::array({
                                            map_x(pt[0].get<double>(), frame),
                                            map_y(pt[1].get<double>(), frame)
                                        }));
                                    }
                                }
                                m["points"] = std::move(pts);
                            }
                            mapped_items.push_back(std::move(m));
                        }
                    }
                    shell_act["items"] = std::move(mapped_items);
                    shell_act["message"] = args.value("message", "");
                    shell_act["duration_ms"] = args.value("duration_ms", 6000);
                    shell_act["replace"] = args.value("replace", true);
                    summary = "Highlight: " + args.value("message", "Annotated screen");
                } else if (tc.name == "clear_annotations") {
                    summary = "Clear annotations";
                } else if (tc.name == "focus_window") {
                    std::string q = args.value("query", "");
                    shell_act["query"] = q;
                    summary = "Focus " + q;
                }

                set_state(AgentState::ACTING, summary, true);
                std::cout << "[computer_use] Step " << step << ": " << tc.name
                          << " " << tc.arguments_json << std::endl;
                if (callbacks_.on_step) {
                    callbacks_.on_step(step, max_steps, summary, resp.content);
                }

                std::string result_json = perform_shell_action(shell_act.dump());
                std::cout << "[computer_use]   -> " << result_json << std::endl;

                RichMessage tr_msg;
                tr_msg.role = "tool";
                tr_msg.tool_call_id = tc.id;
                tr_msg.name = tc.name;
                tr_msg.content = result_json;
                history.push_back(std::move(tr_msg));

                try {
                    json rj = json::parse(result_json);
                    if (!rj.value("ok", true)) any_action_failed = true;
                    if (rj.value("aborted", false)) {
                        step_aborted = true;
                        break;
                    }
                } catch (...) {}

                // Brief inter-action focus settle inside batched micro-actions (e.g. ctrl+l -> type_text)
                if (tc_idx + 1 < resp.tool_calls.size() &&
                    (tc.name == "left_click" || tc.name == "double_click" ||
                     tc.name == "right_click" || tc.name == "press_key" ||
                     tc.name == "focus_window")) {
                    const std::string& next_name = resp.tool_calls[tc_idx + 1].name;
                    if (next_name != "done" && next_name != "speak" &&
                        next_name != "inspect_screen" && next_name != "annotate") {
                        std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    }
                }
            }

            if (step_aborted) {
                for (size_t k = executed_count; k < resp.tool_calls.size(); ++k) {
                    RichMessage skipped;
                    skipped.role = "tool";
                    skipped.tool_call_id = resp.tool_calls[k].id;
                    skipped.name = resp.tool_calls[k].name;
                    skipped.content = R"({"ok":false,"aborted":true,"message":"Interrupted by user"})";
                    history.push_back(std::move(skipped));
                }
                if (task_completed || task_abort_requested_.load(std::memory_order_relaxed)) {
                    break;
                }
                continue;
            }

            // Decide tier for the next iteration (never blindly force System 2 during fast visual loops)
            if (routed_to_vision) {
                tier = next_tier;
                if (route_hops < 2) {
                    // Don't charge a full step budget for an instant System-1 routing hop
                    --step;
                    ++route_hops;
                }
            } else if (any_action_failed && s1_enabled) {
                // Escalate to full-resolution System 2 if an action failed
                tier = TurnTier::SYSTEM2_DEEP;
            } else if (tier == TurnTier::SYSTEM1_TEXT) {
                // System 1 executed an action without calling done -> observe result with fast vision
                tier = TurnTier::SYSTEM1_VISION;
            }

            // Brief settle delay before next screenshot so apps finish rendering
            if (!skip_step_delay && config_.computer_use.step_delay_ms > 0) {
                std::unique_lock<std::mutex> lock(state_mutex_);
                control_cv_.wait_for(
                    lock,
                    std::chrono::milliseconds(config_.computer_use.step_delay_ms),
                    [this]() {
                        return stop_requested_.load(std::memory_order_relaxed) ||
                               task_abort_requested_.load(std::memory_order_relaxed) ||
                               paused_.load(std::memory_order_relaxed) ||
                               barge_in_active_.load(std::memory_order_relaxed);
                    });
            }
        }

        if (!live_session) {
            if (task_completed) {
                finished_ok = true;
                final_summary = task_summary;
                finish_session(true, final_summary, "done");
                return;
            }
            break;
        }

        // Live Guide (Yudo) session: return smoothly to hands-free Listening standby!
        active_instruction.clear();
        if (!stop_requested_.load(std::memory_order_relaxed)) {
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                current_goal_.clear();
            }
            const std::string standby_detail = task_completed && !task_summary.empty()
                ? task_summary
                : (task_abort_requested_.load(std::memory_order_relaxed) ? "" : "Reached step limit");
            set_state(AgentState::LISTENING, standby_detail, true);
        }
    }

    if (stop_requested_.load(std::memory_order_relaxed)) {
        std::string reason;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            reason = stop_reason_.empty() ? "Stopped by user" : stop_reason_;
        }
        const std::string terminal = takeover_triggered_.load(std::memory_order_relaxed) ? "takeover" : "idle";
        finish_session(live_session, reason, terminal);
        return;
    }

    if (!finished_ok) {
        final_summary = "Reached maximum step limit (" + std::to_string(max_steps) + " steps).";
        tts_client_.speak_async("I reached the step limit. Let me know if you want me to continue.");
        finish_session(false, final_summary, "error");
    }
}

} // namespace sasayaku
