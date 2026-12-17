#include "reaction_tree.hpp"
#include <algorithm>
#include <cctype>
#include <sstream>
#include <unordered_map>

using json = nlohmann::json;

namespace sasayaku {

namespace {

struct SpannedToken {
    std::string norm;
    size_t start = 0;
    size_t end = 0;
};

std::string to_lower_ascii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string trim_ws(const std::string& s) {
    auto f = s.find_first_not_of(" \t\r\n");
    if (f == std::string::npos) return "";
    auto l = s.find_last_not_of(" \t\r\n");
    return s.substr(f, l - f + 1);
}

bool is_leading_filler_single(const std::string& w) {
    return w == "please" || w == "okay" || w == "ok" || w == "hey" || w == "now" || w == "just";
}

bool is_connector_word(const std::string& w) {
    return w == "and" || w == "then" || w == "please" || w == "now";
}

std::vector<SpannedToken> tokenize_spanned(const std::string& text) {
    std::vector<SpannedToken> out;
    size_t i = 0;
    const size_t n = text.size();
    while (i < n) {
        while (i < n && !std::isalnum(static_cast<unsigned char>(text[i]))) {
            ++i;
        }
        if (i >= n) break;
        size_t start = i;
        std::string norm;
        while (i < n) {
            unsigned char c = static_cast<unsigned char>(text[i]);
            if (std::isalnum(c)) {
                norm.push_back(static_cast<char>(std::tolower(c)));
                ++i;
            } else if (c == '\'' && i + 1 < n && std::isalnum(static_cast<unsigned char>(text[i + 1]))) {
                // Keep contractions together ("let's" -> "lets")
                ++i;
            } else {
                break;
            }
        }
        if (!norm.empty()) {
            out.push_back({std::move(norm), start, i});
        }
    }
    return out;
}

// Parse a trigger pattern string such as "go left {count:int} times" or "tweet {message}"
std::vector<TriggerPart> compile_trigger_pattern(const std::string& raw) {
    std::vector<TriggerPart> parts;
    size_t i = 0;
    const size_t n = raw.size();
    while (i < n) {
        if (raw[i] == '{') {
            size_t close = raw.find('}', i + 1);
            if (close != std::string::npos) {
                std::string spec = trim_ws(raw.substr(i + 1, close - i - 1));
                std::string name = spec;
                bool is_int = false;
                auto colon = spec.find(':');
                if (colon != std::string::npos) {
                    name = trim_ws(spec.substr(0, colon));
                    std::string ty = to_lower_ascii(trim_ws(spec.substr(colon + 1)));
                    if (ty == "int" || ty == "integer" || ty == "number" || ty == "num") {
                        is_int = true;
                    }
                }
                if (!name.empty()) {
                    TriggerPart p;
                    p.is_slot = true;
                    p.is_int_slot = is_int;
                    p.text = name;
                    parts.push_back(std::move(p));
                }
                i = close + 1;
                continue;
            }
        }
        // Literal chunk up to next '{'
        size_t next_brace = raw.find('{', i);
        std::string chunk = raw.substr(i, next_brace == std::string::npos ? n - i : next_brace - i);
        for (const auto& tok : tokenize_spanned(chunk)) {
            TriggerPart p;
            p.is_slot = false;
            p.text = tok.norm;
            parts.push_back(std::move(p));
        }
        if (next_brace == std::string::npos) break;
        i = next_brace;
    }

    // Safety guard: reject patterns with zero literal anchor words (e.g. bare "{anything}")
    // and reject adjacent consecutive slots (ambiguous split).
    bool has_literal = false;
    for (size_t k = 0; k < parts.size(); ++k) {
        if (!parts[k].is_slot) {
            has_literal = true;
        } else if (k > 0 && parts[k - 1].is_slot) {
            return {};
        }
    }
    if (!has_literal) return {};
    return parts;
}

bool pattern_has_slots(const std::vector<TriggerPart>& pat) {
    for (const auto& p : pat) {
        if (p.is_slot) return true;
    }
    return false;
}

size_t count_literals(const std::vector<TriggerPart>& pat) {
    size_t c = 0;
    for (const auto& p : pat) {
        if (!p.is_slot) ++c;
    }
    return c;
}

// Match a parameterized pattern against tokens[start .. tokens.size()) completely.
// Captures preserve original casing/punctuation slices from `raw_text`.
bool match_template_recursive(
    const std::vector<TriggerPart>& pat,
    size_t pi,
    const std::vector<SpannedToken>& tokens,
    size_t ti,
    const std::string& raw_text,
    std::map<std::string, std::string>& captures
) {
    if (pi == pat.size()) {
        return ti == tokens.size();
    }

    const auto& part = pat[pi];
    if (!part.is_slot) {
        if (ti < tokens.size() && tokens[ti].norm == part.text) {
            return match_template_recursive(pat, pi + 1, tokens, ti + 1, raw_text, captures);
        }
        return false;
    }

    // Slot matches 1 or more tokens (or exactly 1 token for :int slots)
    const size_t remaining_literals = [&]() {
        size_t r = 0;
        for (size_t k = pi + 1; k < pat.size(); ++k) {
            ++r;  // each remaining part needs at least 1 token
        }
        return r;
    }();
    if (ti + 1 + remaining_literals > tokens.size()) {
        return false;
    }

    const size_t max_end = part.is_int_slot
        ? std::min(tokens.size() - remaining_literals, ti + 1)
        : (tokens.size() - remaining_literals);

    // If this is the final part of the pattern, it consumes all remaining tokens.
    const size_t min_end = (pi + 1 == pat.size()) ? tokens.size() : (ti + 1);

    for (size_t end_ti = min_end; end_ti <= max_end; ++end_ti) {
        std::string slice = raw_text.substr(tokens[ti].start, tokens[end_ti - 1].end - tokens[ti].start);
        slice = trim_ws(slice);
        if (slice.empty()) continue;

        if (part.is_int_slot) {
            int parsed_int = 0;
            if (!ReactionTreeManager::parse_spoken_int(slice, parsed_int)) {
                continue;
            }
        }

        auto saved = captures;
        captures[part.text] = slice;
        if (match_template_recursive(pat, pi + 1, tokens, end_ti, raw_text, captures)) {
            return true;
        }
        captures = std::move(saved);
    }
    return false;
}

std::string substitute_placeholders(
    const std::string& input,
    const std::map<std::string, std::string>& captures
) {
    if (captures.empty() || input.find('{') == std::string::npos) {
        return input;
    }
    std::string out;
    out.reserve(input.size());
    size_t i = 0;
    while (i < input.size()) {
        if (input[i] == '{') {
            size_t close = input.find('}', i + 1);
            if (close != std::string::npos) {
                std::string spec = trim_ws(input.substr(i + 1, close - i - 1));
                auto colon = spec.find(':');
                std::string key = trim_ws(colon == std::string::npos ? spec : spec.substr(0, colon));
                auto it = captures.find(key);
                if (it != captures.end()) {
                    out += it->second;
                    i = close + 1;
                    continue;
                }
            }
        }
        out.push_back(input[i]);
        ++i;
    }
    return out;
}

void substitute_json_values(json& node, const std::map<std::string, std::string>& captures) {
    if (node.is_object()) {
        for (auto it = node.begin(); it != node.end(); ++it) {
            const std::string key = it.key();
            auto& val = it.value();
            if (val.is_string()) {
                std::string raw = val.get<std::string>();
                std::string replaced = substitute_placeholders(raw, captures);
                // Convert pure placeholder values on numeric fields into integers
                if (replaced != raw &&
                    (key == "amount" || key == "repeat" || key == "percent" || key == "ms")) {
                    int n = 0;
                    if (ReactionTreeManager::parse_spoken_int(replaced, n)) {
                        if (key == "repeat") n = std::max(1, std::min(20, n));
                        else if (key == "amount") n = std::max(1, std::min(30, n));
                        else if (key == "percent") n = std::max(1, std::min(100, n));
                        else if (key == "ms") n = std::max(0, std::min(5000, n));
                        val = n;
                        continue;
                    }
                }
                val = std::move(replaced);
            } else {
                substitute_json_values(val, captures);
            }
        }
    } else if (node.is_array()) {
        for (auto& el : node) {
            if (el.is_string()) {
                el = substitute_placeholders(el.get<std::string>(), captures);
            } else {
                substitute_json_values(el, captures);
            }
        }
    }
}

void expand_rule_actions(
    const ReactionRule& rule,
    const std::map<std::string, std::string>& captures,
    std::vector<ReactionAction>& out_actions
) {
    constexpr size_t kMaxExpandedActions = 24;
    for (const auto& act : rule.actions) {
        int rep = std::max(1, std::min(20, act.repeat));
        if (!act.repeat_slot.empty()) {
            auto it = captures.find(act.repeat_slot);
            if (it != captures.end()) {
                int parsed = 1;
                if (ReactionTreeManager::parse_spoken_int(it->second, parsed)) {
                    rep = std::max(1, std::min(20, parsed));
                }
            }
        }

        std::string resolved_args = act.args_json;
        if (!captures.empty() && resolved_args.find('{') != std::string::npos) {
            try {
                json j = json::parse(resolved_args);
                substitute_json_values(j, captures);
                if (j.contains("repeat") && j["repeat"].is_number_integer()) {
                    rep = std::max(1, std::min(20, j["repeat"].get<int>()));
                }
                resolved_args = j.dump();
            } catch (...) {
                resolved_args = substitute_placeholders(resolved_args, captures);
            }
        }

        for (int r = 0; r < rep && out_actions.size() < kMaxExpandedActions; ++r) {
            ReactionAction inst;
            inst.type = act.type;
            inst.args_json = resolved_args;
            inst.repeat = 1;
            out_actions.push_back(std::move(inst));
        }
    }
}

} // namespace

std::vector<std::string> ReactionTreeManager::tokenize(const std::string& text) {
    std::vector<std::string> tokens;
    for (auto& t : tokenize_spanned(text)) {
        tokens.push_back(std::move(t.norm));
    }
    return tokens;
}

bool ReactionTreeManager::parse_spoken_int(const std::string& text, int& out_val) {
    const std::string t = to_lower_ascii(trim_ws(text));
    if (t.empty()) return false;

    // Pure digits?
    bool all_digits = true;
    for (unsigned char c : t) {
        if (!std::isdigit(c)) {
            all_digits = false;
            break;
        }
    }
    if (all_digits) {
        try {
            out_val = std::stoi(t);
            return true;
        } catch (...) {
            return false;
        }
    }

    static const std::unordered_map<std::string, int> kWords = {
        {"once", 1}, {"one", 1}, {"a", 1},
        {"twice", 2}, {"two", 2}, {"couple", 2},
        {"three", 3}, {"four", 4}, {"five", 5},
        {"six", 6}, {"seven", 7}, {"eight", 8},
        {"nine", 9}, {"ten", 10}, {"eleven", 11},
        {"twelve", 12}, {"thirteen", 13}, {"fourteen", 14},
        {"fifteen", 15}, {"sixteen", 16}, {"seventeen", 17},
        {"eighteen", 18}, {"nineteen", 19}, {"twenty", 20},
    };
    auto it = kWords.find(t);
    if (it != kWords.end()) {
        out_val = it->second;
        return true;
    }
    return false;
}

void ReactionTreeManager::prepare_rule(ReactionRule& rule) {
    rule.compiled_triggers.clear();
    for (const auto& trig : rule.triggers) {
        auto compiled = compile_trigger_pattern(trig);
        if (!compiled.empty()) {
            rule.compiled_triggers.push_back(std::move(compiled));
        }
    }
    for (auto& child : rule.next_rules) {
        prepare_rule(child);
    }
}

bool ReactionTreeManager::set_tree(
    const std::string& context_label,
    const std::string& window_match,
    int ttl_seconds,
    bool replace,
    std::vector<ReactionRule> rules,
    uint64_t now_ms
) {
    for (auto& r : rules) {
        prepare_rule(r);
    }
    rules.erase(
        std::remove_if(rules.begin(), rules.end(), [](const ReactionRule& r) {
            return r.compiled_triggers.empty() || r.actions.empty();
        }),
        rules.end());

    if (replace) {
        rules_ = std::move(rules);
        context_label_ = context_label;
        window_match_ = window_match;
        ttl_seconds_ = std::max(10, std::min(3600, ttl_seconds > 0 ? ttl_seconds : 300));
        created_ms_ = now_ms;
        last_used_ms_ = now_ms;
        window_uncertain_ = false;
    } else {
        if (!context_label.empty()) context_label_ = context_label;
        if (!window_match.empty()) window_match_ = window_match;
        if (ttl_seconds > 0) ttl_seconds_ = std::max(10, std::min(3600, ttl_seconds));
        if (created_ms_ == 0) created_ms_ = now_ms;
        last_used_ms_ = now_ms;
        window_uncertain_ = false;
        for (auto& incoming : rules) {
            auto it = std::find_if(rules_.begin(), rules_.end(), [&](const ReactionRule& existing) {
                return !incoming.id.empty() && existing.id == incoming.id;
            });
            if (it != rules_.end()) {
                *it = std::move(incoming);
            } else {
                rules_.push_back(std::move(incoming));
            }
        }
    }

    constexpr size_t kMaxRules = 32;
    if (rules_.size() > kMaxRules) {
        rules_.resize(kMaxRules);
    }
    return !rules_.empty();
}

void ReactionTreeManager::clear() {
    context_label_.clear();
    window_match_.clear();
    rules_.clear();
    created_ms_ = 0;
    last_used_ms_ = 0;
    window_uncertain_ = false;
}

void ReactionTreeManager::mark_window_changed(uint64_t /*now_ms*/) {
    window_uncertain_ = true;
}

bool ReactionTreeManager::is_expired(uint64_t now_ms) const {
    if (rules_.empty()) return true;
    if (ttl_seconds_ <= 0) return false;
    const uint64_t ref = last_used_ms_ > 0 ? last_used_ms_ : created_ms_;
    return now_ms > ref && (now_ms - ref) > static_cast<uint64_t>(ttl_seconds_) * 1000ULL;
}

bool ReactionTreeManager::window_matches(
    const std::string& active_title,
    const std::string& active_class,
    bool context_live
) const {
    if (window_match_.empty()) {
        return true;
    }
    if (!context_live) {
        return !window_uncertain_;
    }
    const std::string needle = to_lower_ascii(window_match_);
    const std::string title_l = to_lower_ascii(active_title);
    const std::string class_l = to_lower_ascii(active_class);
    return title_l.find(needle) != std::string::npos ||
           class_l.find(needle) != std::string::npos;
}

bool ReactionTreeManager::is_armed_for(
    const std::string& active_title,
    const std::string& active_class,
    bool context_live,
    uint64_t now_ms
) const {
    if (is_expired(now_ms)) return false;
    return window_matches(active_title, active_class, context_live);
}

ReactionMatch ReactionTreeManager::match_utterance(
    const std::string& transcript,
    const std::string& active_title,
    const std::string& active_class,
    bool context_live,
    uint64_t now_ms
) {
    ReactionMatch result;
    if (is_expired(now_ms)) {
        clear();
        return result;
    }
    if (!window_matches(active_title, active_class, context_live)) {
        return result;
    }

    std::vector<SpannedToken> tokens = tokenize_spanned(transcript);
    if (tokens.empty()) {
        return result;
    }

    auto literal_matches_at = [&](size_t idx) -> bool {
        for (const auto& rule : rules_) {
            for (const auto& pat : rule.compiled_triggers) {
                if (pattern_has_slots(pat)) continue;
                if (idx + pat.size() <= tokens.size()) {
                    bool ok = true;
                    for (size_t k = 0; k < pat.size(); ++k) {
                        if (tokens[idx + k].norm != pat[k].text) {
                            ok = false;
                            break;
                        }
                    }
                    if (ok) return true;
                }
            }
        }
        return false;
    };

    auto starts_with_template_anchor = [&](size_t idx) -> bool {
        for (const auto& rule : rules_) {
            for (const auto& pat : rule.compiled_triggers) {
                if (!pattern_has_slots(pat) || pat.empty() || pat[0].is_slot) continue;
                if (idx < tokens.size() && tokens[idx].norm == pat[0].text) {
                    return true;
                }
            }
        }
        return false;
    };

    // Strip leading polite wrappers (e.g. "can you", "please", "okay")
    size_t pos = 0;
    while (pos < tokens.size() && !literal_matches_at(pos) && !starts_with_template_anchor(pos)) {
        if (pos + 1 < tokens.size() &&
            (tokens[pos].norm == "can" || tokens[pos].norm == "could" || tokens[pos].norm == "would") &&
            tokens[pos + 1].norm == "you") {
            pos += 2;
            continue;
        }
        if (is_leading_filler_single(tokens[pos].norm)) {
            ++pos;
            continue;
        }
        break;
    }
    if (pos >= tokens.size()) {
        return result;
    }

    // Pass 1: Greedy exact/chained literal matching (highest priority — e.g. "up, left, right")
    constexpr size_t kMaxChain = 6;
    std::vector<size_t> matched_indices;
    std::map<std::string, std::string> matched_captures;
    size_t scan = pos;
    bool literal_chain_ok = true;

    while (scan < tokens.size() && matched_indices.size() < kMaxChain) {
        size_t best_rule_idx = rules_.size();
        size_t best_len = 0;

        for (size_t ri = 0; ri < rules_.size(); ++ri) {
            for (const auto& pat : rules_[ri].compiled_triggers) {
                if (pattern_has_slots(pat)) continue;
                if (pat.size() > best_len && scan + pat.size() <= tokens.size()) {
                    bool ok = true;
                    for (size_t k = 0; k < pat.size(); ++k) {
                        if (tokens[scan + k].norm != pat[k].text) {
                            ok = false;
                            break;
                        }
                    }
                    if (ok) {
                        best_len = pat.size();
                        best_rule_idx = ri;
                    }
                }
            }
        }

        if (best_rule_idx == rules_.size()) {
            literal_chain_ok = false;
            break;
        }

        matched_indices.push_back(best_rule_idx);
        scan += best_len;
        while (scan < tokens.size() && is_connector_word(tokens[scan].norm) && !literal_matches_at(scan)) {
            ++scan;
        }
    }

    if (!literal_chain_ok || scan < tokens.size() || matched_indices.empty()) {
        matched_indices.clear();

        // Pass 2: Parameterized {slot} template matching (prefer rule with most literal anchor words)
        size_t best_rule_idx = rules_.size();
        size_t best_literal_score = 0;
        std::map<std::string, std::string> best_captures;

        for (size_t ri = 0; ri < rules_.size(); ++ri) {
            for (const auto& pat : rules_[ri].compiled_triggers) {
                if (!pattern_has_slots(pat)) continue;
                const size_t lit_score = count_literals(pat);
                if (lit_score <= best_literal_score) continue;
                std::map<std::string, std::string> caps;
                if (match_template_recursive(pat, 0, tokens, pos, transcript, caps)) {
                    best_literal_score = lit_score;
                    best_rule_idx = ri;
                    best_captures = std::move(caps);
                }
            }
        }

        if (best_rule_idx == rules_.size()) {
            return ReactionMatch{};
        }
        matched_indices.push_back(best_rule_idx);
        matched_captures = std::move(best_captures);
    }

    // Enforce cooldown against previous utterances
    for (size_t idx : matched_indices) {
        const auto& r = rules_[idx];
        if (r.last_fired_ms > 0 && r.cooldown_ms > 0 &&
            now_ms >= r.last_fired_ms &&
            (now_ms - r.last_fired_ms) < static_cast<uint64_t>(r.cooldown_ms)) {
            return ReactionMatch{};
        }
    }

    result.matched = true;
    result.context_label = context_label_;
    result.captures = matched_captures;
    last_used_ms_ = now_ms;

    std::vector<ReactionRule> next_branch;
    bool transition_branch = false;
    std::vector<bool> to_erase(rules_.size(), false);

    for (size_t idx : matched_indices) {
        auto& r = rules_[idx];
        r.last_fired_ms = now_ms;
        result.matched_rule_ids.push_back(r.id.empty() ? "rule_" + std::to_string(idx) : r.id);
        expand_rule_actions(r, matched_captures, result.actions);
        if (!r.speak.empty()) {
            std::string sp = substitute_placeholders(r.speak, matched_captures);
            if (!result.speak.empty()) result.speak += " ";
            result.speak += sp;
        }
        if (r.escalate_after) {
            result.escalate_after = true;
        }
        if (!r.next_rules.empty()) {
            next_branch = r.next_rules;
            transition_branch = true;
        } else if (r.clear_after_match) {
            to_erase[idx] = true;
        }
    }

    if (transition_branch) {
        rules_ = std::move(next_branch);
    } else {
        std::vector<ReactionRule> remaining;
        remaining.reserve(rules_.size());
        for (size_t i = 0; i < rules_.size(); ++i) {
            if (!to_erase[i]) {
                remaining.push_back(std::move(rules_[i]));
            }
        }
        rules_ = std::move(remaining);
    }

    return result;
}

std::string ReactionTreeManager::describe_for_prompt() const {
    if (rules_.empty()) return "none";
    std::ostringstream out;
    out << (context_label_.empty() ? "Active" : context_label_);
    if (!window_match_.empty()) {
        out << " [window~" << window_match_ << "]";
    }
    out << ": ";
    for (size_t i = 0; i < rules_.size() && i < 12; ++i) {
        if (i > 0) out << ", ";
        out << (rules_[i].id.empty() ? ("r" + std::to_string(i)) : rules_[i].id) << "(";
        for (size_t t = 0; t < rules_[i].triggers.size() && t < 3; ++t) {
            if (t > 0) out << "/";
            out << "\"" << rules_[i].triggers[t] << "\"";
        }
        out << ")";
    }
    if (rules_.size() > 12) {
        out << " (+" << (rules_.size() - 12) << " more)";
    }
    return out.str();
}

} // namespace sasayaku
