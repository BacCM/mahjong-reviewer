#pragma once

#include <gio/gio.h>
#include <gtk/gtk.h>
#include <array>
#include <string>
#include <utility>
#include <vector>

#include "report.hpp"

enum class BackTarget { Overview, Stats, Library, Import };

struct OverviewSegment {
    std::string label;
    int count = 0;
    double r = 0.0, g = 0.0, b = 0.0;
};

struct OverviewDonut {
    std::string title;
    std::string center_value;
    std::string center_label;
    std::string caption;
    std::vector<OverviewSegment> segments;
};

struct StatsChartBar {
    std::string label;
    int entries = 0;
    double match_pct = 0.0;
    double rating = 0.0;
    double ev_loss = 0.0;
    double error_pct = 0.0;
    double place_avg = 0.0;
    bool has = false;
};

struct StatsLuckBin {
    std::string label;
    int games = 0;
    double percent = 0.0;
};

enum StatsMetric {
    STATS_METRIC_MATCH = 0,
    STATS_METRIC_RATING = 1,
    STATS_METRIC_EVLOSS = 2,
    STATS_METRIC_COUNT = 3
};

enum StatsScope {
    STATS_SCOPE_KYOKU = 0,
    STATS_SCOPE_GAMES = 1,
    STATS_SCOPE_JUNME = 2,
    STATS_SCOPE_MOVETYPE = 3,
    STATS_SCOPE_SEAT = 4,
    STATS_SCOPE_ROOM = 5,
    STATS_SCOPE_COUNT = 6
};

struct LibraryEntry {
    std::string cache_key;
    std::string date;
    std::string player;
    std::string place;
    std::string rule_raw;
    std::string rule_display;
    std::string source;
    std::string source_path;
    std::string rounds;
    std::string rating;
    std::string match;
    std::string errors;
    std::string ev;
    std::string status;
    std::string kind;
    std::string report;
    std::string log;
    std::string search;
};

class App {
public:
    App();
    ~App();

    GtkWidget *window() const { return window_; }
    void show_home();
    void set_log_path(const std::string &path);
    void set_player(int player);
    void set_kyoku_filter(const std::string &filter);
    void queue_auto_start();
    void show_report_file(const std::string &path);
    void open_batch_page();
    void open_stats_page();
    void open_library_page();
    void queue_batch_path(const std::string &path);
    void queue_batch_start();

private:
    void build_ui();
    void build_tabbar(GtkWidget *outer);
    void build_topbar(GtkWidget *outer);
    void set_active_tab(const std::string &name);
    void switch_tab(const std::string &name);
    void sync_tab_for_back_target();
    void show_subbar();
    void build_overview_page();
    void build_prepare_page();
    void build_progress_page();
    void build_batch_page();
    void build_stats_page();
    void build_library_page();
    void load_library();
    void fill_library_store();
    void load_settings();
    void save_settings();
    void open_settings_dialog();

    void show_overview();
    void show_prepare();
    void show_progress();
    void show_report();
    void show_batch();
    void show_stats();
    void show_library();
    void open_library_row(GtkTreeIter *it);
    void open_stats_row(GtkTreeIter *it);
    void set_back_target(BackTarget target);
    void go_back();
    BackTarget page_origin() const;

    void choose_log();
    void choose_report();
    void open_log_file(const std::string &path, int forced_player = -1,
                       const std::string &note = "",
                       const std::string &recent_path = "",
                       BackTarget origin = BackTarget::Import);
    void open_report_file(const std::string &path,
                          BackTarget origin = BackTarget::Import);
    void open_any_file(const std::string &path,
                       BackTarget origin = BackTarget::Import);
    void handle_html_file(const std::string &path,
                          BackTarget origin = BackTarget::Import);
    void handle_mjai_file(const std::string &path,
                          BackTarget origin = BackTarget::Import);
    void batch_add_paths(const std::vector<std::string> &paths, bool recursive);
    void batch_start();
    void batch_stop();
    void open_majsoul_dialog();
    bool start_token_listener();
    void stop_token_listener();
    void stop_token_wait();
    void request_amae_token();
    bool apply_amae_token(const std::string &raw, const std::string &origin);
    void start_majsoul_fetch(const std::vector<std::string> &links,
                             const std::string &amae_player, int depth,
                             const std::string &amae_token,
                             bool refresh_amae = false,
                             bool recheck_unavailable = false);
    void load_overview();
    bool run_stats_json(std::string &out, std::string &err);
    void load_stats();
    void sync_stats_chart_controls();
    void start_seats_backfill();
    void adopt_report();
    int effective_jobs() const;
    void batch_refresh_progress();
    bool attach_batch_job(int pid);
    void terminate_batch_job();
    void close_batch_job();
    bool maybe_use_cache(int player, const std::string &filter,
                         const std::string &tactics);
    void append_batch_row(const std::string &path);
    void batch_log_clear();
    void batch_log_append(const std::string &text);
    void add_recent(const std::string &path);
    void rebuild_recent();

    void update_prepare_info();
    bool parse_log_json(const std::string &path, std::vector<std::string> *names,
                        std::string *rule, std::string *date) const;
    bool expand_kyoku_filter(const std::string &path, const std::string &filter,
                             std::string &expanded, std::string &error) const;
    void update_player_names(const std::vector<std::string> &names);
    void select_player_by_name();

    void start_review();
    void cancel_review();
    void finish_review(bool success, const std::string &error);
    void set_running(bool running);
    void show_error(const std::string &text);
    void show_warning(const std::string &text);
    std::string tail_log() const;
    void update_progress_line(const std::string &line);
    void start_progress_timer();
    void stop_progress_timer();

    static void on_choose_log(GtkButton *, gpointer);
    static void on_open_report(GtkButton *, gpointer);
    static void on_start(GtkButton *, gpointer);
    static void on_cancel(GtkButton *, gpointer);
    static void on_settings(GtkButton *, gpointer);
    static void on_back(GtkButton *, gpointer);
    static void on_tab_toggled(GtkToggleButton *, gpointer);
    static void on_window_destroy(GtkWidget *, gpointer);
    static void on_batch_add_files(GtkButton *, gpointer);
    static void on_batch_add_folder(GtkButton *, gpointer);
    static void on_batch_majsoul(GtkButton *, gpointer);
    static void on_get_amae_token(GtkButton *, gpointer);
    static void on_stop_amae_token(GtkButton *, gpointer);
    static void on_token_from_file(GtkButton *, gpointer);
    static void on_token_from_clipboard(GtkButton *, gpointer);
    static void on_token_accept(GObject *, GAsyncResult *, gpointer);
    static gboolean on_token_timeout(gpointer);
    static gboolean on_token_tick(gpointer);
    static void on_majsoul_stdout(GObject *, GAsyncResult *, gpointer);
    static void on_majsoul_wait(GObject *, GAsyncResult *, gpointer);
    void maybe_finish_majsoul();
    void append_majsoul_log(const std::string &line);
    static gboolean on_majsoul_timer(gpointer);
    static void on_batch_start(GtkButton *, gpointer);
    static void on_batch_stop(GtkButton *, gpointer);
    static void on_batch_stats(GtkButton *, gpointer);
    static void on_open_batch(GtkButton *, gpointer);
    static void on_open_stats(GtkButton *, gpointer);
    static void on_open_library(GtkButton *, gpointer);
    static void on_overview_refresh(GtkButton *, gpointer);
    static gboolean on_overview_donut_draw(GtkWidget *, cairo_t *, gpointer);
    static void on_stats_refresh(GtkButton *, gpointer);
    static void on_stats_metric_toggled(GtkToggleButton *, gpointer);
    static void on_stats_scope_toggled(GtkToggleButton *, gpointer);
    static void on_stats_chart_clicked(GtkWidget *, GdkEventButton *, gpointer);
    static void on_stats_time_metric(GtkComboBox *, gpointer);
    static void on_stats_time_mode(GtkToggleButton *, gpointer);
    static gboolean on_stats_time_draw(GtkWidget *, cairo_t *, gpointer);
    static gboolean on_stats_luck_draw(GtkWidget *, cairo_t *, gpointer);
    static void on_stats_backfill(GtkButton *, gpointer);
    static void on_stats_row_activated(GtkTreeView *, GtkTreePath *,
                                       GtkTreeViewColumn *, gpointer);
    static void on_stats_open(GtkButton *, gpointer);
    static void on_library_refresh(GtkButton *, gpointer);
    static void on_library_filter_changed(GtkWidget *, gpointer);
    static void on_library_row_activated(GtkTreeView *, GtkTreePath *,
                                         GtkTreeViewColumn *, gpointer);
    static void on_library_open(GtkButton *, gpointer);
    static void on_batch_stdout(GObject *, GAsyncResult *, gpointer);
    static void on_batch_wait(GObject *, GAsyncResult *, gpointer);
    static gboolean on_stats_draw(GtkWidget *, cairo_t *, gpointer);
    static void on_batch_progress_cell(GtkTreeViewColumn *, GtkCellRenderer *,
                                       GtkTreeModel *, GtkTreeIter *, gpointer);
    static void on_browse_reviewer(GtkButton *, gpointer);
    static void on_browse_akochan(GtkButton *, gpointer);
    static void on_browse_tactics(GtkButton *, gpointer);
    static void on_recent_clicked(GtkButton *, gpointer);
    static gboolean on_key_press(GtkWidget *, GdkEventKey *, gpointer);
    static void on_drag_data(GtkWidget *, GdkDragContext *, gint, gint,
                             GtkSelectionData *, guint, guint, gpointer);
    static void on_stderr_line(GObject *, GAsyncResult *, gpointer);
    static void on_proc_wait(GObject *, GAsyncResult *, gpointer);
    static gboolean on_progress_timer(gpointer);

    GtkWidget *window_ = nullptr;
    GtkWidget *stack_ = nullptr;
    GtkWidget *topbar_ = nullptr;
    GtkWidget *tabbar_ = nullptr;
    GtkWidget *tab_overview_ = nullptr;
    GtkWidget *tab_library_ = nullptr;
    GtkWidget *tab_stats_ = nullptr;
    GtkWidget *tab_batch_ = nullptr;
    bool syncing_tabs_ = false;
    GtkWidget *back_button_ = nullptr;
    GtkWidget *top_title_ = nullptr;
    GtkWidget *settings_button_ = nullptr;

    GtkWidget *overview_page_ = nullptr;
    GtkWidget *overview_subtitle_ = nullptr;
    std::vector<GtkWidget *> overview_kpi_values_;
    std::vector<GtkWidget *> overview_kpi_subs_;
    std::array<OverviewDonut, 4> overview_donuts_;
    std::array<GtkWidget *, 4> overview_donut_areas_{};
    GtkWidget *recent_box_ = nullptr;
    GtkWidget *drop_label_ = nullptr;

    GtkWidget *prepare_page_ = nullptr;
    GtkWidget *prepare_info_ = nullptr;
    GtkWidget *player_combo_ = nullptr;
    GtkWidget *player_hint_ = nullptr;
    GtkWidget *kyoku_entry_ = nullptr;
    GtkWidget *start_button_ = nullptr;

    GtkWidget *progress_page_ = nullptr;
    GtkWidget *progress_bar_ = nullptr;
    GtkWidget *progress_title_ = nullptr;
    GtkWidget *progress_stage_ = nullptr;
    GtkWidget *progress_time_ = nullptr;
    GtkWidget *cancel_button_ = nullptr;
    GtkWidget *progress_log_ = nullptr;

    GtkWidget *batch_page_ = nullptr;
    GtkWidget *batch_store_view_ = nullptr;
    GtkListStore *batch_store_ = nullptr;
    GtkWidget *batch_progress_ = nullptr;
    GtkWidget *batch_label_ = nullptr;
    GtkWidget *batch_start_button_ = nullptr;
    GtkWidget *batch_stop_button_ = nullptr;
    GtkWidget *batch_majsoul_button_ = nullptr;
    GtkWidget *batch_log_view_ = nullptr;
    GtkTextBuffer *batch_log_buffer_ = nullptr;

    GtkWidget *stats_page_ = nullptr;
    GtkWidget *stats_summary_ = nullptr;
    GtkWidget *stats_view_ = nullptr;
    GtkListStore *stats_store_ = nullptr;
    GtkWidget *stats_chart_ = nullptr;
    GtkWidget *stats_time_chart_ = nullptr;
    GtkWidget *stats_luck_chart_ = nullptr;
    std::vector<StatsLuckBin> stats_luck_bins_;
    double stats_luck_avg_ = 0.0;
    double stats_luck_scale_ = 0.0;
    int stats_luck_games_ = 0;
    GtkWidget *stats_time_metric_combo_ = nullptr;
    GtkWidget *stats_time_mode4_ = nullptr;
    GtkWidget *stats_time_mode24_ = nullptr;
    GtkWidget *stats_backfill_button_ = nullptr;
    std::array<GtkWidget *, STATS_SCOPE_COUNT> stats_scope_toggles_{};
    std::array<GtkWidget *, STATS_METRIC_COUNT> stats_metric_toggles_{};
    std::array<std::vector<StatsChartBar>, STATS_SCOPE_COUNT> stats_chart_bars_;
    std::array<std::vector<StatsChartBar>, 2> stats_time_bars_;
    int stats_time_mode_ = 0;
    int stats_time_metric_ = 0;
    int stats_games_total_ = 0;
    int stats_seats_covered_ = 0;
    double stats_match_avg_ = 0.0;
    double stats_rating_avg_ = 0.0;
    double stats_ev_avg_ = 0.0;
    int stats_place_counts_[5] = {0, 0, 0, 0, 0};
    double stats_place_avg_ = 0.0;
    int stats_scope_ = STATS_SCOPE_KYOKU;
    bool stats_metric_active_[STATS_SCOPE_COUNT][STATS_METRIC_COUNT] = {
        {true, false, false}, {true, true, true}, {true, false, true},
        {true, false, true},   {true, false, true}, {true, false, true}};
    bool stats_syncing_charts_ = false;
    BackTarget back_target_ = BackTarget::Import;
    GtkWidget *library_page_ = nullptr;
    GtkWidget *library_summary_ = nullptr;
    GtkWidget *library_view_ = nullptr;
    GtkListStore *library_store_ = nullptr;
    GtkWidget *library_search_ = nullptr;
    GtkWidget *library_status_combo_ = nullptr;
    std::vector<LibraryEntry> library_entries_;
    int last_player_ = -1;
    std::string last_filter_;
    std::string last_tactics_;

    GtkWidget *reviewer_entry_ = nullptr;
    GtkWidget *akochan_entry_ = nullptr;
    GtkWidget *tactics_entry_ = nullptr;
    GtkWidget *threads_spin_ = nullptr;
    GtkWidget *parallel_spin_ = nullptr;
    GtkWidget *large_tiles_check_ = nullptr;
    GSocketListener *token_listener_ = nullptr;
    GCancellable *token_cancel_ = nullptr;
    guint token_timeout_ = 0;
    guint token_wait_timer_ = 0;
    gint64 token_wait_start_us_ = 0;
    GtkWidget *token_dialog_amae_entry_ = nullptr;
    GtkWidget *token_dialog_token_entry_ = nullptr;
    GtkWidget *token_dialog_status_ = nullptr;
    GtkWidget *token_dialog_stop_ = nullptr;
    std::string proxy_;
    std::string browser_path_;
    std::string amae_player_;
    int amae_depth_ = 20;
    double err_inaccuracy_ = 0.2;
    double err_mistake_ = 1.0;
    double err_blunder_ = 3.0;

    ReportView *report_view_ = nullptr;
    Report last_report_;
    bool has_report_ = false;
    GSubprocess *proc_ = nullptr;
    GDataInputStream *stderr_stream_ = nullptr;
    GSubprocess *batch_proc_ = nullptr;
    GDataInputStream *batch_stream_ = nullptr;
    bool batch_seats_mode_ = false;
    GSubprocess *majsoul_proc_ = nullptr;
    GDataInputStream *majsoul_stream_ = nullptr;
    size_t majsoul_added_ = 0;
    size_t majsoul_total_ = 0;
    size_t majsoul_skipped_ = 0;
    size_t majsoul_failed_ = 0;
    size_t majsoul_unavailable_ = 0;
    size_t majsoul_unavailable_skipped_ = 0;
    bool majsoul_rate_limited_ = false;
    std::string majsoul_error_;
    std::string majsoul_warning_;
    std::string majsoul_status_;
    guint majsoul_timer_ = 0;
    gint64 majsoul_start_us_ = 0;
    bool majsoul_proc_done_ = false;
    bool majsoul_stream_done_ = false;
    bool majsoul_finished_ = false;
    size_t batch_total_ = 0;
    size_t batch_processed_ = 0;
    int batch_active_ = 0;
    int parallel_jobs_ = 0;
    bool review_all_players_ = true;
#ifdef G_OS_WIN32
    void *batch_job_ = nullptr;
#endif
    guint progress_timer_ = 0;
    gint64 progress_start_us_ = 0;
    bool running_ = false;
    bool canceled_ = false;
    bool large_tiles_ = false;
    int win_width_ = 1180;
    int win_height_ = 740;
    std::string log_path_;
    std::string out_path_;
    std::string display_name_;
    std::string player_name_;
    std::string source_note_;
    std::vector<std::string> current_names_;
    std::string prepare_rule_;
    std::string prepare_date_;
    std::vector<std::string> recent_;
    std::vector<std::string> log_tail_;
};
