#pragma once

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <sys/types.h>

namespace sasayaku {

struct TtsConfig {
    bool enabled = false;
    std::string url = "http://localhost:8091";
    std::string voice_id = "default";
    float speed = 1.0f;
    int timeout_seconds = 15;
};

// Interruptible OmniVoice-compatible HTTP TTS client.
// Compatible with scripts/omnivoice_server.py (audio/wav) and other
// /synth HTTP TTS servers returning audio/wav or audio/mpeg.
class TtsClient {
public:
    TtsClient();
    ~TtsClient();

    void configure(const TtsConfig& config);
    bool is_enabled() const;

    // Synthesize and play asynchronously (interrupting any previous utterance).
    void speak_async(const std::string& text);

    // Synthesize and play synchronously until complete or interrupted.
    bool speak_sync(const std::string& text, const std::atomic<bool>* external_cancel = nullptr);

    // Immediately abort any in-flight HTTP synth and kill audio playback.
    void stop_playback();

    // True while audio is playing (plus a brief echo tail window for VAD gating).
    bool is_speaking() const;

private:
    TtsConfig config_;
    mutable std::mutex config_mutex_;

    std::atomic<bool> cancel_flag_{false};
    std::atomic<bool> playing_{false};
    std::atomic<pid_t> player_pid_{-1};
    std::atomic<uint64_t> last_playback_end_ms_{0};
    std::atomic<uint64_t> seq_{0};

    std::mutex worker_mutex_;
    std::thread worker_thread_;

    bool synthesize_to_file(
        const TtsConfig& cfg,
        const std::string& text,
        std::string& out_path,
        bool& out_is_wav,
        const std::atomic<bool>* external_cancel,
        std::string* error
    );

    bool play_file(const std::string& path, bool is_wav, const std::atomic<bool>* external_cancel);
    void kill_player_locked();
    static uint64_t now_monotonic_ms();
};

} // namespace sasayaku
