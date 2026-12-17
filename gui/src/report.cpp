#include "report.hpp"
#include "tiles.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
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
    auto t = j.find("tsumogiri");
    if (t != j.end() && t->is_boolean()) m.tsumogiri = t->get<bool>();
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

bool same_move(const Move &a, const Move &b) {
    return a.type == b.type && a.pai == b.pai && a.tsumogiri == b.tsumogiri;
}

bool moves_equal(const std::vector<Move> &a, const std::vector<Move> &b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++)
        if (!same_move(a[i], b[i])) return false;
    return true;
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
            gtk_box_pack_start(GTK_BOX(box), tile_image(m.pai), FALSE, FALSE, 0);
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

GtkWidget *candidate_action_widget(const Move &m) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_set_size_request(box, 150, -1);
    if (!m.pai.empty()) {
        gtk_box_pack_start(GTK_BOX(box), tile_image(m.pai), FALSE, FALSE, 0);
        if (m.type != "dahai") {
            GtkWidget *l = gtk_label_new(move_label(m).c_str());
            gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim");
            gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
        }
    } else {
        GtkWidget *l = gtk_label_new(move_label(m).c_str());
        gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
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
    if (m.type == "hora") return "хора";
    if (m.type == "tsumo") return "цумо";
    if (m.type == "ryukyoku") return "рюкёку";
    return m.type;
}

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
                        k.entries.push_back(std::move(e));
                    }
                }
                out.kyokus.push_back(std::move(k));
            }
        }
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
    filter_errors_ = gtk_button_new_with_label("Ошибки");
    g_signal_connect(filter_all_, "clicked", G_CALLBACK(on_filter_all), this);
    g_signal_connect(filter_errors_, "clicked", G_CALLBACK(on_filter_errors),
                     this);
    gtk_box_pack_start(GTK_BOX(toolbar), filter_all_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(toolbar), filter_errors_, FALSE, FALSE, 0);

    GtkWidget *spacer = gtk_label_new("");
    gtk_box_pack_start(GTK_BOX(toolbar), spacer, TRUE, TRUE, 0);
    GtkWidget *prev = gtk_button_new_with_label("◀ Пред. ошибка");
    GtkWidget *next = gtk_button_new_with_label("След. ошибка ▶");
    g_signal_connect(prev, "clicked", G_CALLBACK(on_prev_error), this);
    g_signal_connect(next, "clicked", G_CALLBACK(on_next_error), this);
    gtk_box_pack_start(GTK_BOX(toolbar), prev, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(toolbar), next, FALSE, FALSE, 0);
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
    error_list_.clear();
    for (size_t ki = 0; ki < report_.kyokus.size(); ki++) {
        const auto &k = report_.kyokus[ki];
        for (size_t ei = 0; ei < k.entries.size(); ei++) {
            if (k.entries[ei].acceptance == "disagree")
                error_list_.emplace_back((int)ki, (int)ei);
        }
    }

    int total = 0, agree = 0;
    for (const auto &k : report_.kyokus)
        for (const auto &e : k.entries) {
            total++;
            if (e.acceptance == "agree") agree++;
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

    std::ostringstream el;
    el << "Ошибки (" << error_list_.size() << ")";
    gtk_button_set_label(GTK_BUTTON(filter_errors_), el.str().c_str());
    set_errors_only(false);

    rebuild_kyoku_list();

    GtkListBoxRow *row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(kyoku_list_), 0);
    if (row) {
        gtk_list_box_select_row(GTK_LIST_BOX(kyoku_list_), row);
    } else {
        show_kyoku(-1);
    }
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

        int agree = 0, bad = 0;
        for (const auto &e : k.entries) {
            if (e.acceptance == "agree") agree++;
            else if (e.acceptance == "disagree") bad++;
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
        if (bad > 0) sub << " · " << bad << " ошиб.";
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

void ReportView::show_kyoku(int index, int scroll_ordinal) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(entries_box_));
    for (GList *it = children; it; it = it->next)
        gtk_widget_destroy(GTK_WIDGET(it->data));
    g_list_free(children);
    entry_widgets_.clear();

    if (index < 0 || index >= (int)report_.kyokus.size()) {
        gtk_label_set_markup(GTK_LABEL(kyoku_header_), "");
        return;
    }
    current_ = index;
    const Kyoku &k = report_.kyokus[index];

    int agree = 0, tol = 0, bad = 0;
    for (const auto &e : k.entries) {
        if (e.acceptance == "agree") agree++;
        else if (e.acceptance == "tolerable") tol++;
        else bad++;
    }
    std::ostringstream h;
    h << "<b>" << kyoku_label(k.kyoku) << "</b>"
      << " · " << k.entries.size() << " решений"
      << " · <span foreground='#1e8e3e'>" << agree << " ✓</span>"
      << " · <span foreground='#c07a00'>" << tol << " ~</span>"
      << " · <span foreground='#d93025'>" << bad << " ✗</span>";
    gtk_label_set_markup(GTK_LABEL(kyoku_header_), h.str().c_str());

    int shown = 0;
    for (const auto &e : k.entries) {
        if (errors_only_ && e.acceptance != "disagree") continue;
        GtkWidget *card = build_entry_card(e);
        entry_widgets_.push_back(card);
        gtk_box_pack_start(GTK_BOX(entries_box_), card, FALSE, FALSE, 0);
        shown++;
    }
    if (shown == 0) {
        GtkWidget *l = gtk_label_new(
            errors_only_ ? "В этой раздаче ошибок нет." : "Решений нет.");
        gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim");
        gtk_widget_set_margin_start(l, 12);
        gtk_box_pack_start(GTK_BOX(entries_box_), l, FALSE, FALSE, 0);
    }
    gtk_widget_show_all(entries_box_);
    if (scroll_ordinal >= 0) scroll_to_card(scroll_ordinal);
}

void ReportView::set_errors_only(bool errors_only) {
    errors_only_ = errors_only;
    GtkStyleContext *a = gtk_widget_get_style_context(filter_all_);
    GtkStyleContext *e = gtk_widget_get_style_context(filter_errors_);
    if (errors_only) {
        gtk_style_context_add_class(a, "flat");
        gtk_style_context_remove_class(a, "filter-active");
        gtk_style_context_add_class(e, "filter-active");
        gtk_style_context_remove_class(e, "flat");
    } else {
        gtk_style_context_add_class(a, "filter-active");
        gtk_style_context_remove_class(a, "flat");
        gtk_style_context_add_class(e, "flat");
        gtk_style_context_remove_class(e, "filter-active");
    }
}

int ReportView::error_ordinal_in_kyoku(int kyoku_index, int entry_index) const {
    int ordinal = 0;
    const Kyoku &k = report_.kyokus[kyoku_index];
    for (int i = 0; i < entry_index && i < (int)k.entries.size(); i++)
        if (k.entries[i].acceptance == "disagree") ordinal++;
    return ordinal;
}

void ReportView::scroll_to_card(int ordinal) {
    if (ordinal < 0 || ordinal >= (int)entry_widgets_.size()) return;
    GtkWidget *w = entry_widgets_[ordinal];
    int x = 0, y = 0;
    if (gtk_widget_translate_coordinates(w, entries_box_, 0, 0, &x, &y)) {
        GtkAdjustment *adj =
            gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(entries_scroll_));
        double target = y - 10;
        double maxv = gtk_adjustment_get_upper(adj) -
                      gtk_adjustment_get_page_size(adj);
        if (target < 0) target = 0;
        if (target > maxv) target = maxv;
        gtk_adjustment_set_value(adj, target);
    }
}

void ReportView::navigate_error(int direction) {
    if (error_list_.empty()) return;
    if (!errors_only_) set_errors_only(true);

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
    self->set_errors_only(false);
    self->show_kyoku(self->current_);
}

void ReportView::on_filter_errors(GtkButton *, gpointer user_data) {
    ReportView *self = static_cast<ReportView *>(user_data);
    self->set_errors_only(true);
    self->show_kyoku(self->current_);
}

void ReportView::on_prev_error(GtkButton *, gpointer user_data) {
    static_cast<ReportView *>(user_data)->prev_error();
}

void ReportView::on_next_error(GtkButton *, gpointer user_data) {
    static_cast<ReportView *>(user_data)->next_error();
}


GtkWidget *ReportView::build_candidate_row(const Candidate &c, double best,
                                           const Move &expected_move,
                                           const Move &actual_move) const {
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_style_context_add_class(gtk_widget_get_style_context(row), "cand-row");
    if (c.moves.empty()) return row;
    const Move &m = c.moves.front();

    bool is_actual = !actual_move.type.empty() && same_move(m, actual_move);
    bool is_expected =
        !expected_move.type.empty() && same_move(m, expected_move);
    if (is_expected)
        gtk_style_context_add_class(gtk_widget_get_style_context(row),
                                    "expected-row");
    else if (is_actual)
        gtk_style_context_add_class(gtk_widget_get_style_context(row),
                                    "actual-row");

    gtk_box_pack_start(GTK_BOX(row), candidate_action_widget(m), FALSE, FALSE, 0);

    std::string danger =
        c.has_review ? fmt("%.4f%%", c.houjuu_prob * 100.0) : "—";
    std::string ev = c.has_review ? fmt("%.2f", c.pt_exp_total) : "—";
    std::string delta = c.has_review ? fmt("%+.2f", c.pt_exp_total - best) : "—";
    gtk_box_pack_start(GTK_BOX(row), fixed_label(danger, 90), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), fixed_label(ev, 90), FALSE, FALSE, 0);
    gtk_box_pack_start(
        GTK_BOX(row),
        fixed_label(delta, 80,
                    c.has_review && std::abs(c.pt_exp_total - best) < 1e-9),
        FALSE, FALSE, 0);
    return row;
}

GtkWidget *ReportView::build_entry_card(const Entry &e) const {
    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(card), "card");

    // Header
    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *badge = gtk_label_new(acceptance_text(e.acceptance).c_str());
    GtkStyleContext *bc = gtk_widget_get_style_context(badge);
    gtk_style_context_add_class(bc, "badge");
    gtk_style_context_add_class(bc, acceptance_class(e.acceptance).c_str());
    gtk_box_pack_start(GTK_BOX(header), badge, FALSE, FALSE, 0);

    std::ostringstream title;
    title << "<b>Ход " << e.junme << "</b>"
          << " · осталось плиток: " << e.tiles_left;
    GtkWidget *title_label = gtk_label_new(nullptr);
    gtk_label_set_markup(GTK_LABEL(title_label), title.str().c_str());
    gtk_box_pack_start(GTK_BOX(header), title_label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(card), header, FALSE, FALSE, 0);

    // Hand
    GtkWidget *hand = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
    gtk_box_pack_start(GTK_BOX(hand), dim_label("Рука:"), FALSE, FALSE, 0);
    for (size_t i = 0; i < e.tehai.size(); i++) {
        bool hl = (i + 1 == e.tehai.size()) && !e.tile.empty() &&
                  e.tehai[i] == e.tile;
        gtk_box_pack_start(GTK_BOX(hand), tile_image(e.tehai[i], hl), FALSE, FALSE,
                           0);
    }
    if (!e.fuuros.empty()) {
        gtk_box_pack_start(GTK_BOX(hand), dim_label("  Фууро:"), FALSE, FALSE, 0);
        for (const auto &f : e.fuuros) {
            if (!f.pai.empty())
                gtk_box_pack_start(GTK_BOX(hand), tile_image(f.pai), FALSE, FALSE,
                                   0);
            for (const auto &c : f.consumed)
                gtk_box_pack_start(GTK_BOX(hand), tile_image(c), FALSE, FALSE, 0);
        }
    }
    gtk_box_pack_start(GTK_BOX(card), hand, FALSE, FALSE, 0);

    // Actual vs expected
    GtkWidget *cmp = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(cmp), dim_label("Факт:"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(cmp), moves_widget(e.actual), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(cmp), dim_label("   Лучше:"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(cmp), moves_widget(e.expected), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(card), cmp, FALSE, FALSE, 0);

    if (e.details.empty()) {
        gtk_box_pack_start(GTK_BOX(card),
                           dim_label("Нет подробных оценок для этой раздачи."),
                           FALSE, FALSE, 0);
        return card;
    }

    double best = e.details[0].pt_exp_total;
    for (const auto &c : e.details)
        if (c.has_review) best = std::max(best, c.pt_exp_total);

    GtkWidget *thead = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GtkWidget *h_action = fixed_label("Ход", 150, true);
    GtkWidget *h_risk = fixed_label("Риск", 90, true);
    GtkWidget *h_ev = fixed_label("EV", 90, true);
    GtkWidget *h_delta = fixed_label("ΔEV", 80, true);
    gtk_widget_set_tooltip_text(h_risk, "危険度: вероятность, что соперник выиграет на этом сбросе");
    gtk_widget_set_tooltip_text(h_ev, "期待値: ожидаемая полезность после хода");
    gtk_widget_set_tooltip_text(h_delta, "Отставание от лучшего хода по EV");
    gtk_box_pack_start(GTK_BOX(thead), h_action, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(thead), h_risk, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(thead), h_ev, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(thead), h_delta, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(card), thead, FALSE, FALSE, 0);

    Move expected_move = e.expected.empty() ? Move{} : e.expected.front();
    Move actual_move = e.actual.empty() ? Move{} : e.actual.front();

    std::vector<int> valid;
    for (int i = 0; i < (int)e.details.size(); i++)
        if (!e.details[i].moves.empty()) valid.push_back(i);

    std::vector<bool> shown(e.details.size(), false);
    int top = std::min<int>(3, (int)valid.size());
    for (int i = 0; i < top; i++) {
        int idx = valid[i];
        gtk_box_pack_start(GTK_BOX(card),
                           build_candidate_row(e.details[idx], best, expected_move,
                                               actual_move),
                           FALSE, FALSE, 0);
        shown[idx] = true;
    }

    // Keep the actual move visible even if it is outside the top 3.
    if (!actual_move.type.empty()) {
        for (int idx : valid) {
            if (shown[idx]) continue;
            if (!same_move(e.details[idx].moves.front(), actual_move)) continue;
            gtk_box_pack_start(GTK_BOX(card),
                               build_candidate_row(e.details[idx], best,
                                                   expected_move, actual_move),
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
                      (int)e.details.size());
        gtk_expander_set_label(GTK_EXPANDER(expander), label);
        GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_container_set_border_width(GTK_CONTAINER(box), 4);
        for (int idx : valid) {
            if (shown[idx]) continue;
            gtk_box_pack_start(GTK_BOX(box),
                               build_candidate_row(e.details[idx], best,
                                                   expected_move, actual_move),
                               FALSE, FALSE, 0);
        }
        gtk_container_add(GTK_CONTAINER(expander), box);
        gtk_box_pack_start(GTK_BOX(card), expander, FALSE, FALSE, 0);
    }

    return card;
}

