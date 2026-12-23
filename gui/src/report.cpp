#include "report.hpp"
#include "tiles.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>

using json = nlohmann::json;

namespace {

double num_or(const json &j, const char *key, double def = 0.0) {
    auto it = j.find(key);
    if (it == j.end() || it->is_null() || !it->is_number()) return def;
    return it->get<double>();
}

std::string str_or(const json &j, const char *key, const std::string &def = "") {
    auto it = j.find(key);
    if (it == j.end() || it->is_null() || !it->is_string()) return def;
    return it->get<std::string>();
}

void parse_move(const json &j, Move &m) {
    m.type = str_or(j, "type");
    m.pai = str_or(j, "pai");
    auto a = j.find("actor");
    if (a != j.end() && a->is_number()) m.actor = a->get<int>();
    auto tgt = j.find("target");
    if (tgt != j.end() && tgt->is_number()) m.target = tgt->get<int>();
    auto t = j.find("tsumogiri");
    if (t != j.end() && t->is_boolean()) m.tsumogiri = t->get<bool>();
    auto c = j.find("consumed");
    if (c != j.end() && c->is_array()) {
        for (const auto &v : *c)
            if (v.is_string()) m.consumed.push_back(v.get<std::string>());
    }
}

std::vector<Move> parse_moves(const json &j) {
    std::vector<Move> out;
    if (!j.is_array()) return out;
    for (const auto &item : j) {
        Move m;
        parse_move(item, m);
        out.push_back(m);
    }
    return out;
}

void parse_entry(const json &j, Entry &e) {
    e.junme = (int)num_or(j, "junme");
    e.tiles_left = (int)num_or(j, "tiles_left");
    e.last_actor = (int)num_or(j, "last_actor");
    e.tile = str_or(j, "tile");
    e.acceptance = str_or(j, "acceptance");
    auto kakan = j.find("at_opponent_kakan");
    if (kakan != j.end() && kakan->is_boolean())
        e.at_opponent_kakan = kakan->get<bool>();

    if (j.contains("state")) {
        const auto &st = j["state"];
        if (st.contains("tehai") && st["tehai"].is_array()) {
            for (const auto &t : st["tehai"])
                if (t.is_string()) e.tehai.push_back(t.get<std::string>());
        }
        if (st.contains("fuuros") && st["fuuros"].is_array()) {
            for (const auto &f : st["fuuros"]) {
                Fuuro fu;
                fu.type = str_or(f, "type");
                fu.pai = str_or(f, "pai");
                auto tgt = f.find("target");
                if (tgt != f.end() && tgt->is_number())
                    fu.target = (int)tgt->get<double>();
                if (f.contains("consumed") && f["consumed"].is_array())
                    for (const auto &c : f["consumed"])
                        if (c.is_string()) fu.consumed.push_back(c.get<std::string>());
                e.fuuros.push_back(std::move(fu));
            }
        }
    }

    if (j.contains("expected")) e.expected = parse_moves(j["expected"]);
    if (j.contains("actual")) e.actual = parse_moves(j["actual"]);

    if (j.contains("details") && j["details"].is_array()) {
        for (const auto &d : j["details"]) {
            Candidate c;
            if (d.contains("moves")) c.moves = parse_moves(d["moves"]);
            if (d.contains("review") && d["review"].is_object() &&
                !d["review"].empty()) {
                c.has_review = true;
                c.houjuu_prob = num_or(d["review"], "total_houjuu_hai_prob_now");
                c.houjuu_value = num_or(d["review"], "total_houjuu_hai_value_now");
                c.pt_exp_after = num_or(d["review"], "pt_exp_after");
                c.pt_exp_total = num_or(d["review"], "pt_exp_total");
            }
            e.details.push_back(std::move(c));
        }
    }
}

std::string acceptance_class(const std::string &a) {
    if (a == "agree") return "badge-agree";
    if (a == "tolerable") return "badge-tolerable";
    if (a == "disagree") return "badge-disagree";
    return "badge-tolerable";
}

std::string acceptance_text(const std::string &a) {
    if (a == "agree") return "совпадает";
    if (a == "tolerable") return "допустимо";
    if (a == "disagree") return "ошибка";
    return a;
}

bool is_call_action(const std::string &type) {
    return type == "chi" || type == "pon" || type == "daiminkan" ||
           type == "ankan" || type == "kakan";
}

bool same_move(const Move &a, const Move &b) {
    return a.type == b.type && a.target == b.target && a.pai == b.pai &&
           a.tsumogiri == b.tsumogiri && a.consumed == b.consumed;
}

bool moves_equal(const std::vector<Move> &a, const std::vector<Move> &b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++)
        if (!same_move(a[i], b[i])) return false;
    return true;
}

bool same_action(const Move &a, const Move &b) {
    if (is_call_action(a.type) || is_call_action(b.type))
        return a.type == b.type;
    return same_move(a, b);
}

bool candidate_matches(const std::vector<Move> &cand,
                       const std::vector<Move> &ref) {
    if (cand.empty() || ref.empty()) return false;
    if (is_call_action(cand.front().type))
        return same_action(cand.front(), ref.front());
    return moves_equal(cand, ref);
}

std::vector<Candidate> group_candidates(const std::vector<Candidate> &details) {
    std::vector<Candidate> groups;
    std::map<std::string, int> pos;
    for (int i = 0; i < (int)details.size(); i++) {
        const Candidate &c = details[i];
        if (c.moves.empty()) continue;
        const std::string &type = c.moves.front().type;
        if (!is_call_action(type)) {
            groups.push_back(c);
            continue;
        }
        auto it = pos.find(type);
        if (it == pos.end()) {
            pos[type] = (int)groups.size();
            groups.push_back(c);
        } else {
            Candidate &g = groups[it->second];
            if (c.has_review &&
                (!g.has_review || c.pt_exp_total > g.pt_exp_total))
                g = c;
        }
    }
    std::stable_sort(groups.begin(), groups.end(),
                     [](const Candidate &a, const Candidate &b) {
                         if (a.has_review != b.has_review)
                             return a.has_review && !b.has_review;
                         if (a.has_review && b.has_review)
                             return a.pt_exp_total > b.pt_exp_total;
                         return false;
                     });
    return groups;
}

void compute_entry_ev_loss(Entry &e) {
    e.has_ev_loss = false;
    e.ev_loss = 0.0;
    if (e.actual.empty()) return;
    double best = -1e300;
    bool has_best = false;
    for (const auto &c : e.details) {
        if (!c.has_review) continue;
        best = std::max(best, c.pt_exp_total);
        has_best = true;
    }
    if (!has_best) return;
    for (const auto &c : e.details) {
        if (!c.has_review || c.moves.empty()) continue;
        if (moves_equal(c.moves, e.actual)) {
            e.ev_loss = std::max(0.0, best - c.pt_exp_total);
            e.has_ev_loss = true;
            return;
        }
    }
    if (!e.expected.empty() && moves_equal(e.actual, e.expected)) {
        e.ev_loss = 0.0;
        e.has_ev_loss = true;
    }
}

std::string fmt(const char *pattern, double v) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), pattern, v);
    return buf;
}

GtkWidget *dim_label(const char *text) {
    GtkWidget *l = gtk_label_new(text);
    gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim");
    gtk_widget_set_halign(l, GTK_ALIGN_START);
    return l;
}

GtkWidget *moves_widget(const std::vector<Move> &moves) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
    if (moves.empty()) {
        gtk_box_pack_start(GTK_BOX(box), dim_label("—"), FALSE, FALSE, 0);
        return box;
    }
    for (const auto &m : moves) {
        if (!m.pai.empty()) {
            gtk_box_pack_start(GTK_BOX(box), tile_image_medium(m.pai), FALSE,
                               FALSE, 0);
        }
        std::string label = move_label(m);
        if (m.pai.empty()) {
            GtkWidget *l = gtk_label_new(label.c_str());
            gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
        } else if (m.type != "dahai") {
            GtkWidget *l = gtk_label_new(label.c_str());
            gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim");
            gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
        }
    }
    return box;
}

GtkWidget *candidate_action_widget(const Candidate &c) {
    const Move &m = c.moves.front();
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
    gtk_widget_set_size_request(box, 120, -1);
    const Move *follow = nullptr;
    if (c.moves.size() > 1 && c.moves[1].type == "dahai" &&
        !c.moves[1].pai.empty())
        follow = &c.moves[1];

    if (!m.pai.empty())
        gtk_box_pack_start(GTK_BOX(box), tile_image_medium(m.pai), FALSE, FALSE,
                           0);
    if (m.type != "dahai") {
        std::string text = move_label(m);
        if (follow) text += " →";
        GtkWidget *l = gtk_label_new(text.c_str());
        gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim");
        gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
        if (follow)
            gtk_box_pack_start(GTK_BOX(box), tile_image_medium(follow->pai),
                               FALSE, FALSE, 0);
    } else if (m.pai.empty()) {
        GtkWidget *l = gtk_label_new(move_label(m).c_str());
        gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
    }

    if (is_call_action(m.type)) {
        std::string tip = move_label(m);
        if (!m.consumed.empty()) {
            tip += " · взято:";
            for (const auto &t : m.consumed) tip += " " + t;
        }
        if (follow) tip += " · сброс после взятия: " + follow->pai;
        gtk_widget_set_tooltip_text(box, tip.c_str());
    }
    return box;
}

GtkWidget *fixed_label(const std::string &text, int width, bool bold = false,
                       const char *cls = nullptr) {
    GtkWidget *l = gtk_label_new(text.c_str());
    gtk_widget_set_size_request(l, width, -1);
    gtk_widget_set_halign(l, GTK_ALIGN_START);
    if (bold)
        gtk_style_context_add_class(gtk_widget_get_style_context(l), "best");
    if (cls) gtk_style_context_add_class(gtk_widget_get_style_context(l), cls);
    return l;
}

} // namespace

std::string kyoku_label(int index) {
    static const char *rounds[] = {"E", "S", "W", "N"};
    int round = index / 4;
    int num = index % 4 + 1;
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%s%d", rounds[round & 3], num);
    return buf;
}

std::string move_label(const Move &m) {
    if (m.type == "dahai") return m.pai.empty() ? "сброс" : m.pai;
    if (m.type == "none") return "пропуск";
    if (m.type == "reach") return "риичи";
    if (m.type == "reach_accepted") return "риичи принят";
    if (m.type == "chi") return "чи";
    if (m.type == "pon") return "пон";
    if (m.type == "daiminkan") return "дайминкан";
    if (m.type == "ankan") return "анкан";
    if (m.type == "kakan") return "какан";
    if (m.type == "hora") {
        if (m.target >= 0 && m.actor >= 0)
            return m.target == m.actor ? "цумо" : "рон";
        return "хора";
    }
    if (m.type == "tsumo") return "цумо";
    if (m.type == "ryukyoku") return "рюкёку";
    return m.type;
}

namespace {

int bakaze_index(const std::string &s) {
    if (s.empty()) return 0;
    if (s[0] == 'S') return 1;
    if (s[0] == 'W') return 2;
    if (s[0] == 'N') return 3;
    return 0;
}

bool remove_called_discard(TablePlayer &p, const std::string &pai) {
    for (int i = (int)p.discards.size() - 1; i >= 0; --i) {
        if (p.discards[i].pai == pai) {
            bool was_riichi_marker = p.discards[i].riichi;
            p.discards.erase(p.discards.begin() + i);
            return was_riichi_marker;
        }
    }
    return false;
}

std::vector<std::string> string_array(const json &j, const char *key) {
    std::vector<std::string> out;
    auto it = j.find(key);
    if (it != j.end() && it->is_array()) {
        for (const auto &v : *it)
            if (v.is_string()) out.push_back(v.get<std::string>());
    }
    return out;
}

struct TableSnap {
    int junme = 0;
    int last_actor = -1;
    std::string tile;
    bool kakan = false;
    TableState table;
};

void parse_mjai_tables(const json &j, Report &out) {
    auto log_it = j.find("mjai_log");
    if (log_it == j.end() || !log_it->is_array()) return;
    std::array<std::string, 4> names;
    for (int i = 0; i < 4; i++) names[i] = "Игрок " + std::to_string(i + 1);
    TableState cur;
    std::array<bool, 4> pending_riichi{{false, false, false, false}};
    std::array<bool, 4> carry_riichi{{false, false, false, false}};
    std::map<int, std::vector<TableSnap>> snaps;
    int junme = 0;

    auto add_snap = [&](int last_actor, const std::string &tile, bool kakan) {
        if (!cur.valid) return;
        TableSnap s;
        s.junme = junme;
        s.last_actor = last_actor;
        s.tile = tile;
        s.kakan = kakan;
        s.table = cur;
        snaps[cur.kyoku].push_back(std::move(s));
    };

    for (const auto &ev : *log_it) {
        if (!ev.is_object()) continue;
        std::string type = str_or(ev, "type");
        if (type == "start_game") {
            auto ns = string_array(ev, "names");
            for (int i = 0; i < 4 && i < (int)ns.size(); i++) names[i] = ns[i];
        } else if (type == "start_kyoku") {
            cur = TableState{};
            cur.valid = true;
            cur.player_id = out.player_id;
            int bk = bakaze_index(str_or(ev, "bakaze"));
            int kn = (int)num_or(ev, "kyoku", 1);
            cur.kyoku = bk * 4 + (kn > 0 ? kn - 1 : 0);
            cur.honba = (int)num_or(ev, "honba");
            cur.kyotaku = (int)num_or(ev, "kyotaku");
            cur.oya = (int)num_or(ev, "oya");
            auto sc = ev.find("scores");
            if (sc != ev.end() && sc->is_array()) {
                for (int i = 0; i < 4 && i < (int)sc->size(); i++)
                    if ((*sc)[i].is_number())
                        cur.scores[i] = (int)(*sc)[i].get<double>();
            }
            std::string dm = str_or(ev, "dora_marker");
            if (!dm.empty()) cur.dora.push_back(dm);
            for (int i = 0; i < 4; i++) {
                cur.players[i] = TablePlayer{};
                cur.players[i].name = names[i];
            }
            for (int i = 0; i < 4; i++) {
                pending_riichi[i] = false;
                carry_riichi[i] = false;
            }
            junme = 0;
        } else if (!cur.valid) {
            continue;
        } else if (type == "tsumo") {
            int actor = (int)num_or(ev, "actor", -1);
            std::string pai = str_or(ev, "pai");
            if (actor == out.player_id) {
                junme++;
                add_snap(actor, pai, false);
            }
        } else if (type == "dahai") {
            int actor = (int)num_or(ev, "actor", -1);
            if (actor < 0 || actor > 3) continue;
            std::string pai = str_or(ev, "pai");
            TableDiscard d;
            d.pai = pai;
            auto tg = ev.find("tsumogiri");
            d.tsumogiri = tg != ev.end() && tg->is_boolean() && tg->get<bool>();
            d.riichi = pending_riichi[actor] || carry_riichi[actor];
            pending_riichi[actor] = false;
            carry_riichi[actor] = false;
            cur.players[actor].discards.push_back(d);
            if (actor != out.player_id) add_snap(actor, pai, false);
        } else if (type == "chi" || type == "pon" || type == "daiminkan") {
            int actor = (int)num_or(ev, "actor", -1);
            int target = (int)num_or(ev, "target", -1);
            std::string pai = str_or(ev, "pai");
            if (target >= 0 && target < 4 &&
                remove_called_discard(cur.players[target], pai))
                carry_riichi[target] = true;
            if (actor >= 0 && actor < 4) {
                Fuuro f;
                f.type = type;
                f.pai = pai;
                f.target = target;
                f.consumed = string_array(ev, "consumed");
                cur.players[actor].melds.push_back(std::move(f));
                if (actor == out.player_id && (type == "chi" || type == "pon"))
                    junme++;
            }
        } else if (type == "ankan") {
            int actor = (int)num_or(ev, "actor", -1);
            if (actor >= 0 && actor < 4) {
                Fuuro f;
                f.type = "ankan";
                f.consumed = string_array(ev, "consumed");
                cur.players[actor].melds.push_back(std::move(f));
            }
        } else if (type == "kakan") {
            int actor = (int)num_or(ev, "actor", -1);
            if (actor < 0 || actor > 3) continue;
            std::string pai = str_or(ev, "pai");
            auto consumed = string_array(ev, "consumed");
            bool upgraded = false;
            for (auto &m : cur.players[actor].melds) {
                if (m.type == "pon" && m.pai == pai) {
                    m.type = "kakan";
                    m.consumed = consumed;
                    upgraded = true;
                    break;
                }
            }
            if (!upgraded) {
                Fuuro f;
                f.type = "kakan";
                f.pai = pai;
                f.consumed = consumed;
                cur.players[actor].melds.push_back(std::move(f));
            }
            if (actor != out.player_id) add_snap(actor, pai, true);
        } else if (type == "dora") {
            std::string dm = str_or(ev, "dora_marker");
            if (!dm.empty()) cur.dora.push_back(dm);
        } else if (type == "reach") {
            int actor = (int)num_or(ev, "actor", -1);
            if (actor >= 0 && actor < 4) pending_riichi[actor] = true;
        } else if (type == "reach_accepted") {
            int actor = (int)num_or(ev, "actor", -1);
            if (actor >= 0 && actor < 4) {
                cur.players[actor].riichi = true;
                pending_riichi[actor] = false;
                cur.kyotaku++;
            }
        }
    }

    for (Kyoku &k : out.kyokus) {
        auto it = snaps.find(k.kyoku);
        if (it == snaps.end()) continue;
        const auto &list = it->second;
        size_t pos = 0;
        for (Entry &e : k.entries) {
            int found = -1;
            for (size_t i = pos; i < list.size(); ++i) {
                const auto &s = list[i];
                if (s.last_actor == e.last_actor && s.tile == e.tile &&
                    s.kakan == e.at_opponent_kakan && s.junme == e.junme) {
                    found = (int)i;
                    break;
                }
            }
            if (found < 0) {
                for (size_t i = pos; i < list.size(); ++i) {
                    const auto &s = list[i];
                    if (s.last_actor == e.last_actor && s.tile == e.tile &&
                        s.kakan == e.at_opponent_kakan) {
                        found = (int)i;
                        break;
                    }
                }
            }
            if (found < 0) continue;
            e.table = list[found].table;
            pos = (size_t)found + 1;
        }
    }
}

} // namespace

bool load_report(const std::string &path, Report &out, std::string &error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "не удалось открыть файл отчёта";
        return false;
    }
    json j;
    try {
        in >> j;
    } catch (const std::exception &e) {
        error = std::string("ошибка разбора JSON: ") + e.what();
        return false;
    }

    try {
        const json *review = &j;
        if (j.contains("review") && j["review"].is_object()) {
            review = &j["review"];
            out.engine = str_or(j, "engine");
            out.player_id = (int)num_or(j, "player_id");
            out.review_time = str_or(j, "review_time");
            out.loading_time = str_or(j, "loading_time");
        }
        out.total_reviewed = (int)num_or(*review, "total_reviewed");
        out.rating = num_or(*review, "rating");

        if (review->contains("kyokus") && (*review)["kyokus"].is_array()) {
            for (const auto &kj : (*review)["kyokus"]) {
                Kyoku k;
                k.kyoku = (int)num_or(kj, "kyoku");
                k.honba = (int)num_or(kj, "honba");
                if (kj.contains("entries") && kj["entries"].is_array()) {
                    for (const auto &ej : kj["entries"]) {
                        Entry e;
                        parse_entry(ej, e);
                        compute_entry_ev_loss(e);
                        k.entries.push_back(std::move(e));
                    }
                }
                out.kyokus.push_back(std::move(k));
            }
        }
        parse_mjai_tables(j, out);
    } catch (const std::exception &e) {
        error = std::string("некорректная структура отчёта: ") + e.what();
        return false;
    }
    return true;
}

ReportView::ReportView() { build_shell(); }

ReportView::~ReportView() = default;

void ReportView::build_shell() {
    root_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    summary_ = gtk_label_new(nullptr);
    gtk_label_set_use_markup(GTK_LABEL(summary_), TRUE);
    gtk_label_set_xalign(GTK_LABEL(summary_), 0.0);
    gtk_widget_set_margin_top(summary_, 8);
    gtk_widget_set_margin_bottom(summary_, 8);
    gtk_widget_set_margin_start(summary_, 12);
    gtk_widget_set_margin_end(summary_, 12);
    gtk_box_pack_start(GTK_BOX(root_), summary_, FALSE, FALSE, 0);

    GtkWidget *toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_margin_start(toolbar, 12);
    gtk_widget_set_margin_end(toolbar, 12);
    gtk_widget_set_margin_bottom(toolbar, 8);
    filter_all_ = gtk_button_new_with_label("Все");
    filter_inaccuracy_ = gtk_button_new_with_label("Неточности+");
    filter_mistake_ = gtk_button_new_with_label("Ошибки+");
    filter_blunder_ = gtk_button_new_with_label("Зевки");
    g_signal_connect(filter_all_, "clicked", G_CALLBACK(on_filter_all), this);
    g_signal_connect(filter_inaccuracy_, "clicked",
                     G_CALLBACK(on_filter_inaccuracy), this);
    g_signal_connect(filter_mistake_, "clicked",
                     G_CALLBACK(on_filter_mistake), this);
    g_signal_connect(filter_blunder_, "clicked",
                     G_CALLBACK(on_filter_blunder), this);
    gtk_box_pack_start(GTK_BOX(toolbar), filter_all_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(toolbar), filter_inaccuracy_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(toolbar), filter_mistake_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(toolbar), filter_blunder_, FALSE, FALSE, 0);

    GtkWidget *spacer = gtk_label_new("");
    gtk_box_pack_start(GTK_BOX(toolbar), spacer, TRUE, TRUE, 0);
    GtkWidget *prev = gtk_button_new_with_label("◀ Пред. ошибка");
    GtkWidget *next = gtk_button_new_with_label("След. ошибка ▶");
    g_signal_connect(prev, "clicked", G_CALLBACK(on_prev_error), this);
    g_signal_connect(next, "clicked", G_CALLBACK(on_next_error), this);
    gtk_box_pack_start(GTK_BOX(toolbar), prev, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(toolbar), next, FALSE, FALSE, 0);
    table_toggle_ = gtk_toggle_button_new_with_label("Стол");
    gtk_widget_set_tooltip_text(
        table_toggle_, "Показывать сбросы, открытия, риичи и очки игроков");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(table_toggle_), TRUE);
    g_signal_connect(table_toggle_, "toggled", G_CALLBACK(on_toggle_table), this);
    gtk_box_pack_start(GTK_BOX(toolbar), table_toggle_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(root_), toolbar, FALSE, FALSE, 0);

    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_pack_start(GTK_BOX(root_), hbox, TRUE, TRUE, 0);

    kyoku_list_ = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(kyoku_list_), GTK_SELECTION_SINGLE);
    g_signal_connect(kyoku_list_, "row-selected", G_CALLBACK(on_kyoku_selected),
                     this);
    GtkWidget *left_scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_widget_set_size_request(left_scroll, 230, -1);
    gtk_container_add(GTK_CONTAINER(left_scroll), kyoku_list_);
    gtk_box_pack_start(GTK_BOX(hbox), left_scroll, FALSE, TRUE, 0);

    GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_pack_start(GTK_BOX(hbox), right, TRUE, TRUE, 0);

    kyoku_header_ = gtk_label_new(nullptr);
    gtk_label_set_use_markup(GTK_LABEL(kyoku_header_), TRUE);
    gtk_label_set_xalign(GTK_LABEL(kyoku_header_), 0.0);
    gtk_widget_set_margin_top(kyoku_header_, 8);
    gtk_widget_set_margin_start(kyoku_header_, 12);
    gtk_box_pack_start(GTK_BOX(right), kyoku_header_, FALSE, FALSE, 0);

    board_area_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(board_area_),
                                "board-area");
    GtkWidget *board_nav = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_margin_start(board_nav, 12);
    gtk_widget_set_margin_end(board_nav, 12);
    gtk_widget_set_margin_top(board_nav, 4);
    gtk_widget_set_margin_bottom(board_nav, 4);
    board_info_ = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(board_info_), 0.0);
    gtk_widget_set_hexpand(board_info_, TRUE);
    gtk_box_pack_start(GTK_BOX(board_nav), board_info_, TRUE, TRUE, 0);
    board_prev_ = gtk_button_new_with_label("◀ Ход");
    board_next_ = gtk_button_new_with_label("Ход ▶");
    gtk_widget_set_tooltip_text(board_prev_, "Предыдущий ход на столе");
    gtk_widget_set_tooltip_text(board_next_, "Следующий ход на столе");
    g_signal_connect(board_prev_, "clicked", G_CALLBACK(on_board_prev), this);
    g_signal_connect(board_next_, "clicked", G_CALLBACK(on_board_next), this);
    gtk_box_pack_start(GTK_BOX(board_nav), board_prev_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(board_nav), board_next_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(board_area_), board_nav, FALSE, FALSE, 0);
    board_content_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_margin_start(board_content_, 12);
    gtk_widget_set_margin_end(board_content_, 12);
    gtk_widget_set_margin_bottom(board_content_, 6);
    gtk_box_pack_start(GTK_BOX(board_area_), board_content_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(right), board_area_, FALSE, FALSE, 0);

    entries_scroll_ = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_box_pack_start(GTK_BOX(right), entries_scroll_, TRUE, TRUE, 0);
    entries_box_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(entries_box_), 10);
    gtk_container_add(GTK_CONTAINER(entries_scroll_), entries_box_);
}

void ReportView::set_report(const Report &report) {
    report_ = report;
    current_ = 0;
    error_cursor_ = -1;
    filter_ = ErrorFilter::All;
    if (scroll_timer_) {
        g_source_remove(scroll_timer_);
        scroll_timer_ = 0;
    }
    pending_scroll_ordinal_ = -1;
    rebuild_error_list();
    update_filter_labels();
    set_filter(ErrorFilter::All);

    int total = 0, agree = 0;
    for (const auto &k : report_.kyokus)
        for (const auto &e : k.entries) {
            total++;
            if (entry_severity(e) == 0) agree++;
        }
    if (total == 0) total = report_.total_reviewed;
    double match = total > 0 ? 100.0 * agree / total : 0.0;

    std::ostringstream s;
    s << "<b>"
      << (report_.engine.empty() ? std::string("akochan") : report_.engine)
      << "</b> · решений: " << report_.total_reviewed
      << " · совпадений: " << fmt("%.1f", match) << "%"
      << " · рейтинг: " << fmt("%.2f", report_.rating * 100.0);
    if (!report_.review_time.empty())
        s << " · время разбора: " << report_.review_time;
    gtk_label_set_markup(GTK_LABEL(summary_), s.str().c_str());

    rebuild_kyoku_list();

    GtkListBoxRow *row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(kyoku_list_), 0);
    if (row) {
        gtk_list_box_select_row(GTK_LIST_BOX(kyoku_list_), row);
    } else {
        show_kyoku(-1);
    }
}

int ReportView::entry_severity(const Entry &e) const {
    // 0 = agree, 1 = tolerable, 2 = inaccuracy, 3 = mistake, 4 = blunder
    if (e.has_ev_loss) {
        if (e.ev_loss <= 1e-9) return 0;
        if (e.ev_loss > thr_blunder_) return 4;
        if (e.ev_loss > thr_mistake_) return 3;
        if (e.ev_loss > thr_inaccuracy_) return 2;
        return 1;
    }
    if (e.acceptance == "agree") return 0;
    if (e.acceptance == "tolerable") return 1;
    return 3;
}

bool ReportView::passes_filter(int severity) const {
    switch (filter_) {
        case ErrorFilter::All: return true;
        case ErrorFilter::InaccuracyPlus: return severity >= 2;
        case ErrorFilter::MistakePlus: return severity >= 3;
        case ErrorFilter::BlunderOnly: return severity >= 4;
    }
    return true;
}

void ReportView::rebuild_error_list() {
    error_list_.clear();
    for (size_t ki = 0; ki < report_.kyokus.size(); ki++) {
        const auto &k = report_.kyokus[ki];
        for (size_t ei = 0; ei < k.entries.size(); ei++) {
            int sev = entry_severity(k.entries[ei]);
            if (sev >= 2 && passes_filter(sev))
                error_list_.emplace_back((int)ki, (int)ei);
        }
    }
}

void ReportView::update_filter_labels() {
    int n_inacc = 0, n_mist = 0, n_blunder = 0;
    for (const auto &k : report_.kyokus)
        for (const auto &e : k.entries) {
            int sev = entry_severity(e);
            if (sev >= 2) n_inacc++;
            if (sev >= 3) n_mist++;
            if (sev >= 4) n_blunder++;
        }
    if (filter_inaccuracy_)
        gtk_button_set_label(GTK_BUTTON(filter_inaccuracy_),
                             ("Неточности+ (" + std::to_string(n_inacc) + ")").c_str());
    if (filter_mistake_)
        gtk_button_set_label(GTK_BUTTON(filter_mistake_),
                             ("Ошибки+ (" + std::to_string(n_mist) + ")").c_str());
    if (filter_blunder_)
        gtk_button_set_label(GTK_BUTTON(filter_blunder_),
                             ("Зевки (" + std::to_string(n_blunder) + ")").c_str());
}

void ReportView::set_filter(ErrorFilter filter) {
    filter_ = filter;
    GtkWidget *buttons[4] = {filter_all_, filter_inaccuracy_, filter_mistake_,
                             filter_blunder_};
    for (int i = 0; i < 4; i++) {
        if (!buttons[i]) continue;
        GtkStyleContext *sc = gtk_widget_get_style_context(buttons[i]);
        bool active = ((int)filter == i);
        if (active) {
            gtk_style_context_add_class(sc, "filter-active");
            gtk_style_context_remove_class(sc, "flat");
        } else {
            gtk_style_context_add_class(sc, "flat");
            gtk_style_context_remove_class(sc, "filter-active");
        }
    }
    error_cursor_ = -1;
    rebuild_error_list();
    update_filter_labels();
}

void ReportView::set_error_thresholds(double inaccuracy, double mistake,
                                      double blunder) {
    if (inaccuracy < 0) inaccuracy = 0;
    if (mistake < inaccuracy) mistake = inaccuracy;
    if (blunder < mistake) blunder = mistake;
    thr_inaccuracy_ = inaccuracy;
    thr_mistake_ = mistake;
    thr_blunder_ = blunder;
    if (report_.kyokus.empty()) {
        rebuild_error_list();
        update_filter_labels();
        return;
    }
    error_cursor_ = -1;
    rebuild_error_list();
    update_filter_labels();
    rebuild_kyoku_list();
    // Re-select current kyoku without losing the report.
    GtkListBoxRow *row =
        gtk_list_box_get_row_at_index(GTK_LIST_BOX(kyoku_list_), current_);
    if (row) {
        navigating_ = true;
        gtk_list_box_select_row(GTK_LIST_BOX(kyoku_list_), row);
        navigating_ = false;
    }
    show_kyoku(current_);
}

void ReportView::rebuild_kyoku_list() {
    GList *children = gtk_container_get_children(GTK_CONTAINER(kyoku_list_));
    for (GList *it = children; it; it = it->next)
        gtk_widget_destroy(GTK_WIDGET(it->data));
    g_list_free(children);

    for (size_t i = 0; i < report_.kyokus.size(); i++) {
        const Kyoku &k = report_.kyokus[i];
        GtkWidget *row = gtk_list_box_row_new();
        GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
        gtk_container_set_border_width(GTK_CONTAINER(box), 6);

        int agree = 0, inacc = 0, mist = 0, blunder = 0;
        for (const auto &e : k.entries) {
            int sev = entry_severity(e);
            if (sev == 0) agree++;
            else if (sev == 2) inacc++;
            else if (sev == 3) mist++;
            else if (sev == 4) blunder++;
        }

        char head[64];
        std::snprintf(head, sizeof(head), "%s", kyoku_label(k.kyoku).c_str());
        GtkWidget *title = gtk_label_new(nullptr);
        std::ostringstream t;
        t << "<b>" << head << "</b>";
        if (k.honba > 0) t << " <span size='small'>" << k.honba << " хонба</span>";
        gtk_label_set_markup(GTK_LABEL(title), t.str().c_str());
        gtk_label_set_xalign(GTK_LABEL(title), 0.0);
        gtk_box_pack_start(GTK_BOX(box), title, FALSE, FALSE, 0);

        std::ostringstream sub;
        sub << agree << "/" << k.entries.size();
        if (inacc > 0) sub << " · неточн. " << inacc;
        if (mist > 0) sub << " · ошиб. " << mist;
        if (blunder > 0) sub << " · зевк. " << blunder;
        GtkWidget *sub_label = gtk_label_new(sub.str().c_str());
        gtk_style_context_add_class(gtk_widget_get_style_context(sub_label), "dim");
        gtk_label_set_xalign(GTK_LABEL(sub_label), 0.0);
        gtk_box_pack_start(GTK_BOX(box), sub_label, FALSE, FALSE, 0);

        gtk_container_add(GTK_CONTAINER(row), box);
        g_object_set_data(G_OBJECT(row), "idx", GINT_TO_POINTER((int)i));
        gtk_list_box_insert(GTK_LIST_BOX(kyoku_list_), row, -1);
    }
    gtk_widget_show_all(kyoku_list_);
}

void ReportView::on_kyoku_selected(GtkListBox *box, GtkListBoxRow *row,
                                   gpointer user_data) {
    (void)box;
    if (!row) return;
    ReportView *self = static_cast<ReportView *>(user_data);
    int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "idx"));
    if (!self->navigating_) self->error_cursor_ = -1;
    self->show_kyoku(idx);
}

void ReportView::show_kyoku(int index, int select_ordinal) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(entries_box_));
    for (GList *it = children; it; it = it->next)
        gtk_widget_destroy(GTK_WIDGET(it->data));
    g_list_free(children);
    entry_widgets_.clear();
    visible_entries_.clear();
    selected_ordinal_ = -1;

    if (index < 0 || index >= (int)report_.kyokus.size()) {
        gtk_label_set_markup(GTK_LABEL(kyoku_header_), "");
        update_board();
        return;
    }
    current_ = index;
    const Kyoku &k = report_.kyokus[index];

    int agree = 0, tol = 0, inacc = 0, mist = 0, blunder = 0;
    for (const auto &e : k.entries) {
        int sev = entry_severity(e);
        if (sev == 0) agree++;
        else if (sev == 1) tol++;
        else if (sev == 2) inacc++;
        else if (sev == 3) mist++;
        else if (sev == 4) blunder++;
    }
    std::ostringstream h;
    h << "<b>" << kyoku_label(k.kyoku) << "</b>"
      << " · " << k.entries.size() << " решений"
      << " · <span foreground='#1e8e3e'>" << agree << " ✓</span>";
    if (tol > 0)
        h << " · <span foreground='#6b7280'>" << tol << " допустимо</span>";
    if (inacc > 0)
        h << " · <span foreground='#a16207'>" << inacc << " неточн.</span>";
    if (mist > 0)
        h << " · <span foreground='#c2410c'>" << mist << " ошиб.</span>";
    if (blunder > 0)
        h << " · <span foreground='#b91c1c'>" << blunder << " зевк.</span>";
    gtk_label_set_markup(GTK_LABEL(kyoku_header_), h.str().c_str());

    int shown = 0;
    for (const auto &e : k.entries) {
        if (!passes_filter(entry_severity(e))) continue;
        GtkWidget *card = build_entry_card(e);
        int ordinal = shown;
        GtkWidget *wrap = gtk_event_box_new();
        gtk_event_box_set_visible_window(GTK_EVENT_BOX(wrap), FALSE);
        gtk_container_add(GTK_CONTAINER(wrap), card);
        g_object_set_data(G_OBJECT(wrap), "ordinal",
                          GINT_TO_POINTER(ordinal));
        g_signal_connect(wrap, "button-press-event", G_CALLBACK(on_card_press),
                         this);
        entry_widgets_.push_back(card);
        visible_entries_.push_back(&e);
        gtk_box_pack_start(GTK_BOX(entries_box_), wrap, FALSE, FALSE, 0);
        shown++;
    }
    if (shown == 0) {
        GtkWidget *l = gtk_label_new(
            filter_ == ErrorFilter::All
                ? "Решений нет."
                : "В этой раздаче нет ходов выбранной категории.");
        gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim");
        gtk_widget_set_margin_start(l, 12);
        gtk_box_pack_start(GTK_BOX(entries_box_), l, FALSE, FALSE, 0);
    }
    gtk_widget_show_all(entries_box_);
    if (shown > 0) {
        int target = select_ordinal >= 0 ? select_ordinal : 0;
        if (target >= shown) target = shown - 1;
        selected_ordinal_ = target;
    }
    refresh_card_selection();
    update_board();
    if (select_ordinal >= 0) schedule_scroll_to_card(select_ordinal);
}

int ReportView::error_ordinal_in_kyoku(int kyoku_index, int entry_index) const {
    int ordinal = 0;
    const Kyoku &k = report_.kyokus[kyoku_index];
    for (int i = 0; i < entry_index && i < (int)k.entries.size(); i++)
        if (passes_filter(entry_severity(k.entries[i]))) ordinal++;
    return ordinal;
}

void ReportView::scroll_to_card(int ordinal) {
    if (ordinal < 0 || ordinal >= (int)entry_widgets_.size()) return;
    GtkWidget *w = entry_widgets_[ordinal];
    if (!gtk_widget_get_realized(w)) return;
    int x = 0, y = 0;
    if (gtk_widget_translate_coordinates(w, entries_box_, 0, 0, &x, &y)) {
        GtkAdjustment *adj =
            gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(entries_scroll_));
        double target = y - 6;
        double maxv = gtk_adjustment_get_upper(adj) -
                      gtk_adjustment_get_page_size(adj);
        if (target < 0) target = 0;
        if (target > maxv) target = maxv;
        gtk_adjustment_set_value(adj, target);
    }
}

void ReportView::schedule_scroll_to_card(int ordinal) {
    pending_scroll_ordinal_ = ordinal;
    if (scroll_timer_) g_source_remove(scroll_timer_);
    scroll_timer_ = g_timeout_add(
        25,
        [](gpointer p) -> gboolean {
            ReportView *self = static_cast<ReportView *>(p);
            self->scroll_timer_ = 0;
            int ord = self->pending_scroll_ordinal_;
            self->pending_scroll_ordinal_ = -1;
            self->scroll_to_card(ord);
            return G_SOURCE_REMOVE;
        },
        this);
}

void ReportView::navigate_error(int direction) {
    if (filter_ == ErrorFilter::All) set_filter(ErrorFilter::InaccuracyPlus);
    rebuild_error_list();
    if (error_list_.empty()) return;

    if (error_cursor_ < 0) {
        error_cursor_ = 0;
        if (direction > 0) {
            for (size_t i = 0; i < error_list_.size(); i++) {
                if (error_list_[i].first >= current_) {
                    error_cursor_ = (int)i;
                    break;
                }
            }
        } else {
            error_cursor_ = (int)error_list_.size() - 1;
            for (int i = (int)error_list_.size() - 1; i >= 0; i--) {
                if (error_list_[i].first <= current_) {
                    error_cursor_ = i;
                    break;
                }
            }
        }
    } else {
        int n = (int)error_list_.size();
        error_cursor_ = (error_cursor_ + direction + n) % n;
    }

    auto target = error_list_[error_cursor_];
    int ordinal = error_ordinal_in_kyoku(target.first, target.second);

    GtkListBoxRow *row =
        gtk_list_box_get_row_at_index(GTK_LIST_BOX(kyoku_list_), target.first);
    if (row) {
        navigating_ = true;
        gtk_list_box_select_row(GTK_LIST_BOX(kyoku_list_), row);
        navigating_ = false;
    }
    show_kyoku(target.first, ordinal);
}

void ReportView::next_error() { navigate_error(1); }
void ReportView::prev_error() { navigate_error(-1); }

void ReportView::next_kyoku() {
    if (report_.kyokus.empty()) return;
    int next = std::min((int)report_.kyokus.size() - 1, current_ + 1);
    GtkListBoxRow *row =
        gtk_list_box_get_row_at_index(GTK_LIST_BOX(kyoku_list_), next);
    if (row) gtk_list_box_select_row(GTK_LIST_BOX(kyoku_list_), row);
}

void ReportView::prev_kyoku() {
    if (report_.kyokus.empty()) return;
    int prev = std::max(0, current_ - 1);
    GtkListBoxRow *row =
        gtk_list_box_get_row_at_index(GTK_LIST_BOX(kyoku_list_), prev);
    if (row) gtk_list_box_select_row(GTK_LIST_BOX(kyoku_list_), row);
}

void ReportView::on_filter_all(GtkButton *, gpointer user_data) {
    ReportView *self = static_cast<ReportView *>(user_data);
    self->set_filter(ErrorFilter::All);
    self->show_kyoku(self->current_);
}

void ReportView::on_filter_inaccuracy(GtkButton *, gpointer user_data) {
    ReportView *self = static_cast<ReportView *>(user_data);
    self->set_filter(ErrorFilter::InaccuracyPlus);
    self->show_kyoku(self->current_);
}

void ReportView::on_filter_mistake(GtkButton *, gpointer user_data) {
    ReportView *self = static_cast<ReportView *>(user_data);
    self->set_filter(ErrorFilter::MistakePlus);
    self->show_kyoku(self->current_);
}

void ReportView::on_filter_blunder(GtkButton *, gpointer user_data) {
    ReportView *self = static_cast<ReportView *>(user_data);
    self->set_filter(ErrorFilter::BlunderOnly);
    self->show_kyoku(self->current_);
}

void ReportView::on_prev_error(GtkButton *, gpointer user_data) {
    static_cast<ReportView *>(user_data)->prev_error();
}

void ReportView::on_toggle_table(GtkToggleButton *b, gpointer user_data) {
    ReportView *self = static_cast<ReportView *>(user_data);
    self->show_table_ = gtk_toggle_button_get_active(b);
    self->update_board();
}

void ReportView::on_board_prev(GtkButton *, gpointer user_data) {
    ReportView *self = static_cast<ReportView *>(user_data);
    if (self->selected_ordinal_ > 0)
        self->select_entry(self->selected_ordinal_ - 1, true);
}

void ReportView::on_board_next(GtkButton *, gpointer user_data) {
    ReportView *self = static_cast<ReportView *>(user_data);
    if (self->selected_ordinal_ + 1 < (int)self->visible_entries_.size())
        self->select_entry(self->selected_ordinal_ + 1, true);
}

gboolean ReportView::on_card_press(GtkWidget *widget, GdkEventButton *event,
                                   gpointer user_data) {
    if (!event || event->type != GDK_BUTTON_PRESS || event->button != 1)
        return FALSE;
    ReportView *self = static_cast<ReportView *>(user_data);
    int ordinal =
        GPOINTER_TO_INT(g_object_get_data(G_OBJECT(widget), "ordinal"));
    self->select_entry(ordinal, false);
    return FALSE;
}

void ReportView::select_entry(int ordinal, bool scroll) {
    if (ordinal < 0 || ordinal >= (int)visible_entries_.size()) return;
    selected_ordinal_ = ordinal;
    refresh_card_selection();
    update_board();
    if (scroll) schedule_scroll_to_card(ordinal);
}

void ReportView::refresh_card_selection() {
    for (size_t i = 0; i < entry_widgets_.size(); i++) {
        GtkStyleContext *sc =
            gtk_widget_get_style_context(entry_widgets_[i]);
        if ((int)i == selected_ordinal_)
            gtk_style_context_add_class(sc, "card-selected");
        else
            gtk_style_context_remove_class(sc, "card-selected");
    }
}

void ReportView::on_next_error(GtkButton *, gpointer user_data) {
    static_cast<ReportView *>(user_data)->next_error();
}


namespace {

std::string esc_markup(const std::string &s) {
    gchar *e = g_markup_escape_text(s.c_str(), -1);
    std::string r = e ? e : "";
    g_free(e);
    return r;
}

int tile_sort_value(const std::string &code) {
    if (code.size() < 2) return 10000;
    char r = code[0], s = code[1];
    int suit = s == 'm' ? 0 : (s == 'p' ? 1 : (s == 's' ? 2 : 3));
    int rank = (r >= '1' && r <= '9') ? (r - '0') : 10;
    return suit * 100 + rank;
}

std::string fuuro_type_label(const std::string &type) {
    if (type == "chi") return "чи";
    if (type == "pon") return "пон";
    if (type == "daiminkan") return "дайминкан";
    if (type == "ankan") return "анкан";
    if (type == "kakan") return "какан";
    return type;
}

GtkWidget *build_meld_group(const Fuuro &f, int actor, bool small,
                            int extra_rot = 0) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 1);
    gtk_widget_set_valign(box, GTK_ALIGN_END);
    auto upright = [&](const std::string &code) -> GtkWidget * {
        GtkWidget *w =
            small ? tile_image_small_rotated(code, extra_rot)
                  : tile_image_medium_rotated(code, extra_rot);
        gtk_widget_set_valign(w, GTK_ALIGN_END);
        return w;
    };
    auto sideways = [&](const std::string &code) -> GtkWidget * {
        int rot = (90 + extra_rot) % 360;
        GtkWidget *w = small ? tile_image_small_rotated(code, rot)
                             : tile_image_medium_rotated(code, rot);
        gtk_widget_set_valign(w, GTK_ALIGN_END);
        return w;
    };
    auto back = [&]() -> GtkWidget * {
        GtkWidget *w = small ? tile_image_small_back_rotated(extra_rot)
                             : tile_image_medium_back();
        gtk_widget_set_valign(w, GTK_ALIGN_END);
        return w;
    };
    int rel = -1;
    if (f.target >= 0 && actor >= 0)
        rel = ((f.target - actor) % 4 + 4) % 4;

    if (f.type == "ankan") {
        if (f.consumed.size() >= 4) {
            gtk_box_pack_start(GTK_BOX(box), back(), FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(box), upright(f.consumed[1]), FALSE,
                               FALSE, 0);
            gtk_box_pack_start(GTK_BOX(box), upright(f.consumed[2]), FALSE,
                               FALSE, 0);
            gtk_box_pack_start(GTK_BOX(box), back(), FALSE, FALSE, 0);
        } else {
            for (const auto &c : f.consumed)
                gtk_box_pack_start(GTK_BOX(box), upright(c), FALSE, FALSE, 0);
        }
    } else if (f.type == "chi") {
        struct Item {
            std::string code;
            bool called;
        };
        std::vector<Item> items;
        if (!f.pai.empty()) items.push_back({f.pai, true});
        for (const auto &c : f.consumed) items.push_back({c, false});
        std::stable_sort(items.begin(), items.end(),
                         [](const Item &a, const Item &b) {
                             return tile_sort_value(a.code) <
                                    tile_sort_value(b.code);
                         });
        for (const auto &it : items)
            gtk_box_pack_start(GTK_BOX(box),
                               it.called ? sideways(it.code) : upright(it.code),
                               FALSE, FALSE, 0);
    } else {
        int total = f.type == "daiminkan" ? 4 : 3;
        int called_pos = -1;
        if (rel == 3) called_pos = 0;
        else if (rel == 2) called_pos = 1;
        else if (rel == 1) called_pos = total == 4 ? 3 : 2;
        bool called_sideways = called_pos >= 0;
        if (called_pos < 0) called_pos = 0;
        std::vector<std::string> slots(total, "");
        if (!f.pai.empty()) slots[called_pos] = f.pai;
        int idx = 0;
        for (int i = 0; i < total; i++) {
            if (i == called_pos) continue;
            if (idx >= (int)f.consumed.size()) break;
            slots[i] = f.consumed[idx++];
        }
        if (f.type == "kakan") {
            for (int i = 0; i < 3; i++) {
                if (i == called_pos) {
                    bool horizontal = extra_rot == 90 || extra_rot == 270;
                    GtkWidget *stack = gtk_box_new(
                        horizontal ? GTK_ORIENTATION_HORIZONTAL
                                   : GTK_ORIENTATION_VERTICAL,
                        0);
                    gtk_widget_set_valign(stack, GTK_ALIGN_END);
                    std::string extra =
                        f.consumed.size() > 2
                            ? f.consumed[2]
                            : (f.consumed.empty() ? f.pai : f.consumed.back());
                    bool extra_first =
                        extra_rot == 0 || extra_rot == 90;
                    if (extra_first)
                        gtk_box_pack_start(GTK_BOX(stack), sideways(extra),
                                           FALSE, FALSE, 0);
                    if (!slots[i].empty())
                        gtk_box_pack_start(GTK_BOX(stack), sideways(slots[i]),
                                           FALSE, FALSE, 0);
                    if (!extra_first)
                        gtk_box_pack_start(GTK_BOX(stack), sideways(extra),
                                           FALSE, FALSE, 0);
                    gtk_box_pack_start(GTK_BOX(box), stack, FALSE, FALSE, 0);
                } else if (!slots[i].empty()) {
                    gtk_box_pack_start(GTK_BOX(box), upright(slots[i]), FALSE,
                                       FALSE, 0);
                }
            }
        } else {
            for (int i = 0; i < total; i++) {
                if (slots[i].empty()) continue;
                bool side = (i == called_pos) && called_sideways;
                gtk_box_pack_start(GTK_BOX(box),
                                   side ? sideways(slots[i]) : upright(slots[i]),
                                   FALSE, FALSE, 0);
            }
        }
    }
    std::string tip = fuuro_type_label(f.type);
    if (rel == 1) tip += " · взято: справа";
    else if (rel == 2) tip += " · взято: напротив";
    else if (rel == 3) tip += " · взято: слева";
    gtk_widget_set_tooltip_text(box, tip.c_str());
    return box;
}

GtkWidget *small_meld_widget(const Fuuro &f, int actor, int extra_rot = 0) {
    return build_meld_group(f, actor, true, extra_rot);
}

GtkWidget *own_meld_widget(const Fuuro &f, int self_id) {
    return build_meld_group(f, self_id, false, 0);
}

std::string dora_from_indicator(const std::string &code) {
    if (code.size() >= 2) {
        char n = code[0], suit = code[1];
        if (n >= '1' && n <= '9' &&
            (suit == 'm' || suit == 'p' || suit == 's')) {
            char next = n == '9' ? '1' : (char)(n + 1);
            return std::string(1, next) + suit;
        }
    }
    if (code == "E") return "S";
    if (code == "S") return "W";
    if (code == "W") return "N";
    if (code == "N") return "E";
    if (code == "P") return "F";
    if (code == "F") return "C";
    if (code == "C") return "P";
    return "";
}

} // namespace

GtkWidget *ReportView::build_board_cell(const Entry &e, int actor,
                                        int seat_off) const {
    const TableState &t = e.table;
    const TablePlayer &p = t.players[actor];
    bool is_self = actor == t.player_id;
    bool side = seat_off == 1 || seat_off == 3;
    int seat_rot = seat_off == 1 ? 270
                                 : (seat_off == 2 ? 180
                                                  : (seat_off == 3 ? 90 : 0));
    GtkWidget *box =
        gtk_box_new(side ? GTK_ORIENTATION_HORIZONTAL : GTK_ORIENTATION_VERTICAL,
                    side ? 6 : 2);
    GtkStyleContext *sc = gtk_widget_get_style_context(box);
    gtk_style_context_add_class(sc, "board-seat");
    if (is_self) gtk_style_context_add_class(sc, "board-self");
    if (actor == e.last_actor) gtk_style_context_add_class(sc, "board-event");

    static const char *winds[4] = {"E", "S", "W", "N"};
    int wind = ((actor - t.oya) % 4 + 4) % 4;
    std::ostringstream ls;
    ls << "<b>" << winds[wind];
    if (is_self) ls << " · Вы";
    ls << " · " << esc_markup(p.name.empty() ? "—" : p.name) << "</b> · "
       << t.scores[actor];
    if (actor == t.oya) ls << " · дилер";
    GtkWidget *head = gtk_label_new(nullptr);
    gtk_label_set_markup(GTK_LABEL(head), ls.str().c_str());
    gtk_widget_set_halign(head, GTK_ALIGN_CENTER);
    if (seat_off == 3)
        gtk_label_set_angle(GTK_LABEL(head), 90);
    else if (seat_off == 1)
        gtk_label_set_angle(GTK_LABEL(head), 270);

    GtkWidget *meld_box = nullptr;
    if (!p.melds.empty()) {
        if (side) {
            meld_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
            for (const auto &m : p.melds) {
                GtkWidget *g = small_meld_widget(m, actor, seat_rot);
                gtk_widget_set_halign(g, GTK_ALIGN_CENTER);
                gtk_box_pack_start(GTK_BOX(meld_box), g, FALSE, FALSE, 0);
            }
        } else {
            meld_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
            for (const auto &m : p.melds)
                gtk_box_pack_start(GTK_BOX(meld_box),
                                   small_meld_widget(m, actor, seat_rot), FALSE,
                                   FALSE, 0);
        }
        gtk_widget_set_halign(meld_box, GTK_ALIGN_CENTER);
    }

    GtkWidget *river = nullptr;
    if (p.discards.empty()) {
        river = dim_label("Сбросы: —");
    } else {
        int n = (int)p.discards.size();
        const int per_row = 6;
        int chunks = (n + per_row - 1) / per_row;
        auto make_discard_tile = [&](int i) -> GtkWidget * {
            const TableDiscard &d = p.discards[i];
            bool hl_last = actor == e.last_actor && actor != t.player_id &&
                           !e.at_opponent_kakan && i + 1 == n &&
                           d.pai == e.tile;
            int rot = (seat_rot + (d.riichi ? 90 : 0)) % 360;
            return tile_image_small_rotated_marked(
                d.pai, rot, d.riichi || hl_last, d.tsumogiri);
        };

        if (side) {
            // Left/right rivers: columns of 6 rotated tiles. The first column
            // is nearest the table center; later columns move toward the
            // player. seat_off 1 (right): center is left, player's
            // left-to-right is bottom-to-top. seat_off 3 (left): center is
            // right, player's left-to-right is top-to-bottom.
            GtkWidget *cols = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
            int start_c = seat_off == 1 ? 0 : chunks - 1;
            int end_c = seat_off == 1 ? chunks : -1;
            int step = seat_off == 1 ? 1 : -1;
            for (int c = start_c; c != end_c; c += step) {
                GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
                // Partial columns start at the player's left edge.
                gtk_widget_set_valign(
                    col, seat_off == 1 ? GTK_ALIGN_END : GTK_ALIGN_START);
                if (seat_off == 1) {
                    for (int i = std::min(n, (c + 1) * per_row) - 1;
                         i >= c * per_row; --i)
                        gtk_box_pack_start(GTK_BOX(col), make_discard_tile(i),
                                           FALSE, FALSE, 0);
                } else {
                    for (int i = c * per_row;
                         i < n && i < (c + 1) * per_row; i++)
                        gtk_box_pack_start(GTK_BOX(col), make_discard_tile(i),
                                           FALSE, FALSE, 0);
                }
                gtk_box_pack_start(GTK_BOX(cols), col, FALSE, FALSE, 0);
            }
            river = cols;
        } else {
            // Top/bottom rivers: rows of 6. The first row is nearest the
            // table center; later rows move toward the player. seat_off 0
            // (bottom): center is above, left-to-right is normal. seat_off 2
            // (top): center is below, left-to-right is mirrored
            // (right-to-left on screen).
            GtkWidget *rows = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
            int start_c = seat_off == 0 ? 0 : chunks - 1;
            int end_c = seat_off == 0 ? chunks : -1;
            int step = seat_off == 0 ? 1 : -1;
            for (int c = start_c; c != end_c; c += step) {
                GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 1);
                // Partial rows start at the player's left edge.
                gtk_widget_set_halign(
                    row, seat_off == 2 ? GTK_ALIGN_END : GTK_ALIGN_START);
                if (seat_off == 2) {
                    for (int i = std::min(n, (c + 1) * per_row) - 1;
                         i >= c * per_row; --i)
                        gtk_box_pack_start(GTK_BOX(row), make_discard_tile(i),
                                           FALSE, FALSE, 0);
                } else {
                    for (int i = c * per_row;
                         i < n && i < (c + 1) * per_row; i++)
                        gtk_box_pack_start(GTK_BOX(row), make_discard_tile(i),
                                           FALSE, FALSE, 0);
                }
                gtk_box_pack_start(GTK_BOX(rows), row, FALSE, FALSE, 0);
            }
            river = rows;
        }
    }

    if (side) {
        GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_widget_set_valign(outer, GTK_ALIGN_CENTER);
        gtk_box_pack_start(GTK_BOX(outer), head, FALSE, FALSE, 0);
        if (meld_box)
            gtk_box_pack_start(GTK_BOX(outer), meld_box, FALSE, FALSE, 0);
        if (seat_off == 3) {
            gtk_box_pack_start(GTK_BOX(box), outer, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(box), river, FALSE, FALSE, 0);
        } else {
            gtk_box_pack_start(GTK_BOX(box), river, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(box), outer, FALSE, FALSE, 0);
        }
    } else if (seat_off == 2) {
        // Top player: header and melds are on the outer side, river is
        // nearest the center.
        gtk_box_pack_start(GTK_BOX(box), head, FALSE, FALSE, 0);
        if (meld_box)
            gtk_box_pack_start(GTK_BOX(box), meld_box, FALSE, FALSE, 0);
        gtk_widget_set_halign(river, GTK_ALIGN_CENTER);
        gtk_box_pack_start(GTK_BOX(box), river, FALSE, FALSE, 0);
    } else {
        // Bottom player: river is nearest the center, header is on the outer
        // side.
        gtk_widget_set_halign(river, GTK_ALIGN_CENTER);
        gtk_box_pack_start(GTK_BOX(box), river, FALSE, FALSE, 0);
        if (meld_box)
            gtk_box_pack_start(GTK_BOX(box), meld_box, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(box), head, FALSE, FALSE, 0);
    }
    return box;
}

GtkWidget *ReportView::build_board_center(const Entry &e) const {
    const TableState &t = e.table;
    GtkWidget *frame = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(frame),
                                "board-center");
    gtk_widget_set_halign(frame, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(frame, GTK_ALIGN_CENTER);
    gtk_widget_set_size_request(frame, 176, 150);
    GtkWidget *overlay = gtk_overlay_new();
    gtk_box_pack_start(GTK_BOX(frame), overlay, TRUE, TRUE, 0);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_halign(box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_start(box, 16);
    gtk_widget_set_margin_end(box, 16);
    gtk_widget_set_margin_top(box, 14);
    gtk_widget_set_margin_bottom(box, 14);

    std::ostringstream hs;
    hs << "<b>" << kyoku_label(t.kyoku) << "</b> · хонба " << t.honba;
    GtkWidget *hl = gtk_label_new(nullptr);
    gtk_label_set_markup(GTK_LABEL(hl), hs.str().c_str());
    gtk_box_pack_start(GTK_BOX(box), hl, FALSE, FALSE, 0);

    GtkWidget *left =
        gtk_label_new(("Осталось тайлов: " + std::to_string(e.tiles_left)).c_str());
    gtk_style_context_add_class(gtk_widget_get_style_context(left), "dim");
    gtk_box_pack_start(GTK_BOX(box), left, FALSE, FALSE, 0);

    if (t.kyotaku > 0) {
        GtkWidget *krow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
        gtk_box_pack_start(GTK_BOX(krow), dim_label("Киотаку:"), FALSE, FALSE,
                           0);
        gtk_box_pack_start(GTK_BOX(krow), riichi_stick_image(), FALSE, FALSE,
                           0);
        GtkWidget *kcount =
            gtk_label_new(("×" + std::to_string(t.kyotaku)).c_str());
        gtk_box_pack_start(GTK_BOX(krow), kcount, FALSE, FALSE, 0);
        std::string tip = "Киотаку: " + std::to_string(t.kyotaku) +
                          " × 1000 очков";
        gtk_widget_set_tooltip_text(krow, tip.c_str());
        gtk_box_pack_start(GTK_BOX(box), krow, FALSE, FALSE, 0);
    }

    std::vector<std::string> doras;
    for (const auto &ind : t.dora) {
        std::string d = dora_from_indicator(ind);
        if (!d.empty()) doras.push_back(d);
    }
    if (!doras.empty()) {
        GtkWidget *drow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
        gtk_box_pack_start(GTK_BOX(drow), dim_label("Дора:"), FALSE, FALSE, 0);
        for (const auto &d : doras)
            gtk_box_pack_start(GTK_BOX(drow), tile_image_small(d), FALSE, FALSE,
                               0);
        gtk_box_pack_start(GTK_BOX(box), drow, FALSE, FALSE, 0);
    }

    int actor = e.last_actor;
    if (actor >= 0 && actor < 4) {
        std::string name = t.players[actor].name;
        std::string event;
        if (actor == t.player_id) event = "Ваш ход · взята";
        else if (e.at_opponent_kakan) event = "Какан · " + name;
        else event = "Сброс · " + name;
        GtkWidget *erow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        GtkWidget *el = gtk_label_new(nullptr);
        gtk_label_set_markup(
            GTK_LABEL(el),
            ("<b>" + esc_markup(event) + "</b>").c_str());
        gtk_box_pack_start(GTK_BOX(erow), el, FALSE, FALSE, 0);
        if (!e.tile.empty())
            gtk_box_pack_start(GTK_BOX(erow), tile_image_small(e.tile, true),
                               FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(box), erow, FALSE, FALSE, 0);
    }
    gtk_container_add(GTK_CONTAINER(overlay), box);

    // Player riichi sticks lie inside the central square, parallel to the
    // corresponding side of the table.
    auto add_stick = [&](int who, int rotation, GtkAlign halign,
                         GtkAlign valign, int ms, int me, int mt, int mb) {
        if (who < 0 || who > 3 || !t.players[who].riichi) return;
        GtkWidget *stick = riichi_stick_image(rotation);
        gtk_widget_set_halign(stick, halign);
        gtk_widget_set_valign(stick, valign);
        gtk_widget_set_margin_start(stick, ms);
        gtk_widget_set_margin_end(stick, me);
        gtk_widget_set_margin_top(stick, mt);
        gtk_widget_set_margin_bottom(stick, mb);
        std::string tip = "Риичи";
        if (!t.players[who].name.empty())
            tip += " · " + t.players[who].name;
        gtk_widget_set_tooltip_text(stick, tip.c_str());
        gtk_overlay_add_overlay(GTK_OVERLAY(overlay), stick);
    };
    add_stick(t.player_id, 0, GTK_ALIGN_CENTER, GTK_ALIGN_END, 0, 0, 0, 3);
    add_stick((t.player_id + 2) % 4, 0, GTK_ALIGN_CENTER, GTK_ALIGN_START, 0,
              0, 3, 0);
    add_stick((t.player_id + 3) % 4, 90, GTK_ALIGN_START, GTK_ALIGN_CENTER, 3,
              0, 0, 0);
    add_stick((t.player_id + 1) % 4, 90, GTK_ALIGN_END, GTK_ALIGN_CENTER, 0, 3,
              0, 0);
    return frame;
}

void ReportView::update_board() {
    if (!board_area_ || !board_content_) return;
    GList *children = gtk_container_get_children(GTK_CONTAINER(board_content_));
    for (GList *it = children; it; it = it->next)
        gtk_widget_destroy(GTK_WIDGET(it->data));
    g_list_free(children);

    if (!show_table_ || selected_ordinal_ < 0 ||
        selected_ordinal_ >= (int)visible_entries_.size()) {
        gtk_widget_hide(board_area_);
        return;
    }
    const Entry &e = *visible_entries_[selected_ordinal_];
    if (!e.table.valid) {
        gtk_widget_hide(board_area_);
        return;
    }
    const TableState &t = e.table;
    int pid = t.player_id;
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
    gtk_style_context_add_class(gtk_widget_get_style_context(grid),
                                "board-grid");
    gtk_widget_set_halign(grid, GTK_ALIGN_CENTER);

    GtkWidget *top = build_board_cell(e, (pid + 2) % 4, 2);
    gtk_widget_set_halign(top, GTK_ALIGN_CENTER);
    gtk_grid_attach(GTK_GRID(grid), top, 1, 0, 1, 1);

    GtkWidget *left = build_board_cell(e, (pid + 3) % 4, 3);
    gtk_widget_set_halign(left, GTK_ALIGN_END);
    gtk_widget_set_valign(left, GTK_ALIGN_CENTER);
    gtk_grid_attach(GTK_GRID(grid), left, 0, 1, 1, 1);

    GtkWidget *center = build_board_center(e);
    gtk_grid_attach(GTK_GRID(grid), center, 1, 1, 1, 1);

    GtkWidget *right = build_board_cell(e, (pid + 1) % 4, 1);
    gtk_widget_set_halign(right, GTK_ALIGN_START);
    gtk_widget_set_valign(right, GTK_ALIGN_CENTER);
    gtk_grid_attach(GTK_GRID(grid), right, 2, 1, 1, 1);

    GtkWidget *bottom = build_board_cell(e, pid, 0);
    gtk_widget_set_halign(bottom, GTK_ALIGN_CENTER);
    gtk_grid_attach(GTK_GRID(grid), bottom, 1, 2, 1, 1);
    gtk_box_pack_start(GTK_BOX(board_content_), grid, FALSE, FALSE, 0);

    std::string info = "Ход " + std::to_string(selected_ordinal_ + 1) +
                       " из " + std::to_string(visible_entries_.size()) +
                       " · " + kyoku_label(t.kyoku) +
                       " · хонба " + std::to_string(t.honba);
    gtk_label_set_text(GTK_LABEL(board_info_), info.c_str());
    if (board_prev_) {
        gtk_widget_set_sensitive(board_prev_, selected_ordinal_ > 0);
        gtk_widget_set_sensitive(
            board_next_,
            selected_ordinal_ + 1 < (int)visible_entries_.size());
    }
    gtk_widget_show_all(board_content_);
    gtk_widget_show_all(board_area_);
}

GtkWidget *ReportView::build_candidate_row(
    const Candidate &c, double best, const std::vector<Move> &expected_moves,
    const std::vector<Move> &actual_moves) const {
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_style_context_add_class(gtk_widget_get_style_context(row), "cand-row");
    if (c.moves.empty()) return row;

    bool is_actual = candidate_matches(c.moves, actual_moves);
    bool is_expected = candidate_matches(c.moves, expected_moves);
    if (is_expected)
        gtk_style_context_add_class(gtk_widget_get_style_context(row),
                                    "expected-row");
    else if (is_actual)
        gtk_style_context_add_class(gtk_widget_get_style_context(row),
                                    "actual-row");

    gtk_box_pack_start(GTK_BOX(row), candidate_action_widget(c), FALSE, FALSE, 0);

    std::string danger =
        c.has_review ? fmt("%.4f%%", c.houjuu_prob * 100.0) : "—";
    std::string ev = c.has_review ? fmt("%.2f", c.pt_exp_total) : "—";
    std::string delta = c.has_review ? fmt("%+.2f", c.pt_exp_total - best) : "—";
    gtk_box_pack_start(GTK_BOX(row), fixed_label(danger, 75), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), fixed_label(ev, 70), FALSE, FALSE, 0);
    gtk_box_pack_start(
        GTK_BOX(row),
        fixed_label(delta, 55,
                    c.has_review && std::abs(c.pt_exp_total - best) < 1e-9),
        FALSE, FALSE, 0);
    return row;
}

GtkWidget *ReportView::build_entry_card(const Entry &e) const {
    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(card), "card");

    // Header
    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    int sev = entry_severity(e);
    static const char *sev_text[] = {"совпадает", "допустимо", "неточность",
                                     "ошибка", "зевок"};
    static const char *sev_class[] = {"badge-agree", "badge-tolerable",
                                      "badge-inaccuracy", "badge-mistake",
                                      "badge-blunder"};
    GtkWidget *badge = gtk_label_new(sev_text[sev]);
    GtkStyleContext *bc = gtk_widget_get_style_context(badge);
    gtk_style_context_add_class(bc, "badge");
    gtk_style_context_add_class(bc, sev_class[sev]);
    if (e.has_ev_loss) {
        char tip[128];
        std::snprintf(tip, sizeof(tip),
                      "ΔEV = %.2f\nПороги: неточность > %.2f, ошибка > %.2f, "
                      "зевок > %.2f",
                      e.ev_loss, thr_inaccuracy_, thr_mistake_, thr_blunder_);
        gtk_widget_set_tooltip_text(badge, tip);
    }
    gtk_box_pack_start(GTK_BOX(header), badge, FALSE, FALSE, 0);

    std::ostringstream title;
    title << "<b>Ход " << e.junme << "</b>"
          << " · осталось тайлов: " << e.tiles_left;
    GtkWidget *title_label = gtk_label_new(nullptr);
    gtk_label_set_markup(GTK_LABEL(title_label), title.str().c_str());
    gtk_box_pack_start(GTK_BOX(header), title_label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(card), header, FALSE, FALSE, 0);

    GtkWidget *body = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_hexpand(left, TRUE);

    // Hand and fuuro
    GtkWidget *hand_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GtkWidget *hand_lbl = dim_label("Рука:");
    gtk_widget_set_valign(hand_lbl, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(hand_row), hand_lbl, FALSE, FALSE, 0);
    GtkWidget *hand_tiles = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 1);
    for (size_t i = 0; i < e.tehai.size(); i++) {
        bool hl = (i + 1 == e.tehai.size()) && !e.tile.empty() &&
                  e.tehai[i] == e.tile;
        gtk_box_pack_start(GTK_BOX(hand_tiles),
                           tile_image_medium(e.tehai[i], hl), FALSE, FALSE, 0);
    }
    gtk_box_pack_start(GTK_BOX(hand_row), hand_tiles, FALSE, FALSE, 0);

    std::vector<Fuuro> own_melds;
    if (e.table.valid)
        own_melds = e.table.players[e.table.player_id].melds;
    if (own_melds.empty() && !e.fuuros.empty()) own_melds = e.fuuros;

    GtkWidget *meld_row = nullptr;
    if (!own_melds.empty()) {
        meld_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        int self_id = e.table.valid ? e.table.player_id : -1;
        for (const auto &f : own_melds)
            gtk_box_pack_start(GTK_BOX(meld_row), own_meld_widget(f, self_id),
                               FALSE, FALSE, 0);
        gtk_widget_set_margin_start(meld_row, 64);  // промежуток ~2 тайла
        GtkWidget *top_line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_set_valign(hand_row, GTK_ALIGN_END);
        gtk_box_pack_start(GTK_BOX(top_line), hand_row, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(top_line), meld_row, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(left), top_line, FALSE, FALSE, 0);
    } else {
        gtk_box_pack_start(GTK_BOX(left), hand_row, FALSE, FALSE, 0);
    }

    // Actual vs expected
    GtkWidget *cmp = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_pack_start(GTK_BOX(cmp), dim_label("Факт:"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(cmp), moves_widget(e.actual), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(cmp), dim_label("   Лучше:"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(cmp), moves_widget(e.expected), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(left), cmp, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(body), left, TRUE, TRUE, 0);

    GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_size_request(right, 333, -1);
    gtk_widget_set_valign(right, GTK_ALIGN_START);

    std::vector<Candidate> candidates = group_candidates(e.details);
    if (candidates.empty()) {
        gtk_box_pack_start(GTK_BOX(right),
                           dim_label("Нет подробных оценок для этой раздачи."),
                           FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(body), right, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(card), body, FALSE, FALSE, 0);
        return card;
    }

    double best = e.details[0].pt_exp_total;
    for (const auto &c : e.details)
        if (c.has_review) best = std::max(best, c.pt_exp_total);

    GtkWidget *thead = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GtkWidget *h_action = fixed_label("Ход", 120, true);
    GtkWidget *h_risk = fixed_label("Риск", 75, true);
    GtkWidget *h_ev = fixed_label("EV", 70, true);
    GtkWidget *h_delta = fixed_label("ΔEV", 55, true);
    gtk_widget_set_tooltip_text(h_risk, "危険度: вероятность, что соперник выиграет на этом сбросе");
    gtk_widget_set_tooltip_text(h_ev, "期待値: ожидаемая полезность после хода");
    gtk_widget_set_tooltip_text(h_delta, "Отставание от лучшего хода по EV");
    gtk_box_pack_start(GTK_BOX(thead), h_action, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(thead), h_risk, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(thead), h_ev, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(thead), h_delta, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(right), thead, FALSE, FALSE, 0);

    std::vector<int> valid;
    for (int i = 0; i < (int)candidates.size(); i++)
        if (!candidates[i].moves.empty()) valid.push_back(i);

    std::vector<bool> shown(candidates.size(), false);
    int top = std::min<int>(4, (int)valid.size());
    for (int i = 0; i < top; i++) {
        int idx = valid[i];
        gtk_box_pack_start(GTK_BOX(right),
                           build_candidate_row(candidates[idx], best,
                                               e.expected, e.actual),
                           FALSE, FALSE, 0);
        shown[idx] = true;
    }

    // Keep the actual move visible even if it is outside the top 4.
    if (!e.actual.empty()) {
        for (int idx : valid) {
            if (shown[idx]) continue;
            if (!candidate_matches(candidates[idx].moves, e.actual))
                continue;
            gtk_box_pack_start(GTK_BOX(right),
                               build_candidate_row(candidates[idx], best,
                                                   e.expected, e.actual),
                               FALSE, FALSE, 0);
            shown[idx] = true;
            break;
        }
    }

    int remaining = 0;
    for (bool s : shown)
        if (!s) remaining++;
    if (remaining > 0) {
        GtkWidget *expander = gtk_expander_new(nullptr);
        char label[64];
        std::snprintf(label, sizeof(label), "Показать все %d вариантов",
                      (int)candidates.size());
        gtk_expander_set_label(GTK_EXPANDER(expander), label);
        GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_container_set_border_width(GTK_CONTAINER(box), 4);
        for (int idx : valid) {
            if (shown[idx]) continue;
            gtk_box_pack_start(GTK_BOX(box),
                               build_candidate_row(candidates[idx], best,
                                                   e.expected, e.actual),
                               FALSE, FALSE, 0);
        }
        gtk_container_add(GTK_CONTAINER(expander), box);
        gtk_box_pack_start(GTK_BOX(right), expander, FALSE, FALSE, 0);
    }

    gtk_box_pack_start(GTK_BOX(body), right, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(card), body, FALSE, FALSE, 0);
    return card;
}

