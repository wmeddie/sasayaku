#include "tts_client.hpp"
#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cctype>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <sys/wait.h>
#include <unistd.h>

using json = nlohmann::json;

namespace sasayaku {

struct TtsCancelContext {
    const std::atomic<bool>* internal_cancel = nullptr;
    const std::atomic<bool>* external_cancel = nullptr;
};

static size_t tts_write_cb(void* contents, size_t size, size_t nmemb, void* userp) {
    size_t total = size * nmemb;
    auto* bytes = static_cast<std::string*>(userp);
    bytes->append(static_cast<char*>(contents), total);
    return total;
}

static size_t tts_header_cb(char* buffer, size_t size, size_t nitems, void* userp) {
    size_t total = size * nitems;
    auto* content_type = static_cast<std::string*>(userp);
    std::string line(buffer, total);
    std::string lower = line;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const std::string prefix = "content-type:";
    if (lower.rfind(prefix, 0) == 0) {
        std::string val = lower.substr(prefix.size());
        auto first = val.find_first_not_of(" \t");
        if (first != std::string::npos) {
            auto last = val.find_last_not_of(" \t\r\n");
            *content_type = val.substr(first, last - first + 1);
        }
    }
    return total;
}

static int tts_xferinfo_cb(
    void* clientp,
    curl_off_t, curl_off_t, curl_off_t, curl_off_t
) {
    auto* ctx = static_cast<const TtsCancelContext*>(clientp);
    if (!ctx) return 0;
    if ((ctx->internal_cancel && ctx->internal_cancel->load(std::memory_order_relaxed)) ||
        (ctx->external_cancel && ctx->external_cancel->load(std::memory_order_relaxed))) {
        return 1;
    }
    return 0;
}

static std::string get_tts_temp_dir() {
    const char* runtime = std::getenv("XDG_RUNTIME_DIR");
    std::string dir = (runtime && runtime[0] == '/')
        ? (std::string(runtime) + "/sasayaku")
        : "/tmp/sasayaku";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

TtsClient::TtsClient() {
    static std::once_flag once;
    std::call_once(once, []() { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

TtsClient::~TtsClient() {
    stop_playback();
    std::lock_guard<std::mutex> lock(worker_mutex_);
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
}

void TtsClient::configure(const TtsConfig& config) {
    std::lock_guard<std::mutex> lock(config_mutex_);
    config_ = config;
    while (!config_.url.empty() && config_.url.back() == '/') {
        config_.url.pop_back();
    }
}

bool TtsClient::is_enabled() const {
    std::lock_guard<std::mutex> lock(config_mutex_);
    return config_.enabled && !config_.url.empty();
}

uint64_t TtsClient::now_monotonic_ms() {
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

bool TtsClient::is_speaking() const {
    if (playing_.load(std::memory_order_relaxed)) {
        return true;
    }
    uint64_t end_ms = last_playback_end_ms_.load(std::memory_order_relaxed);
    if (end_ms == 0) return false;
    uint64_t now = now_monotonic_ms();
    return now >= end_ms && (now - end_ms) < 280;
}

void TtsClient::kill_player_locked() {
    pid_t pid = player_pid_.exchange(-1, std::memory_order_acq_rel);
    if (pid > 0) {
        ::kill(pid, SIGTERM);
    }
}

void TtsClient::stop_playback() {
    cancel_flag_.store(true, std::memory_order_release);
    kill_player_locked();
}

void TtsClient::speak_async(const std::string& text) {
    if (text.find_first_not_of(" \t\r\n") == std::string::npos) {
        return;
    }
    if (!is_enabled()) {
        return;
    }

    stop_playback();
    std::lock_guard<std::mutex> lock(worker_mutex_);
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
    cancel_flag_.store(false, std::memory_order_release);
    worker_thread_ = std::thread([this, text]() {
        speak_sync(text, nullptr);
    });
}

bool TtsClient::speak_sync(const std::string& text, const std::atomic<bool>* external_cancel) {
    if (text.find_first_not_of(" \t\r\n") == std::string::npos) {
        return false;
    }

    TtsConfig cfg;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        cfg = config_;
    }
    if (!cfg.enabled || cfg.url.empty()) {
        return false;
    }

    if (cancel_flag_.load(std::memory_order_relaxed) ||
        (external_cancel && external_cancel->load(std::memory_order_relaxed))) {
        return false;
    }

    std::string path;
    bool is_wav = false;
    std::string error;
    if (!synthesize_to_file(cfg, text, path, is_wav, external_cancel, &error)) {
        if (!error.empty() && error != "Cancelled") {
            std::cerr << "[tts] OmniVoice synth failed: " << error << std::endl;
        }
        return false;
    }

    bool ok = play_file(path, is_wav, external_cancel);
    std::error_code ec;
    std::filesystem::remove(path, ec);
    return ok;
}

bool TtsClient::synthesize_to_file(
    const TtsConfig& cfg,
    const std::string& text,
    std::string& out_path,
    bool& out_is_wav,
    const std::atomic<bool>* external_cancel,
    std::string* error
) {
    CURL* curl = curl_easy_init();
    if (!curl) {
        if (error) *error = "Failed to initialize CURL";
        return false;
    }

    std::string endpoint = cfg.url;
    if (endpoint.size() < 6 || endpoint.substr(endpoint.size() - 6) != "/synth") {
        endpoint += "/synth";
    }

    json body;
    body["text"] = text;
    if (!cfg.voice_id.empty()) {
        body["voiceId"] = cfg.voice_id;
    }
    float clamped_speed = std::max(0.8f, std::min(1.2f, cfg.speed));
    body["speed"] = clamped_speed;
    std::string body_str = body.dump();

    std::string audio_bytes;
    std::string content_type;
    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/json");

    TtsCancelContext cancel_ctx{&cancel_flag_, external_cancel};

    curl_easy_setopt(curl, CURLOPT_URL, endpoint.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body_str.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body_str.size()));
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, tts_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &audio_bytes);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, tts_header_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &content_type);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, static_cast<long>(std::max(3, cfg.timeout_seconds)));
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 4L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, tts_xferinfo_cb);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &cancel_ctx);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (res == CURLE_ABORTED_BY_CALLBACK ||
        cancel_flag_.load(std::memory_order_relaxed) ||
        (external_cancel && external_cancel->load(std::memory_order_relaxed))) {
        if (error) *error = "Cancelled";
        return false;
    }
    if (res != CURLE_OK) {
        if (error) *error = curl_easy_strerror(res);
        return false;
    }
    if (http_code < 200 || http_code >= 300) {
        if (error) *error = "HTTP " + std::to_string(http_code);
        return false;
    }
    if (audio_bytes.size() < 16) {
        if (error) *error = "Empty audio response";
        return false;
    }

    out_is_wav = (content_type.find("wav") != std::string::npos) ||
                 (audio_bytes.size() >= 4 && audio_bytes.compare(0, 4, "RIFF") == 0);
    const std::string ext = out_is_wav ? ".wav" : ".mp3";
    const uint64_t id = ++seq_;
    out_path = get_tts_temp_dir() + "/tts_" + std::to_string(getpid()) + "_" + std::to_string(id) + ext;

    std::ofstream out(out_path, std::ios::binary);
    if (!out.is_open()) {
        if (error) *error = "Could not open temp audio file";
        return false;
    }
    out.write(audio_bytes.data(), static_cast<std::streamsize>(audio_bytes.size()));
    out.close();
    return true;
}

bool TtsClient::play_file(const std::string& path, bool is_wav, const std::atomic<bool>* external_cancel) {
    if (cancel_flag_.load(std::memory_order_relaxed) ||
        (external_cancel && external_cancel->load(std::memory_order_relaxed))) {
        return false;
    }

    pid_t pid = ::fork();
    if (pid < 0) {
        return false;
    }
    if (pid == 0) {
        // Child process: silence stdout/stderr and exec PipeWire / ffplay player.
        FILE* devnull = std::fopen("/dev/null", "w");
        if (devnull) {
            dup2(fileno(devnull), STDOUT_FILENO);
            dup2(fileno(devnull), STDERR_FILENO);
            std::fclose(devnull);
        }
        if (is_wav) {
            execlp("pw-play", "pw-play", path.c_str(), nullptr);
            execlp("ffplay", "ffplay", "-nodisp", "-autoexit", "-loglevel", "quiet", path.c_str(), nullptr);
            execlp("aplay", "aplay", "-q", path.c_str(), nullptr);
        } else {
            execlp("ffplay", "ffplay", "-nodisp", "-autoexit", "-loglevel", "quiet", path.c_str(), nullptr);
            execlp("pw-play", "pw-play", path.c_str(), nullptr);
        }
        _exit(127);
    }

    playing_.store(true, std::memory_order_release);
    player_pid_.store(pid, std::memory_order_release);

    int status = 0;
    bool killed = false;
    while (true) {
        pid_t w = ::waitpid(pid, &status, WNOHANG);
        if (w == pid || w < 0) {
            break;
        }
        bool should_cancel = cancel_flag_.load(std::memory_order_relaxed) ||
                             (external_cancel && external_cancel->load(std::memory_order_relaxed));
        if (should_cancel && !killed) {
            killed = true;
            ::kill(pid, SIGTERM);
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
            if (::waitpid(pid, &status, WNOHANG) == 0) {
                ::kill(pid, SIGKILL);
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    player_pid_.store(-1, std::memory_order_release);
    playing_.store(false, std::memory_order_release);
    last_playback_end_ms_.store(now_monotonic_ms(), std::memory_order_release);

    return !killed && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

} // namespace sasayaku
