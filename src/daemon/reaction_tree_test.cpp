#include "reaction_tree.hpp"
#include <cassert>
#include <iostream>

using json = nlohmann::json;
using namespace sasayaku;

static ReactionRule make_key_rule(const std::string& id, std::vector<std::string> triggers, const std::string& keys) {
    ReactionRule r;
    r.id = id;
    r.triggers = std::move(triggers);
    r.actions.push_back({"press_key", std::string(R"({"keys":")") + keys + R"("})", 1, ""});
    return r;
}

int main() {
    ReactionTreeManager mgr;

    // 1. Install a 2048 game reaction tree scoped to "2048" (including parameterized repeat!)
    ReactionRule left_n;
    left_n.id = "move_left_n";
    left_n.triggers = {"left {count:int} times", "go left {count:int} times"};
    ReactionAction left_rep;
    left_rep.type = "press_key";
    left_rep.args_json = R"({"keys":"Left","repeat":"{count:int}"})";
    left_rep.repeat_slot = "count";
    left_n.actions.push_back(left_rep);

    std::vector<ReactionRule> rules = {
        make_key_rule("move_up", {"up", "go up", "move up"}, "Up"),
        make_key_rule("move_down", {"down", "go down", "move down"}, "Down"),
        make_key_rule("move_left", {"left", "go left", "move left"}, "Left"),
        make_key_rule("move_right", {"right", "go right", "move right"}, "Right"),
        left_n,
    };
    assert(mgr.set_tree("Playing 2048", "2048", 300, true, rules, 1000));
    assert(mgr.rule_count() == 5);

    // Exact match on matching window
    auto m1 = mgr.match_utterance("Left.", "2048 - Google Chrome", "google-chrome", true, 2000);
    assert(m1.matched && m1.actions.size() == 1);
    assert(m1.actions[0].args_json.find("Left") != std::string::npos);

    // Polite wrapper stripping ("Can you go up?")
    auto m2 = mgr.match_utterance("Can you go up?", "2048 - Google Chrome", "google-chrome", true, 2500);
    assert(m2.matched && m2.actions.size() == 1);
    assert(m2.actions[0].args_json.find("Up") != std::string::npos);

    // Chained multi-move utterance ("up, up, left and then right")
    auto m3 = mgr.match_utterance("up, up, left and then right", "2048 - Google Chrome", "google-chrome", true, 3000);
    assert(m3.matched && m3.actions.size() == 4);
    assert(m3.matched_rule_ids[0] == "move_up" && m3.matched_rule_ids[3] == "move_right");

    // Parameterized spoken-number repeat ("Can you go left three times?")
    auto m_rep = mgr.match_utterance("Can you go left three times?", "2048 - Google Chrome", "google-chrome", true, 3500);
    assert(m_rep.matched && m_rep.matched_rule_ids[0] == "move_left_n");
    assert(m_rep.captures["count"] == "three");
    assert(m_rep.actions.size() == 3);

    // Typed :int slot MUST NOT match non-number ("go left banana times")
    auto m_bad_int = mgr.match_utterance("go left banana times", "2048 - Google Chrome", "google-chrome", true, 3800);
    assert(!m_bad_int.matched);

    // Conversational utterance with extra intent MUST NOT misfire!
    auto m4 = mgr.match_utterance("Okay I'm getting tired, can you play to 32?", "2048 - Google Chrome", "google-chrome", true, 4000);
    assert(!m4.matched);

    // Wrong window MUST NOT fire!
    auto m6 = mgr.match_utterance("Left", "Terminal", "ptyxis", true, 5000);
    assert(!m6.matched);

    // 2. Composite parameterized macro: "go to {site}" -> ctrl+l + wait + type_text("{site}", press_enter=true)
    ReactionRule nav_macro;
    nav_macro.id = "open_site";
    nav_macro.triggers = {"go to {site}", "open {site}"};
    nav_macro.actions.push_back({"press_key", R"({"keys":"ctrl+l"})", 1, ""});
    nav_macro.actions.push_back({"wait", R"({"ms":60})", 1, ""});
    nav_macro.actions.push_back({"type_text", R"({"text":"{site}","press_enter":true})", 1, ""});
    nav_macro.speak = "Opening {site}";

    // Composite composer macro preserving original casing & internal punctuation
    ReactionRule tweet_macro;
    tweet_macro.id = "draft_tweet";
    tweet_macro.triggers = {"tweet {message}", "write {message}"};
    tweet_macro.actions.push_back({"left_click", R"({"x":960,"y":540})", 1, ""});
    tweet_macro.actions.push_back({"type_text", R"({"text":"{message}","press_enter":false})", 1, ""});

    // Bare catch-all "{anything}" MUST be rejected for safety!
    ReactionRule unsafe_wildcard;
    unsafe_wildcard.id = "bad";
    unsafe_wildcard.triggers = {"{anything}"};
    unsafe_wildcard.actions.push_back({"press_key", R"({"keys":"Return"})", 1, ""});

    assert(mgr.set_tree("Chrome", "chrome", 300, true, {nav_macro, tweet_macro, unsafe_wildcard}, 8000));
    assert(mgr.rule_count() == 2);  // unsafe_wildcard dropped!

    auto nav_hit = mgr.match_utterance("Can you go to github.com?", "Google Chrome", "google-chrome", true, 8500);
    assert(nav_hit.matched && nav_hit.matched_rule_ids[0] == "open_site");
    assert(nav_hit.captures["site"] == "github.com");
    assert(nav_hit.actions.size() == 3);
    assert(json::parse(nav_hit.actions[2].args_json)["text"] == "github.com");
    assert(nav_hit.speak == "Opening github.com");

    auto tw_hit = mgr.match_utterance("Tweet Hello from Local AI!", "X - Google Chrome", "google-chrome", true, 9000);
    assert(tw_hit.matched && tw_hit.matched_rule_ids[0] == "draft_tweet");
    assert(tw_hit.actions.size() == 2);
    assert(json::parse(tw_hit.actions[1].args_json)["text"] == "Hello from Local AI");

    // 3. Hierarchical tree transition (next_rules)
    ReactionRule open_menu = make_key_rule("open_history", {"history", "open history"}, "ctrl+h");
    ReactionRule close_menu = make_key_rule("close_history", {"close", "go back"}, "ctrl+w");
    close_menu.clear_after_match = true;
    open_menu.next_rules.push_back(close_menu);
    assert(mgr.set_tree("Chrome", "chrome", 60, true, {open_menu}, 10000));

    auto t1 = mgr.match_utterance("open history", "Google Chrome", "google-chrome", true, 10500);
    assert(t1.matched && t1.matched_rule_ids[0] == "open_history");
    auto t2 = mgr.match_utterance("open history", "Google Chrome", "google-chrome", true, 11000);
    assert(!t2.matched);
    auto t3 = mgr.match_utterance("go back", "Google Chrome", "google-chrome", true, 11500);
    assert(t3.matched && t3.matched_rule_ids[0] == "close_history");
    assert(!mgr.has_rules());

    // 4. TTL expiration
    assert(mgr.set_tree("Short", "", 10, true, {make_key_rule("r", {"ping"}, "Return")}, 20000));
    assert(mgr.is_armed_for("", "", true, 25000));
    assert(!mgr.is_armed_for("", "", true, 31000));
    auto exp = mgr.match_utterance("ping", "", "", true, 31000);
    assert(!exp.matched && !mgr.has_rules());

    std::cout << "ReactionTreeManager unit tests (literal, chained, {slot} macros, {count:int} repeat, tree transitions, TTL) passed!" << std::endl;
    return 0;
}
