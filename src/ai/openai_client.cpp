#include "openai_client.hpp"
#include "prompt_templates.hpp"
#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <mutex>
#include <sstream>

using json = nlohmann::json;

namespace sasayaku {

static void ensure_curl_initialized() {
    static std::once_flag curl_init_once;
    std::call_once(curl_init_once, []() {
        curl_global_init(CURL_GLOBAL_DEFAULT);
    });
}

// libcurl write callback
static size_t write_callback(void* contents, size_t size, size_t nmemb, void* userp) {
    size_t total_size = size * nmemb;
    auto* str = static_cast<std::string*>(userp);
    str->append(static_cast<char*>(contents), total_size);
    return total_size;
}

static int xferinfo_cancel_callback(
    void* clientp,
    curl_off_t /*dltotal*/,
    curl_off_t /*dlnow*/,
    curl_off_t /*ultotal*/,
    curl_off_t /*ulnow*/
) {
    auto* cancel_flag = static_cast<const std::atomic<bool>*>(clientp);
    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        return 1;  // Abort transfer
    }
    return 0;
}

OpenAIClient::OpenAIClient() {
    ensure_curl_initialized();
}

OpenAIClient::~OpenAIClient() = default;

void OpenAIClient::configure(const OpenAIConfig& config) {
    config_ = config;
    while (!config_.base_url.empty() && config_.base_url.back() == '/')
        config_.base_url.pop_back();
}

std::string OpenAIClient::complete(
    const std::string& prompt,
    std::string* error
) {
    std::vector<ChatMessage> messages = {
        {"user", prompt}
    };

    return chat_complete(messages, error);
}

std::string OpenAIClient::chat_complete(
    const std::vector<ChatMessage>& messages,
    std::string* error
) {
    if (error) error->clear();
    std::string json_body = build_chat_json(messages);
    std::string endpoint = config_.base_url + "/chat/completions";

    std::string response = make_request(endpoint, json_body, error);

    if (response.empty()) {
        return "";
    }

    try {
        json response_json = json::parse(response);

        if (response_json.contains("error")) {
            if (error) {
                if (response_json["error"].is_object() && response_json["error"].contains("message")) {
                    *error = "API error: " + response_json["error"]["message"].get<std::string>();
                } else {
                    *error = "API error: " + response_json["error"].dump();
                }
            }
            return "";
        }

        if (response_json.contains("choices") && !response_json["choices"].empty()) {
            auto& choice = response_json["choices"][0];
            if (choice.contains("message") && choice["message"].contains("content") &&
                choice["message"]["content"].is_string()) {
                return choice["message"]["content"].get<std::string>();
            }
        }

        if (error) {
            *error = "Unexpected response format";
        }
        return "";

    } catch (const json::exception& e) {
        if (error) {
            *error = std::string("JSON parse error: ") + e.what();
        }
        return "";
    }
}

ChatResponse OpenAIClient::chat_complete_rich(
    const std::vector<RichMessage>& messages,
    const ChatOptions& options
) {
    ChatResponse result;
    std::string json_body;
    try {
        json_body = build_rich_chat_json(messages, options);
    } catch (const json::exception& e) {
        result.error = std::string("Request JSON error: ") + e.what();
        return result;
    }

    std::string endpoint = config_.base_url + "/chat/completions";
    std::string req_error;
    bool cancelled = false;
    std::string response = make_request(endpoint, json_body, &req_error, options.cancel_flag, &cancelled);

    if (cancelled) {
        result.cancelled = true;
        result.error = "Request cancelled";
        return result;
    }
    if (response.empty()) {
        result.error = req_error.empty() ? "Empty response from model server" : req_error;
        return result;
    }

    try {
        json response_json = json::parse(response);
        if (response_json.contains("error")) {
            if (response_json["error"].is_object() && response_json["error"].contains("message")) {
                result.error = "API error: " + response_json["error"]["message"].get<std::string>();
            } else {
                result.error = "API error: " + response_json["error"].dump();
            }
            return result;
        }

        if (!response_json.contains("choices") || response_json["choices"].empty()) {
            result.error = "No choices in model response";
            return result;
        }

        const auto& choice = response_json["choices"][0];
        if (choice.contains("finish_reason") && choice["finish_reason"].is_string()) {
            result.finish_reason = choice["finish_reason"].get<std::string>();
        }

        if (choice.contains("message") && choice["message"].is_object()) {
            const auto& msg = choice["message"];
            if (msg.contains("content") && msg["content"].is_string()) {
                result.content = msg["content"].get<std::string>();
            }
            if (msg.contains("reasoning_content") && msg["reasoning_content"].is_string()) {
                result.reasoning_content = msg["reasoning_content"].get<std::string>();
            }
            if (msg.contains("tool_calls") && msg["tool_calls"].is_array()) {
                for (const auto& tc : msg["tool_calls"]) {
                    ToolCall parsed;
                    if (tc.contains("id") && tc["id"].is_string()) {
                        parsed.id = tc["id"].get<std::string>();
                    }
                    if (tc.contains("function") && tc["function"].is_object()) {
                        const auto& fn = tc["function"];
                        if (fn.contains("name") && fn["name"].is_string()) {
                            parsed.name = fn["name"].get<std::string>();
                        }
                        if (fn.contains("arguments")) {
                            if (fn["arguments"].is_string()) {
                                parsed.arguments_json = fn["arguments"].get<std::string>();
                            } else {
                                parsed.arguments_json = fn["arguments"].dump();
                            }
                        }
                    }
                    if (!parsed.name.empty()) {
                        result.tool_calls.push_back(std::move(parsed));
                    }
                }
            }
        }

        result.ok = true;
        return result;
    } catch (const json::exception& e) {
        result.error = std::string("JSON parse error: ") + e.what();
        return result;
    }
}

bool OpenAIClient::complete_stream(
    const std::string& prompt,
    StreamCallback callback,
    std::string* error
) {
    // TODO: Implement streaming support
    if (error) {
        *error = "Streaming not yet implemented";
    }
    return false;
}

bool OpenAIClient::test_connection(std::string* error) {
    std::string test_prompt = "Say 'OK' if you can hear me.";
    std::string result = complete(test_prompt, error);
    return !result.empty();
}

std::string OpenAIClient::make_request(
    const std::string& endpoint,
    const std::string& json_body,
    std::string* error,
    const std::atomic<bool>* cancel_flag,
    bool* out_cancelled
) {
    if (out_cancelled) *out_cancelled = false;
    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        if (out_cancelled) *out_cancelled = true;
        if (error) *error = "Cancelled";
        return "";
    }

    CURL* curl = curl_easy_init();
    if (!curl) {
        if (error) {
            *error = "Failed to initialize CURL";
        }
        return "";
    }

    std::string response;
    struct curl_slist* headers = nullptr;

    // Set headers
    headers = curl_slist_append(headers, "Content-Type: application/json");
    if (!config_.api_key.empty()) {
        std::string auth_header = "Authorization: Bearer " + config_.api_key;
        headers = curl_slist_append(headers, auth_header.c_str());
    }

    // Set curl options
    curl_easy_setopt(curl, CURLOPT_URL, endpoint.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, json_body.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(json_body.size()));
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, config_.timeout_seconds);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    if (cancel_flag) {
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, xferinfo_cancel_callback);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, const_cast<std::atomic<bool>*>(cancel_flag));
    }

    // Perform request
    CURLcode res = curl_easy_perform(curl);

    if (res != CURLE_OK) {
        if (res == CURLE_ABORTED_BY_CALLBACK ||
            (cancel_flag && cancel_flag->load(std::memory_order_relaxed))) {
            if (out_cancelled) *out_cancelled = true;
            if (error) *error = "Request cancelled";
        } else if (error) {
            *error = std::string("CURL error: ") + curl_easy_strerror(res);
        }
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
        return "";
    }

    // Check HTTP status code
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (http_code < 200 || http_code >= 300) {
        if (error) {
            *error = "HTTP error " + std::to_string(http_code) + ": " + response;
        }
        return "";
    }

    return response;
}

std::string OpenAIClient::build_chat_json(const std::vector<ChatMessage>& messages) {
    json j;
    j["model"] = config_.model;
    j["temperature"] = config_.temperature;
    j["max_tokens"] = config_.max_tokens;

    json messages_array = json::array();
    for (const auto& msg : messages) {
        json msg_obj;
        msg_obj["role"] = msg.role;
        msg_obj["content"] = msg.content;
        messages_array.push_back(msg_obj);
    }
    j["messages"] = messages_array;

    return j.dump();
}

std::string OpenAIClient::build_rich_chat_json(
    const std::vector<RichMessage>& messages,
    const ChatOptions& options
) {
    json j;
    j["model"] = config_.model;
    j["temperature"] = options.temperature_override.value_or(config_.temperature);
    j["max_tokens"] = options.max_tokens_override.value_or(config_.max_tokens);

    json messages_array = json::array();
    for (const auto& msg : messages) {
        json msg_obj;
        msg_obj["role"] = msg.role;

        if (!msg.parts.empty()) {
            json content_arr = json::array();
            for (const auto& part : msg.parts) {
                if (part.type == ContentPart::Type::IMAGE_URL) {
                    content_arr.push_back({
                        {"type", "image_url"},
                        {"image_url", {{"url", part.image_url}}}
                    });
                } else {
                    content_arr.push_back({
                        {"type", "text"},
                        {"text", part.text}
                    });
                }
            }
            msg_obj["content"] = std::move(content_arr);
        } else if (msg.role == "assistant" && !msg.tool_calls.empty() && msg.content.empty()) {
            msg_obj["content"] = nullptr;
        } else {
            msg_obj["content"] = msg.content;
        }

        if (!msg.tool_calls.empty()) {
            json calls = json::array();
            for (const auto& tc : msg.tool_calls) {
                calls.push_back({
                    {"id", tc.id},
                    {"type", "function"},
                    {"function", {
                        {"name", tc.name},
                        {"arguments", tc.arguments_json.empty() ? "{}" : tc.arguments_json}
                    }}
                });
            }
            msg_obj["tool_calls"] = std::move(calls);
        }

        if (!msg.tool_call_id.empty()) {
            msg_obj["tool_call_id"] = msg.tool_call_id;
        }
        if (!msg.name.empty()) {
            msg_obj["name"] = msg.name;
        }

        messages_array.push_back(std::move(msg_obj));
    }
    j["messages"] = std::move(messages_array);

    if (!options.tools_json.empty()) {
        j["tools"] = json::parse(options.tools_json);
        if (!options.tool_choice.empty()) {
            j["tool_choice"] = options.tool_choice;
        }
    }

    if (options.enable_thinking.has_value()) {
        j["chat_template_kwargs"] = {
            {"enable_thinking", *options.enable_thinking}
        };
    }

    return j.dump();
}

} // namespace sasayaku
