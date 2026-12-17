#pragma once

#include <cstdint>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace sasayaku {

struct ReactionAction {
    std::string type;       // press_key, type_text, left_click, double_click, right_click,
                            // scroll, focus_window, launch_app, web_search, open_path,
                            // system_control, wait, clear_annotations
    std::string args_json;  // JSON object of normalized arguments (may contain {slot} templates)
    int repeat = 1;         // Static repeat count (or overridden by repeat_slot)
    std::string repeat_slot; // Optional capture slot name for dynamic repeat count (e.g. "count")
};

struct TriggerPart {
    bool is_slot = false;
    bool is_int_slot = false;   // e.g. {count:int} or {n:number}
    std::string text;           // lowercase literal token OR slot name
};

struct ReactionRule {
    std::string id;
    std::vector<std::string> triggers;                      // Raw trigger phrases / templates
    std::vector<std::vector<TriggerPart>> compiled_triggers; // Compiled literal/slot patterns
    std::vector<ReactionAction> actions;                    // 1..N composite macro actions
    std::string speak;                                      // Optional brief spoken ack (supports {slot})
    int cooldown_ms = 120;
    bool clear_after_match = false;
    bool escalate_after = false;
    std::vector<ReactionRule> next_rules;                   // Optional child branch (tree transition)
    uint64_t last_fired_ms = 0;
};

struct ReactionMatch {
    bool matched = false;
    bool escalate_after = false;
    std::string context_label;
    std::vector<std::string> matched_rule_ids;
    std::map<std::string, std::string> captures;            // Captured {slot} values from speech
    std::vector<ReactionAction> actions;                    // Fully substituted & expanded macro actions
    std::string speak;                                      // Fully substituted spoken ack
};

class ReactionTreeManager {
public:
    ReactionTreeManager() = default;

    // Install or merge a reaction tree from parsed rules (after coordinate mapping).
    bool set_tree(
        const std::string& context_label,
        const std::string& window_match,
        int ttl_seconds,
        bool replace,
        std::vector<ReactionRule> rules,
        uint64_t now_ms
    );

    void clear();

    // Mark window context uncertain (e.g. after physical mouse takeover when live context is unavailable).
    void mark_window_changed(uint64_t now_ms);

    // Returns true if the tree is currently active and valid for the given window.
    bool is_armed_for(
        const std::string& active_title,
        const std::string& active_class,
        bool context_live,
        uint64_t now_ms
    ) const;

    bool has_rules() const { return !rules_.empty(); }
    const std::string& context_label() const { return context_label_; }
    const std::string& window_match() const { return window_match_; }
    size_t rule_count() const { return rules_.size(); }

    // Match an entire spoken utterance against the active reaction tree.
    // Supports:
    //   - Single & chained literal commands ("up, left, right", "Can you go up?")
    //   - Parameterized composite macros with {slot} and {count:int} captures
    //     (e.g. "go to {site}", "tweet {message}", "left {count:int} times")
    //   - Action-level repeat expansion and recursive {slot} JSON substitution
    //   - Hierarchical next_rules tree transitions
    ReactionMatch match_utterance(
        const std::string& transcript,
        const std::string& active_title,
        const std::string& active_class,
        bool context_live,
        uint64_t now_ms
    );

    // Compact 1-line summary for injecting into LLM prompts.
    std::string describe_for_prompt() const;

    // Helpers exposed for parsing/testing.
    static std::vector<std::string> tokenize(const std::string& text);
    static bool parse_spoken_int(const std::string& text, int& out_val);
    static void prepare_rule(ReactionRule& rule);

private:
    std::string context_label_;
    std::string window_match_;
    int ttl_seconds_ = 300;
    uint64_t created_ms_ = 0;
    uint64_t last_used_ms_ = 0;
    bool window_uncertain_ = false;
    std::vector<ReactionRule> rules_;

    bool is_expired(uint64_t now_ms) const;
    bool window_matches(const std::string& active_title, const std::string& active_class, bool context_live) const;
};

} // namespace sasayaku
