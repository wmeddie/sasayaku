#pragma once

#include <atomic>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace sasayaku {

struct OpenAIConfig {
    std::string base_url = "https://api.openai.com/v1";
    std::string api_key;
    std::string model = "gpt-4o-mini";
    float temperature = 0.7f;
    int max_tokens = 2048;
    int timeout_seconds = 30;
};

struct ChatMessage {
    std::string role;  // "system", "user", "assistant"
    std::string content;
};

struct ContentPart {
    enum class Type { TEXT, IMAGE_URL };
    Type type = Type::TEXT;
    std::string text;
    std::string image_url;  // e.g. "data:image/jpeg;base64,..."

    static ContentPart make_text(const std::string& t) {
        ContentPart p;
        p.type = Type::TEXT;
        p.text = t;
        return p;
    }

    static ContentPart make_image_data_url(const std::string& mime, const std::string& base64_data) {
        ContentPart p;
        p.type = Type::IMAGE_URL;
        p.image_url = "data:" + mime + ";base64," + base64_data;
        return p;
    }
};

struct ToolCall {
    std::string id;
    std::string name;
    std::string arguments_json;
};

struct RichMessage {
    std::string role;  // "system", "user", "assistant", "tool"
    std::string content;
    std::vector<ContentPart> parts;   // If non-empty, serialized as multimodal content array
    std::vector<ToolCall> tool_calls; // For assistant tool calls
    std::string tool_call_id;         // For role == "tool"
    std::string name;                 // Optional tool name
};

struct ChatResponse {
    bool ok = false;
    bool cancelled = false;
    std::string content;
    std::string reasoning_content;
    std::vector<ToolCall> tool_calls;
    std::string finish_reason;
    std::string error;
};

struct ChatOptions {
    std::string tools_json;  // Raw JSON array of OpenAI tool definitions
    std::string tool_choice = "auto";
    std::optional<bool> enable_thinking;  // Sets chat_template_kwargs.enable_thinking
    std::optional<int> max_tokens_override;
    std::optional<float> temperature_override;
    const std::atomic<bool>* cancel_flag = nullptr;
};

using StreamCallback = std::function<void(const std::string& chunk)>;

class OpenAIClient {
public:
    OpenAIClient();
    ~OpenAIClient();

    // Configure client
    void configure(const OpenAIConfig& config);

    // Simple completion request
    std::string complete(
        const std::string& prompt,
        std::string* error = nullptr
    );

    // Chat completion with message history
    std::string chat_complete(
        const std::vector<ChatMessage>& messages,
        std::string* error = nullptr
    );

    // Multimodal / tool-calling chat completion with optional cancellation
    ChatResponse chat_complete_rich(
        const std::vector<RichMessage>& messages,
        const ChatOptions& options = {}
    );

    // Streaming completion
    bool complete_stream(
        const std::string& prompt,
        StreamCallback callback,
        std::string* error = nullptr
    );

    // Test connection
    bool test_connection(std::string* error = nullptr);

private:
    OpenAIConfig config_;

    std::string make_request(
        const std::string& endpoint,
        const std::string& json_body,
        std::string* error,
        const std::atomic<bool>* cancel_flag = nullptr,
        bool* out_cancelled = nullptr
    );

    std::string build_chat_json(const std::vector<ChatMessage>& messages);
    std::string build_rich_chat_json(
        const std::vector<RichMessage>& messages,
        const ChatOptions& options
    );
};

} // namespace sasayaku
