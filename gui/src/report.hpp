#pragma once

#include <gtk/gtk.h>
#include <array>
#include <string>
#include <utility>
#include <vector>

struct Move {
    std::string type;
    int actor = -1;
    int target = -1;
    std::string pai;
    bool tsumogiri = false;
    std::vector<std::string> consumed;
};

struct Fuuro {
    std::string type;
    std::string pai;
    std::vector<std::string> consumed;
    int target = -1;
};

struct Candidate {
    std::vector<Move> moves;
    bool has_review = false;
    double houjuu_prob = 0.0;
    double houjuu_value = 0.0;
    double pt_exp_after = 0.0;
    double pt_exp_total = 0.0;
};

struct TableDiscard {
    std::string pai;
    bool tsumogiri = false;
    bool riichi = false;
};

struct TablePlayer {
    std::string name;
    std::vector<TableDiscard> discards;
    std::vector<Fuuro> melds;
    bool riichi = false;
};

struct TableState {
    bool valid = false;
    int player_id = 0;
    int kyoku = 0;
    int honba = 0;
    int kyotaku = 0;
    int oya = 0;
    std::array<int, 4> scores{{0, 0, 0, 0}};
    std::vector<std::string> dora;
    std::array<TablePlayer, 4> players;
};

struct Entry {
    int junme = 0;
    int tiles_left = 0;
    int last_actor = 0;
    std::string tile;
    bool at_opponent_kakan = false;
    std::vector<std::string> tehai;
    std::vector<Fuuro> fuuros;
    std::vector<Move> expected;
    std::vector<Move> actual;
    std::vector<Candidate> details;
    std::string acceptance;
    double ev_loss = 0.0;
    bool has_ev_loss = false;
    TableState table;
};

struct Kyoku {
    int kyoku = 0;
    int honba = 0;
    std::vector<Entry> entries;
};

struct Report {
    std::string engine;
    int player_id = 0;
    int total_reviewed = 0;
    double rating = 0.0;
    std::string review_time;
    std::string loading_time;
    std::vector<Kyoku> kyokus;
};

// Parses a review JSON file produced by `mjai-reviewer --json -o FILE`.
// On failure returns false and fills `error`.
bool load_report(const std::string &path, Report &out, std::string &error);

// A native GTK report widget. Owns its parsed data.
class ReportView {
public:
    ReportView();
    ~ReportView();

    GtkWidget *root() const { return root_; }
    void set_report(const Report &report);
    void next_error();
    void prev_error();
    void next_kyoku();
    void prev_kyoku();
    void set_error_thresholds(double inaccuracy, double mistake, double blunder);

private:
    enum class ErrorFilter { All, InaccuracyPlus, MistakePlus, BlunderOnly };
    void build_shell();
    void rebuild_kyoku_list();
    void show_kyoku(int index, int select_ordinal = -1);
    int entry_severity(const Entry &e) const;
    bool passes_filter(int severity) const;
    void rebuild_error_list();
    void update_filter_labels();
    void set_filter(ErrorFilter filter);
    void schedule_scroll_to_card(int ordinal);
    static gboolean on_scroll_timer(gpointer user_data);
    GtkWidget *build_entry_card(const Entry &e) const;
    GtkWidget *build_board_cell(const Entry &e, int actor,
                                int seat_off) const;
    GtkWidget *build_board_center(const Entry &e) const;
    void update_board();
    void select_entry(int ordinal, bool scroll);
    void refresh_card_selection();
    GtkWidget *build_candidate_row(const Candidate &c, double best,
                                   const std::vector<Move> &expected_moves,
                                   const std::vector<Move> &actual_moves) const;
    int error_ordinal_in_kyoku(int kyoku_index, int entry_index) const;
    void navigate_error(int direction);
    void scroll_to_card(int ordinal);
    static void on_kyoku_selected(GtkListBox *box, GtkListBoxRow *row,
                                  gpointer user_data);
    static void on_filter_all(GtkButton *b, gpointer user_data);
    static void on_filter_inaccuracy(GtkButton *b, gpointer user_data);
    static void on_filter_mistake(GtkButton *b, gpointer user_data);
    static void on_filter_blunder(GtkButton *b, gpointer user_data);
    static void on_toggle_table(GtkToggleButton *b, gpointer user_data);
    static void on_board_prev(GtkButton *b, gpointer user_data);
    static void on_board_next(GtkButton *b, gpointer user_data);
    static gboolean on_card_press(GtkWidget *widget, GdkEventButton *event,
                                  gpointer user_data);
    static void on_prev_error(GtkButton *b, gpointer user_data);
    static void on_next_error(GtkButton *b, gpointer user_data);

    GtkWidget *root_ = nullptr;
    GtkWidget *summary_ = nullptr;
    GtkWidget *kyoku_list_ = nullptr;
    GtkWidget *entries_box_ = nullptr;
    GtkWidget *entries_scroll_ = nullptr;
    GtkWidget *kyoku_header_ = nullptr;
    GtkWidget *board_area_ = nullptr;
    GtkWidget *board_content_ = nullptr;
    GtkWidget *board_info_ = nullptr;
    GtkWidget *board_prev_ = nullptr;
    GtkWidget *board_next_ = nullptr;
    GtkWidget *filter_all_ = nullptr;
    GtkWidget *filter_inaccuracy_ = nullptr;
    GtkWidget *filter_mistake_ = nullptr;
    GtkWidget *filter_blunder_ = nullptr;
    GtkWidget *table_toggle_ = nullptr;
    bool show_table_ = true;
    Report report_;
    int current_ = 0;
    ErrorFilter filter_ = ErrorFilter::All;
    double thr_inaccuracy_ = 0.2;
    double thr_mistake_ = 1.0;
    double thr_blunder_ = 3.0;
    bool navigating_ = false;
    int error_cursor_ = -1;
    std::vector<std::pair<int, int>> error_list_;
    guint scroll_timer_ = 0;
    int pending_scroll_ordinal_ = -1;
    std::vector<GtkWidget *> entry_widgets_;
    std::vector<const Entry *> visible_entries_;
    int selected_ordinal_ = -1;
};

std::string kyoku_label(int index);
std::string move_label(const Move &m);
