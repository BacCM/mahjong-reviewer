#include "app.hpp"
#include "tiles.hpp"

#include <gio/gio.h>
#include <glib/gstdio.h>
#include <gtk/gtk.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

#ifdef G_OS_WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <signal.h>
#endif

namespace {

std::string app_home() {
    const char *env = g_getenv("MR_HOME");
    std::string base;
    if (env && *env) {
        base = env;
    } else {
        base = std::string(g_get_home_dir()) + "/mahjong-reviewer";
    }
    while (base.size() > 1 && (base.back() == '/' || base.back() == '\\'))
        base.pop_back();
    g_mkdir_with_parents(base.c_str(), 0700);
    return base;
}

void copy_missing_dir_fs(const std::string &src, const std::string &dst) {
    std::error_code ec;
    if (!std::filesystem::is_directory(src, ec)) return;
    for (auto it = std::filesystem::recursive_directory_iterator(
             src, std::filesystem::directory_options::skip_permission_denied,
             ec);
         it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        if (ec) break;
        std::string name = it->path().filename().string();
        if (name == "locks" || name == "tmp" || name == "cache") continue;
        if (it->path().parent_path().filename() == "locks") continue;
        if (name == "gui-debug.log" || name == "settings.ini.bak") continue;
        if (!it->is_regular_file(ec)) continue;
        auto rel = std::filesystem::relative(it->path(), src, ec);
        if (ec) continue;
        auto target = std::filesystem::path(dst) / rel;
        if (std::filesystem::exists(target, ec)) continue;
        std::error_code ec2;
        std::filesystem::create_directories(target.parent_path(), ec2);
        std::filesystem::copy_file(it->path(), target,
                                   std::filesystem::copy_options::skip_existing,
                                   ec2);
    }
}

void migrate_legacy_home() {
    std::string dst = app_home();
    std::vector<std::string> olds;
#ifdef G_OS_WIN32
    if (const char *local = g_getenv("LOCALAPPDATA")) {
        olds.push_back(std::string(local) + "/mahjong-reviewer");
    }
#else
    std::string home = g_get_home_dir();
    olds.push_back(home + "/.local/share/mahjong-reviewer");
#endif
    for (const auto &old : olds) {
        if (old == dst) continue;
        copy_missing_dir_fs(old, dst);
#ifndef G_OS_WIN32
        std::string old_cfg = home + "/.config/mahjong-reviewer/settings.ini";
        std::string new_cfg = dst + "/settings.ini";
        std::error_code ec;
        if (std::filesystem::is_regular_file(old_cfg, ec) &&
            !std::filesystem::exists(new_cfg, ec))
            std::filesystem::copy_file(old_cfg, new_cfg,
                                       std::filesystem::copy_options::none, ec);
#endif
    }
}

std::string batch_kyoku_label(int kyoku) {
    static const char winds[] = "ESWN";
    if (kyoku < 0) kyoku = 0;
    int round = kyoku / 4;
    if (round > 3) round = 3;
    return std::string(1, winds[round]) + std::to_string(kyoku % 4 + 1);
}

// Turns tenhou/Mahjong Soul rule codes into readable Russian text while
// keeping the original string untouched in the library.
std::string localize_rule(const std::string &rule) {
    if (rule.empty()) return rule;
    struct Token {
        const char *key;
        const char *value;
    };
    static const Token tokens[] = {
        {"王座の間", "Тронный зал"},
        {"王座之間", "Тронный зал"},
        {"玉の間", "Нефритовый зал"},
        {"玉之間", "Нефритовый зал"},
        {"金の間", "Золотой зал"},
        {"金之間", "Золотой зал"},
        {"銀の間", "Серебряный зал"},
        {"銀之間", "Серебряный зал"},
        {"銅の間", "Бронзовый зал"},
        {"銅之間", "Бронзовый зал"},
        {"東風", "тонпу"},
        {"東", "тонпу"},
        {"南", "ханчан"},
        {"喰", "куитань"},
        {"赤", "ака-дора"},
        {"速", "быстрая"},
        {"三", "санма"},
        {"般", "Обычный зал"},
        {"上", "Верхний зал"},
        {"特", "Особый зал"},
        {"鳳", "Зал Феникса"},
    };
    std::vector<std::string> parts;
    size_t i = 0;
    bool matched_any = false;
    while (i < rule.size()) {
        bool matched = false;
        for (const auto &t : tokens) {
            size_t len = std::strlen(t.key);
            if (rule.compare(i, len, t.key) == 0) {
                parts.emplace_back(t.value);
                i += len;
                matched = true;
                matched_any = true;
                break;
            }
        }
        if (matched) continue;
        // Keep unknown fragments (e.g. custom room names) as-is.
        size_t start = i;
        while (i < rule.size()) {
            bool known = false;
            for (const auto &t : tokens) {
                if (rule.compare(i, std::strlen(t.key), t.key) == 0) {
                    known = true;
                    break;
                }
            }
            if (known) break;
            // advance one UTF-8 code point
            unsigned char c = (unsigned char)rule[i];
            size_t step = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
            i += std::min(step, rule.size() - i);
        }
        parts.emplace_back(rule.substr(start, i - start));
    }
    if (!matched_any) return rule;
    std::string out;
    for (const auto &p : parts) {
        if (p.empty()) continue;
        if (!out.empty()) out += " · ";
        out += p;
    }
    return out.empty() ? rule : out;
}

#ifndef G_OS_WIN32
void kill_process_tree(pid_t pid) {
    if (pid <= 0) return;
    std::string dir = "/proc/" + std::to_string((long)pid) + "/task/" +
                      std::to_string((long)pid) + "/children";
    std::ifstream f(dir);
    std::string line;
    if (std::getline(f, line)) {
        std::istringstream is(line);
        long child = 0;
        while (is >> child) kill_process_tree((pid_t)child);
    }
    kill(pid, SIGTERM);
}
#endif

void dbg(const std::string &msg) {
    static int enabled = g_getenv("MR_DEBUG") ? 1 : 0;
    if (!enabled) return;
    std::string dir = app_home() + "/cache";
    g_mkdir_with_parents(dir.c_str(), 0700);
    std::ofstream f(dir + "/gui-debug.log", std::ios::app);
    f << g_get_real_time() / 1000 << " " << msg << "\n";
}

void log_handler(const gchar *domain, GLogLevelFlags level, const gchar *message,
                 gpointer) {
    std::ostringstream s;
    s << "GLIB[" << (domain ? domain : "") << "] level=" << (int)level << " "
      << (message ? message : "");
    dbg(s.str());
}

const char *kCss = R"CSS(
window { background-color: #f4f3ef; }
.topbar { background-color: #ffffff; border-bottom: 1px solid #dddbd4; padding: 8px 12px; }
.tabbar { background-color: #ffffff; border-bottom: 1px solid #dddbd4; padding: 6px 12px; }
.tab-button { padding: 7px 16px; border-radius: 7px; border: 1px solid transparent; background-image: none; background-color: transparent; box-shadow: none; font-weight: normal; color: #4a4438; }
.tab-button:hover { background-color: #efece4; }
.tab-button:checked { background-color: #2f6fd0; color: #ffffff; font-weight: bold; }
.subbar { background-color: #faf9f5; border-bottom: 1px solid #dddbd4; padding: 6px 12px; }
.brand { font-size: 22px; font-weight: bold; }
.subtitle { color: #6b6457; }
.dropzone { background-color: #ffffff; border: 2px dashed #c9c3b5; border-radius: 12px; padding: 26px; }
.dropzone:hover { border-color: #a89f8b; background-color: #fffdf7; }
.dropzone.compact { padding: 10px 14px; border-radius: 8px; }
.kpi-card { background-color: #ffffff; border: 1px solid #dedbd2; border-radius: 10px; padding: 9px 11px; }
.kpi-title { font-size: 11px; color: #6b6457; }
.kpi-value { font-size: 21px; font-weight: bold; color: #2f2b24; }
.kpi-sub { font-size: 10px; color: #777064; }
.side-panel { background-color: #ffffff; border: 1px solid #dedbd2; border-radius: 10px; padding: 10px; }
.overview-note { font-size: 11px; color: #6b6457; }
.card { background-color: #ffffff; border: 1px solid #dedbd2; border-radius: 8px; padding: 10px; }
.card:hover { border-color: #c6c0b2; }
.table-state { background-color: #faf9f5; border: 1px solid #e1ded5; border-radius: 6px; padding: 5px 8px; }
.table-state label { font-size: 12px; }
.board-area { background-color: #f8f6f0; border-bottom: 1px solid #dddbd4; }
.board-grid { background-color: #ffffff; border: 1px solid #dedbd2; border-radius: 10px; padding: 8px; }
.board-grid label { font-size: 12px; }
.board-seat { padding: 4px 6px; border-radius: 7px; }
.board-self { background-color: #edf3ff; }
.board-event { background-color: #fff3d2; }
.board-center { background-color: #f4f3ef; border: 1px solid #ddd8cc; border-radius: 8px; padding: 0; }
.card { transition: none; }
.card-selected { border-color: #2f6fd0; border-width: 2px; background-color: #fffdf5; }
.badge { border-radius: 10px; padding: 2px 10px; font-weight: bold; }
.badge-agree { background-color: #1e8e3e; color: #ffffff; }
.badge-tolerable { background-color: #6b7280; color: #ffffff; }
.badge-inaccuracy { background-color: #f2c94c; color: #2b2100; }
.badge-mistake { background-color: #e8710a; color: #ffffff; }
.badge-blunder { background-color: #b31414; color: #ffffff; }
.badge-disagree { background-color: #d93025; color: #ffffff; }
.dim { color: #6b665b; }
.best { font-weight: bold; }
.mono { font-family: monospace; font-size: 11px; }
.cand-row { padding: 2px 4px; border-radius: 4px; }
.expected-row { background-color: #e6f4ea; }
.actual-row { background-color: #e8f0fe; }
list row:selected { background-color: #cfe3ff; }
list row:selected label { color: #15233b; }
.chart-toggle { padding: 2px 8px; min-height: 0; font-size: 11px; }
.chart-toggle:checked { background-image: none; color: #ffffff; }
.chart-toggle.scope { padding: 2px 6px; }
.chart-toggle.scope:checked { background-color: #555555; border-color: #555555; }
.chart-toggle.match:checked { background-color: #2173bf; border-color: #2173bf; }
.chart-toggle.rating:checked { background-color: #298c5c; border-color: #298c5c; }
.chart-toggle.evloss:checked { background-color: #c74638; border-color: #c74638; }
.filter-active { background-image: none; background-color: #2f6fd0; color: #ffffff; }
button.filter-active { background-image: none; background-color: #2f6fd0; color: #ffffff; border-color: #2f6fd0; }
.big-title { font-size: 26px; font-weight: bold; }
.section-title { font-size: 15px; font-weight: bold; color: #4a4438; }
.recent-button { padding: 4px 8px; }
.note { color: #6b6457; }
)CSS";

std::string exe_dir() {
#ifdef G_OS_WIN32
    wchar_t buf[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0) return ".";
    gchar *u = g_utf16_to_utf8(reinterpret_cast<gunichar2 *>(buf), -1, nullptr,
                               nullptr, nullptr);
    if (!u) return ".";
    std::string p(u);
    g_free(u);
    for (char &c : p)
        if (c == '\\') c = '/';
    auto pos = p.find_last_of('/');
    return pos == std::string::npos ? std::string(".") : p.substr(0, pos);
#else
    gchar *link = g_file_read_link("/proc/self/exe", nullptr);
    if (!link) return ".";
    std::string p(link);
    g_free(link);
    auto pos = p.find_last_of('/');
    return pos == std::string::npos ? std::string(".") : p.substr(0, pos);
#endif
}

bool exists(const std::string &p) {
    return !p.empty() && g_file_test(p.c_str(), G_FILE_TEST_EXISTS);
}

std::string pick_path(const std::vector<std::string> &candidates) {
    for (const auto &c : candidates)
        if (exists(c)) return c;
    return candidates.empty() ? std::string() : candidates.front();
}

std::string env_or(const char *name) {
    const char *v = g_getenv(name);
    return v ? std::string(v) : std::string();
}

std::string exe_name(const char *base) {
#ifdef G_OS_WIN32
    return std::string(base) + ".exe";
#else
    return std::string(base);
#endif
}

std::string default_reviewer() {
    std::string env = env_or("MR_REVIEWER");
    if (!env.empty()) return env;
    std::string d = exe_dir();
    std::vector<std::string> c;
    for (const std::string &base : {d, d + "/..", d + "/../.."}) {
        c.push_back(base + "/" + exe_name("mjai-reviewer"));
        c.push_back(base + "/third_party/mjai-reviewer/target/release/" +
                    exe_name("mjai-reviewer"));
    }
    c.push_back("D:/fun_files/mahjong/application/third_party/mjai-reviewer/"
                "target/release/" +
                exe_name("mjai-reviewer"));
    return pick_path(c);
}

std::string default_akochan() {
    std::string env = env_or("MR_AKOCHAN");
    if (!env.empty()) return env;
    std::string d = exe_dir();
    std::vector<std::string> c;
    for (const std::string &base : {d, d + "/..", d + "/../.."}) {
        c.push_back(base + "/akochan");
        c.push_back(base + "/third_party/akochan");
    }
    c.push_back("D:/fun_files/mahjong/application/third_party/akochan");
    for (const auto &p : c)
        if (exists(p + "/" + exe_name("system"))) return p;
    return c.back();
}

std::string default_tactics() {
    std::string env = env_or("MR_TACTICS");
    if (!env.empty()) return env;
    std::string d = exe_dir();
    std::vector<std::string> c;
    for (const std::string &base : {d, d + "/..", d + "/../.."}) {
        c.push_back(base + "/tactics.json");
        c.push_back(base + "/third_party/mjai-reviewer/tactics.json");
    }
    c.push_back("D:/fun_files/mahjong/application/third_party/mjai-reviewer/"
                "tactics.json");
    return pick_path(c);
}

std::string settings_path() {
    return app_home() + "/settings.ini";
}

std::string default_mr_import() {
    std::string env = env_or("MR_IMPORT");
    if (!env.empty()) return env;
    std::string d = exe_dir();
    std::vector<std::string> c;
    for (const std::string &base : {d, d + "/..", d + "/../.."}) {
        c.push_back(base + "/" + exe_name("mr-import"));
        c.push_back(base + "/tools/mr-import/target/release/" +
                    exe_name("mr-import"));
    }
    c.push_back("D:/fun_files/mahjong/application/tools/mr-import/target/"
                "release/" +
                exe_name("mr-import"));
    return pick_path(c);
}

std::string default_mr_batch() {
    std::string env = env_or("MR_BATCH");
    if (!env.empty()) return env;
    std::string d = exe_dir();
    std::vector<std::string> c;
    for (const std::string &base : {d, d + "/..", d + "/../.."}) {
        c.push_back(base + "/" + exe_name("mr-batch"));
        c.push_back(base + "/tools/mr-batch/target/release/" +
                    exe_name("mr-batch"));
    }
    c.push_back("D:/fun_files/mahjong/application/tools/mr-batch/target/"
                "release/" +
                exe_name("mr-batch"));
    return pick_path(c);
}

std::string default_mr_fetch() {
    std::string env = env_or("MR_FETCH");
    if (!env.empty()) return env;
    std::string d = exe_dir();
    std::vector<std::string> c;
    for (const std::string &base : {d, d + "/..", d + "/../.."}) {
        c.push_back(base + "/" + exe_name("mr-fetch"));
        c.push_back(base + "/tools/mr-fetch/target/release/" +
                    exe_name("mr-fetch"));
    }
    c.push_back("D:/fun_files/mahjong/application/tools/mr-fetch/target/"
                "release/" +
                exe_name("mr-fetch"));
    return pick_path(c);
}

std::string default_library_dir() {
    if (const char *lib = g_getenv("MR_LIBRARY")) {
        if (*lib) return lib;
    }
    return app_home() + "/library";
}

bool run_capture(const std::vector<std::string> &args, std::string &out,
                 std::string &err) {
    std::vector<char *> argv;
    for (const auto &a : args) argv.push_back(const_cast<char *>(a.c_str()));
    argv.push_back(nullptr);
    gchar *stdout_buf = nullptr;
    gchar *stderr_buf = nullptr;
    gint status = 0;
    GError *error = nullptr;
    bool ok = g_spawn_sync(nullptr, argv.data(), nullptr, (GSpawnFlags)0, nullptr,
                           nullptr, &stdout_buf, &stderr_buf, &status, &error);
    if (stdout_buf) {
        out = stdout_buf;
        g_free(stdout_buf);
    }
    if (stderr_buf) {
        err = stderr_buf;
        g_free(stderr_buf);
    }
    if (!ok) {
        if (error) {
            err = error->message;
            g_error_free(error);
        }
        return false;
    }
    if (!g_spawn_check_wait_status(status, &error)) {
        if (error) {
            err = error->message;
            g_error_free(error);
        }
        return false;
    }
    return true;
}

std::string read_text_file(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return "";
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool looks_like_html(const std::string &path) {
    std::string ext;
    auto dot = path.find_last_of('.');
    if (dot != std::string::npos) {
        ext = path.substr(dot);
        for (char &c : ext)
            if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    }
    if (ext == ".html" || ext == ".htm") return true;
    std::string head = read_text_file(path).substr(0, 512);
    std::string lower = head;
    for (char &c : lower)
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return lower.find("<!doctype html") != std::string::npos ||
           lower.find("<html") != std::string::npos;
}

bool same_nick(const std::string &a, const std::string &b) {
    if (a.empty() || b.empty()) return false;
    gchar *fa = g_utf8_casefold(a.c_str(), -1);
    gchar *fb = g_utf8_casefold(b.c_str(), -1);
    bool same = fa && fb && std::strcmp(fa, fb) == 0;
    g_free(fa);
    g_free(fb);
    return same;
}

std::string trimmed(const std::string &s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

std::string nice_progress(const std::string &line) {
    auto tab = line.find_last_of('\t');
    std::string out = tab == std::string::npos ? line : line.substr(tab + 1);
    return trimmed(out);
}

std::string base_name(const std::string &path) {
    auto slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string format_elapsed(gint64 us) {
    long sec = (long)(us / 1000000);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%ld:%02ld", sec / 60, sec % 60);
    return buf;
}

std::string kyoku_name(int kyoku) {
    static const char *rounds[] = {"E", "S", "W", "N"};
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%s%d", rounds[(kyoku / 4) & 3],
                  kyoku % 4 + 1);
    return buf;
}

void browse_for_entry(GtkButton *, gpointer entry_ptr) {
    GtkWidget *entry = GTK_WIDGET(entry_ptr);
    GtkWidget *dialog = gtk_file_chooser_dialog_new(
        "Выбрать файл", nullptr, GTK_FILE_CHOOSER_ACTION_OPEN, "Отмена",
        GTK_RESPONSE_CANCEL, "Выбрать", GTK_RESPONSE_ACCEPT, nullptr);
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        gchar *fn = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
        if (fn) {
            gtk_entry_set_text(GTK_ENTRY(entry), fn);
            g_free(fn);
        }
    }
    gtk_widget_destroy(dialog);
}

} // namespace

gint sort_text_col(GtkTreeModel *model, GtkTreeIter *a, GtkTreeIter *b,
                   gpointer data);
gint sort_num_col(GtkTreeModel *model, GtkTreeIter *a, GtkTreeIter *b,
                  gpointer data);
gint sort_status_col(GtkTreeModel *model, GtkTreeIter *a, GtkTreeIter *b,
                     gpointer data);

App::App() {
    migrate_legacy_home();
    if (g_getenv("MR_DEBUG")) g_log_set_default_handler(log_handler, nullptr);
    build_ui();
    load_settings();
    tile_set_large(large_tiles_);
    show_overview();
    start_token_listener();
    if (report_view_)
        report_view_->set_error_thresholds(err_inaccuracy_, err_mistake_,
                                           err_blunder_);
}

App::~App() {
    stop_token_listener();
    stop_progress_timer();
    if (proc_) {
        g_subprocess_force_exit(proc_);
        g_object_unref(proc_);
    }
    if (stderr_stream_) g_object_unref(stderr_stream_);
}

void App::on_window_destroy(GtkWidget *widget, gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    int w = 0, h = 0;
    gtk_window_get_size(GTK_WINDOW(widget), &w, &h);
    if (w > 200 && h > 200) {
        self->win_width_ = w;
        self->win_height_ = h;
    }
    self->save_settings();
    self->window_ = nullptr;
    gtk_main_quit();
}

void App::build_tabbar(GtkWidget *outer) {
    tabbar_ = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_style_context_add_class(gtk_widget_get_style_context(tabbar_), "tabbar");
    gtk_box_pack_start(GTK_BOX(outer), tabbar_, FALSE, FALSE, 0);

    auto finish_tab = [&](GtkWidget *b, const char *name) {
        gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(b), FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(b), "tab-button");
        g_object_set_data(G_OBJECT(b), "tab-name", (gpointer)name);
        g_signal_connect(b, "toggled", G_CALLBACK(on_tab_toggled), this);
        gtk_box_pack_start(GTK_BOX(tabbar_), b, FALSE, FALSE, 0);
        return b;
    };
    tab_overview_ = gtk_radio_button_new_with_label(nullptr, "Обзор");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(tab_overview_), TRUE);
    finish_tab(tab_overview_, "overview");
    tab_library_ = finish_tab(
        gtk_radio_button_new_with_label_from_widget(GTK_RADIO_BUTTON(tab_overview_),
                                                    "База игр"),
        "library");
    tab_stats_ = finish_tab(
        gtk_radio_button_new_with_label_from_widget(GTK_RADIO_BUTTON(tab_overview_),
                                                    "Статистика"),
        "stats");
    tab_batch_ = finish_tab(
        gtk_radio_button_new_with_label_from_widget(GTK_RADIO_BUTTON(tab_overview_),
                                                    "Импорт игр"),
        "batch");

    settings_button_ = gtk_button_new_with_label("⚙");
    gtk_widget_set_tooltip_text(settings_button_, "Настройки (Ctrl+,)");
    g_signal_connect(settings_button_, "clicked", G_CALLBACK(on_settings), this);
    gtk_box_pack_end(GTK_BOX(tabbar_), settings_button_, FALSE, FALSE, 0);
}

void App::build_topbar(GtkWidget *outer) {
    topbar_ = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_style_context_add_class(gtk_widget_get_style_context(topbar_), "subbar");
    gtk_widget_set_no_show_all(topbar_, TRUE);
    gtk_box_pack_start(GTK_BOX(outer), topbar_, FALSE, FALSE, 0);

    back_button_ = gtk_button_new_with_label("← Импорт игр");
    g_signal_connect(back_button_, "clicked", G_CALLBACK(on_back), this);
    gtk_box_pack_start(GTK_BOX(topbar_), back_button_, FALSE, FALSE, 0);

    top_title_ = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(top_title_), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_xalign(GTK_LABEL(top_title_), 0.0);
    gtk_widget_set_hexpand(top_title_, TRUE);
    gtk_box_pack_start(GTK_BOX(topbar_), top_title_, TRUE, TRUE, 0);
}

void App::set_active_tab(const std::string &name) {
    syncing_tabs_ = true;
    struct Item { GtkWidget *button; const char *name; } items[] = {
        {tab_overview_, "overview"}, {tab_library_, "library"},
        {tab_stats_, "stats"}, {tab_batch_, "batch"}};
    for (const auto &it : items) {
        if (it.button)
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(it.button),
                                         name == it.name);
    }
    syncing_tabs_ = false;
}

void App::switch_tab(const std::string &name) {
    if (running_) {
        show_error("Сначала отмените разбор.");
        sync_tab_for_back_target();
        return;
    }
    if (name == "library") show_library();
    else if (name == "stats") show_stats();
    else if (name == "batch") show_batch();
    else show_overview();
}

void App::build_overview_page() {
    overview_page_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_box_pack_start(GTK_BOX(overview_page_), scroll, TRUE, TRUE, 0);

    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_container_set_border_width(GTK_CONTAINER(content), 18);
    gtk_container_add(GTK_CONTAINER(scroll), content);

    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *title = gtk_label_new("Обзор");
    gtk_style_context_add_class(gtk_widget_get_style_context(title), "big-title");
    gtk_box_pack_start(GTK_BOX(header), title, FALSE, FALSE, 0);

    overview_subtitle_ = gtk_label_new("Нет данных.");
    gtk_style_context_add_class(gtk_widget_get_style_context(overview_subtitle_),
                                "dim");
    gtk_label_set_ellipsize(GTK_LABEL(overview_subtitle_), PANGO_ELLIPSIZE_END);
    gtk_label_set_xalign(GTK_LABEL(overview_subtitle_), 0.0);
    gtk_widget_set_hexpand(overview_subtitle_, TRUE);
    gtk_widget_set_valign(overview_subtitle_, GTK_ALIGN_CENTER);
    gtk_box_pack_start(GTK_BOX(header), overview_subtitle_, TRUE, TRUE, 10);

    GtkWidget *refresh = gtk_button_new_with_label("Обновить");
    g_signal_connect(refresh, "clicked", G_CALLBACK(on_overview_refresh), this);
    gtk_box_pack_start(GTK_BOX(header), refresh, FALSE, FALSE, 0);
    GtkWidget *more = gtk_button_new_with_label("Статистика →");
    g_signal_connect(more, "clicked", G_CALLBACK(on_open_stats), this);
    gtk_box_pack_start(GTK_BOX(header), more, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), header, FALSE, FALSE, 0);

    GtkWidget *kpi_flow = gtk_flow_box_new();
    gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(kpi_flow),
                                    GTK_SELECTION_NONE);
    gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(kpi_flow), TRUE);
    gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(kpi_flow), 5);
    gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(kpi_flow), 2);
    gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(kpi_flow), 8);
    gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(kpi_flow), 8);
    static const char *kpi_titles[] = {
        "Игр всего", "Среднее место", "Победы", "Набросы",
        "Риичи",     "Взятия",       "Match%", "Рейтинг 10",
        "Удача",     "Стол"};
    for (const char *kt : kpi_titles) {
        GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
        gtk_style_context_add_class(gtk_widget_get_style_context(card),
                                    "kpi-card");
        gtk_widget_set_size_request(card, 132, -1);
        GtkWidget *t = gtk_label_new(kt);
        gtk_style_context_add_class(gtk_widget_get_style_context(t),
                                    "kpi-title");
        gtk_label_set_xalign(GTK_LABEL(t), 0.0);
        gtk_box_pack_start(GTK_BOX(card), t, FALSE, FALSE, 0);
        GtkWidget *v = gtk_label_new("—");
        gtk_style_context_add_class(gtk_widget_get_style_context(v),
                                    "kpi-value");
        gtk_label_set_xalign(GTK_LABEL(v), 0.0);
        gtk_box_pack_start(GTK_BOX(card), v, FALSE, FALSE, 0);
        GtkWidget *s = gtk_label_new("");
        gtk_style_context_add_class(gtk_widget_get_style_context(s),
                                    "kpi-sub");
        gtk_label_set_xalign(GTK_LABEL(s), 0.0);
        gtk_label_set_ellipsize(GTK_LABEL(s), PANGO_ELLIPSIZE_END);
        gtk_label_set_max_width_chars(GTK_LABEL(s), 22);
        gtk_box_pack_start(GTK_BOX(card), s, FALSE, FALSE, 0);
        overview_kpi_values_.push_back(v);
        overview_kpi_subs_.push_back(s);
        gtk_container_add(GTK_CONTAINER(kpi_flow), card);
    }
    gtk_box_pack_start(GTK_BOX(content), kpi_flow, FALSE, FALSE, 0);

    GtkWidget *donut_flow = gtk_flow_box_new();
    gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(donut_flow),
                                    GTK_SELECTION_NONE);
    gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(donut_flow), TRUE);
    gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(donut_flow), 2);
    gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(donut_flow), 1);
    gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(donut_flow), 10);
    gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(donut_flow), 10);
    for (int i = 0; i < 4; i++) {
        GtkWidget *area = gtk_drawing_area_new();
        gtk_widget_set_size_request(area, 360, 212);
        gtk_widget_set_hexpand(area, TRUE);
        g_object_set_data(G_OBJECT(area), "mr-app", this);
        g_signal_connect(area, "draw", G_CALLBACK(on_overview_donut_draw),
                         GINT_TO_POINTER(i));
        overview_donut_areas_[i] = area;
        gtk_container_add(GTK_CONTAINER(donut_flow), area);
    }
    gtk_box_pack_start(GTK_BOX(content), donut_flow, FALSE, FALSE, 0);

    GtkWidget *note = gtk_label_new(
        "Учитываются только полные игры: частичные разборы -k и игры без лога "
        "не входят. Наброс — тайл, с которого соперник выиграл роном.");
    gtk_label_set_line_wrap(GTK_LABEL(note), TRUE);
    gtk_label_set_xalign(GTK_LABEL(note), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(note),
                                "overview-note");
    gtk_box_pack_start(GTK_BOX(content), note, FALSE, FALSE, 0);

    gtk_stack_add_named(GTK_STACK(stack_), overview_page_, "overview");
}

void App::build_prepare_page() {
    prepare_page_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_container_set_border_width(GTK_CONTAINER(prepare_page_), 32);

    GtkWidget *title = gtk_label_new("Лог готов к разбору");
    gtk_style_context_add_class(gtk_widget_get_style_context(title), "big-title");
    gtk_label_set_xalign(GTK_LABEL(title), 0.0);
    gtk_box_pack_start(GTK_BOX(prepare_page_), title, FALSE, FALSE, 0);

    prepare_info_ = gtk_label_new(nullptr);
    gtk_label_set_use_markup(GTK_LABEL(prepare_info_), TRUE);
    gtk_label_set_line_wrap(GTK_LABEL(prepare_info_), TRUE);
    gtk_label_set_xalign(GTK_LABEL(prepare_info_), 0.0);
    gtk_box_pack_start(GTK_BOX(prepare_page_), prepare_info_, FALSE, FALSE, 0);

    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 8);

    GtkWidget *pl = gtk_label_new("Игрок:");
    gtk_label_set_xalign(GTK_LABEL(pl), 0.0);
    gtk_grid_attach(GTK_GRID(grid), pl, 0, 0, 1, 1);
    player_combo_ = gtk_combo_box_text_new();
    for (int i = 0; i < 4; i++) {
        char buf[16];
        g_snprintf(buf, sizeof(buf), "%d", i);
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(player_combo_), buf);
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(player_combo_), 0);
    gtk_grid_attach(GTK_GRID(grid), player_combo_, 1, 0, 1, 1);

    GtkWidget *kl = gtk_label_new("Раздачи:");
    gtk_label_set_xalign(GTK_LABEL(kl), 0.0);
    gtk_grid_attach(GTK_GRID(grid), kl, 0, 1, 1, 1);
    kyoku_entry_ = gtk_entry_new();
    gtk_entry_set_placeholder_text(
        GTK_ENTRY(kyoku_entry_),
        "пусто = все; E2 = все хонба; E2.1 = конкретная");
    gtk_widget_set_size_request(kyoku_entry_, 260, -1);
    gtk_grid_attach(GTK_GRID(grid), kyoku_entry_, 1, 1, 1, 1);

    start_button_ = gtk_button_new_with_label("Разобрать");
    gtk_style_context_add_class(gtk_widget_get_style_context(start_button_),
                                "suggested-action");
    g_signal_connect(start_button_, "clicked", G_CALLBACK(on_start), this);
    gtk_grid_attach(GTK_GRID(grid), start_button_, 2, 0, 1, 2);

    gtk_box_pack_start(GTK_BOX(prepare_page_), grid, FALSE, FALSE, 0);

    player_hint_ = gtk_label_new("");
    gtk_style_context_add_class(gtk_widget_get_style_context(player_hint_),
                                "note");
    gtk_label_set_xalign(GTK_LABEL(player_hint_), 0.0);
    gtk_box_pack_start(GTK_BOX(prepare_page_), player_hint_, FALSE, FALSE, 0);

    gtk_stack_add_named(GTK_STACK(stack_), prepare_page_, "prepare");
}

void App::build_progress_page() {
    progress_page_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_container_set_border_width(GTK_CONTAINER(progress_page_), 32);

    progress_title_ = gtk_label_new("Идёт разбор");
    gtk_style_context_add_class(gtk_widget_get_style_context(progress_title_),
                                "big-title");
    gtk_label_set_xalign(GTK_LABEL(progress_title_), 0.0);
    gtk_box_pack_start(GTK_BOX(progress_page_), progress_title_, FALSE, FALSE, 0);

    progress_bar_ = gtk_progress_bar_new();
    gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(progress_bar_), TRUE);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(progress_bar_), "0%");
    gtk_box_pack_start(GTK_BOX(progress_page_), progress_bar_, FALSE, FALSE, 0);

    progress_stage_ = gtk_label_new("Запуск akochan…");
    gtk_label_set_xalign(GTK_LABEL(progress_stage_), 0.0);
    gtk_box_pack_start(GTK_BOX(progress_page_), progress_stage_, FALSE, FALSE, 0);

    progress_time_ = gtk_label_new("прошло 0:00");
    gtk_label_set_xalign(GTK_LABEL(progress_time_), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(progress_time_),
                                "dim");
    gtk_box_pack_start(GTK_BOX(progress_page_), progress_time_, FALSE, FALSE, 0);

    cancel_button_ = gtk_button_new_with_label("Отмена");
    g_signal_connect(cancel_button_, "clicked", G_CALLBACK(on_cancel), this);
    gtk_box_pack_start(GTK_BOX(progress_page_), cancel_button_, FALSE, FALSE, 0);

    GtkWidget *expander = gtk_expander_new("Подробный лог");
    GtkWidget *scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_widget_set_size_request(scroll, -1, 160);
    progress_log_ = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(progress_log_), FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(progress_log_), TRUE);
    gtk_container_add(GTK_CONTAINER(scroll), progress_log_);
    gtk_container_add(GTK_CONTAINER(expander), scroll);
    gtk_box_pack_start(GTK_BOX(progress_page_), expander, TRUE, TRUE, 0);

    gtk_stack_add_named(GTK_STACK(stack_), progress_page_, "progress");
}

void App::build_batch_page() {
    batch_page_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(batch_page_), 18);

    GtkWidget *toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *add_files = gtk_button_new_with_label("Добавить файлы…");
    GtkWidget *add_folder = gtk_button_new_with_label("Добавить папку…");
    GtkWidget *open_log = gtk_button_new_with_label("Открыть лог / HTML…");
    GtkWidget *open_rep = gtk_button_new_with_label("Открыть отчёт…");
    gtk_widget_set_tooltip_text(
        open_log, "Разобрать один лог, MJAI или HTML-отчёт");
    gtk_widget_set_tooltip_text(open_rep, "Открыть готовый JSON-отчёт");
    batch_start_button_ = gtk_button_new_with_label("Запустить");
    gtk_style_context_add_class(
        gtk_widget_get_style_context(batch_start_button_), "suggested-action");
    batch_stop_button_ = gtk_button_new_with_label("Остановить");
    gtk_widget_set_sensitive(batch_stop_button_, FALSE);
    batch_majsoul_button_ = gtk_button_new_with_label("Mahjong Soul…");
    gtk_widget_set_tooltip_text(batch_majsoul_button_,
                                "Скачать реплеи по ссылкам ?paipu=…");
    g_signal_connect(add_files, "clicked", G_CALLBACK(on_batch_add_files), this);
    g_signal_connect(add_folder, "clicked", G_CALLBACK(on_batch_add_folder),
                     this);
    g_signal_connect(open_log, "clicked", G_CALLBACK(on_choose_log), this);
    g_signal_connect(open_rep, "clicked", G_CALLBACK(on_open_report), this);
    g_signal_connect(batch_majsoul_button_, "clicked",
                     G_CALLBACK(on_batch_majsoul), this);
    g_signal_connect(batch_start_button_, "clicked",
                     G_CALLBACK(on_batch_start), this);
    g_signal_connect(batch_stop_button_, "clicked", G_CALLBACK(on_batch_stop),
                     this);
    gtk_box_pack_start(GTK_BOX(toolbar), add_files, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(toolbar), add_folder, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(toolbar), open_log, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(toolbar), open_rep, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(toolbar), batch_majsoul_button_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(toolbar), batch_start_button_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(toolbar), batch_stop_button_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(batch_page_), toolbar, FALSE, FALSE, 0);

    GtkWidget *drop = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(drop), "dropzone");
    gtk_style_context_add_class(gtk_widget_get_style_context(drop), "compact");
    drop_label_ = gtk_label_new(
        "Перетащите сюда логи, MJAI или HTML-отчёты; один файл откроется "
        "для разбора, несколько — попадут в очередь");
    gtk_label_set_line_wrap(GTK_LABEL(drop_label_), TRUE);
    gtk_label_set_xalign(GTK_LABEL(drop_label_), 0.5);
    gtk_widget_set_hexpand(drop_label_, TRUE);
    gtk_box_pack_start(GTK_BOX(drop), drop_label_, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(batch_page_), drop, FALSE, FALSE, 0);

    GtkWidget *body = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_pack_start(GTK_BOX(batch_page_), body, TRUE, TRUE, 0);

    GtkWidget *left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_hexpand(left, TRUE);
    gtk_box_pack_start(GTK_BOX(body), left, TRUE, TRUE, 0);

    batch_progress_ = gtk_progress_bar_new();
    gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(batch_progress_), TRUE);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(batch_progress_), "0/0");
    gtk_box_pack_start(GTK_BOX(left), batch_progress_, FALSE, FALSE, 0);

    batch_label_ = gtk_label_new("Файлы ещё не добавлены.");
    gtk_label_set_xalign(GTK_LABEL(batch_label_), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(batch_label_),
                                "dim");
    gtk_box_pack_start(GTK_BOX(left), batch_label_, FALSE, FALSE, 0);

    batch_store_ = gtk_list_store_new(3, G_TYPE_STRING, G_TYPE_INT,
                                      G_TYPE_STRING);
    batch_store_view_ = gtk_tree_view_new_with_model(GTK_TREE_MODEL(batch_store_));
    GtkCellRenderer *r = gtk_cell_renderer_text_new();
    GtkTreeViewColumn *c1 =
        gtk_tree_view_column_new_with_attributes("Файл", r, "text", 0, nullptr);
    gtk_tree_view_column_set_expand(c1, TRUE);
    gtk_tree_view_append_column(GTK_TREE_VIEW(batch_store_view_), c1);
    GtkCellRenderer *rp = gtk_cell_renderer_progress_new();
    GtkTreeViewColumn *cp =
        gtk_tree_view_column_new_with_attributes("Прогресс", rp, "value", 1,
                                                 nullptr);
    gtk_tree_view_column_set_cell_data_func(cp, rp, on_batch_progress_cell,
                                            nullptr, nullptr);
    gtk_tree_view_column_set_min_width(cp, 120);
    gtk_tree_view_append_column(GTK_TREE_VIEW(batch_store_view_), cp);
    GtkCellRenderer *r2 = gtk_cell_renderer_text_new();
    GtkTreeViewColumn *c2 =
        gtk_tree_view_column_new_with_attributes("Статус", r2, "text", 2, nullptr);
    gtk_tree_view_column_set_min_width(c2, 210);
    gtk_tree_view_append_column(GTK_TREE_VIEW(batch_store_view_), c2);
    GtkWidget *scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_container_add(GTK_CONTAINER(scroll), batch_store_view_);
    gtk_box_pack_start(GTK_BOX(left), scroll, TRUE, TRUE, 0);

    GtkWidget *log_scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(log_scroll),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(log_scroll, -1, 100);
    batch_log_view_ = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(batch_log_view_), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(batch_log_view_), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(batch_log_view_), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(batch_log_view_), 4);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(batch_log_view_), 3);
    batch_log_buffer_ = gtk_text_view_get_buffer(GTK_TEXT_VIEW(batch_log_view_));
    gtk_container_add(GTK_CONTAINER(log_scroll), batch_log_view_);
    GtkWidget *log_expander = gtk_expander_new("Журнал импорта");
    gtk_container_add(GTK_CONTAINER(log_expander), log_scroll);
    gtk_box_pack_start(GTK_BOX(left), log_expander, FALSE, FALSE, 0);

    GtkWidget *side = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(side),
                                "side-panel");
    gtk_widget_set_size_request(side, 240, -1);
    GtkWidget *recent_title = gtk_label_new("Недавние");
    gtk_style_context_add_class(gtk_widget_get_style_context(recent_title),
                                "section-title");
    gtk_label_set_xalign(GTK_LABEL(recent_title), 0.0);
    gtk_box_pack_start(GTK_BOX(side), recent_title, FALSE, FALSE, 0);
    recent_box_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_box_pack_start(GTK_BOX(side), recent_box_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(body), side, FALSE, FALSE, 0);

    GtkWidget *hint = gtk_label_new(
        "Принимается tenhou.net/6 JSON; MJAI — только с парным tenhou; "
        "HTML-отчёты mjai-reviewer с встроенным логом.");
    gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
    gtk_label_set_xalign(GTK_LABEL(hint), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(hint), "note");
    gtk_box_pack_start(GTK_BOX(batch_page_), hint, FALSE, FALSE, 0);

    gtk_stack_add_named(GTK_STACK(stack_), batch_page_, "batch");
}

void App::build_stats_page() {
    stats_page_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(stats_page_), 18);

    GtkWidget *toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *refresh = gtk_button_new_with_label("Обновить");
    GtkWidget *open_btn = gtk_button_new_with_label("Открыть анализ");
    gtk_widget_set_tooltip_text(
        open_btn, "Открыть отчёт выбранной игры (или двойной клик по строке)");
    g_signal_connect(refresh, "clicked", G_CALLBACK(on_stats_refresh), this);
    g_signal_connect(open_btn, "clicked", G_CALLBACK(on_stats_open), this);
    gtk_box_pack_start(GTK_BOX(toolbar), refresh, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(toolbar), open_btn, FALSE, FALSE, 0);
    stats_backfill_button_ = gtk_button_new_with_label("Дооценить игроков");
    gtk_widget_set_tooltip_text(
        stats_backfill_button_,
        "Запустить akochan для остальных мест в играх без полной оценки "
        "(в 4 раза дольше обычного разбора)");
    g_signal_connect(stats_backfill_button_, "clicked",
                     G_CALLBACK(on_stats_backfill), this);
    gtk_box_pack_start(GTK_BOX(toolbar), stats_backfill_button_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(stats_page_), toolbar, FALSE, FALSE, 0);

    stats_summary_ = gtk_label_new("Нет данных.");
    gtk_label_set_use_markup(GTK_LABEL(stats_summary_), TRUE);
    gtk_label_set_xalign(GTK_LABEL(stats_summary_), 0.0);
    gtk_box_pack_start(GTK_BOX(stats_page_), stats_summary_, FALSE, FALSE, 0);

    GtkWidget *chart_controls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    static const char *scope_labels[STATS_SCOPE_COUNT] = {
        "Раздачи", "Игры", "Джунме", "Ходы", "Место", "Комната"};
    for (int i = 0; i < STATS_SCOPE_COUNT; i++) {
        GtkWidget *b = gtk_toggle_button_new_with_label(scope_labels[i]);
        GtkStyleContext *bc = gtk_widget_get_style_context(b);
        gtk_style_context_add_class(bc, "chart-toggle");
        gtk_style_context_add_class(bc, "scope");
        if (i == STATS_SCOPE_MOVETYPE)
            gtk_widget_set_tooltip_text(b, "Тип хода: сброс, взятие, риичи и т.д.");
        if (i == STATS_SCOPE_SEAT)
            gtk_widget_set_tooltip_text(b, "Место за столом / ветер");
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(b), i == 0);
        g_object_set_data(G_OBJECT(b), "mr-app", this);
        g_signal_connect(b, "toggled", G_CALLBACK(on_stats_scope_toggled),
                         GINT_TO_POINTER(i));
        gtk_box_pack_start(GTK_BOX(chart_controls), b, FALSE, FALSE, 0);
        stats_scope_toggles_[i] = b;
    }
    GtkWidget *sep = gtk_label_new("|");
    gtk_style_context_add_class(gtk_widget_get_style_context(sep), "dim");
    gtk_box_pack_start(GTK_BOX(chart_controls), sep, FALSE, FALSE, 2);
    static const char *metric_labels[STATS_METRIC_COUNT] = {
        "Match%", "Рейтинг", "EV Loss"};
    static const char *metric_classes[STATS_METRIC_COUNT] = {
        "match", "rating", "evloss"};
    for (int i = 0; i < STATS_METRIC_COUNT; i++) {
        GtkWidget *b = gtk_toggle_button_new_with_label(metric_labels[i]);
        GtkStyleContext *bc = gtk_widget_get_style_context(b);
        gtk_style_context_add_class(bc, "chart-toggle");
        gtk_style_context_add_class(bc, metric_classes[i]);
        gtk_toggle_button_set_active(
            GTK_TOGGLE_BUTTON(b), stats_metric_active_[0][i]);
        g_object_set_data(G_OBJECT(b), "mr-app", this);
        g_signal_connect(b, "toggled", G_CALLBACK(on_stats_metric_toggled),
                         GINT_TO_POINTER(i));
        gtk_box_pack_start(GTK_BOX(chart_controls), b, FALSE, FALSE, 0);
        stats_metric_toggles_[i] = b;
    }
    gtk_box_pack_start(GTK_BOX(stats_page_), chart_controls, FALSE, FALSE, 0);

    stats_chart_ = gtk_drawing_area_new();
    gtk_widget_set_size_request(stats_chart_, -1, 190);
    g_signal_connect(stats_chart_, "draw", G_CALLBACK(on_stats_draw), this);
    gtk_box_pack_start(GTK_BOX(stats_page_), stats_chart_, FALSE, FALSE, 0);

    GtkWidget *time_controls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *time_title = gtk_label_new("Время суток:");
    gtk_box_pack_start(GTK_BOX(time_controls), time_title, FALSE, FALSE, 0);
    stats_time_metric_combo_ = gtk_combo_box_text_new();
    for (const char *m : {"Рейтинг", "Ошибки, %", "EV loss", "Среднее место",
                          "Match%"})
        gtk_combo_box_text_append_text(
            GTK_COMBO_BOX_TEXT(stats_time_metric_combo_), m);
    gtk_combo_box_set_active(GTK_COMBO_BOX(stats_time_metric_combo_), 0);
    g_signal_connect(stats_time_metric_combo_, "changed",
                     G_CALLBACK(on_stats_time_metric), this);
    gtk_box_pack_start(GTK_BOX(time_controls), stats_time_metric_combo_, FALSE,
                       FALSE, 0);
    stats_time_mode4_ = gtk_toggle_button_new_with_label("4 интервала");
    stats_time_mode24_ = gtk_toggle_button_new_with_label("24 часа");
    gtk_style_context_add_class(gtk_widget_get_style_context(stats_time_mode4_),
                                "chart-toggle");
    gtk_style_context_add_class(gtk_widget_get_style_context(stats_time_mode4_),
                                "scope");
    gtk_style_context_add_class(gtk_widget_get_style_context(stats_time_mode24_),
                                "chart-toggle");
    gtk_style_context_add_class(gtk_widget_get_style_context(stats_time_mode24_),
                                "scope");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(stats_time_mode4_), TRUE);
    g_signal_connect(stats_time_mode4_, "toggled",
                     G_CALLBACK(on_stats_time_mode), this);
    g_signal_connect(stats_time_mode24_, "toggled",
                     G_CALLBACK(on_stats_time_mode), this);
    gtk_box_pack_start(GTK_BOX(time_controls), stats_time_mode4_, FALSE, FALSE,
                       0);
    gtk_box_pack_start(GTK_BOX(time_controls), stats_time_mode24_, FALSE, FALSE,
                       0);
    gtk_box_pack_start(GTK_BOX(stats_page_), time_controls, FALSE, FALSE, 0);
    GtkWidget *charts_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    stats_time_chart_ = gtk_drawing_area_new();
    gtk_widget_set_size_request(stats_time_chart_, -1, 165);
    gtk_widget_set_hexpand(stats_time_chart_, TRUE);
    g_signal_connect(stats_time_chart_, "draw",
                     G_CALLBACK(on_stats_time_draw), this);
    gtk_box_pack_start(GTK_BOX(charts_row), stats_time_chart_, TRUE, TRUE, 0);
    stats_luck_chart_ = gtk_drawing_area_new();
    gtk_widget_set_size_request(stats_luck_chart_, 360, 165);
    g_signal_connect(stats_luck_chart_, "draw",
                     G_CALLBACK(on_stats_luck_draw), this);
    gtk_box_pack_start(GTK_BOX(charts_row), stats_luck_chart_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(stats_page_), charts_row, FALSE, FALSE, 0);

    stats_store_ = gtk_list_store_new(11, G_TYPE_STRING, G_TYPE_STRING,
                                      G_TYPE_STRING, G_TYPE_STRING,
                                      G_TYPE_STRING, G_TYPE_STRING,
                                      G_TYPE_STRING, G_TYPE_STRING,
                                      G_TYPE_STRING, G_TYPE_STRING,
                                      G_TYPE_STRING);
    stats_view_ = gtk_tree_view_new_with_model(GTK_TREE_MODEL(stats_store_));
    gtk_tree_view_set_tooltip_column(GTK_TREE_VIEW(stats_view_), 6);
    g_signal_connect(stats_view_, "row-activated",
                     G_CALLBACK(on_stats_row_activated), this);
    GtkTreeSortable *stats_sort = GTK_TREE_SORTABLE(stats_store_);
    int stats_text_cols[] = {0, 1};
    for (int c : stats_text_cols)
        gtk_tree_sortable_set_sort_func(stats_sort, c, sort_text_col,
                                        GINT_TO_POINTER(c), nullptr);
    int stats_num_cols[] = {2, 3, 4, 5, 8, 9, 10};
    for (int c : stats_num_cols)
        gtk_tree_sortable_set_sort_func(stats_sort, c, sort_num_col,
                                        GINT_TO_POINTER(c), nullptr);
    struct StatsCol { const char *title; int model_col; bool expand; int min_w; };
    const StatsCol stats_cols[] = {
        {"Дата", 0, false, 0},     {"Правило", 1, true, 0},
        {"Место", 8, false, 55},   {"Удача", 9, false, 55},
        {"Рейтинг", 2, false, 0},  {"Δ ср.", 10, false, 55},
        {"Match%", 3, false, 0},   {"Ошибки", 4, false, 0},
        {"EV loss", 5, false, 0},
    };
    for (const auto &spec : stats_cols) {
        GtkCellRenderer *r = gtk_cell_renderer_text_new();
        GtkTreeViewColumn *c = gtk_tree_view_column_new_with_attributes(
            spec.title, r, "text", spec.model_col, nullptr);
        if (spec.expand) gtk_tree_view_column_set_expand(c, TRUE);
        if (spec.min_w > 0) gtk_tree_view_column_set_min_width(c, spec.min_w);
        gtk_tree_view_column_set_sort_column_id(c, spec.model_col);
        gtk_tree_view_append_column(GTK_TREE_VIEW(stats_view_), c);
    }
    gtk_tree_sortable_set_sort_column_id(stats_sort, 0, GTK_SORT_DESCENDING);
    GtkWidget *scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_container_add(GTK_CONTAINER(scroll), stats_view_);
    gtk_box_pack_start(GTK_BOX(stats_page_), scroll, TRUE, TRUE, 0);

    gtk_stack_add_named(GTK_STACK(stack_), stats_page_, "stats");
}

void App::build_library_page() {
    library_page_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(library_page_), 18);

    GtkWidget *toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *refresh = gtk_button_new_with_label("Обновить");
    GtkWidget *open_btn = gtk_button_new_with_label("Открыть");
    gtk_widget_set_tooltip_text(open_btn,
                                "Открыть отчёт для обработанной игры или лог для новой");
    g_signal_connect(refresh, "clicked", G_CALLBACK(on_library_refresh), this);
    g_signal_connect(open_btn, "clicked", G_CALLBACK(on_library_open), this);
    gtk_box_pack_start(GTK_BOX(toolbar), refresh, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(toolbar), open_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(library_page_), toolbar, FALSE, FALSE, 0);

    GtkWidget *filter_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    library_search_ = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(library_search_),
                                   "Поиск: игрок, файл, дата, правило…");
    gtk_widget_set_hexpand(library_search_, TRUE);
    g_signal_connect(library_search_, "changed",
                     G_CALLBACK(on_library_filter_changed), this);
    gtk_box_pack_start(GTK_BOX(filter_row), library_search_, TRUE, TRUE, 0);
    library_status_combo_ = gtk_combo_box_text_new();
    for (const char *s : {"Все", "Обработанные", "Частичные", "Не разобрано"})
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(library_status_combo_), s);
    gtk_combo_box_set_active(GTK_COMBO_BOX(library_status_combo_), 0);
    g_signal_connect(library_status_combo_, "changed",
                     G_CALLBACK(on_library_filter_changed), this);
    gtk_box_pack_start(GTK_BOX(filter_row), library_status_combo_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(library_page_), filter_row, FALSE, FALSE, 0);

    library_summary_ = gtk_label_new("Игр: —");
    gtk_label_set_xalign(GTK_LABEL(library_summary_), 0.0);
    gtk_box_pack_start(GTK_BOX(library_page_), library_summary_, FALSE, FALSE, 0);

    library_store_ = gtk_list_store_new(
        15, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING,
        G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING,
        G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING,
        G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
    library_view_ = gtk_tree_view_new_with_model(GTK_TREE_MODEL(library_store_));
    GtkTreeSortable *lib_sort = GTK_TREE_SORTABLE(library_store_);
    int lib_text_cols[] = {0, 1, 2, 3};
    for (int c : lib_text_cols)
        gtk_tree_sortable_set_sort_func(lib_sort, c, sort_text_col,
                                        GINT_TO_POINTER(c), nullptr);
    gtk_tree_sortable_set_sort_func(lib_sort, 9, sort_status_col,
                                    GINT_TO_POINTER(9), nullptr);
    int lib_num_cols[] = {4, 5, 6, 7, 8, 14};
    for (int c : lib_num_cols)
        gtk_tree_sortable_set_sort_func(lib_sort, c, sort_num_col,
                                        GINT_TO_POINTER(c), nullptr);
    struct LibCol { const char *title; int model_col; bool expand; int min_w; };
    const LibCol lib_cols[] = {
        {"Дата", 0, false, 130},     {"Игрок", 1, false, 0},
        {"Место", 14, false, 55},    {"Правило", 2, true, 0},
        {"Источник", 3, false, 130},{"Раздач", 4, false, 0},
        {"Рейтинг", 5, false, 0},    {"Match%", 6, false, 0},
        {"Ошибки", 7, false, 0},     {"EV loss", 8, false, 0},
        {"Статус", 9, false, 130},
    };
    for (const auto &spec : lib_cols) {
        GtkCellRenderer *r = gtk_cell_renderer_text_new();
        GtkTreeViewColumn *c = gtk_tree_view_column_new_with_attributes(
            spec.title, r, "text", spec.model_col, nullptr);
        if (spec.expand) gtk_tree_view_column_set_expand(c, TRUE);
        if (spec.min_w > 0) gtk_tree_view_column_set_min_width(c, spec.min_w);
        gtk_tree_view_column_set_sort_column_id(c, spec.model_col);
        gtk_tree_view_append_column(GTK_TREE_VIEW(library_view_), c);
    }
    gtk_tree_sortable_set_sort_column_id(lib_sort, 0, GTK_SORT_DESCENDING);
    gtk_tree_view_set_tooltip_column(GTK_TREE_VIEW(library_view_), 10);
    g_signal_connect(library_view_, "row-activated",
                     G_CALLBACK(on_library_row_activated), this);
    GtkWidget *scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_container_add(GTK_CONTAINER(scroll), library_view_);
    gtk_box_pack_start(GTK_BOX(library_page_), scroll, TRUE, TRUE, 0);

    gtk_stack_add_named(GTK_STACK(stack_), library_page_, "library");
}

void App::build_ui() {
    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_data(css, kCss, -1, nullptr);
    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    window_ = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(window_), "Mahjong Reviewer — akochan");
    gtk_window_set_default_size(GTK_WINDOW(window_), 1180, 740);
    g_signal_connect(window_, "destroy", G_CALLBACK(on_window_destroy), this);

    GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(window_), outer);
    build_tabbar(outer);
    build_topbar(outer);

    stack_ = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(stack_),
                                  GTK_STACK_TRANSITION_TYPE_CROSSFADE);
    gtk_box_pack_start(GTK_BOX(outer), stack_, TRUE, TRUE, 0);

    build_overview_page();
    build_prepare_page();
    build_progress_page();
    build_batch_page();
    build_stats_page();
    build_library_page();

    // Hidden model widgets for settings (paths/threads are edited in a dialog).
    reviewer_entry_ = gtk_entry_new();
    akochan_entry_ = gtk_entry_new();
    tactics_entry_ = gtk_entry_new();
    threads_spin_ = gtk_spin_button_new_with_range(1, 32, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(threads_spin_), 1);

    report_view_ = new ReportView();
    gtk_stack_add_named(GTK_STACK(stack_), report_view_->root(), "report");
    gtk_widget_show_all(report_view_->root());

    gtk_widget_add_events(window_, GDK_KEY_PRESS_MASK);
    g_signal_connect(window_, "key-press-event", G_CALLBACK(on_key_press), this);

    GtkTargetEntry targets[] = {{(gchar *)"text/uri-list", 0, 0}};
    gtk_drag_dest_set(window_, GTK_DEST_DEFAULT_ALL, targets, 1,
                      GDK_ACTION_COPY);
    g_signal_connect(window_, "drag-data-received", G_CALLBACK(on_drag_data),
                     this);

    gtk_widget_show_all(outer);
}

void App::load_settings() {
    GKeyFile *kf = g_key_file_new();
    std::string path = settings_path();
    if (g_key_file_load_from_file(kf, path.c_str(), G_KEY_FILE_NONE, nullptr)) {
        gchar *v = nullptr;
        v = g_key_file_get_string(kf, "paths", "reviewer", nullptr);
        gtk_entry_set_text(GTK_ENTRY(reviewer_entry_),
                           (v && exists(v)) ? v : default_reviewer().c_str());
        if (v) g_free(v);
        v = g_key_file_get_string(kf, "paths", "akochan", nullptr);
        gtk_entry_set_text(GTK_ENTRY(akochan_entry_),
                           (v && exists(v)) ? v : default_akochan().c_str());
        if (v) g_free(v);
        v = g_key_file_get_string(kf, "paths", "tactics", nullptr);
        gtk_entry_set_text(GTK_ENTRY(tactics_entry_),
                           (v && exists(v)) ? v : default_tactics().c_str());
        if (v) g_free(v);
        gint t = g_key_file_get_integer(kf, "options", "threads", nullptr);
        if (t > 0) gtk_spin_button_set_value(GTK_SPIN_BUTTON(threads_spin_), t);
        gint pj = g_key_file_get_integer(kf, "options", "parallel_jobs", nullptr);
        if (pj >= 0) parallel_jobs_ = pj;
        if (g_key_file_has_key(kf, "options", "review_all_players", nullptr))
            review_all_players_ = g_key_file_get_boolean(
                kf, "options", "review_all_players", nullptr);
        gboolean large = g_key_file_get_boolean(kf, "options", "large_tiles",
                                                nullptr);
        large_tiles_ = large;
        if (large_tiles_check_)
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(large_tiles_check_),
                                         large_tiles_);
        v = g_key_file_get_string(kf, "options", "player_name", nullptr);
        if (v) {
            player_name_ = trimmed(v);
            g_free(v);
        }
        v = g_key_file_get_string(kf, "options", "proxy", nullptr);
        if (v) {
            proxy_ = trimmed(v);
            g_free(v);
        }
        v = g_key_file_get_string(kf, "options", "browser", nullptr);
        if (v) {
            browser_path_ = trimmed(v);
            g_free(v);
        }
        v = g_key_file_get_string(kf, "options", "amae_player", nullptr);
        if (v) {
            amae_player_ = trimmed(v);
            g_free(v);
        }
        gint ad = g_key_file_get_integer(kf, "options", "amae_depth", nullptr);
        if (ad > 0) amae_depth_ = ad;
        double t1 = g_key_file_get_double(kf, "options", "error_inaccuracy", nullptr);
        double t2 = g_key_file_get_double(kf, "options", "error_mistake", nullptr);
        double t3 = g_key_file_get_double(kf, "options", "error_blunder", nullptr);
        if (t1 > 0) err_inaccuracy_ = t1;
        if (t2 > 0) err_mistake_ = t2;
        if (t3 > 0) err_blunder_ = t3;
        if (err_mistake_ < err_inaccuracy_) err_mistake_ = err_inaccuracy_;
        if (err_blunder_ < err_mistake_) err_blunder_ = err_mistake_;
        win_width_ = g_key_file_get_integer(kf, "window", "width", nullptr);
        win_height_ = g_key_file_get_integer(kf, "window", "height", nullptr);
        if (win_width_ < 600) win_width_ = 1180;
        if (win_height_ < 400) win_height_ = 740;
        recent_.clear();
        for (int i = 0; i < 8; i++) {
            std::string key = "file" + std::to_string(i);
            v = g_key_file_get_string(kf, "recent", key.c_str(), nullptr);
            if (v && *v && exists(v)) recent_.push_back(v);
            if (v) g_free(v);
        }
    } else {
        gtk_entry_set_text(GTK_ENTRY(reviewer_entry_), default_reviewer().c_str());
        gtk_entry_set_text(GTK_ENTRY(akochan_entry_), default_akochan().c_str());
        gtk_entry_set_text(GTK_ENTRY(tactics_entry_), default_tactics().c_str());
    }
    g_key_file_unref(kf);
    if (window_) gtk_window_resize(GTK_WINDOW(window_), win_width_, win_height_);
    rebuild_recent();
}

void App::save_settings() {
    GKeyFile *kf = g_key_file_new();
    g_key_file_set_string(kf, "paths", "reviewer",
                          gtk_entry_get_text(GTK_ENTRY(reviewer_entry_)));
    g_key_file_set_string(kf, "paths", "akochan",
                          gtk_entry_get_text(GTK_ENTRY(akochan_entry_)));
    g_key_file_set_string(kf, "paths", "tactics",
                          gtk_entry_get_text(GTK_ENTRY(tactics_entry_)));
    if (threads_spin_)
        g_key_file_set_integer(kf, "options", "threads",
                               gtk_spin_button_get_value_as_int(
                                   GTK_SPIN_BUTTON(threads_spin_)));
    g_key_file_set_integer(kf, "options", "parallel_jobs", parallel_jobs_);
    g_key_file_set_boolean(kf, "options", "review_all_players",
                           review_all_players_);
    g_key_file_set_boolean(kf, "options", "large_tiles", large_tiles_);
    g_key_file_set_string(kf, "options", "player_name", player_name_.c_str());
    g_key_file_set_string(kf, "options", "proxy", proxy_.c_str());
    g_key_file_set_string(kf, "options", "browser", browser_path_.c_str());
    g_key_file_set_string(kf, "options", "amae_player", amae_player_.c_str());
    g_key_file_set_integer(kf, "options", "amae_depth", amae_depth_);
    g_key_file_set_double(kf, "options", "error_inaccuracy", err_inaccuracy_);
    g_key_file_set_double(kf, "options", "error_mistake", err_mistake_);
    g_key_file_set_double(kf, "options", "error_blunder", err_blunder_);
    g_key_file_set_integer(kf, "window", "width", win_width_);
    g_key_file_set_integer(kf, "window", "height", win_height_);
    for (size_t i = 0; i < recent_.size() && i < 8; i++) {
        std::string key = "file" + std::to_string(i);
        g_key_file_set_string(kf, "recent", key.c_str(), recent_[i].c_str());
    }
    gsize len = 0;
    gchar *data = g_key_file_to_data(kf, &len, nullptr);
    std::string path = settings_path();
    g_file_set_contents(path.c_str(), data, (gssize)len, nullptr);
    g_free(data);
    g_key_file_unref(kf);
}

void App::open_settings_dialog() {
    GtkWidget *dialog = gtk_dialog_new_with_buttons(
        "Настройки", GTK_WINDOW(window_), GTK_DIALOG_MODAL,
        "Отмена", GTK_RESPONSE_CANCEL, "Сохранить", GTK_RESPONSE_ACCEPT, nullptr);
    gtk_window_set_default_size(GTK_WINDOW(dialog), 860, 540);
    GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 6);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
    gtk_container_add(GTK_CONTAINER(area), grid);

    GtkWidget *reviewer = gtk_entry_new();
    GtkWidget *akochan = gtk_entry_new();
    GtkWidget *tactics = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(reviewer),
                       gtk_entry_get_text(GTK_ENTRY(reviewer_entry_)));
    gtk_entry_set_text(GTK_ENTRY(akochan),
                       gtk_entry_get_text(GTK_ENTRY(akochan_entry_)));
    gtk_entry_set_text(GTK_ENTRY(tactics),
                       gtk_entry_get_text(GTK_ENTRY(tactics_entry_)));
    gtk_widget_set_hexpand(reviewer, TRUE);
    gtk_widget_set_hexpand(akochan, TRUE);
    gtk_widget_set_hexpand(tactics, TRUE);
    gtk_widget_set_size_request(reviewer, 520, -1);
    gtk_widget_set_size_request(akochan, 520, -1);
    gtk_widget_set_size_request(tactics, 520, -1);

    auto add_row = [&](int row, const char *label, GtkWidget *entry) {
        GtkWidget *l = gtk_label_new(label);
        gtk_label_set_xalign(GTK_LABEL(l), 0.0);
        gtk_grid_attach(GTK_GRID(grid), l, 0, row, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), entry, 1, row, 1, 1);
        GtkWidget *b = gtk_button_new_with_label("…");
        g_signal_connect(b, "clicked", G_CALLBACK(browse_for_entry), entry);
        gtk_grid_attach(GTK_GRID(grid), b, 2, row, 1, 1);
    };
    add_row(0, "mjai-reviewer:", reviewer);
    add_row(1, "Каталог akochan:", akochan);
    add_row(2, "tactics.json:", tactics);

    GtkWidget *tl = gtk_label_new("Потоков OpenMP:");
    gtk_label_set_xalign(GTK_LABEL(tl), 0.0);
    gtk_grid_attach(GTK_GRID(grid), tl, 0, 3, 1, 1);
    GtkWidget *threads = gtk_spin_button_new_with_range(1, 32, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(threads),
                              gtk_spin_button_get_value(GTK_SPIN_BUTTON(threads_spin_)));
    gtk_grid_attach(GTK_GRID(grid), threads, 1, 3, 1, 1);

    GtkWidget *pl = gtk_label_new("Параллельных разборов:");
    gtk_label_set_xalign(GTK_LABEL(pl), 0.0);
    gtk_grid_attach(GTK_GRID(grid), pl, 0, 5, 1, 1);
    GtkWidget *parallel = gtk_spin_button_new_with_range(0, 16, 1);
    gtk_widget_set_tooltip_text(parallel, "0 — авто: min(4, число ядер)");
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(parallel), parallel_jobs_);
    gtk_grid_attach(GTK_GRID(grid), parallel, 1, 5, 1, 1);
    GtkWidget *plhint = gtk_label_new("0 = авто");
    gtk_label_set_xalign(GTK_LABEL(plhint), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(plhint), "dim");
    gtk_grid_attach(GTK_GRID(grid), plhint, 2, 5, 1, 1);

    GtkWidget *large = gtk_check_button_new_with_label("Крупные тайлы");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(large), large_tiles_);
    gtk_grid_attach(GTK_GRID(grid), large, 1, 6, 1, 1);
    GtkWidget *all_players = gtk_check_button_new_with_label(
        "Оценивать всех игроков (в 4 раза дольше)");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(all_players),
                                 review_all_players_);
    gtk_widget_set_tooltip_text(
        all_players,
        "Считать рейтинг akochan для всех четырёх мест: нужен для удачи и "
        "сравнения со столом. Каждая игра разбирается 4 раза.");
    gtk_grid_attach(GTK_GRID(grid), all_players, 2, 6, 1, 1);

    GtkWidget *proxyl = gtk_label_new("Прокси:");
    gtk_label_set_xalign(GTK_LABEL(proxyl), 0.0);
    gtk_grid_attach(GTK_GRID(grid), proxyl, 0, 7, 1, 1);
    GtkWidget *proxy = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(proxy),
                                   "http://user:pass@host:port (пусто — env/системный)");
    gtk_entry_set_text(GTK_ENTRY(proxy), proxy_.c_str());
    gtk_widget_set_tooltip_text(
        proxy, "Прокси для скачивания из Mahjong Soul; пусто — HTTPS_PROXY/proxy.txt");
    gtk_widget_set_hexpand(proxy, TRUE);
    gtk_grid_attach(GTK_GRID(grid), proxy, 1, 7, 2, 1);

    GtkWidget *nl = gtk_label_new("Ваш ник в игре:");
    gtk_label_set_xalign(GTK_LABEL(nl), 0.0);
    gtk_grid_attach(GTK_GRID(grid), nl, 0, 4, 1, 1);
    GtkWidget *nick = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(nick),
                                   "как в логе; место определится само");
    gtk_entry_set_text(GTK_ENTRY(nick), player_name_.c_str());
    gtk_widget_set_hexpand(nick, TRUE);
    gtk_grid_attach(GTK_GRID(grid), nick, 1, 4, 2, 1);

    GtkWidget *brl = gtk_label_new("Браузер (amae-koromo):");
    gtk_label_set_xalign(GTK_LABEL(brl), 0.0);
    gtk_grid_attach(GTK_GRID(grid), brl, 0, 8, 1, 1);
    GtkWidget *browser = gtk_entry_new();
    gtk_entry_set_placeholder_text(
        GTK_ENTRY(browser),
        "пусто — по умолчанию; например C:\\Program Files\\Mozilla Firefox\\firefox.exe");
    gtk_entry_set_text(GTK_ENTRY(browser), browser_path_.c_str());
    gtk_widget_set_tooltip_text(
        browser,
        "Браузер для кнопки «Получить токен…» (путь к exe или команда из PATH)");
    gtk_widget_set_hexpand(browser, TRUE);
    gtk_grid_attach(GTK_GRID(grid), browser, 1, 8, 1, 1);
    GtkWidget *browse_browser = gtk_button_new_with_label("…");
    g_signal_connect(browse_browser, "clicked", G_CALLBACK(browse_for_entry),
                     browser);
    gtk_grid_attach(GTK_GRID(grid), browse_browser, 2, 8, 1, 1);

    auto add_threshold_row = [&](int row, const char *text, double value,
                                 const char *tip) {
        GtkWidget *l = gtk_label_new(text);
        gtk_label_set_xalign(GTK_LABEL(l), 0.0);
        gtk_grid_attach(GTK_GRID(grid), l, 0, row, 1, 1);
        GtkWidget *spin = gtk_spin_button_new_with_range(0.0, 99.99, 0.05);
        gtk_spin_button_set_digits(GTK_SPIN_BUTTON(spin), 2);
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), value);
        gtk_widget_set_tooltip_text(spin, tip);
        gtk_grid_attach(GTK_GRID(grid), spin, 1, row, 1, 1);
        return spin;
    };
    GtkWidget *inacc_spin = add_threshold_row(
        9, "Неточность от ΔEV:", err_inaccuracy_,
        "Потеря EV выше порога считается неточностью");
    GtkWidget *mist_spin = add_threshold_row(
        10, "Ошибка от ΔEV:", err_mistake_,
        "Потеря EV выше порога считается ошибкой");
    GtkWidget *blunder_spin = add_threshold_row(
        11, "Зевок от ΔEV:", err_blunder_,
        "Потеря EV выше порога считается зевком");

    gtk_widget_show_all(dialog);
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        gtk_entry_set_text(GTK_ENTRY(reviewer_entry_),
                           gtk_entry_get_text(GTK_ENTRY(reviewer)));
        gtk_entry_set_text(GTK_ENTRY(akochan_entry_),
                           gtk_entry_get_text(GTK_ENTRY(akochan)));
        gtk_entry_set_text(GTK_ENTRY(tactics_entry_),
                           gtk_entry_get_text(GTK_ENTRY(tactics)));
        gtk_spin_button_set_value(
            GTK_SPIN_BUTTON(threads_spin_),
            gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(threads)));
        parallel_jobs_ =
            gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(parallel));
        large_tiles_ = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(large));
        review_all_players_ =
            gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(all_players));
        tile_set_large(large_tiles_);
        player_name_ = trimmed(gtk_entry_get_text(GTK_ENTRY(nick)));
        proxy_ = trimmed(gtk_entry_get_text(GTK_ENTRY(proxy)));
        browser_path_ = trimmed(gtk_entry_get_text(GTK_ENTRY(browser)));
        double t1 = gtk_spin_button_get_value(GTK_SPIN_BUTTON(inacc_spin));
        double t2 = gtk_spin_button_get_value(GTK_SPIN_BUTTON(mist_spin));
        double t3 = gtk_spin_button_get_value(GTK_SPIN_BUTTON(blunder_spin));
        if (t1 < 0) t1 = 0;
        if (t2 < t1) t2 = t1;
        if (t3 < t2) t3 = t2;
        err_inaccuracy_ = t1;
        err_mistake_ = t2;
        err_blunder_ = t3;
        select_player_by_name();
        if (report_view_)
            report_view_->set_error_thresholds(err_inaccuracy_, err_mistake_,
                                               err_blunder_);
        if (has_report_) report_view_->set_report(last_report_);
        save_settings();
    }
    gtk_widget_destroy(dialog);
}

void App::sync_tab_for_back_target() {
    if (back_target_ == BackTarget::Stats) set_active_tab("stats");
    else if (back_target_ == BackTarget::Library) set_active_tab("library");
    else if (back_target_ == BackTarget::Import) set_active_tab("batch");
    else set_active_tab("overview");
}

void App::set_back_target(BackTarget target) {
    back_target_ = target;
    if (!back_button_) return;
    const char *label = "← Импорт игр";
    if (target == BackTarget::Stats) label = "← Статистика";
    else if (target == BackTarget::Library) label = "← База игр";
    else if (target == BackTarget::Overview) label = "← Обзор";
    gtk_button_set_label(GTK_BUTTON(back_button_), label);
}

BackTarget App::page_origin() const {
    if (stack_) {
        const char *name = gtk_stack_get_visible_child_name(GTK_STACK(stack_));
        if (name) {
            std::string page = name;
            if (page == "overview") return BackTarget::Overview;
            if (page == "stats") return BackTarget::Stats;
            if (page == "library") return BackTarget::Library;
            if (page == "batch") return BackTarget::Import;
            if (page == "report" || page == "prepare" || page == "progress")
                return back_target_;
        }
    }
    return BackTarget::Import;
}

void App::go_back() {
    if (running_) {
        show_error("Сначала отмените разбор.");
        return;
    }
    if (back_target_ == BackTarget::Stats) {
        show_stats();
        return;
    }
    if (back_target_ == BackTarget::Library) {
        show_library();
        return;
    }
    if (back_target_ == BackTarget::Import) {
        show_batch();
        return;
    }
    show_overview();
}

void App::show_subbar() {
    if (!topbar_) return;
    gtk_widget_show(topbar_);
    if (back_button_) gtk_widget_show(back_button_);
    if (top_title_) gtk_widget_show(top_title_);
}

void App::show_overview() {
    load_overview();
    set_back_target(BackTarget::Overview);
    set_active_tab("overview");
    gtk_stack_set_visible_child_name(GTK_STACK(stack_), "overview");
    gtk_widget_hide(topbar_);
}

void App::show_prepare() {
    update_prepare_info();
    std::string shown = display_name_.empty() ? base_name(log_path_) : display_name_;
    gtk_stack_set_visible_child_name(GTK_STACK(stack_), "prepare");
    sync_tab_for_back_target();
    show_subbar();
    gtk_widget_set_sensitive(back_button_, TRUE);
    gtk_label_set_text(GTK_LABEL(top_title_),
                       shown.empty() ? "Подготовка"
                                     : ("Подготовка · " + shown).c_str());
}

void App::show_progress() {
    std::string shown = display_name_.empty() ? base_name(log_path_) : display_name_;
    gtk_stack_set_visible_child_name(GTK_STACK(stack_), "progress");
    sync_tab_for_back_target();
    show_subbar();
    gtk_widget_set_sensitive(back_button_, FALSE);
    gtk_label_set_text(GTK_LABEL(top_title_),
                       ("Разбор · " + shown).c_str());
}

void App::show_report() {
    std::string shown = display_name_.empty() ? base_name(log_path_) : display_name_;
    gtk_stack_set_visible_child_name(GTK_STACK(stack_), "report");
    sync_tab_for_back_target();
    show_subbar();
    gtk_widget_set_sensitive(back_button_, TRUE);
    gtk_label_set_text(GTK_LABEL(top_title_),
                       shown.empty() ? "Отчёт"
                                     : ("Отчёт · " + shown).c_str());
}

void App::show_batch() {
    set_back_target(BackTarget::Import);
    set_active_tab("batch");
    gtk_stack_set_visible_child_name(GTK_STACK(stack_), "batch");
    gtk_widget_hide(topbar_);
}

void App::show_stats() {
    load_stats();
    set_back_target(BackTarget::Overview);
    set_active_tab("stats");
    gtk_stack_set_visible_child_name(GTK_STACK(stack_), "stats");
    gtk_widget_hide(topbar_);
}

void App::batch_log_clear() {
    if (batch_log_buffer_)
        gtk_text_buffer_set_text(batch_log_buffer_, "", 0);
}

void App::batch_log_append(const std::string &text) {
    if (!batch_log_buffer_ || !batch_log_view_) return;
    time_t now = time(nullptr);
    struct tm lt;
#ifdef G_OS_WIN32
    localtime_s(&lt, &now);
#else
    localtime_r(&now, &lt);
#endif
    char ts[16];
    std::strftime(ts, sizeof(ts), "%H:%M:%S", &lt);
    std::string line = std::string("[") + ts + "] " + text + "\n";
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(batch_log_buffer_, &end);
    gtk_text_buffer_insert(batch_log_buffer_, &end, line.c_str(), -1);
    if (gtk_text_buffer_get_line_count(batch_log_buffer_) > 400) {
        GtkTextIter start, cut;
        gtk_text_buffer_get_start_iter(batch_log_buffer_, &start);
        gtk_text_buffer_get_iter_at_line(batch_log_buffer_, &cut, 100);
        gtk_text_buffer_delete(batch_log_buffer_, &start, &cut);
    }
    gtk_text_buffer_get_end_iter(batch_log_buffer_, &end);
    gtk_text_view_scroll_to_iter(GTK_TEXT_VIEW(batch_log_view_), &end, 0.0, FALSE,
                                 0.0, 0.0);
}

void App::append_batch_row(const std::string &path) {
    GtkTreeIter it;
    gboolean ok = gtk_tree_model_get_iter_first(GTK_TREE_MODEL(batch_store_), &it);
    while (ok) {
        gchar *existing = nullptr;
        gtk_tree_model_get(GTK_TREE_MODEL(batch_store_), &it, 0, &existing, -1);
        bool same = existing && path == existing;
        g_free(existing);
        if (same) return;
        ok = gtk_tree_model_iter_next(GTK_TREE_MODEL(batch_store_), &it);
    }
    gtk_list_store_append(batch_store_, &it);
    gtk_list_store_set(batch_store_, &it, 0, path.c_str(), 1, 0, 2,
                       "ожидает", -1);
    batch_total_++;
    batch_refresh_progress();
    char buf[64];
    g_snprintf(buf, sizeof(buf), "%zu/%zu", batch_processed_, batch_total_);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(batch_progress_), buf);
}

void App::batch_add_paths(const std::vector<std::string> &paths,
                          bool recursive) {
    for (const auto &p : paths) {
        std::error_code ec;
        if (std::filesystem::is_directory(p, ec)) {
            if (!recursive) continue;
            for (auto it = std::filesystem::recursive_directory_iterator(
                     p, std::filesystem::directory_options::skip_permission_denied,
                     ec);
                 it != std::filesystem::recursive_directory_iterator();
                 it.increment(ec)) {
                if (ec) break;
                if (!it->is_regular_file()) continue;
                std::string ext = it->path().extension().string();
                for (char &c : ext)
                    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
                if (ext == ".json" || ext == ".jsonl" || ext == ".html" ||
                    ext == ".htm")
                    append_batch_row(it->path().string());
            }
        } else if (std::filesystem::is_regular_file(p, ec)) {
            append_batch_row(p);
        }
    }
    if (batch_label_)
        gtk_label_set_text(
            GTK_LABEL(batch_label_),
            ("В очереди: " + std::to_string(batch_total_)).c_str());
}

int App::effective_jobs() const {
    if (parallel_jobs_ > 0) return parallel_jobs_;
    int n = (int)g_get_num_processors();
    int jobs = std::min(4, std::max(1, n));
    return jobs;
}

void App::batch_refresh_progress() {
    if (!batch_store_ || !batch_progress_) return;
    double sum = 0.0;
    size_t finished = 0;
    size_t rows = 0;
    GtkTreeIter it;
    gboolean ok = gtk_tree_model_get_iter_first(GTK_TREE_MODEL(batch_store_), &it);
    while (ok) {
        gint pct = 0;
        gchar *status = nullptr;
        gtk_tree_model_get(GTK_TREE_MODEL(batch_store_), &it, 1, &pct, 2,
                           &status, -1);
        std::string st = status ? status : "";
        g_free(status);
        if (pct < 0) pct = 0;
        if (pct > 1000) pct = 1000;
        sum += pct / 1000.0;
        if (st == "готово" || st == "в кэше" || st == "ошибка" ||
            st == "нужен игрок")
            finished++;
        rows++;
        ok = gtk_tree_model_iter_next(GTK_TREE_MODEL(batch_store_), &it);
    }
    size_t total = batch_total_ > 0 ? batch_total_ : rows;
    double frac = total > 0 ? sum / (double)total : 0.0;
    if (frac > 1.0) frac = 1.0;
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(batch_progress_), frac);
    char buf[80];
    g_snprintf(buf, sizeof(buf), "%zu/%zu", finished, total);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(batch_progress_), buf);
    if (batch_proc_ && batch_label_) {
        std::string text = "в работе: " + std::to_string(batch_active_) +
                           " · готово: " + std::to_string(finished) + "/" +
                           std::to_string(total);
        gtk_label_set_text(GTK_LABEL(batch_label_), text.c_str());
    }
}

bool App::attach_batch_job(int pid) {
#ifdef G_OS_WIN32
    close_batch_job();
    if (pid <= 0) return false;
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) {
        dbg("CreateJobObject failed err=" + std::to_string(GetLastError()));
        return false;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info;
    ZeroMemory(&info, sizeof(info));
    info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info,
                            sizeof(info));
    HANDLE proc = OpenProcess(
        PROCESS_SET_QUOTA | PROCESS_TERMINATE | PROCESS_QUERY_INFORMATION,
        FALSE, (DWORD)pid);
    if (!proc) {
        dbg("OpenProcess failed pid=" + std::to_string(pid) + " err=" +
            std::to_string(GetLastError()));
        CloseHandle(job);
        return false;
    }
    bool ok = AssignProcessToJobObject(job, proc) != 0;
    DWORD assign_err = ok ? 0 : GetLastError();
    CloseHandle(proc);
    if (!ok) {
        dbg("AssignProcessToJobObject failed pid=" + std::to_string(pid) +
            " err=" + std::to_string(assign_err));
        CloseHandle(job);
        return false;
    }
    batch_job_ = job;
    dbg("batch job attached pid=" + std::to_string(pid));
    return true;
#else
    (void)pid;
    return false;
#endif
}

void App::terminate_batch_job() {
#ifdef G_OS_WIN32
    if (batch_job_) {
        TerminateJobObject((HANDLE)batch_job_, 1);
    }
#endif
}

void App::close_batch_job() {
#ifdef G_OS_WIN32
    if (batch_job_) {
        CloseHandle((HANDLE)batch_job_);
        batch_job_ = nullptr;
    }
#endif
}

void App::batch_start() {
    if (batch_proc_) return;
    std::string cli = default_mr_batch();
    if (!exists(cli)) {
        show_error("Не найден mr-batch.exe. Соберите tools/mr-batch.");
        return;
    }
    std::vector<std::string> paths;
    GtkTreeIter it;
    gboolean ok = gtk_tree_model_get_iter_first(GTK_TREE_MODEL(batch_store_), &it);
    while (ok) {
        gchar *path = nullptr;
        gtk_tree_model_get(GTK_TREE_MODEL(batch_store_), &it, 0, &path, -1);
        if (path && *path) paths.push_back(path);
        g_free(path);
        gtk_list_store_set(batch_store_, &it, 1, 0, 2, "ожидает", -1);
        ok = gtk_tree_model_iter_next(GTK_TREE_MODEL(batch_store_), &it);
    }
    if (paths.empty()) {
        show_error("Очередь пуста.");
        return;
    }
    batch_seats_mode_ = false;
    batch_total_ = paths.size();
    batch_processed_ = 0;
    batch_active_ = 0;
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(batch_progress_), 0.0);
    char buf[64];
    g_snprintf(buf, sizeof(buf), "0/%zu", batch_total_);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(batch_progress_), buf);
    gtk_label_set_text(GTK_LABEL(batch_label_), "Запуск…");

    std::vector<std::string> args;
    args.push_back(cli);
    args.push_back("add");
    args.push_back("--json");
    args.push_back("--jobs");
    args.push_back(std::to_string(effective_jobs()));
    if (!player_name_.empty()) {
        args.push_back("--name");
        args.push_back(player_name_);
    }
    if (review_all_players_) args.push_back("--all-players");
    for (const auto &p : paths) args.push_back(p);
    std::vector<const char *> argv;
    for (const auto &a : args) argv.push_back(a.c_str());
    argv.push_back(nullptr);

    GError *err = nullptr;
    GSubprocessLauncher *launcher =
        g_subprocess_launcher_new((GSubprocessFlags)(
            G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE));
    batch_proc_ = g_subprocess_launcher_spawnv(launcher, argv.data(), &err);
    g_object_unref(launcher);
    if (!batch_proc_) {
        std::string msg = err ? err->message : "не удалось запустить mr-batch";
        if (err) g_error_free(err);
        show_error(msg);
        return;
    }
    {
        const char *ident = g_subprocess_get_identifier(batch_proc_);
        int pid = ident ? std::atoi(ident) : 0;
        if (pid > 0) attach_batch_job(pid);
        else dbg("batch pid not parsed");
    }
    gtk_widget_set_sensitive(batch_start_button_, FALSE);
    gtk_widget_set_sensitive(batch_stop_button_, TRUE);
    GInputStream *pipe = g_subprocess_get_stdout_pipe(batch_proc_);
    batch_stream_ = g_data_input_stream_new(pipe);
    g_data_input_stream_set_newline_type(batch_stream_,
                                         G_DATA_STREAM_NEWLINE_TYPE_ANY);
    g_data_input_stream_read_line_async(batch_stream_, G_PRIORITY_DEFAULT,
                                        nullptr, on_batch_stdout, this);
    g_subprocess_wait_async(batch_proc_, nullptr, on_batch_wait, this);
}

void App::batch_stop() {
    if (majsoul_proc_) {
        g_subprocess_force_exit(majsoul_proc_);
        if (batch_label_) gtk_label_set_text(GTK_LABEL(batch_label_), "Скачивание остановлено.");
        return;
    }
    if (!batch_proc_) return;
    dbg("batch_stop requested");
#ifdef G_OS_WIN32
    if (batch_job_) {
        terminate_batch_job();
    } else {
        g_subprocess_force_exit(batch_proc_);
    }
#else
    const char *ident = g_subprocess_get_identifier(batch_proc_);
    int pid = ident ? std::atoi(ident) : 0;
    if (pid > 0) {
        kill_process_tree(pid);
    } else {
        g_subprocess_force_exit(batch_proc_);
    }
#endif
    if (batch_label_) gtk_label_set_text(GTK_LABEL(batch_label_), "Остановка…");
}

void App::on_batch_progress_cell(GtkTreeViewColumn *, GtkCellRenderer *renderer,
                                 GtkTreeModel *model, GtkTreeIter *iter,
                                 gpointer) {
    gint tenths = 0;
    gtk_tree_model_get(model, iter, 1, &tenths, -1);
    if (tenths < 0) tenths = 0;
    if (tenths > 1000) tenths = 1000;
    double pct = tenths / 10.0;
    char buf[24];
    if (tenths % 10 == 0)
        g_snprintf(buf, sizeof(buf), "%d%%", tenths / 10);
    else
        g_snprintf(buf, sizeof(buf), "%.1f%%", pct);
    g_object_set(renderer, "value", (int)(pct + 0.5), "text", buf, nullptr);
}

void App::on_batch_stdout(GObject *source, GAsyncResult *res,
                          gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    GDataInputStream *stream = G_DATA_INPUT_STREAM(source);
    GError *err = nullptr;
    gchar *line =
        g_data_input_stream_read_line_finish_utf8(stream, res, nullptr, &err);
    if (err) g_error_free(err);
    if (!line) return;
    std::string text = line;
    g_free(line);
    nlohmann::json ev;
    try {
        ev = nlohmann::json::parse(text);
    } catch (const std::exception &) {
        g_data_input_stream_read_line_async(stream, G_PRIORITY_DEFAULT, nullptr,
                                            on_batch_stdout, self);
        return;
    }
    std::string event = ev.value("event", "");
    if (self->batch_seats_mode_) {
        if (event == "start") {
            self->batch_total_ = (size_t)ev.value("total", 0);
            if (self->batch_label_)
                gtk_label_set_text(
                    GTK_LABEL(self->batch_label_),
                    ("Дооценка игроков: игр " +
                     std::to_string(self->batch_total_))
                        .c_str());
        } else if (event == "progress") {
            double pct = ev.value("percent", 0.0);
            int seat = ev.value("seat", 0);
            int seats = ev.value("seats", 0);
            std::string st = "Дооценка игроков: " +
                             std::to_string((int)std::lround(pct)) + "%";
            if (seats > 0)
                st += " · место " + std::to_string(seat) + "/" +
                      std::to_string(seats);
            if (self->batch_label_)
                gtk_label_set_text(GTK_LABEL(self->batch_label_), st.c_str());
            if (self->stats_summary_)
                gtk_label_set_text(GTK_LABEL(self->stats_summary_), st.c_str());
        } else if (event == "file") {
            std::string file = ev.value("file", "");
            std::string status = ev.value("status", "");
            if (status == "reviewing") {
                std::string st = "Дооценка: " + base_name(file);
                if (self->batch_label_)
                    gtk_label_set_text(GTK_LABEL(self->batch_label_), st.c_str());
                if (self->stats_summary_)
                    gtk_label_set_text(GTK_LABEL(self->stats_summary_), st.c_str());
            }
        } else if (event == "log") {
            std::string msg = ev.value("message", "");
            if (!msg.empty()) self->batch_log_append(msg);
        } else if (event == "summary") {
            self->batch_active_ = 0;
            std::string text = "Дооценка завершена: готово " +
                               std::to_string(ev.value("done", 0)) +
                               ", из кэша: " +
                               std::to_string(ev.value("cached", 0)) +
                               ", ошибок: " +
                               std::to_string(ev.value("errors", 0));
            if (self->batch_label_)
                gtk_label_set_text(GTK_LABEL(self->batch_label_), text.c_str());
        }
        g_data_input_stream_read_line_async(stream, G_PRIORITY_DEFAULT, nullptr,
                                            on_batch_stdout, self);
        return;
    }
    if (event == "progress") {
        std::string file = ev.value("file", "");
        int pct = (int)std::lround(ev.value("percent", 0.0) * 10.0);
        if (pct < 0) pct = 0;
        if (pct > 1000) pct = 1000;
        std::string stage = ev.value("stage", "");
        std::string display;
        if (stage == "preparing") {
            display = "подготовка";
        } else if (stage == "writing") {
            display = "формирование отчёта";
        } else if (stage == "complete") {
            display = "готово";
        } else {
            int kyoku = ev.value("kyoku", 0);
            int honba = ev.value("honba", 0);
            int junme = ev.value("junme", 0);
            display = batch_kyoku_label(kyoku);
            if (honba > 0) display += "-" + std::to_string(honba);
            display += " · ход " + std::to_string(junme);
        }
        self->batch_active_ = ev.value("active", self->batch_active_);
        GtkTreeIter it;
        gboolean ok = gtk_tree_model_get_iter_first(
            GTK_TREE_MODEL(self->batch_store_), &it);
        while (ok) {
            gchar *path = nullptr;
            gtk_tree_model_get(GTK_TREE_MODEL(self->batch_store_), &it, 0,
                               &path, -1);
            bool same = path && file == path;
            g_free(path);
            if (same) {
                gtk_list_store_set(self->batch_store_, &it, 1, pct, 2,
                                   display.c_str(), -1);
                break;
            }
            ok = gtk_tree_model_iter_next(GTK_TREE_MODEL(self->batch_store_),
                                          &it);
        }
        self->batch_refresh_progress();
    } else if (event == "file") {
        std::string file = ev.value("file", "");
        std::string status = ev.value("status", "");
        std::string display;
        int pct = -1;
        if (status == "cached") {
            display = "в кэше";
            pct = 1000;
        } else if (status == "reviewing") {
            display = "разбирается";
        } else if (status == "reviewed") {
            display = "готово";
            pct = 1000;
        } else if (status == "needs_player") {
            display = "нужен игрок";
            pct = 0;
        } else if (status == "error") {
            display = "ошибка";
            std::string e = ev.value("error", "");
            if (!e.empty()) display += ": " + e;
            pct = 0;
        } else display = status;
        GtkTreeIter it;
        gboolean ok = gtk_tree_model_get_iter_first(
            GTK_TREE_MODEL(self->batch_store_), &it);
        while (ok) {
            gchar *path = nullptr;
            gchar *old_status = nullptr;
            gtk_tree_model_get(GTK_TREE_MODEL(self->batch_store_), &it, 0,
                               &path, 2, &old_status, -1);
            bool same = path && file == path;
            std::string old = old_status ? old_status : "";
            g_free(path);
            g_free(old_status);
            if (same) {
                if (pct >= 0)
                    gtk_list_store_set(self->batch_store_, &it, 1, pct, 2,
                                       display.c_str(), -1);
                else
                    gtk_list_store_set(self->batch_store_, &it, 2,
                                       display.c_str(), -1);
                bool was_final = old == "готово" || old == "в кэше" ||
                                 old == "ошибка" || old == "нужен игрок";
                bool is_final = status == "reviewed" || status == "cached" ||
                                status == "error" || status == "needs_player";
                if (is_final && !was_final) self->batch_processed_++;
                break;
            }
            ok = gtk_tree_model_iter_next(GTK_TREE_MODEL(self->batch_store_),
                                          &it);
        }
        self->batch_refresh_progress();
    } else if (event == "summary") {
        self->batch_active_ = 0;
        std::string text = "Готово: " + std::to_string(ev.value("done", 0)) +
                           ", из кэша: " + std::to_string(ev.value("cached", 0)) +
                           ", ошибок: " + std::to_string(ev.value("errors", 0));
        int needs = ev.value("needs_player", 0);
        if (needs > 0) text += ", нужен игрок: " + std::to_string(needs);
        gtk_label_set_text(GTK_LABEL(self->batch_label_), text.c_str());
    }
    g_data_input_stream_read_line_async(stream, G_PRIORITY_DEFAULT, nullptr,
                                        on_batch_stdout, self);
}

void App::on_batch_wait(GObject *source, GAsyncResult *res, gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    GError *err = nullptr;
    g_subprocess_wait_finish(G_SUBPROCESS(source), res, &err);
    if (err) g_error_free(err);
    if (self->batch_stream_) {
        g_object_unref(self->batch_stream_);
        self->batch_stream_ = nullptr;
    }
    if (self->batch_proc_) {
        g_object_unref(self->batch_proc_);
        self->batch_proc_ = nullptr;
    }
    self->close_batch_job();
    self->batch_active_ = 0;
    bool was_seats = self->batch_seats_mode_;
    self->batch_seats_mode_ = false;
    self->batch_refresh_progress();
    gtk_widget_set_sensitive(self->batch_start_button_, TRUE);
    gtk_widget_set_sensitive(self->batch_stop_button_, FALSE);
    if (was_seats) {
        self->load_stats();
        self->load_overview();
        self->load_library();
    }
}

bool App::maybe_use_cache(int player, const std::string &filter,
                          const std::string &tactics) {
    std::string cli = default_mr_batch();
    if (!exists(cli) || !exists(log_path_)) return true;
    std::vector<std::string> args = {cli, "check", "--log", log_path_,
                                     "--player", std::to_string(player)};
    if (!filter.empty()) {
        args.push_back("--kyoku");
        args.push_back(filter);
    }
    if (!tactics.empty()) {
        args.push_back("--tactics");
        args.push_back(tactics);
    }
    std::string out, err;
    if (!run_capture(args, out, err)) return true;
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(out);
    } catch (const std::exception &) {
        return true;
    }
    if (!j.value("cached", false)) return true;
    std::string report_path = j.value("report", "");
    if (report_path.empty() || !exists(report_path)) return true;

    std::ostringstream sec;
    auto sm = j["summary"];
    sec << "Рейтинг: " << sm.value("rating", 0.0)
        << " · Match: " << sm.value("match_pct", 0.0) << "%"
        << " · Решений: " << sm.value("total", 0)
        << " · Ошибок: " << sm.value("disagree", 0);
    std::string rule = j.value("rule", "");
    if (!rule.empty()) sec << "\nПравило: " << localize_rule(rule);
    std::string played = j.value("played_at", "");
    if (!played.empty()) sec << " · " << played;

    GtkWidget *dialog = gtk_message_dialog_new(
        GTK_WINDOW(window_), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION,
        GTK_BUTTONS_NONE, nullptr);
    gtk_message_dialog_set_markup(GTK_MESSAGE_DIALOG(dialog),
                                  "<b>Найдена сохранённая игра</b>");
    gtk_message_dialog_format_secondary_markup(GTK_MESSAGE_DIALOG(dialog), "%s",
                                               sec.str().c_str());
    gtk_dialog_add_button(GTK_DIALOG(dialog), "Использовать кэш", 1);
    gtk_dialog_add_button(GTK_DIALOG(dialog), "Пересчитать", 2);
    gtk_dialog_add_button(GTK_DIALOG(dialog), "Отмена", GTK_RESPONSE_CANCEL);
    int response = gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
    if (response == 2) return true;
    if (response != 1) return false;

    Report report;
    std::string load_error;
    if (!load_report(report_path, report, load_error)) {
        show_error(load_error);
        return true;
    }
    last_report_ = report;
    has_report_ = true;
    report_view_->set_report(report);
    show_report();
    return false;
}

void App::adopt_report() {    if (last_player_ < 0 || !exists(log_path_) || !exists(out_path_)) return;
    std::string cli = default_mr_batch();
    if (!exists(cli)) return;
    std::vector<std::string> args = {
        cli, "adopt", "--log", log_path_, "--report", out_path_,
        "--player", std::to_string(last_player_)};
    if (!last_tactics_.empty()) {
        args.push_back("--tactics");
        args.push_back(last_tactics_);
    }
    if (!last_filter_.empty()) {
        args.push_back("--kyoku");
        args.push_back(last_filter_);
    }
    if (!player_name_.empty()) {
        args.push_back("--name");
        args.push_back(player_name_);
    }
    std::string out, err;
    if (!run_capture(args, out, err))
        dbg("adopt failed: " + (err.empty() ? out : err));
}

std::string utf8_lower_cpp(const std::string &s) {
    gchar *l = g_utf8_strdown(s.c_str(), -1);
    std::string out = l ? l : "";
    g_free(l);
    return out;
}

int compare_utf8_ci(const std::string &a, const std::string &b) {
    gchar *la = g_utf8_strdown(a.c_str(), -1);
    gchar *lb = g_utf8_strdown(b.c_str(), -1);
    int r = g_utf8_collate(la ? la : "", lb ? lb : "");
    g_free(la);
    g_free(lb);
    return r < 0 ? -1 : (r > 0 ? 1 : 0);
}

gint sort_text_col(GtkTreeModel *model, GtkTreeIter *a, GtkTreeIter *b,
                   gpointer data) {
    int col = GPOINTER_TO_INT(data);
    gchar *sa = nullptr, *sb = nullptr;
    gtk_tree_model_get(model, a, col, &sa, -1);
    gtk_tree_model_get(model, b, col, &sb, -1);
    std::string x = sa ? sa : "", y = sb ? sb : "";
    g_free(sa);
    g_free(sb);
    return compare_utf8_ci(x, y);
}

double parse_sort_number(const std::string &s) {
    if (s.empty() || s == "—") return 1e300;
    std::string t = s;
    for (char &c : t)
        if (c == ',') c = '.';
    char *end = nullptr;
    double v = g_ascii_strtod(t.c_str(), &end);
    if (end == t.c_str()) return 1e300;
    return v;
}

gint sort_num_col(GtkTreeModel *model, GtkTreeIter *a, GtkTreeIter *b,
                  gpointer data) {
    int col = GPOINTER_TO_INT(data);
    gchar *sa = nullptr, *sb = nullptr;
    gtk_tree_model_get(model, a, col, &sa, -1);
    gtk_tree_model_get(model, b, col, &sb, -1);
    double x = parse_sort_number(sa ? sa : "");
    double y = parse_sort_number(sb ? sb : "");
    g_free(sa);
    g_free(sb);
    if (x < y) return -1;
    if (x > y) return 1;
    return 0;
}

int status_sort_rank(const std::string &s) {
    if (s.rfind("обработана", 0) == 0) return 0;
    if (s.rfind("частичная", 0) == 0) return 1;
    if (s.rfind("не разобрана", 0) == 0) return 2;
    return 3;
}

gint sort_status_col(GtkTreeModel *model, GtkTreeIter *a, GtkTreeIter *b,
                     gpointer data) {
    int col = GPOINTER_TO_INT(data);
    gchar *sa = nullptr, *sb = nullptr;
    gtk_tree_model_get(model, a, col, &sa, -1);
    gtk_tree_model_get(model, b, col, &sb, -1);
    std::string x = sa ? sa : "", y = sb ? sb : "";
    g_free(sa);
    g_free(sb);
    int rx = status_sort_rank(x), ry = status_sort_rank(y);
    if (rx != ry) return rx < ry ? -1 : 1;
    return compare_utf8_ci(x, y);
}

void App::show_library() {
    load_library();
    set_back_target(BackTarget::Overview);
    set_active_tab("library");
    gtk_stack_set_visible_child_name(GTK_STACK(stack_), "library");
    gtk_widget_hide(topbar_);
}

void App::load_library() {
    std::string cli = default_mr_batch();
    if (!exists(cli)) {
        gtk_label_set_text(GTK_LABEL(library_summary_),
                           "mr-batch не найден. Соберите tools/mr-batch.");
        return;
    }
    std::vector<std::string> args = {cli, "library", "--json"};
    {
        char b1[32], b2[32], b3[32];
        std::snprintf(b1, sizeof(b1), "%.3f", err_inaccuracy_);
        std::snprintf(b2, sizeof(b2), "%.3f", err_mistake_);
        std::snprintf(b3, sizeof(b3), "%.3f", err_blunder_);
        args.push_back("--inaccuracy-threshold");
        args.push_back(b1);
        args.push_back("--mistake-threshold");
        args.push_back(b2);
        args.push_back("--blunder-threshold");
        args.push_back(b3);
    }
    std::string out, err;
    if (!run_capture(args, out, err)) {
        gtk_label_set_text(GTK_LABEL(library_summary_),
                           ("Ошибка базы игр: " + (err.empty() ? out : err)).c_str());
        return;
    }
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(out);
    } catch (const std::exception &e) {
        gtk_label_set_text(GTK_LABEL(library_summary_), e.what());
        return;
    }
    library_entries_.clear();
    for (const auto &g : j["entries"]) {
        LibraryEntry e;
        e.cache_key = g.value("cache_key", "");
        e.date = g.value("played_at", "");
        if (g.contains("player") && g["player"].is_object())
            e.player = g["player"].value("name", "");
        if (g.contains("place") && g["place"].is_number_integer())
            e.place = std::to_string(g["place"].get<int>());
        else
            e.place = "—";
        e.rule_raw = g.value("rule", "");
        e.rule_display = localize_rule(e.rule_raw);
        std::string sk = g["source"].value("kind", "");
        if (sk == "html") e.source = "HTML";
        else if (sk == "majsoul") e.source = "Mahjong Soul";
        else if (sk == "mjai") e.source = "MJAI";
        else if (sk == "tenhou") e.source = "Tenhou";
        else e.source = sk;
        int rounds = g.value("kyokus", 0);
        e.rounds = rounds > 0 ? std::to_string(rounds) : "";
        e.kind = g.value("kind", "game");
        bool partial = g.value("partial", false);
        if (e.kind == "log") {
            e.status = "не разобрана";
        } else if (partial) {
            e.status = "частичная";
        } else {
            e.status = "обработана";
        }
        if (e.kind == "game") {
            bool report_exists = g.value("report_exists", true);
            if (!report_exists) e.status += " · нет отчёта";
            if (g.contains("summary") && g["summary"].is_object()) {
                auto sm = g["summary"];
                char buf[48];
                std::snprintf(buf, sizeof(buf), "%.0f", sm.value("rating", 0.0));
                e.rating = buf;
                std::snprintf(buf, sizeof(buf), "%.1f", sm.value("match_pct", 0.0));
                e.match = buf;
                e.errors = std::to_string(sm.value("disagree", 0));
                std::snprintf(buf, sizeof(buf), "%.2f", sm.value("ev_loss_total", 0.0));
                e.ev = buf;
            }
        }
        e.report = g["source"].value("report", "");
        e.log = g["source"].value("log", "");
        if (e.source == "Tenhou" && e.log.find("majsoul-") != std::string::npos)
            e.source = "Mahjong Soul";
        e.source_path = g["source"].value("path", "");
        e.search = utf8_lower_cpp(e.date + " " + e.player + " " + e.place + " " +
                                  e.rule_raw + " " + e.rule_display + " " +
                                  e.source + " " + e.status + " " + e.source_path +
                                  " " + e.log);
        library_entries_.push_back(e);
    }
    auto s = j["summary"];
    std::string summary = "Игр: " + std::to_string(s.value("total", 0)) +
                          " · обработано: " + std::to_string(s.value("processed", 0)) +
                          " · частичных: " + std::to_string(s.value("partial", 0)) +
                          " · не разобрано: " + std::to_string(s.value("unprocessed", 0));
    gtk_label_set_text(GTK_LABEL(library_summary_), summary.c_str());
    fill_library_store();
}

void App::fill_library_store() {
    if (!library_store_) return;
    gtk_list_store_clear(library_store_);
    std::string query = library_search_
                            ? utf8_lower_cpp(trimmed(gtk_entry_get_text(GTK_ENTRY(library_search_))))
                            : "";
    int filter = library_status_combo_
                     ? gtk_combo_box_get_active(GTK_COMBO_BOX(library_status_combo_))
                     : 0;
    for (const auto &e : library_entries_) {
        if (!query.empty() && e.search.find(query) == std::string::npos) continue;
        bool is_log = e.kind == "log";
        bool is_partial = e.status.rfind("частичная", 0) == 0;
        if (filter == 1 && (is_log || is_partial)) continue;
        if (filter == 2 && !is_partial) continue;
        if (filter == 3 && !is_log) continue;
        std::string tooltip = e.rule_raw;
        if (!e.source_path.empty()) tooltip += "\n" + e.source_path;
        if (!e.log.empty()) tooltip += "\n" + e.log;
        GtkTreeIter it;
        gtk_list_store_append(library_store_, &it);
        gtk_list_store_set(
            library_store_, &it, 0, e.date.c_str(), 1, e.player.c_str(), 2,
            e.rule_display.c_str(), 3, e.source.c_str(), 4, e.rounds.c_str(), 5,
            e.rating.c_str(), 6, e.match.c_str(), 7, e.errors.c_str(), 8,
            e.ev.c_str(), 9, e.status.c_str(), 10, tooltip.c_str(), 11,
            e.report.c_str(), 12, e.log.c_str(), 13, e.kind.c_str(), 14,
            e.place.c_str(), -1);
    }
}

void App::open_library_row(GtkTreeIter *it) {
    gchar *report = nullptr, *log = nullptr, *kind = nullptr;
    gtk_tree_model_get(GTK_TREE_MODEL(library_store_), it, 11, &report, 12,
                       &log, 13, &kind, -1);
    std::string k = kind ? kind : "";
    std::string r = report ? report : "";
    std::string l = log ? log : "";
    g_free(report);
    g_free(log);
    g_free(kind);
    if (k == "game" && !r.empty() && exists(r)) {
        open_report_file(r, BackTarget::Library);
        return;
    }
    if (!l.empty() && exists(l)) {
        open_any_file(l, BackTarget::Library);
        return;
    }
    show_error("Не найден файл отчёта или лога для выбранной игры.");
}

void App::open_stats_row(GtkTreeIter *it) {
    gchar *key = nullptr;
    gtk_tree_model_get(GTK_TREE_MODEL(stats_store_), it, 7, &key, -1);
    std::string cache_key = key ? key : "";
    g_free(key);
    if (cache_key.empty()) {
        show_error("Не удалось определить игру для открытия отчёта.");
        return;
    }
    auto find_report = [&]() -> std::string {
        for (const auto &e : library_entries_) {
            if (e.kind == "game" && e.cache_key == cache_key &&
                !e.report.empty() && exists(e.report))
                return e.report;
        }
        return "";
    };
    std::string report = find_report();
    if (report.empty()) {
        load_library();
        report = find_report();
    }
    if (!report.empty()) {
        open_report_file(report, BackTarget::Stats);
        return;
    }
    show_error("Не найден файл отчёта для выбранной игры.");
}

void App::load_overview() {
    auto set_kpi = [&](int i, const std::string &value, const std::string &sub) {
        if (i >= 0 && i < (int)overview_kpi_values_.size())
            gtk_label_set_text(GTK_LABEL(overview_kpi_values_[i]), value.c_str());
        if (i >= 0 && i < (int)overview_kpi_subs_.size())
            gtk_label_set_text(GTK_LABEL(overview_kpi_subs_[i]), sub.c_str());
    };
    auto redraw = [&]() {
        for (GtkWidget *area : overview_donut_areas_)
            if (area) gtk_widget_queue_draw(area);
    };
    auto clear = [&]() {
        for (int i = 0; i < (int)overview_kpi_values_.size(); i++)
            set_kpi(i, "—", "");
        for (auto &d : overview_donuts_) d = OverviewDonut{};
        redraw();
    };

    std::string out, err;
    if (!run_stats_json(out, err)) {
        if (overview_subtitle_)
            gtk_label_set_text(GTK_LABEL(overview_subtitle_),
                               ("Ошибка обзора: " + err).c_str());
        clear();
        return;
    }
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(out);
    } catch (const std::exception &e) {
        if (overview_subtitle_)
            gtk_label_set_text(GTK_LABEL(overview_subtitle_), e.what());
        clear();
        return;
    }
    auto s = j["summary"];
    nlohmann::json ov = nlohmann::json::object();
    if (j.contains("overview") && j["overview"].is_object())
        ov = j["overview"];

    int games = s.value("games", 0);
    int parsed = ov.value("games_parsed", 0);
    int hands = ov.value("hands", 0);
    int wins = ov.value("hand_wins", 0);
    int wins_tsumo = ov.value("wins_tsumo", 0);
    int wins_ron = ov.value("wins_ron", 0);
    int dealins = ov.value("hand_dealins", 0);
    int draws = ov.value("hand_draws", 0);
    int other_wins = ov.value("hand_other_wins", 0);
    int wins_riichi = ov.value("wins_riichi", 0);
    int wins_damaten = ov.value("wins_damaten", 0);
    int wins_open = ov.value("wins_open", 0);
    int deals_riichi = ov.value("deals_riichi", 0);
    int deals_damaten = ov.value("deals_damaten", 0);
    int deals_open = ov.value("deals_open", 0);
    int riichi_hands = ov.value("riichi_hands", 0);
    int call_hands = ov.value("call_hands", 0);
    int place[4] = {0, 0, 0, 0};
    if (s.contains("place_counts") && s["place_counts"].is_array()) {
        for (int i = 0; i < 4 && i < (int)s["place_counts"].size(); i++)
            if (s["place_counts"][i].is_number())
                place[i] = s["place_counts"][i].get<int>();
    }
    int placed = place[0] + place[1] + place[2] + place[3];
    double place_avg = s.value("place_avg", 0.0);
    auto pct = [](double n, double d) { return d > 0.0 ? 100.0 * n / d : 0.0; };

    nlohmann::json ins = nlohmann::json::object();
    if (j.contains("insights") && j["insights"].is_object())
        ins = j["insights"];
    int seats_covered = ins.value("seats_covered_games", 0);
    if (overview_subtitle_) {
        std::ostringstream sub;
        sub << (player_name_.empty() ? "Все игроки"
                                     : ("Игрок: " + player_name_))
            << " · полных игр: " << games;
        if (parsed < games) sub << " · учтено логов: " << parsed;
        if (seats_covered < games)
            sub << " · все игроки оценены: " << seats_covered << "/" << games;
        gtk_label_set_text(GTK_LABEL(overview_subtitle_), sub.str().c_str());
    }

    char buf[128];
    set_kpi(0, std::to_string(games),
            parsed < games ? ("учтено логов: " + std::to_string(parsed))
                           : (games > 0 ? "полных игр" : "нет игр"));
    if (placed > 0) {
        char p1[32], p4[32];
        std::snprintf(buf, sizeof(buf), "%.2f", place_avg);
        std::snprintf(p1, sizeof(p1), "1-е: %.1f%%", pct(place[0], placed));
        std::snprintf(p4, sizeof(p4), "4-е: %.1f%%", pct(place[3], placed));
        set_kpi(1, buf, std::string(p1) + " · " + p4);
    } else {
        set_kpi(1, "—", "нет игр");
    }
    if (hands > 0) {
        set_kpi(2, std::to_string(wins),
                std::to_string(wins_tsumo) + " цумо · " +
                    std::to_string(wins_ron) + " рон");
        set_kpi(3, std::to_string(dealins), [&] {
            std::snprintf(buf, sizeof(buf), "%.1f%% раздач",
                          pct(dealins, hands));
            return std::string(buf);
        }());
        set_kpi(4, std::to_string(riichi_hands), [&] {
            std::snprintf(buf, sizeof(buf), "%.1f%% раздач",
                          pct(riichi_hands, hands));
            return std::string(buf);
        }());
        set_kpi(5, std::to_string(call_hands), [&] {
            std::snprintf(buf, sizeof(buf), "%.1f%% раздач",
                          pct(call_hands, hands));
            return std::string(buf);
        }());
    } else {
        for (int i = 2; i <= 5; i++) set_kpi(i, "0", "нет раздач");
    }
    std::snprintf(buf, sizeof(buf), "%.1f%%", s.value("match_pct", 0.0));
    int decisions = s.value("decisions", 0);
    set_kpi(6, buf, decisions > 0 ? (std::to_string(decisions) + " решений")
                                   : "нет решений");

    double recent10 = ins.value("rating_recent10", 0.0);
    double rating_avg = s.value("rating_avg", 0.0);
    std::snprintf(buf, sizeof(buf), "%.1f", recent10);
    {
        char sub[64];
        std::snprintf(sub, sizeof(sub), "всего %.1f (%+.1f)", rating_avg,
                      recent10 - rating_avg);
        set_kpi(7, games > 0 ? buf : "—", games > 0 ? sub : "нет игр");
    }
    int luck_games = ins.value("luck_games", 0);
    if (luck_games > 0) {
        double luck_avg = ins.value("luck_avg", 0.0);
        std::snprintf(buf, sizeof(buf), "%+.2f", luck_avg);
        char sub[80];
        std::snprintf(sub, sizeof(sub), "ожид. %.2f · факт %.2f",
                      ins.value("expected_place_avg", 0.0),
                      ins.value("actual_place_avg", 0.0));
        set_kpi(8, buf, sub);
    } else {
        set_kpi(8, "—", seats_covered > 0 ? "мало данных" : "нужна оценка всех");
    }
    if (seats_covered > 0) {
        double vs = ins.value("vs_field_avg", 0.0);
        std::snprintf(buf, sizeof(buf), "%+.1f", vs);
        char sub[80];
        std::snprintf(sub, sizeof(sub), "соперники: %.1f",
                      ins.value("opp_rating_avg", 0.0));
        set_kpi(9, buf, sub);
    } else {
        set_kpi(9, "—", "нужна оценка всех");
    }

    auto make_donut = [&](int idx, const char *title,
                          const std::string &center_value,
                          const char *center_label, const std::string &caption,
                          std::initializer_list<OverviewSegment> segs) {
        auto &d = overview_donuts_[idx];
        d = OverviewDonut{};
        d.title = title;
        d.center_value = center_value;
        d.center_label = center_label;
        d.caption = caption;
        d.segments.assign(segs.begin(), segs.end());
    };

    if (placed > 0)
        std::snprintf(buf, sizeof(buf), "Среднее место %.2f", place_avg);
    else
        std::snprintf(buf, sizeof(buf), "нет данных");
    make_donut(0, "Места в играх", std::to_string(placed), "игр", buf,
               {{"1-е", place[0], 0.18, 0.49, 0.36},
                {"2-е", place[1], 0.23, 0.47, 0.71},
                {"3-е", place[2], 0.84, 0.61, 0.17},
                {"4-е", place[3], 0.75, 0.28, 0.23}});

    if (hands > 0)
        std::snprintf(buf, sizeof(buf),
                      "Цумо %.1f%% · рон %.1f%% · наброс %.1f%%",
                      pct(wins_tsumo, hands), pct(wins_ron, hands),
                      pct(dealins, hands));
    else
        std::snprintf(buf, sizeof(buf), "нет данных");
    make_donut(1, "Исходы раздач", std::to_string(hands), "раздач", buf,
               {{"Победа цумо", wins_tsumo, 0.18, 0.49, 0.36},
                {"Победа рон", wins_ron, 0.23, 0.47, 0.71},
                {"Наброс", dealins, 0.75, 0.28, 0.23},
                {"Ничья", draws, 0.55, 0.53, 0.48},
                {"Чужая победа", other_wins, 0.42, 0.49, 0.58}});

    if (wins > 0)
        std::snprintf(buf, sizeof(buf),
                      "Риичи %.1f%% · даматен %.1f%% · открытая %.1f%%",
                      pct(wins_riichi, wins), pct(wins_damaten, wins),
                      pct(wins_open, wins));
    else
        std::snprintf(buf, sizeof(buf), "нет данных");
    make_donut(2, "Победы по способу", std::to_string(wins), "побед", buf,
               {{"Риичи", wins_riichi, 0.18, 0.44, 0.82},
                {"Даматен", wins_damaten, 0.84, 0.61, 0.17},
                {"Открытая", wins_open, 0.48, 0.38, 0.66}});

    if (dealins > 0)
        std::snprintf(buf, sizeof(buf),
                      "В риичи %.1f%% · в даматен %.1f%% · открытая %.1f%%",
                      pct(deals_riichi, dealins), pct(deals_damaten, dealins),
                      pct(deals_open, dealins));
    else
        std::snprintf(buf, sizeof(buf), "нет данных");
    make_donut(3, "Набросы: рука соперника", std::to_string(dealins),
               "набросов", buf,
               {{"Риичи", deals_riichi, 0.75, 0.28, 0.23},
                {"Даматен", deals_damaten, 0.84, 0.61, 0.17},
                {"Открытая", deals_open, 0.48, 0.38, 0.66}});

    redraw();
}

bool App::run_stats_json(std::string &out, std::string &err) {
    std::string cli = default_mr_batch();
    if (!exists(cli)) {
        err = "mr-batch не найден. Соберите tools/mr-batch.";
        return false;
    }
    std::vector<std::string> args = {cli, "stats", "--json"};
    if (!player_name_.empty()) {
        args.push_back("--name");
        args.push_back(player_name_);
    }
    char b1[32], b2[32], b3[32];
    std::snprintf(b1, sizeof(b1), "%.3f", err_inaccuracy_);
    std::snprintf(b2, sizeof(b2), "%.3f", err_mistake_);
    std::snprintf(b3, sizeof(b3), "%.3f", err_blunder_);
    args.push_back("--inaccuracy-threshold");
    args.push_back(b1);
    args.push_back("--mistake-threshold");
    args.push_back(b2);
    args.push_back("--blunder-threshold");
    args.push_back(b3);
    out.clear();
    err.clear();
    if (!run_capture(args, out, err)) {
        if (err.empty()) err = out;
        return false;
    }
    return true;
}

void App::load_stats() {
    std::string out, err;
    if (!run_stats_json(out, err)) {
        gtk_label_set_text(GTK_LABEL(stats_summary_),
                           ("Ошибка статистики: " + err).c_str());
        return;
    }
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(out);
    } catch (const std::exception &e) {
        gtk_label_set_text(GTK_LABEL(stats_summary_), e.what());
        return;
    }
    auto s = j["summary"];
    stats_match_avg_ = s.value("match_pct", 0.0);
    stats_rating_avg_ = s.value("rating_avg", 0.0);
    stats_ev_avg_ = s.value("ev_loss_avg", 0.0);
    stats_place_avg_ = s.value("place_avg", 0.0);
    for (int i = 0; i < 5; i++) stats_place_counts_[i] = 0;
    if (s.contains("place_counts") && s["place_counts"].is_array()) {
        for (int i = 0; i < 4 && i < (int)s["place_counts"].size(); i++)
            if (s["place_counts"][i].is_number())
                stats_place_counts_[i + 1] = s["place_counts"][i].get<int>();
    }
    nlohmann::json ins = nlohmann::json::object();
    if (j.contains("insights") && j["insights"].is_object())
        ins = j["insights"];
    stats_games_total_ = s.value("games", 0);
    stats_seats_covered_ = ins.value("seats_covered_games", 0);
    stats_luck_avg_ = ins.value("luck_avg", 0.0);
    stats_luck_games_ = ins.value("luck_games", 0);
    stats_luck_scale_ = 0.0;
    if (ins.contains("luck_model") && ins["luck_model"].is_object())
        stats_luck_scale_ = ins["luck_model"].value("scale", 0.0);
    int time_known = ins.value("time_known_games", 0);

    std::ostringstream summary;
    summary << "<b>Игр:</b> " << s.value("games", 0)
            << " · <b>Решений:</b> " << s.value("decisions", 0)
            << " · <b>Средний рейтинг:</b> " << s.value("rating_avg", 0.0)
            << " · <b>Match:</b> " << s.value("match_pct", 0.0) << "%"
            << " · <b>Ошибки:</b> " << s.value("error_pct", 0.0) << "%"
            << " · <b>EV loss/реш.:</b> " << s.value("ev_loss_avg", 0.0);
    int placed = stats_place_counts_[1] + stats_place_counts_[2] +
                 stats_place_counts_[3] + stats_place_counts_[4];
    if (placed > 0) {
        char avg_buf[32];
        std::snprintf(avg_buf, sizeof(avg_buf), "%.2f", stats_place_avg_);
        summary << " · <b>Места 1–4:</b> " << stats_place_counts_[1] << "/"
                << stats_place_counts_[2] << "/" << stats_place_counts_[3]
                << "/" << stats_place_counts_[4] << " (ср. " << avg_buf
                << ")";
    }
    summary << " · <b>Все игроки:</b> " << stats_seats_covered_ << "/"
            << stats_games_total_ << " · <b>Время:</b> " << time_known << "/"
            << stats_games_total_;
    gtk_label_set_markup(GTK_LABEL(stats_summary_), summary.str().c_str());
    if (stats_backfill_button_ && !batch_proc_) {
        if (stats_seats_covered_ < stats_games_total_) {
            std::string lbl = "Дооценить игроков (" +
                              std::to_string(stats_games_total_ -
                                             stats_seats_covered_) +
                              ")";
            gtk_button_set_label(GTK_BUTTON(stats_backfill_button_),
                                 lbl.c_str());
            gtk_widget_set_sensitive(stats_backfill_button_, TRUE);
        } else {
            gtk_button_set_label(GTK_BUTTON(stats_backfill_button_),
                                 "Все игроки оценены");
            gtk_widget_set_sensitive(stats_backfill_button_, FALSE);
        }
    }

    gtk_list_store_clear(stats_store_);
    for (const auto &g : j["games"]) {
        GtkTreeIter it;
        gtk_list_store_append(stats_store_, &it);
        auto sm = g["summary"];
        std::string rating = std::to_string((int)sm.value("rating", 0.0));
        std::string match = std::to_string((int)sm.value("match_pct", 0.0));
        std::string errors = std::to_string((int)sm.value("disagree", 0));
        std::string ev = std::to_string(sm.value("ev_loss_total", 0.0));
        std::string raw_rule = g.value("rule", "");
        std::string rule = localize_rule(raw_rule);
        std::string place = "—";
        if (g.contains("place") && g["place"].is_number_integer())
            place = std::to_string(g["place"].get<int>());
        std::string luck = "—";
        if (g.contains("luck") && g["luck"].is_number()) {
            char lb[32];
            std::snprintf(lb, sizeof(lb), "%+.2f", g["luck"].get<double>());
            luck = lb;
        }
        std::string delta = "—";
        if (g.contains("rating_delta") && g["rating_delta"].is_number()) {
            char db[32];
            std::snprintf(db, sizeof(db), "%+.1f",
                          g["rating_delta"].get<double>());
            delta = db;
        }
        std::string tooltip = "Двойной клик — открыть анализ\n" + raw_rule;
        if (g.contains("expected_place") && g["expected_place"].is_number()) {
            char eb[96];
            std::snprintf(eb, sizeof(eb), "\nОжидаемое место: %.2f",
                          g["expected_place"].get<double>());
            tooltip += eb;
            if (g.contains("luck") && g["luck"].is_number()) {
                std::snprintf(eb, sizeof(eb), " (удача %+.2f)",
                              g["luck"].get<double>());
                tooltip += eb;
            }
        }
        if (g.contains("place_probs") && g["place_probs"].is_array() &&
            !g["place_probs"].empty()) {
            tooltip += "\nШансы мест:";
            const auto &pp = g["place_probs"];
            for (size_t i = 0; i < pp.size(); i++) {
                if (!pp[i].is_number()) continue;
                char pb[32];
                std::snprintf(pb, sizeof(pb), " %d-е %.0f%%", (int)i + 1,
                              pp[i].get<double>() * 100.0);
                tooltip += pb;
            }
        }
        if (g.contains("actual_place_prob") &&
            g["actual_place_prob"].is_number()) {
            char ab[64];
            std::snprintf(ab, sizeof(ab),
                          "\nВероятность фактического места: %.0f%%",
                          g["actual_place_prob"].get<double>() * 100.0);
            tooltip += ab;
        }
        if (g.contains("opp_rating_avg") && g["opp_rating_avg"].is_number()) {
            char ob[64];
            std::snprintf(ob, sizeof(ob), "\nСредний рейтинг соперников: %.1f",
                          g["opp_rating_avg"].get<double>());
            tooltip += ob;
        }
        if (g.contains("played_local") && g["played_local"].is_string()) {
            tooltip += "\nМестное время: " + g["played_local"].get<std::string>();
        } else if (g.contains("hour_local") &&
                   g["hour_local"].is_number_integer()) {
            char hb[48];
            std::snprintf(hb, sizeof(hb), "\nМестное время: %02d:00",
                          g["hour_local"].get<int>());
            tooltip += hb;
        }
        if (g.contains("seats") && g["seats"].is_array() &&
            !g["seats"].empty()) {
            tooltip += "\nРейтинги игроков:";
            for (const auto &st : g["seats"]) {
                char sb[128];
                std::string nm = st.value("name", "—");
                if (nm.empty()) nm = "—";
                if (st.contains("rating") && st["rating"].is_number()) {
                    std::snprintf(sb, sizeof(sb), "\n  %s — %.1f",
                                  nm.c_str(), st["rating"].get<double>());
                    tooltip += sb;
                    if (st.contains("place") &&
                        st["place"].is_number_integer()) {
                        std::snprintf(sb, sizeof(sb), " (%d-е)",
                                      st["place"].get<int>());
                        tooltip += sb;
                    }
                }
            }
        }
        std::string date_shown = g.value("played_local", "");
        if (date_shown.empty()) date_shown = g.value("played_at", "");
        gtk_list_store_set(stats_store_, &it, 0,
                           date_shown.c_str(), 1,
                           rule.c_str(), 2, rating.c_str(), 3,
                           match.c_str(), 4, errors.c_str(), 5, ev.c_str(), 6,
                           tooltip.c_str(), 7,
                           g.value("cache_key", "").c_str(), 8,
                           place.c_str(), 9, luck.c_str(), 10, delta.c_str(),
                           -1);
    }
    for (auto &v : stats_chart_bars_) v.clear();
    auto pct_of = [](int entries, int agree) {
        return entries > 0 ? 100.0 * (double)agree / (double)entries : 0.0;
    };

    auto &ky = stats_chart_bars_[STATS_SCOPE_KYOKU];
    ky.resize(16);
    for (int i = 0; i < 16; i++) ky[i].label = kyoku_name(i);
    for (const auto &k : j["by_kyoku"]) {
        int idx = k.value("kyoku", -1);
        if (idx < 0 || idx >= 16) continue;
        int entries = k.value("entries", 0);
        int agree = k.value("agree", 0);
        ky[idx].entries = entries;
        ky[idx].match_pct = pct_of(entries, agree);
        ky[idx].ev_loss = k.value("ev_loss", 0.0);
        ky[idx].has = entries > 0;
    }

    std::vector<const nlohmann::json *> game_ptrs;
    for (const auto &g : j["games"]) game_ptrs.push_back(&g);
    std::stable_sort(game_ptrs.begin(), game_ptrs.end(),
                     [](const nlohmann::json *a, const nlohmann::json *b) {
                         return a->value("played_at", "") <
                                b->value("played_at", "");
                     });
    auto &gb = stats_chart_bars_[STATS_SCOPE_GAMES];
    for (const auto *gp : game_ptrs) {
        const auto &g = *gp;
        StatsChartBar b;
        std::string d = g.value("played_at", "");
        b.label = d.size() >= 10 ? d.substr(8, 2) + "." + d.substr(5, 2) : d;
        auto sm = g["summary"];
        b.entries = sm.value("total", 0);
        b.match_pct = sm.value("match_pct", 0.0);
        b.rating = sm.value("rating", 0.0);
        b.ev_loss = sm.value("ev_loss_total", 0.0);
        b.has = true;
        gb.push_back(std::move(b));
    }

    auto &jb = stats_chart_bars_[STATS_SCOPE_JUNME];
    for (const char *lbl : {"1-6", "7-12", "13+"}) {
        StatsChartBar b;
        b.label = lbl;
        jb.push_back(b);
    }
    for (const auto &k : j["by_junme"]) {
        int junme = k.value("junme", 0);
        int bi = junme <= 6 ? 0 : (junme <= 12 ? 1 : 2);
        int entries = k.value("entries", 0);
        int agree = k.value("agree", 0);
        jb[bi].entries += entries;
        jb[bi].match_pct += agree;
        jb[bi].ev_loss += k.value("ev_loss", 0.0);
        jb[bi].has = true;
    }
    for (auto &b : jb)
        b.match_pct = pct_of(b.entries, (int)std::lround(b.match_pct));

    static const std::pair<const char *, const char *> move_names[] = {
        {"dahai", "Сброс"},   {"none", "Пропуск"}, {"chi", "Чи"},
        {"pon", "Пон"},       {"reach", "Риичи"},  {"ankan", "Анкан"},
        {"daiminkan", "Дайминкан"}, {"kakan", "Какан"}, {"hora", "Победа"}};
    auto &mb = stats_chart_bars_[STATS_SCOPE_MOVETYPE];
    for (const auto &mn : move_names) {
        for (const auto &m : j["by_moves"]) {
            if (m.value("move_type", "") != mn.first) continue;
            int entries = m.value("entries", 0);
            if (entries <= 0) break;
            StatsChartBar b;
            b.label = mn.second;
            b.entries = entries;
            b.match_pct = pct_of(entries, m.value("agree", 0));
            b.ev_loss = m.value("ev_loss", 0.0);
            b.has = true;
            mb.push_back(std::move(b));
            break;
        }
    }

    static const char *seat_names[4] = {"Восток", "Юг", "Запад", "Север"};
    auto &sb = stats_chart_bars_[STATS_SCOPE_SEAT];
    for (int i = 0; i < 4; i++) {
        StatsChartBar b;
        b.label = seat_names[i];
        for (const auto &m : j["by_seat"]) {
            if (m.value("seat", -1) != i) continue;
            int entries = m.value("entries", 0);
            b.entries = entries;
            b.match_pct = pct_of(entries, m.value("agree", 0));
            b.ev_loss = m.value("ev_loss", 0.0);
            b.has = entries > 0;
            break;
        }
        sb.push_back(std::move(b));
    }

    auto &rb = stats_chart_bars_[STATS_SCOPE_ROOM];
    for (const auto &r : j["by_rule"]) {
        int entries = r.value("entries", 0);
        if (entries <= 0) continue;
        StatsChartBar b;
        std::string raw_rule = r.value("rule", "");
        b.label = raw_rule.empty() ? "—" : localize_rule(raw_rule);
        b.entries = entries;
        b.match_pct = pct_of(entries, r.value("agree", 0));
        b.ev_loss = r.value("ev_loss", 0.0);
        b.has = true;
        rb.push_back(std::move(b));
    }

    for (auto &v : stats_time_bars_) v.clear();
    static const char *daypart_labels[4] = {"Утро", "День", "Вечер", "Ночь"};
    static const char *daypart_keys[4] = {"morning", "day", "evening",
                                          "night"};
    stats_time_bars_[0].resize(4);
    for (int i = 0; i < 4; i++) stats_time_bars_[0][i].label = daypart_labels[i];
    if (j.contains("by_daypart") && j["by_daypart"].is_array()) {
        for (const auto &d : j["by_daypart"]) {
            std::string key = d.value("daypart", "");
            for (int i = 0; i < 4; i++) {
                if (key != daypart_keys[i]) continue;
                auto &b = stats_time_bars_[0][i];
                b.entries = d.value("games", 0);
                b.rating = d.value("rating_avg", 0.0);
                b.match_pct = d.value("match_pct", 0.0);
                b.ev_loss = d.value("ev_loss_avg", 0.0);
                b.error_pct = d.value("error_pct", 0.0);
                b.place_avg = d.value("place_avg", 0.0);
                b.has = b.entries > 0;
                break;
            }
        }
    }
    stats_time_bars_[1].resize(24);
    for (int h = 0; h < 24; h++)
        stats_time_bars_[1][h].label = std::to_string(h);
    if (j.contains("by_hour") && j["by_hour"].is_array()) {
        for (const auto &d : j["by_hour"]) {
            int h = d.value("hour", -1);
            if (h < 0 || h >= 24) continue;
            auto &b = stats_time_bars_[1][h];
            b.entries = d.value("games", 0);
            b.rating = d.value("rating_avg", 0.0);
            b.match_pct = d.value("match_pct", 0.0);
            b.ev_loss = d.value("ev_loss_avg", 0.0);
            b.error_pct = d.value("error_pct", 0.0);
            b.place_avg = d.value("place_avg", 0.0);
            b.has = b.entries > 0;
        }
    }

    stats_luck_bins_.clear();
    if (j.contains("luck_histogram") && j["luck_histogram"].is_array()) {
        for (const auto &b : j["luck_histogram"]) {
            StatsLuckBin bin;
            bin.label = b.value("label", "");
            bin.games = b.value("games", 0);
            bin.percent = b.value("percent", 0.0);
            stats_luck_bins_.push_back(std::move(bin));
        }
    }

    sync_stats_chart_controls();
    if (stats_chart_) gtk_widget_queue_draw(stats_chart_);
    if (stats_time_chart_) gtk_widget_queue_draw(stats_time_chart_);
    if (stats_luck_chart_) gtk_widget_queue_draw(stats_luck_chart_);
}

void App::sync_stats_chart_controls() {
    stats_syncing_charts_ = true;
    for (int i = 0; i < STATS_SCOPE_COUNT; i++) {
        GtkWidget *b = stats_scope_toggles_[i];
        if (b)
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(b),
                                         stats_scope_ == i);
    }
    for (int i = 0; i < STATS_METRIC_COUNT; i++) {
        GtkWidget *b = stats_metric_toggles_[i];
        if (!b) continue;
        bool available =
            !(i == STATS_METRIC_RATING && stats_scope_ != STATS_SCOPE_GAMES);
        gtk_widget_set_sensitive(b, available);
        gtk_toggle_button_set_active(
            GTK_TOGGLE_BUTTON(b),
            available && stats_metric_active_[stats_scope_][i]);
    }
    stats_syncing_charts_ = false;
}

void App::on_stats_metric_toggled(GtkToggleButton *button, gpointer user_data) {
    App *self = static_cast<App *>(
        g_object_get_data(G_OBJECT(button), "mr-app"));
    if (!self || self->stats_syncing_charts_) return;
    int metric = GPOINTER_TO_INT(user_data);
    if (metric < 0 || metric >= STATS_METRIC_COUNT) return;
    self->stats_metric_active_[self->stats_scope_][metric] =
        gtk_toggle_button_get_active(button);
    if (self->stats_chart_) gtk_widget_queue_draw(self->stats_chart_);
}

void App::on_stats_scope_toggled(GtkToggleButton *button, gpointer user_data) {
    App *self = static_cast<App *>(
        g_object_get_data(G_OBJECT(button), "mr-app"));
    if (!self || self->stats_syncing_charts_) return;
    int scope = GPOINTER_TO_INT(user_data);
    if (scope < 0 || scope >= STATS_SCOPE_COUNT) return;
    if (!gtk_toggle_button_get_active(button)) {
        // Keep one scope selected: restore the active one.
        self->sync_stats_chart_controls();
        return;
    }
    self->stats_scope_ = scope;
    self->sync_stats_chart_controls();
    if (self->stats_chart_) gtk_widget_queue_draw(self->stats_chart_);
}

void App::on_stats_time_metric(GtkComboBox *combo, gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    if (!self) return;
    self->stats_time_metric_ = std::clamp(gtk_combo_box_get_active(combo), 0, 4);
    if (self->stats_time_chart_)
        gtk_widget_queue_draw(self->stats_time_chart_);
}

void App::on_stats_time_mode(GtkToggleButton *button, gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    if (!self) return;
    if (gtk_toggle_button_get_active(button)) {
        self->stats_time_mode_ = (button == GTK_TOGGLE_BUTTON(self->stats_time_mode24_))
                                     ? 1
                                     : 0;
    }
    if (self->stats_time_mode4_ && self->stats_time_mode24_) {
        bool m4 = self->stats_time_mode_ == 0;
        if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(self->stats_time_mode4_)) != m4)
            gtk_toggle_button_set_active(
                GTK_TOGGLE_BUTTON(self->stats_time_mode4_), m4);
        if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(self->stats_time_mode24_)) == m4)
            gtk_toggle_button_set_active(
                GTK_TOGGLE_BUTTON(self->stats_time_mode24_), !m4);
    }
    if (self->stats_time_chart_)
        gtk_widget_queue_draw(self->stats_time_chart_);
}

gboolean App::on_stats_time_draw(GtkWidget *widget, cairo_t *cr,
                                 gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    if (!self) return FALSE;
    GtkAllocation alloc;
    gtk_widget_get_allocation(widget, &alloc);
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_paint(cr);
    const auto &bars = self->stats_time_bars_[self->stats_time_mode_];
    const int n = (int)bars.size();
    const int metric = self->stats_time_metric_;
    const double left = 46, top = 26, bottom = self->stats_time_mode_ == 0 ? 36 : 26;
    const double right = 12;
    double plot_w = alloc.width - left - right;
    double plot_h = alloc.height - top - bottom;
    if (plot_w < 20 || plot_h < 20 || n <= 0) return FALSE;

    auto bar_value = [&](const StatsChartBar &b) -> double {
        switch (metric) {
            case 0: return b.rating;
            case 1: return b.error_pct;
            case 2: return b.ev_loss;
            case 3: return b.place_avg;
            default: return b.match_pct;
        }
    };
    double maxv = 0.0;
    int total_games = 0;
    for (const auto &b : bars) {
        if (!b.has) continue;
        total_games += b.entries;
        maxv = std::max(maxv, bar_value(b));
    }
    double top_value = 100.0;
    if (metric == 3) {
        top_value = 4.0;
    } else if (metric == 1 || metric == 2) {
        if (maxv <= 0.0) {
            top_value = 1.0;
        } else {
            double raw = maxv / 5.0;
            double mag = std::pow(10.0, std::floor(std::log10(raw)));
            double norm = raw / mag;
            static const double nices[] = {1.0, 1.5, 2.0, 2.5, 3.0,
                                           4.0, 5.0, 6.0, 8.0, 10.0};
            double nice = 10.0;
            for (double c : nices) {
                if (norm <= c + 1e-9) {
                    nice = c;
                    break;
                }
            }
            top_value = nice * mag * 5.0;
        }
    }
    static const char *metric_titles[] = {"Рейтинг", "Ошибки", "EV loss",
                                          "Среднее место", "Match%"};
    cairo_select_font_face(cr, "sans", CAIRO_FONT_SLANT_NORMAL,
                           CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, 10.0);
    cairo_set_source_rgb(cr, 0.35, 0.35, 0.35);
    std::string title = std::string("Время суток (местное) · ") +
                        metric_titles[std::clamp(metric, 0, 4)];
    if (total_games <= 0) {
        cairo_set_font_size(cr, 12.0);
        cairo_set_source_rgb(cr, 0.45, 0.45, 0.45);
        cairo_move_to(cr, left + 20, top + plot_h / 2.0);
        cairo_show_text(cr, "Нет данных о времени суток");
        return FALSE;
    }
    cairo_move_to(cr, left, 15.0);
    cairo_show_text(cr, title.c_str());

    for (int i = 0; i <= 4; i++) {
        double y = top + plot_h * (1.0 - i / 4.0);
        cairo_set_source_rgb(cr, i == 0 ? 0.45 : 0.82, i == 0 ? 0.45 : 0.82,
                             i == 0 ? 0.45 : 0.82);
        cairo_move_to(cr, left, y);
        cairo_line_to(cr, alloc.width - right, y);
        cairo_stroke(cr);
        char lbl[32];
        double value = top_value * i / 4.0;
        double step = top_value / 4.0;
        if (metric == 3)
            std::snprintf(lbl, sizeof(lbl), "%.1f", value);
        else if (metric == 0 || metric == 4)
            std::snprintf(lbl, sizeof(lbl), "%.0f", value);
        else if (step < 1.0)
            std::snprintf(lbl, sizeof(lbl), "%.2f", value);
        else
            std::snprintf(lbl, sizeof(lbl), "%.1f", value);
        cairo_set_source_rgb(cr, 0.35, 0.35, 0.35);
        cairo_text_extents_t ext;
        cairo_text_extents(cr, lbl, &ext);
        cairo_move_to(cr, left - 6 - ext.width, y + 3.0);
        cairo_show_text(cr, lbl);
    }

    double r = 0.16, g = 0.55, bcol = 0.36;
    if (metric == 1) {
        r = 0.78; g = 0.27; bcol = 0.22;
    } else if (metric == 2) {
        r = 0.84; g = 0.49; bcol = 0.17;
    } else if (metric == 3) {
        r = 0.22; g = 0.42; bcol = 0.68;
    } else if (metric == 4) {
        r = 0.13; g = 0.45; bcol = 0.75;
    }
    double w = plot_w / (double)n;
    double pad = std::min(3.0, w * 0.16);
    for (int i = 0; i < n; i++) {
        const auto &bar = bars[i];
        if (!bar.has) continue;
        double value = bar_value(bar);
        double frac = std::clamp(value / top_value, 0.0, 1.0);
        double bh = plot_h * frac;
        double x = left + i * w + pad;
        double bw = std::max(1.0, w - 2.0 * pad);
        cairo_set_source_rgb(cr, r, g, bcol);
        cairo_rectangle(cr, x, top + plot_h - bh, bw, bh);
        cairo_fill(cr);
        if (self->stats_time_mode_ == 0) {
            char val[32];
            if (metric == 1 || metric == 4)
                std::snprintf(val, sizeof(val), "%.1f%%", value);
            else if (metric == 2 || metric == 3)
                std::snprintf(val, sizeof(val), "%.2f", value);
            else
                std::snprintf(val, sizeof(val), "%.1f", value);
            cairo_text_extents_t ext;
            cairo_set_source_rgb(cr, 0.20, 0.20, 0.20);
            cairo_set_font_size(cr, 9.0);
            cairo_text_extents(cr, val, &ext);
            double tx = left + i * w + w / 2.0 - ext.width / 2.0;
            double ty = std::max(top + 9.0, top + plot_h - bh - 4.0);
            cairo_move_to(cr, tx, ty);
            cairo_show_text(cr, val);
        }
    }

    cairo_set_source_rgb(cr, 0.25, 0.25, 0.25);
    cairo_set_font_size(cr, 9.0);
    if (self->stats_time_mode_ == 0) {
        for (int i = 0; i < n; i++) {
            const auto &bar = bars[i];
            cairo_text_extents_t ext;
            cairo_text_extents(cr, bar.label.c_str(), &ext);
            double cx = left + i * w + w / 2.0;
            cairo_move_to(cr, cx - ext.width / 2.0, alloc.height - 20.0);
            cairo_show_text(cr, bar.label.c_str());
            char cnt[32];
            std::snprintf(cnt, sizeof(cnt), "%d игр", bar.entries);
            cairo_set_source_rgb(cr, 0.48, 0.48, 0.48);
            cairo_text_extents(cr, cnt, &ext);
            cairo_move_to(cr, cx - ext.width / 2.0, alloc.height - 7.0);
            cairo_show_text(cr, cnt);
            cairo_set_source_rgb(cr, 0.25, 0.25, 0.25);
        }
    } else {
        for (int i = 0; i < n; i++) {
            if (i % 3 != 0) continue;
            std::string lbl = std::to_string(i);
            cairo_text_extents_t ext;
            cairo_text_extents(cr, lbl.c_str(), &ext);
            double cx = left + i * w + w / 2.0;
            cairo_move_to(cr, cx - ext.width / 2.0, alloc.height - 9.0);
            cairo_show_text(cr, lbl.c_str());
        }
    }
    return FALSE;
}

gboolean App::on_stats_luck_draw(GtkWidget *widget, cairo_t *cr,
                                 gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    if (!self) return FALSE;
    GtkAllocation alloc;
    gtk_widget_get_allocation(widget, &alloc);
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_paint(cr);
    const double left = 34, top = 38, bottom = 40, right = 10;
    double plot_w = alloc.width - left - right;
    double plot_h = alloc.height - top - bottom;
    if (plot_w < 40 || plot_h < 30) return FALSE;
    const auto &bins = self->stats_luck_bins_;
    int total = 0, maxc = 0;
    for (const auto &b : bins) {
        total += b.games;
        maxc = std::max(maxc, b.games);
    }
    cairo_select_font_face(cr, "sans", CAIRO_FONT_SLANT_NORMAL,
                           CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, 10.0);
    cairo_set_source_rgb(cr, 0.30, 0.30, 0.30);
    cairo_move_to(cr, 4.0, 15.0);
    cairo_show_text(cr, "Удача за игру (ожид. − факт.)");
    cairo_select_font_face(cr, "sans", CAIRO_FONT_SLANT_NORMAL,
                           CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, 9.0);
    cairo_set_source_rgb(cr, 0.45, 0.45, 0.45);
    char cap[96];
    std::snprintf(cap, sizeof(cap), "ср. %+.2f · учтено игр: %d",
                  self->stats_luck_avg_, total);
    cairo_move_to(cr, 4.0, 28.0);
    cairo_show_text(cr, cap);
    if (bins.empty() || total <= 0) {
        cairo_set_font_size(cr, 11.0);
        cairo_set_source_rgb(cr, 0.45, 0.45, 0.45);
        cairo_move_to(cr, left + 12.0, top + plot_h / 2.0);
        cairo_show_text(cr, "Нет оценок всех игроков");
        return FALSE;
    }
    int top_count = std::max(4, ((maxc + 3) / 4) * 4);
    for (int i = 0; i <= 4; i++) {
        double y = top + plot_h * (1.0 - i / 4.0);
        cairo_set_source_rgb(cr, i == 0 ? 0.45 : 0.82, i == 0 ? 0.45 : 0.82,
                             i == 0 ? 0.45 : 0.82);
        cairo_move_to(cr, left, y);
        cairo_line_to(cr, alloc.width - right, y);
        cairo_stroke(cr);
        char lbl[16];
        std::snprintf(lbl, sizeof(lbl), "%d", top_count * i / 4);
        cairo_text_extents_t ext;
        cairo_set_source_rgb(cr, 0.35, 0.35, 0.35);
        cairo_set_font_size(cr, 8.5);
        cairo_text_extents(cr, lbl, &ext);
        cairo_move_to(cr, left - 5.0 - ext.width, y + 3.0);
        cairo_show_text(cr, lbl);
    }
    static const double colors[5][3] = {
        {0.78, 0.27, 0.22}, {0.84, 0.49, 0.17}, {0.55, 0.53, 0.48},
        {0.22, 0.58, 0.36}, {0.13, 0.45, 0.25}};
    int n = (int)bins.size();
    double w = plot_w / (double)n;
    double pad = std::min(3.0, w * 0.14);
    for (int i = 0; i < n; i++) {
        const auto &bin = bins[i];
        double frac = std::clamp((double)bin.games / (double)top_count, 0.0,
                                 1.0);
        double bh = plot_h * frac;
        double x = left + i * w + pad;
        double bw = std::max(1.0, w - 2.0 * pad);
        const double *c = colors[std::min(i, 4)];
        cairo_set_source_rgb(cr, c[0], c[1], c[2]);
        cairo_rectangle(cr, x, top + plot_h - bh, bw, bh);
        cairo_fill(cr);
        char val[24];
        std::snprintf(val, sizeof(val), "%d", bin.games);
        cairo_text_extents_t ext;
        cairo_set_source_rgb(cr, 0.20, 0.20, 0.20);
        cairo_set_font_size(cr, 8.5);
        cairo_text_extents(cr, val, &ext);
        double cx = left + i * w + w / 2.0;
        double ty = std::max(top + 8.0, top + plot_h - bh - 3.0);
        cairo_move_to(cr, cx - ext.width / 2.0, ty);
        cairo_show_text(cr, val);
        cairo_set_source_rgb(cr, 0.25, 0.25, 0.25);
        cairo_set_font_size(cr, 7.8);
        cairo_text_extents(cr, bin.label.c_str(), &ext);
        cairo_save(cr);
        cairo_rectangle(cr, left + i * w, alloc.height - bottom + 2.0, w, 18.0);
        cairo_clip(cr);
        cairo_move_to(cr, cx - ext.width / 2.0, alloc.height - 20.0);
        cairo_show_text(cr, bin.label.c_str());
        cairo_restore(cr);
        char pct[24];
        std::snprintf(pct, sizeof(pct), "%.0f%%", bin.percent);
        cairo_set_source_rgb(cr, 0.48, 0.48, 0.48);
        cairo_set_font_size(cr, 7.8);
        cairo_text_extents(cr, pct, &ext);
        cairo_move_to(cr, cx - ext.width / 2.0, alloc.height - 7.0);
        cairo_show_text(cr, pct);
    }
    return FALSE;
}

void App::on_stats_backfill(GtkButton *, gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    if (self) self->start_seats_backfill();
}

void App::start_seats_backfill() {
    if (batch_proc_ || majsoul_proc_) {
        show_error("Дождитесь завершения текущего разбора или скачивания.");
        return;
    }
    std::string cli = default_mr_batch();
    if (!exists(cli)) {
        show_error("Не найден mr-batch.exe. Соберите tools/mr-batch.");
        return;
    }
    std::vector<std::string> args = {cli, "seats", "--missing", "--json",
                                     "--jobs", std::to_string(effective_jobs())};
    if (threads_spin_) {
        args.push_back("--threads");
        args.push_back(std::to_string(gtk_spin_button_get_value_as_int(
            GTK_SPIN_BUTTON(threads_spin_))));
    }
    std::vector<const char *> argv;
    for (const auto &a : args) argv.push_back(a.c_str());
    argv.push_back(nullptr);
    GError *err = nullptr;
    GSubprocessLauncher *launcher =
        g_subprocess_launcher_new((GSubprocessFlags)(
            G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE));
    batch_proc_ = g_subprocess_launcher_spawnv(launcher, argv.data(), &err);
    g_object_unref(launcher);
    if (!batch_proc_) {
        std::string msg = err ? err->message : "не удалось запустить mr-batch";
        if (err) g_error_free(err);
        show_error(msg);
        return;
    }
    {
        const char *ident = g_subprocess_get_identifier(batch_proc_);
        int pid = ident ? std::atoi(ident) : 0;
        if (pid > 0) attach_batch_job(pid);
    }
    batch_seats_mode_ = true;
    batch_total_ = 0;
    batch_processed_ = 0;
    batch_active_ = 0;
    if (stats_backfill_button_)
        gtk_widget_set_sensitive(stats_backfill_button_, FALSE);
    if (batch_label_)
        gtk_label_set_text(GTK_LABEL(batch_label_), "Дооценка игроков…");
    gtk_widget_set_sensitive(batch_stop_button_, TRUE);
    GInputStream *pipe = g_subprocess_get_stdout_pipe(batch_proc_);
    batch_stream_ = g_data_input_stream_new(pipe);
    g_data_input_stream_set_newline_type(batch_stream_,
                                         G_DATA_STREAM_NEWLINE_TYPE_ANY);
    g_data_input_stream_read_line_async(batch_stream_, G_PRIORITY_DEFAULT,
                                        nullptr, on_batch_stdout, this);
    g_subprocess_wait_async(batch_proc_, nullptr, on_batch_wait, this);
}

static void overview_round_rect(cairo_t *cr, double x, double y, double w,
                                double h, double r) {
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2.0, 0.0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0.0, G_PI / 2.0);
    cairo_arc(cr, x + r, y + h - r, r, G_PI / 2.0, G_PI);
    cairo_arc(cr, x + r, y + r, r, G_PI, 3.0 * G_PI / 2.0);
    cairo_close_path(cr);
}

static void overview_text_centered(cairo_t *cr, const std::string &text,
                                   double cx, double baseline) {
    cairo_text_extents_t ext;
    cairo_text_extents(cr, text.c_str(), &ext);
    cairo_move_to(cr, cx - ext.width / 2.0 - ext.x_bearing, baseline);
    cairo_show_text(cr, text.c_str());
}

gboolean App::on_overview_donut_draw(GtkWidget *widget, cairo_t *cr,
                                     gpointer user_data) {
    App *self =
        static_cast<App *>(g_object_get_data(G_OBJECT(widget), "mr-app"));
    if (!self) return FALSE;
    int idx = GPOINTER_TO_INT(user_data);
    if (idx < 0 || idx >= (int)self->overview_donuts_.size()) return FALSE;
    const OverviewDonut &d = self->overview_donuts_[idx];
    GtkAllocation alloc;
    gtk_widget_get_allocation(widget, &alloc);
    double w = alloc.width, h = alloc.height;
    if (w < 60 || h < 60) return FALSE;

    overview_round_rect(cr, 0.5, 0.5, w - 1.0, h - 1.0, 10.0);
    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    cairo_fill_preserve(cr);
    cairo_set_source_rgb(cr, 0.87, 0.86, 0.82);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    cairo_select_font_face(cr, "sans", CAIRO_FONT_SLANT_NORMAL,
                           CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, 13.0);
    cairo_set_source_rgb(cr, 0.18, 0.16, 0.13);
    cairo_move_to(cr, 16.0, 25.0);
    cairo_show_text(cr, d.title.c_str());

    const double content_top = 40.0, content_bottom = h - 14.0;
    const double cy = (content_top + content_bottom) / 2.0;
    const double R =
        std::min(58.0, (content_bottom - content_top) / 2.0 - 4.0);
    const double r = R * 0.64;
    const double legend_w =
        std::clamp(w - 2.0 * R - 18.0 - 32.0, 120.0, 190.0);
    const double group_w = 2.0 * R + 18.0 + legend_w;
    const double group_left = std::max(16.0, (w - group_w) / 2.0);
    const double cx = group_left + R;
    int total = 0, nz = 0;
    for (const auto &s : d.segments) {
        total += s.count;
        if (s.count > 0) nz++;
    }

    if (total <= 0) {
        cairo_set_source_rgb(cr, 0.90, 0.89, 0.86);
        cairo_set_line_width(cr, R - r);
        cairo_arc(cr, cx, cy, (R + r) / 2.0, 0.0, 2.0 * G_PI);
        cairo_stroke(cr);
        cairo_select_font_face(cr, "sans", CAIRO_FONT_SLANT_NORMAL,
                               CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, 19.0);
        cairo_set_source_rgb(cr, 0.55, 0.53, 0.48);
        overview_text_centered(cr, "—", cx, cy + 2.0);
        cairo_select_font_face(cr, "sans", CAIRO_FONT_SLANT_NORMAL,
                               CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, 9.0);
        overview_text_centered(cr, "нет данных", cx, cy + 19.0);
    } else {
        double angle = -G_PI / 2.0;
        double gap = nz > 1 ? 0.022 : 0.0;
        for (const auto &s : d.segments) {
            if (s.count <= 0) continue;
            double span = 2.0 * G_PI * (double)s.count / (double)total;
            double a0 = angle + gap / 2.0;
            double a1 = angle + span - gap / 2.0;
            if (a1 > a0) {
                cairo_new_sub_path(cr);
                cairo_arc(cr, cx, cy, R, a0, a1);
                cairo_arc_negative(cr, cx, cy, r, a1, a0);
                cairo_close_path(cr);
                cairo_set_source_rgb(cr, s.r, s.g, s.b);
                cairo_fill(cr);
            }
            angle += span;
        }
        cairo_select_font_face(cr, "sans", CAIRO_FONT_SLANT_NORMAL,
                               CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, 20.0);
        cairo_set_source_rgb(cr, 0.18, 0.16, 0.13);
        cairo_text_extents_t ext;
        cairo_text_extents(cr, d.center_value.c_str(), &ext);
        double vy = cy - ext.height / 2.0 - ext.y_bearing - 5.0;
        overview_text_centered(cr, d.center_value, cx, vy);
        cairo_select_font_face(cr, "sans", CAIRO_FONT_SLANT_NORMAL,
                               CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, 9.0);
        cairo_set_source_rgb(cr, 0.45, 0.43, 0.39);
        overview_text_centered(cr, d.center_label, cx, cy + 19.0);
    }

    const double lx = cx + R + 18.0;
    const double legend_right = lx + legend_w;
    const double row_h = 21.0;
    double first_baseline = cy - nz * row_h / 2.0 + 15.0;
    for (int i = 0, row = 0; i < (int)d.segments.size(); i++) {
        const auto &s = d.segments[i];
        if (s.count <= 0) continue;
        double baseline = first_baseline + row * row_h;
        overview_round_rect(cr, lx, baseline - 9.5, 10.0, 10.0, 2.5);
        cairo_set_source_rgb(cr, s.r, s.g, s.b);
        cairo_fill(cr);

        char stats[64];
        std::snprintf(stats, sizeof(stats), "%d · %.1f%%", s.count,
                      100.0 * (double)s.count / (double)total);
        cairo_select_font_face(cr, "sans", CAIRO_FONT_SLANT_NORMAL,
                               CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, 10.0);
        cairo_text_extents_t sext;
        cairo_text_extents(cr, stats, &sext);
        double sx = legend_right - sext.width;
        cairo_set_source_rgb(cr, 0.45, 0.43, 0.39);
        cairo_move_to(cr, sx, baseline);
        cairo_show_text(cr, stats);

        cairo_save(cr);
        double label_x = lx + 16.0;
        double label_w = std::max(0.0, sx - 8.0 - label_x);
        cairo_rectangle(cr, label_x, baseline - 12.0, label_w, 16.0);
        cairo_clip(cr);
        cairo_select_font_face(cr, "sans", CAIRO_FONT_SLANT_NORMAL,
                               CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, 11.0);
        cairo_set_source_rgb(cr, 0.20, 0.18, 0.15);
        cairo_move_to(cr, label_x, baseline);
        cairo_show_text(cr, s.label.c_str());
        cairo_restore(cr);
        row++;
    }

    cairo_save(cr);
    cairo_rectangle(cr, 16.0, h - 25.0, w - 32.0, 16.0);
    cairo_clip(cr);
    cairo_select_font_face(cr, "sans", CAIRO_FONT_SLANT_NORMAL,
                           CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, 9.5);
    cairo_set_source_rgb(cr, 0.45, 0.43, 0.39);
    cairo_move_to(cr, 16.0, h - 12.0);
    cairo_show_text(cr, d.caption.c_str());
    cairo_restore(cr);
    return FALSE;
}

gboolean App::on_stats_draw(GtkWidget *widget, cairo_t *cr, gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    GtkAllocation alloc;
    gtk_widget_get_allocation(widget, &alloc);
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_paint(cr);

    const bool by_games = self->stats_scope_ == STATS_SCOPE_GAMES;
    const bool category = self->stats_scope_ >= STATS_SCOPE_JUNME;
    const bool show_match =
        self->stats_metric_active_[self->stats_scope_][STATS_METRIC_MATCH];
    const bool show_rating =
        by_games &&
        self->stats_metric_active_[self->stats_scope_][STATS_METRIC_RATING];
    const bool show_ev =
        self->stats_metric_active_[self->stats_scope_][STATS_METRIC_EVLOSS];
    const bool show_pct = show_match || show_rating;
    const double left = 56, top = 32, bottom = category ? 40 : 28;
    const bool dual_axis = show_pct && show_ev;
    const double right = dual_axis ? 54 : 14;
    double plot_w = alloc.width - left - right;
    double plot_h = alloc.height - top - bottom;
    if (plot_w < 20 || plot_h < 20) return FALSE;

    cairo_select_font_face(cr, "sans", CAIRO_FONT_SLANT_NORMAL,
                           CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, 10);
    if (!show_match && !show_rating && !show_ev) {
        cairo_set_font_size(cr, 13);
        cairo_set_source_rgb(cr, 0.45, 0.45, 0.45);
        cairo_move_to(cr, left + plot_w / 2.0 - 68, top + plot_h / 2.0);
        cairo_show_text(cr, "Выберите показатель");
        return FALSE;
    }

    const auto &bars = self->stats_chart_bars_[self->stats_scope_];
    int n = (int)bars.size();
    double top_ev = 100.0;
    if (show_ev) {
        double maxv = 0.0;
        for (const auto &b : bars)
            if (b.has) maxv = std::max(maxv, b.ev_loss);
        if (maxv <= 0.0) {
            top_ev = 1.0;
        } else {
            double raw = maxv / 5.0;
            double mag = std::pow(10.0, std::floor(std::log10(raw)));
            double norm = raw / mag;
            static const double nices[] = {1.0, 1.5, 2.0, 2.5, 3.0,
                                           4.0, 5.0, 6.0, 8.0, 10.0};
            double nice = 10.0;
            for (double c : nices) {
                if (norm <= c + 1e-9) {
                    nice = c;
                    break;
                }
            }
            top_ev = nice * mag * 5.0;
        }
    }
    const bool left_is_ev = show_ev && !show_pct;
    const double left_top = left_is_ev ? top_ev : 100.0;

    auto draw_y_label = [&](const char *label, double x, double y,
                            bool align_right) {
        cairo_text_extents_t ext;
        cairo_text_extents(cr, label, &ext);
        cairo_move_to(cr, align_right ? x - ext.width : x, y);
        cairo_show_text(cr, label);
    };
    for (int i = 0; i <= 5; i++) {
        double y = top + plot_h * (1.0 - i / 5.0);
        cairo_set_source_rgb(cr, i == 0 ? 0.45 : 0.82,
                             i == 0 ? 0.45 : 0.82,
                             i == 0 ? 0.45 : 0.82);
        cairo_move_to(cr, left, y);
        cairo_line_to(cr, alloc.width - right, y);
        cairo_stroke(cr);
        char label[32];
        if (left_is_ev) {
            double value = left_top * i / 5.0;
            double step = left_top / 5.0;
            if (step < 1.0)
                g_snprintf(label, sizeof(label), "%.2f", value);
            else if (step < 10.0)
                g_snprintf(label, sizeof(label), "%.1f", value);
            else
                g_snprintf(label, sizeof(label), "%.0f", value);
        } else {
            g_snprintf(label, sizeof(label), "%d%%", i * 20);
        }
        cairo_set_source_rgb(cr, 0.35, 0.35, 0.35);
        draw_y_label(label, left - 8, y + 3, true);
    }
    if (dual_axis) {
        cairo_set_source_rgb(cr, 0.60, 0.20, 0.16);
        for (int i = 0; i <= 5; i++) {
            double y = top + plot_h * (1.0 - i / 5.0);
            char label[32];
            double value = top_ev * i / 5.0;
            double step = top_ev / 5.0;
            if (step < 1.0)
                g_snprintf(label, sizeof(label), "%.2f", value);
            else if (step < 10.0)
                g_snprintf(label, sizeof(label), "%.1f", value);
            else
                g_snprintf(label, sizeof(label), "%.0f", value);
            draw_y_label(label, alloc.width - right + 6, y + 3, false);
        }
    }
    static const char *scope_titles[STATS_SCOPE_COUNT] = {
        "Раздачи", "Игры", "Джунме", "Тип хода", "Место за столом",
        "Комната"};
    cairo_set_source_rgb(cr, 0.35, 0.35, 0.35);
    cairo_move_to(cr, 4, top - 10);
    cairo_show_text(cr, scope_titles[self->stats_scope_]);
    if (dual_axis) {
        cairo_set_font_size(cr, 9);
        cairo_set_source_rgb(cr, 0.60, 0.20, 0.16);
        cairo_move_to(cr, alloc.width - right - 64, top - 10);
        cairo_show_text(cr, "EV Loss (справа)");
        cairo_set_font_size(cr, 10);
    }

    bool any_bar = false;
    for (const auto &b : bars)
        if (b.has) any_bar = true;
    if (n <= 0 || !any_bar) {
        cairo_set_source_rgb(cr, 0.4, 0.4, 0.4);
        cairo_set_font_size(cr, 14);
        cairo_move_to(cr, left + plot_w / 2.0 - 34, top + plot_h / 2.0);
        cairo_show_text(cr, "Нет данных");
        return FALSE;
    }

    int series_count = (show_match ? 1 : 0) + (show_rating ? 1 : 0) +
                       (show_ev ? 1 : 0);
    double w = plot_w / (double)n;
    double pad = std::min(2.0, w * 0.12);
    double bar_w = std::max(1.0, (w - 2.0 * pad) / series_count);
    for (int i = 0; i < n; i++) {
        if (!bars[i].has) continue;
        int si = 0;
        double base_x = left + i * w + pad;
        auto draw_bar = [&](double value, double maxv, double r, double g,
                            double b) {
            double frac = std::clamp(value / maxv, 0.0, 1.0);
            double h = plot_h * frac;
            cairo_set_source_rgb(cr, r, g, b);
            cairo_rectangle(cr, base_x + si * bar_w, top + plot_h - h,
                            std::max(1.0, bar_w - 0.5), h);
            cairo_fill(cr);
            si++;
        };
        if (show_match) draw_bar(bars[i].match_pct, 100.0, 0.13, 0.45, 0.75);
        if (show_rating) draw_bar(bars[i].rating, 100.0, 0.16, 0.55, 0.36);
        if (show_ev) draw_bar(bars[i].ev_loss, top_ev, 0.78, 0.27, 0.22);
    }

    cairo_set_source_rgb(cr, 0.25, 0.25, 0.25);
    if (category) {
        cairo_set_font_size(cr, 9);
        for (int i = 0; i < n; i++) {
            const std::string &label = bars[i].label;
            cairo_text_extents_t ext;
            cairo_text_extents(cr, label.c_str(), &ext);
            double x = left + i * w + w / 2.0 - ext.width / 2.0;
            cairo_move_to(cr, x, alloc.height - 22);
            cairo_show_text(cr, label.c_str());
            if (bars[i].has) {
                char cnt[32];
                g_snprintf(cnt, sizeof(cnt), "%d", bars[i].entries);
                cairo_text_extents(cr, cnt, &ext);
                x = left + i * w + w / 2.0 - ext.width / 2.0;
                cairo_set_source_rgb(cr, 0.45, 0.45, 0.45);
                cairo_move_to(cr, x, alloc.height - 9);
                cairo_show_text(cr, cnt);
                cairo_set_source_rgb(cr, 0.25, 0.25, 0.25);
            }
        }
    } else if (!by_games) {
        cairo_set_font_size(cr, 10);
        for (int i = 0; i < n; i++) {
            const std::string &label = bars[i].label;
            cairo_text_extents_t ext;
            cairo_text_extents(cr, label.c_str(), &ext);
            double x = left + i * w + w / 2.0 - ext.width / 2.0;
            cairo_move_to(cr, x, alloc.height - 9);
            cairo_show_text(cr, label.c_str());
        }
    } else {
        cairo_set_font_size(cr, 9);
        int step = std::max(1, (int)std::ceil(n / 12.0));
        for (int i = 0; i < n; i += step) {
            const std::string &label = bars[i].label;
            cairo_text_extents_t ext;
            cairo_text_extents(cr, label.c_str(), &ext);
            double x = left + i * w + w / 2.0 - ext.width / 2.0;
            cairo_move_to(cr, x, alloc.height - 9);
            cairo_show_text(cr, label.c_str());
        }
    }
    double ev_sum = 0.0;
    int ev_count = 0;
    for (const auto &b : bars) {
        if (!b.has) continue;
        ev_sum += b.ev_loss;
        ev_count++;
    }
    double avg_ev = ev_count > 0 ? ev_sum / ev_count : 0.0;
    bool single = series_count == 1;
    auto avg_line = [&](double value, double maxv, double r, double g,
                        double b, const char *text) {
        if (value <= 0.0) return;
        double y =
            top + plot_h * (1.0 - std::clamp(value / maxv, 0.0, 1.0));
        cairo_set_source_rgba(cr, r, g, b, single ? 0.95 : 0.72);
        double dashes[] = {5.0, 4.0};
        cairo_set_dash(cr, dashes, 2, 0.0);
        cairo_set_line_width(cr, single ? 1.6 : 1.2);
        cairo_move_to(cr, left, y);
        cairo_line_to(cr, alloc.width - right, y);
        cairo_stroke(cr);
        cairo_set_dash(cr, nullptr, 0, 0.0);
        cairo_set_line_width(cr, 1.0);
        if (!single || !text) return;
        cairo_set_font_size(cr, 10);
        cairo_text_extents_t ext;
        cairo_text_extents(cr, text, &ext);
        double tx = alloc.width - right - ext.width - 6;
        double ty = y - 5;
        if (ty < top + 8) ty = y + ext.height + 3;
        cairo_set_source_rgba(cr, 1, 1, 1, 0.85);
        cairo_rectangle(cr, tx - 3, ty - ext.height - 1, ext.width + 6,
                        ext.height + 4);
        cairo_fill(cr);
        cairo_set_source_rgb(cr, r * 0.8, g * 0.8, b * 0.8);
        cairo_move_to(cr, tx, ty);
        cairo_show_text(cr, text);
    };
    if (show_match) {
        char text[64];
        g_snprintf(text, sizeof(text), "Среднее %.1f%%",
                   self->stats_match_avg_);
        avg_line(self->stats_match_avg_, 100.0, 0.13, 0.45, 0.75, text);
    }
    if (show_rating) {
        char text[64];
        g_snprintf(text, sizeof(text), "Среднее %.1f",
                   self->stats_rating_avg_);
        avg_line(self->stats_rating_avg_, 100.0, 0.16, 0.55, 0.36, text);
    }
    if (show_ev) {
        char text[64];
        g_snprintf(text, sizeof(text), "Среднее %.1f", avg_ev);
        avg_line(avg_ev, top_ev, 0.78, 0.27, 0.22, text);
    }
    return FALSE;
}

bool App::parse_log_json(const std::string &path,
                         std::vector<std::string> *names, std::string *rule,
                         std::string *date) const {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    nlohmann::json j;
    try {
        in >> j;
    } catch (const std::exception &) {
        return false;
    }
    if (!j.is_object() || !j.contains("log") || !j["log"].is_array())
        return false;
    if (!j.contains("rule") && !j.contains("ver") && !j.contains("ref"))
        return false;
    if (names) {
        names->clear();
        if (j.contains("name") && j["name"].is_array())
            for (const auto &n : j["name"])
                names->push_back(n.is_string() ? n.get<std::string>() : "");
    }
    if (rule) {
        rule->clear();
        if (j.contains("rule") && j["rule"].is_object() &&
            j["rule"].contains("disp") && j["rule"]["disp"].is_string())
            *rule = j["rule"]["disp"].get<std::string>();
    }
    if (date) {
        date->clear();
        if (j.contains("title") && j["title"].is_array() &&
            j["title"].size() > 1 && j["title"][1].is_string())
            *date = j["title"][1].get<std::string>();
    }
    return true;
}

bool App::expand_kyoku_filter(const std::string &path,
                              const std::string &filter, std::string &expanded,
                              std::string &error) const {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "Не удалось открыть лог для проверки фильтра.";
        return false;
    }
    nlohmann::json j;
    try {
        in >> j;
    } catch (const std::exception &) {
        error = "Не удалось разобрать tenhou-лог для проверки фильтра.";
        return false;
    }
    if (!j.is_object() || !j.contains("log") || !j["log"].is_array()) {
        error = "В логе нет массива раздач.";
        return false;
    }

    std::vector<std::vector<int>> honbas(16);
    for (const auto &k : j["log"]) {
        if (!k.is_array() || k.empty() || !k[0].is_array() ||
            k[0].size() < 2)
            continue;
        if (!k[0][0].is_number() || !k[0][1].is_number()) continue;
        int kyoku = k[0][0].get<int>();
        int honba = k[0][1].get<int>();
        if (kyoku < 0 || kyoku >= 16) continue;
        if (std::find(honbas[kyoku].begin(), honbas[kyoku].end(), honba) ==
            honbas[kyoku].end())
            honbas[kyoku].push_back(honba);
    }
    for (auto &v : honbas) std::sort(v.begin(), v.end());

    auto label = [](int kyoku, int honba) {
        return kyoku_name(kyoku) +
               (honba > 0 ? "." + std::to_string(honba) : "");
    };
    std::vector<std::string> available;
    for (int i = 0; i < 16; i++)
        for (int h : honbas[i]) available.push_back(label(i, h));
    if (available.empty()) {
        error = "В логе нет раздач.";
        return false;
    }
    auto available_text = [&]() {
        std::string s;
        for (size_t i = 0; i < available.size(); i++) {
            if (i) s += ", ";
            s += available[i];
        }
        return s;
    };

    std::vector<std::string> out;
    auto push_unique = [&](const std::string &s) {
        if (std::find(out.begin(), out.end(), s) == out.end()) out.push_back(s);
    };

    std::stringstream ss(filter);
    std::string token;
    while (std::getline(ss, token, ',')) {
        token = trimmed(token);
        if (token.empty()) continue;
        char bz = token[0];
        if (bz >= 'a' && bz <= 'z') bz = (char)(bz - 'a' + 'A');
        int offset = -1;
        if (bz == 'E') offset = 0;
        else if (bz == 'S') offset = 4;
        else if (bz == 'W') offset = 8;
        else if (bz == 'N') offset = 12;
        if (offset < 0) {
            error = "Неверный фильтр «" + token +
                    "»: ожидается E1..E4, S1..S4 и т.д.";
            return false;
        }
        size_t pos = 1;
        if (pos >= token.size() || token[pos] < '1' || token[pos] > '9') {
            error = "Неверный фильтр «" + token + "»: нет номера раздачи.";
            return false;
        }
        int num = 0;
        while (pos < token.size() && token[pos] >= '0' && token[pos] <= '9') {
            num = num * 10 + (token[pos] - '0');
            pos++;
        }
        if (num < 1 || num > 4) {
            error = "Неверный фильтр «" + token +
                    "»: номер раздачи должен быть 1..4.";
            return false;
        }
        int kyoku = offset + num - 1;
        bool has_honba = false;
        int honba = 0;
        if (pos < token.size() && token[pos] == '.') {
            has_honba = true;
            pos++;
            if (pos >= token.size() || token[pos] < '0' || token[pos] > '9') {
                error = "Неверный фильтр «" + token + "»: нет номера хонба.";
                return false;
            }
            honba = 0;
            while (pos < token.size() && token[pos] >= '0' &&
                   token[pos] <= '9') {
                honba = honba * 10 + (token[pos] - '0');
                pos++;
            }
        }
        if (pos != token.size()) {
            error = "Неверный фильтр «" + token + "».";
            return false;
        }
        if (honbas[kyoku].empty()) {
            error = "В логе нет раздачи " + kyoku_name(kyoku) +
                    ". Есть: " + available_text() + ".";
            return false;
        }
        if (has_honba) {
            if (std::find(honbas[kyoku].begin(), honbas[kyoku].end(), honba) ==
                honbas[kyoku].end()) {
                std::string have;
                for (int h : honbas[kyoku]) {
                    if (!have.empty()) have += ", ";
                    have += label(kyoku, h);
                }
                error = "В логе нет " + label(kyoku, honba) + ". Есть: " +
                        have + ".";
                return false;
            }
            push_unique(label(kyoku, honba));
        } else {
            for (int h : honbas[kyoku]) push_unique(label(kyoku, h));
        }
    }

    if (out.empty()) {
        error = "Пустой фильтр раздач.";
        return false;
    }
    expanded.clear();
    for (size_t i = 0; i < out.size(); i++) {
        if (i) expanded += ",";
        expanded += out[i];
    }
    return true;
}

void App::update_player_names(const std::vector<std::string> &names) {
    current_names_ = names;
    int active = gtk_combo_box_get_active(GTK_COMBO_BOX(player_combo_));
    if (active < 0 || active > 3) active = 0;

    int matched = -1;
    if (!player_name_.empty()) {
        for (int i = 0; i < (int)names.size() && i < 4; i++) {
            if (same_nick(trimmed(player_name_), trimmed(names[i]))) {
                matched = i;
                break;
            }
        }
    }
    if (matched >= 0) active = matched;

    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(player_combo_));
    for (int i = 0; i < 4; i++) {
        std::string text = std::to_string(i);
        if (i < (int)names.size() && !names[i].empty())
            text += " — " + names[i];
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(player_combo_),
                                       text.c_str());
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(player_combo_), active);

    if (player_hint_) {
        std::string hint;
        if (names.empty() || (names.size() == 1 && names[0].empty())) {
            hint = "В логе нет имён — выберите место вручную.";
        } else if (matched >= 0) {
            hint = "Игрок определён по нику: " + std::to_string(matched) +
                   " — " + names[matched];
        } else if (!player_name_.empty()) {
            hint = "Ник «" + player_name_ +
                   "» не найден в логе — выберите место вручную.";
        } else {
            hint = "Выберите место игрока (0 — Восток в E1).";
        }
        gtk_label_set_text(GTK_LABEL(player_hint_), hint.c_str());
    }
}

void App::select_player_by_name() { update_player_names(current_names_); }

void App::update_prepare_info() {
    std::ostringstream s;
    s << "<b>" << (display_name_.empty() ? base_name(log_path_) : display_name_)
      << "</b>";
    if (!source_note_.empty()) s << "\nИсточник: " << source_note_;
    if (!prepare_rule_.empty()) s << "\nПравило: " << localize_rule(prepare_rule_);
    if (!prepare_date_.empty()) s << "\nДата: " << prepare_date_;
    gtk_label_set_markup(GTK_LABEL(prepare_info_), s.str().c_str());
}

void App::open_log_file(const std::string &path, int forced_player,
                        const std::string &note,
                        const std::string &recent_path, BackTarget origin) {
    std::vector<std::string> names;
    std::string rule, date;
    if (!parse_log_json(path, &names, &rule, &date)) {
        show_error("Это не похоже на лог tenhou.net/6 JSON.");
        return;
    }
    log_path_ = path;
    display_name_ = base_name((recent_path.empty() || recent_path == "-")
                                  ? path
                                  : recent_path);
    prepare_rule_ = rule;
    prepare_date_ = date;
    source_note_ = note;
    update_player_names(names);
    if (forced_player >= 0 && forced_player <= 3) {
        gtk_combo_box_set_active(GTK_COMBO_BOX(player_combo_), forced_player);
        if (player_hint_) {
            std::string hint;
            if (note.rfind("HTML", 0) == 0) {
                hint = "Имена в HTML-отчёте анонимные; место определено из tw: " +
                       std::to_string(forced_player);
                if (forced_player < (int)names.size() &&
                    !names[forced_player].empty())
                    hint += " — " + names[forced_player];
            } else {
                hint = "Игрок определён из источника: место " +
                       std::to_string(forced_player);
            }
            gtk_label_set_text(GTK_LABEL(player_hint_), hint.c_str());
        }
    }
    if (recent_path != "-") add_recent(recent_path.empty() ? path : recent_path);
    else rebuild_recent();
    set_back_target(origin);
    show_prepare();
}

void App::open_report_file(const std::string &path, BackTarget origin) {
    Report report;
    std::string error;
    if (!load_report(path, report, error)) {
        show_error(error);
        return;
    }
    log_path_ = path;
    display_name_ = base_name(path);
    prepare_rule_.clear();
    prepare_date_.clear();
    last_report_ = report;
    has_report_ = true;
    report_view_->set_report(report);
    add_recent(path);
    set_back_target(origin);
    show_report();
}

void App::handle_html_file(const std::string &path, BackTarget origin) {
    std::string cli = default_mr_import();
    if (!exists(cli)) {
        show_error(
            "Не найден mr-import.exe. Соберите tools/mr-import или укажите "
            "MR_IMPORT.");
        return;
    }
    std::string out, err;
    if (!run_capture({cli, "info", path}, out, err)) {
        show_error("mr-import info: " + (err.empty() ? out : err));
        return;
    }
    nlohmann::json info;
    try {
        info = nlohmann::json::parse(out);
    } catch (const std::exception &e) {
        show_error(std::string("mr-import info: некорректный ответ: ") + e.what());
        return;
    }
    if (info.value("kind", "") != "html") {
        show_error("Файл не похож на HTML-отчёт mjai-reviewer.");
        return;
    }
    if (info.value("frames", 0) == 0) {
        show_error(
            "В HTML нет встроенного лога tenhou.net/5 (отчёт без log viewer). "
            "Импорт невозможен.");
        return;
    }

    std::string cache_dir = app_home() + "/cache/logs";
    g_mkdir_with_parents(cache_dir.c_str(), 0700);
    char name[64];
    g_snprintf(name, sizeof(name), "html-%lld.tenhou.json",
               (long long)(g_get_real_time() / 1000));
    std::string converted = cache_dir + "/" + name;

    out.clear();
    err.clear();
    if (!run_capture({cli, "from-html", path, "-o", converted}, out, err)) {
        show_error("mr-import from-html: " + (err.empty() ? out : err));
        return;
    }
    int player = info.value("player_id", -1);
    std::string batch_cli = default_mr_batch();
    if (exists(batch_cli)) {
        std::string mout, merr;
        if (run_capture({batch_cli, "match-log", "--json", "--log", converted},
                        mout, merr)) {
            try {
                auto mj = nlohmann::json::parse(mout);
                if (mj.value("matched", false)) {
                    std::string mlog = mj.value("log", "");
                    std::string report = mj.value("report", "");
                    std::string date = mj.value("played_at", "");
                    std::string uuid = mj.value("uuid", "");
                    std::string pname;
                    if (mj.contains("player") && mj["player"].is_object())
                        pname = mj["player"].value("name", "");
                    std::ostringstream msg;
                    msg << "Игра уже есть в библиотеке.";
                    if (!date.empty()) msg << "\nДата: " << date;
                    if (!pname.empty()) msg << "\nИгрок: " << pname;
                    if (!uuid.empty()) msg << "\nUUID: " << uuid;
                    msg << "\n\nОткрываю существующую запись.";
                    g_remove(converted.c_str());
                    if (!report.empty() && exists(report)) {
                        show_warning(msg.str());
                        open_report_file(report, origin);
                        return;
                    }
                    if (!mlog.empty() && exists(mlog)) {
                        int mp = player;
                        if (mj.contains("player_id") &&
                            mj["player_id"].is_number_integer())
                            mp = mj["player_id"].get<int>();
                        show_warning(msg.str());
                        open_log_file(mlog, mp,
                                      "HTML: уже есть в библиотеке", path,
                                      origin);
                        return;
                    }
                }
            } catch (const std::exception &) {
            }
        }
    }
    open_log_file(converted, player, "HTML → tenhou.net/6", path, origin);
}

void App::handle_mjai_file(const std::string &path, BackTarget origin) {
    std::string cli = default_mr_import();
    if (!exists(cli)) {
        show_error("Не найден mr-import.exe для разбора MJAI-лога.");
        return;
    }
    std::string out, err;
    if (!run_capture({cli, "info", path}, out, err)) {
        show_error("mr-import info: " + (err.empty() ? out : err));
        return;
    }
    nlohmann::json info;
    try {
        info = nlohmann::json::parse(out);
    } catch (const std::exception &e) {
        show_error(std::string("mr-import info: некорректный ответ: ") + e.what());
        return;
    }
    std::string paired = info.value("paired_tenhou", "");
    if (paired.empty() || !exists(paired)) {
        show_error(
            "Рядом с MJAI-логом нет парного .tenhou.json. Конвертация MJAI не "
            "поддерживается, чтобы не терять яку/фу/хан. Положите рядом "
            "tenhou-лог.");
        return;
    }
    open_log_file(paired, -1, "MJAI → парный tenhou.net/6", path, origin);
}

void App::open_any_file(const std::string &path, BackTarget origin) {
    if (looks_like_html(path)) {
        handle_html_file(path, origin);
        return;
    }
    std::string text = read_text_file(path);
    if (text.empty()) {
        show_error("Не удалось прочитать файл: " + path);
        return;
    }
    std::string first_line = text.substr(0, text.find('\n'));
    if (first_line.find("\"type\"") != std::string::npos &&
        first_line.find("start_game") != std::string::npos) {
        handle_mjai_file(path, origin);
        return;
    }
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(text);
    } catch (const std::exception &) {
        show_error("Не удалось разобрать JSON: " + base_name(path));
        return;
    }
    if (j.is_object() && j.contains("review")) {
        open_report_file(path, origin);
    } else {
        open_log_file(path, -1, "", "", origin);
    }
}

void App::add_recent(const std::string &path) {
    std::string p = path;
    recent_.erase(std::remove(recent_.begin(), recent_.end(), p), recent_.end());
    recent_.insert(recent_.begin(), p);
    if (recent_.size() > 8) recent_.resize(8);
    rebuild_recent();
    save_settings();
}

void App::rebuild_recent() {
    if (!recent_box_) return;
    GList *children = gtk_container_get_children(GTK_CONTAINER(recent_box_));
    for (GList *it = children; it; it = it->next)
        gtk_widget_destroy(GTK_WIDGET(it->data));
    g_list_free(children);

    if (recent_.empty()) {
        GtkWidget *l = gtk_label_new("Пока пусто.");
        gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim");
        gtk_label_set_xalign(GTK_LABEL(l), 0.0);
        gtk_box_pack_start(GTK_BOX(recent_box_), l, FALSE, FALSE, 0);
    } else {
        for (const auto &p : recent_) {
            GtkWidget *b = gtk_button_new_with_label(
                ("•  " + base_name(p)).c_str());
            GtkWidget *child = gtk_bin_get_child(GTK_BIN(b));
            if (child && GTK_IS_LABEL(child)) {
                gtk_label_set_ellipsize(GTK_LABEL(child), PANGO_ELLIPSIZE_MIDDLE);
                gtk_label_set_xalign(GTK_LABEL(child), 0.0);
                gtk_label_set_max_width_chars(GTK_LABEL(child), 24);
            }
            gtk_style_context_add_class(gtk_widget_get_style_context(b),
                                        "flat");
            gtk_style_context_add_class(gtk_widget_get_style_context(b),
                                        "recent-button");
            gtk_widget_set_halign(b, GTK_ALIGN_START);
            gtk_widget_set_tooltip_text(b, p.c_str());
            g_object_set_data_full(G_OBJECT(b), "path", g_strdup(p.c_str()),
                                   g_free);
            g_signal_connect(b, "clicked", G_CALLBACK(on_recent_clicked), this);
            gtk_box_pack_start(GTK_BOX(recent_box_), b, FALSE, FALSE, 0);
        }
    }
    gtk_widget_show_all(recent_box_);
}

void App::choose_log() {
    GtkWidget *dialog = gtk_file_chooser_dialog_new(
        "Выберите лог tenhou.net/6, MJAI или HTML-отчёт", GTK_WINDOW(window_),
        GTK_FILE_CHOOSER_ACTION_OPEN, "Отмена", GTK_RESPONSE_CANCEL, "Открыть",
        GTK_RESPONSE_ACCEPT, nullptr);

    GtkFileFilter *supported = gtk_file_filter_new();
    gtk_file_filter_set_name(supported, "Логи и отчёты");
    gtk_file_filter_add_pattern(supported, "*.json");
    gtk_file_filter_add_pattern(supported, "*.jsonl");
    gtk_file_filter_add_pattern(supported, "*.html");
    gtk_file_filter_add_pattern(supported, "*.htm");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), supported);

    GtkFileFilter *json = gtk_file_filter_new();
    gtk_file_filter_set_name(json, "JSON / MJAI");
    gtk_file_filter_add_pattern(json, "*.json");
    gtk_file_filter_add_pattern(json, "*.jsonl");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), json);

    GtkFileFilter *html = gtk_file_filter_new();
    gtk_file_filter_set_name(html, "HTML-отчёты");
    gtk_file_filter_add_pattern(html, "*.html");
    gtk_file_filter_add_pattern(html, "*.htm");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), html);

    GtkFileFilter *all = gtk_file_filter_new();
    gtk_file_filter_set_name(all, "Все файлы");
    gtk_file_filter_add_pattern(all, "*");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), all);

    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        gchar *fn = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
        if (fn) {
            open_any_file(fn, page_origin());
            g_free(fn);
        }
    }
    gtk_widget_destroy(dialog);
}

void App::choose_report() {
    GtkWidget *dialog = gtk_file_chooser_dialog_new(
        "Открыть JSON-отчёт mjai-reviewer", GTK_WINDOW(window_),
        GTK_FILE_CHOOSER_ACTION_OPEN, "Отмена", GTK_RESPONSE_CANCEL, "Открыть",
        GTK_RESPONSE_ACCEPT, nullptr);
    GtkFileFilter *filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, "JSON");
    gtk_file_filter_add_pattern(filter, "*.json");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), filter);
    GtkFileFilter *all = gtk_file_filter_new();
    gtk_file_filter_set_name(all, "Все файлы");
    gtk_file_filter_add_pattern(all, "*");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), all);
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        gchar *fn = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
        if (fn) {
            open_report_file(fn, page_origin());
            g_free(fn);
        }
    }
    gtk_widget_destroy(dialog);
}

void App::show_error(const std::string &text) {
    GtkWidget *dialog = gtk_message_dialog_new(
        GTK_WINDOW(window_), GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_OK,
        "%s", text.c_str());
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
}

void App::show_warning(const std::string &text) {
    GtkWidget *dialog = gtk_message_dialog_new(
        GTK_WINDOW(window_), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING,
        GTK_BUTTONS_OK, "%s", text.c_str());
    gtk_window_set_title(GTK_WINDOW(dialog),
                         "Скачивание из Mahjong Soul");
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
}

void App::start_progress_timer() {
    progress_start_us_ = g_get_monotonic_time();
    if (!progress_timer_)
        progress_timer_ = g_timeout_add_seconds(1, on_progress_timer, this);
    gtk_label_set_text(GTK_LABEL(progress_time_), "прошло 0:00");
}

void App::stop_progress_timer() {
    if (progress_timer_) {
        g_source_remove(progress_timer_);
        progress_timer_ = 0;
    }
}

gboolean App::on_progress_timer(gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    if (!self->running_) return G_SOURCE_REMOVE;
    std::string t = "прошло " +
                    format_elapsed(g_get_monotonic_time() -
                                   self->progress_start_us_);
    gtk_label_set_text(GTK_LABEL(self->progress_time_), t.c_str());
    return G_SOURCE_CONTINUE;
}

void App::update_progress_line(const std::string &line) {
    // "reviewing kyoku 0 honba 0 junme 5 (28.23%)"
    int kyoku = -1, honba = 0, junme = 0;
    double pct = -1;
    if (std::sscanf(line.c_str(),
                    "reviewing kyoku %d honba %d junme %d (%lf%%)", &kyoku,
                    &honba, &junme, &pct) >= 4) {
        if (pct >= 0) {
            gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(progress_bar_),
                                          std::min(1.0, pct / 100.0));
            char buf[16];
            std::snprintf(buf, sizeof(buf), "%.0f%%", pct);
            gtk_progress_bar_set_text(GTK_PROGRESS_BAR(progress_bar_), buf);
        }
        std::ostringstream s;
        s << "Разбор " << kyoku_name(kyoku);
        if (honba > 0) s << " · " << honba << " хонба";
        s << " · ход " << junme;
        if (pct >= 0) s << " · " << (int)pct << "%";
        gtk_label_set_text(GTK_LABEL(progress_stage_), s.str().c_str());
    } else {
        gtk_label_set_text(GTK_LABEL(progress_stage_), line.c_str());
    }
}

void App::set_running(bool running) {
    running_ = running;
    gtk_widget_set_sensitive(start_button_, !running);
    gtk_widget_set_sensitive(cancel_button_, running);
    if (running) {
        gtk_progress_bar_pulse(GTK_PROGRESS_BAR(progress_bar_));
        start_progress_timer();
    } else {
        stop_progress_timer();
    }
}

void App::start_review() {
    if (running_) return;
    canceled_ = false;

    if (!exists(log_path_)) {
        show_error("Сначала выберите JSON-файл лога.");
        return;
    }
    std::string reviewer = trimmed(gtk_entry_get_text(GTK_ENTRY(reviewer_entry_)));
    std::string akochan = trimmed(gtk_entry_get_text(GTK_ENTRY(akochan_entry_)));
    std::string tactics = trimmed(gtk_entry_get_text(GTK_ENTRY(tactics_entry_)));
    if (!exists(reviewer)) {
        show_error("Не найден mjai-reviewer. Проверьте путь в настройках.");
        return;
    }
    if (!exists(akochan + "/" + exe_name("system"))) {
        show_error("В каталоге akochan не найден system.exe.");
        return;
    }
    if (!exists(tactics)) {
        show_error("Не найден tactics.json.");
        return;
    }

    int player = gtk_combo_box_get_active(GTK_COMBO_BOX(player_combo_));
    if (player < 0 || player > 3) player = 0;
    std::string kyoku = trimmed(gtk_entry_get_text(GTK_ENTRY(kyoku_entry_)));
    if (!kyoku.empty()) {
        std::string expanded, filter_error;
        if (!expand_kyoku_filter(log_path_, kyoku, expanded, filter_error)) {
            show_error(filter_error);
            return;
        }
        kyoku = expanded;
    }
    last_player_ = player;
    last_filter_ = kyoku;
    last_tactics_ = tactics;
    if (!maybe_use_cache(player, kyoku, tactics)) return;
    int threads = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(threads_spin_));
    save_settings();

    std::string cache_dir = app_home() + "/cache";
    g_mkdir_with_parents(cache_dir.c_str(), 0700);
    char name[64];
    g_snprintf(name, sizeof(name), "report-%lld.json",
               (long long)(g_get_real_time() / 1000));
    out_path_ = cache_dir + "/" + name;

    std::vector<std::string> args;
    args.push_back(reviewer);
    args.push_back("-e");
    args.push_back("akochan");
    args.push_back("-i");
    args.push_back(log_path_);
    args.push_back("-a");
    args.push_back(std::to_string(player));
    args.push_back("--akochan-dir");
    args.push_back(akochan);
    args.push_back("--akochan-tactics");
    args.push_back(tactics);
    args.push_back("--json");
    args.push_back("-o");
    args.push_back(out_path_);
    args.push_back("--no-open");
    if (!kyoku.empty()) {
        args.push_back("-k");
        args.push_back(kyoku);
    }
    std::vector<const char *> argv;
    for (const auto &a : args) argv.push_back(a.c_str());
    argv.push_back(nullptr);

    GError *err = nullptr;
    GSubprocessLauncher *launcher =
        g_subprocess_launcher_new((GSubprocessFlags)(
            G_SUBPROCESS_FLAGS_STDERR_PIPE | G_SUBPROCESS_FLAGS_STDOUT_SILENCE));
    g_subprocess_launcher_setenv(launcher, "OMP_NUM_THREADS",
                                 std::to_string(threads).c_str(), TRUE);
    proc_ = g_subprocess_launcher_spawnv(launcher, argv.data(), &err);
    g_object_unref(launcher);
    if (!proc_) {
        std::string msg = err ? err->message : "не удалось запустить процесс";
        if (err) g_error_free(err);
        show_error(msg);
        return;
    }

    log_tail_.clear();
    if (progress_log_)
        gtk_text_buffer_set_text(
            gtk_text_view_get_buffer(GTK_TEXT_VIEW(progress_log_)), "", -1);
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(progress_bar_), 0.0);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(progress_bar_), "0%");
    std::string shown = display_name_.empty() ? base_name(log_path_) : display_name_;
    gtk_label_set_text(GTK_LABEL(progress_title_),
                       ("Разбор · " + shown).c_str());
    gtk_label_set_text(GTK_LABEL(progress_stage_), "Запуск akochan…");
    show_progress();
    set_running(true);

    GInputStream *pipe = g_subprocess_get_stderr_pipe(proc_);
    stderr_stream_ = g_data_input_stream_new(pipe);
    g_data_input_stream_set_newline_type(stderr_stream_,
                                         G_DATA_STREAM_NEWLINE_TYPE_ANY);
    g_data_input_stream_read_line_async(stderr_stream_, G_PRIORITY_DEFAULT,
                                        nullptr, on_stderr_line, this);
    g_subprocess_wait_async(proc_, nullptr, on_proc_wait, this);
}

void App::cancel_review() {
    if (!proc_) return;
    canceled_ = true;
    gtk_label_set_text(GTK_LABEL(progress_stage_), "Останавливаю…");
    g_subprocess_force_exit(proc_);
}

void App::on_stderr_line(GObject *source, GAsyncResult *res, gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    GDataInputStream *stream = G_DATA_INPUT_STREAM(source);
    GError *err = nullptr;
    gchar *line =
        g_data_input_stream_read_line_finish_utf8(stream, res, nullptr, &err);
    if (err) g_error_free(err);
    if (!line) return;

    std::string raw = line;
    g_free(line);
    std::string text = nice_progress(raw);
    if (!text.empty()) {
        self->log_tail_.push_back(text);
        if (self->log_tail_.size() > 400)
            self->log_tail_.erase(self->log_tail_.begin());
        self->update_progress_line(text);
        if (self->progress_log_) {
            GtkTextBuffer *buf = gtk_text_view_get_buffer(
                GTK_TEXT_VIEW(self->progress_log_));
            GtkTextIter end;
            gtk_text_buffer_get_end_iter(buf, &end);
            gtk_text_buffer_insert(buf, &end, (text + "\n").c_str(), -1);
            gtk_text_view_scroll_to_iter(GTK_TEXT_VIEW(self->progress_log_), &end,
                                         0.0, FALSE, 0.0, 0.0);
        }
    }
    g_data_input_stream_read_line_async(stream, G_PRIORITY_DEFAULT, nullptr,
                                        on_stderr_line, self);
}

void App::on_proc_wait(GObject *source, GAsyncResult *res, gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    GError *err = nullptr;
    g_subprocess_wait_finish(G_SUBPROCESS(source), res, &err);
    std::string error;
    if (err) {
        error = err->message;
        g_error_free(err);
    }
    bool success = self->proc_ && g_subprocess_get_successful(self->proc_);
    self->finish_review(success, error);
}

std::string App::tail_log() const {
    std::string out;
    size_t start = log_tail_.size() > 12 ? log_tail_.size() - 12 : 0;
    for (size_t i = start; i < log_tail_.size(); i++) {
        out += log_tail_[i];
        out += "\n";
    }
    return out;
}

void App::finish_review(bool success, const std::string &error) {
    if (stderr_stream_) {
        g_object_unref(stderr_stream_);
        stderr_stream_ = nullptr;
    }
    if (proc_) {
        g_object_unref(proc_);
        proc_ = nullptr;
    }
    set_running(false);

    if (canceled_) {
        gtk_label_set_text(GTK_LABEL(progress_stage_), "Разбор отменён.");
        show_prepare();
        return;
    }
    if (!success) {
        std::string msg = "Движок завершился с ошибкой.";
        std::string tail = tail_log();
        if (!tail.empty()) msg += "\n\n" + tail;
        if (!error.empty()) msg += "\n" + error;
        show_error(msg);
        show_prepare();
        return;
    }

    Report report;
    std::string parse_error;
    if (!load_report(out_path_, report, parse_error)) {
        show_error(parse_error);
        show_prepare();
        return;
    }
    report_view_->set_report(report);
    last_report_ = report;
    has_report_ = true;
    adopt_report();
    add_recent(out_path_);
    show_report();
}

void App::set_log_path(const std::string &path) {
    open_any_file(path);
}

void App::set_player(int player) {
    if (player < 0 || player > 3) player = 0;
    gtk_combo_box_set_active(GTK_COMBO_BOX(player_combo_), player);
}

void App::set_kyoku_filter(const std::string &filter) {
    gtk_entry_set_text(GTK_ENTRY(kyoku_entry_), filter.c_str());
}

void App::queue_auto_start() {
    g_idle_add_full(
        G_PRIORITY_DEFAULT,
        [](gpointer p) -> gboolean {
            static_cast<App *>(p)->start_review();
            return G_SOURCE_REMOVE;
        },
        this, nullptr);
}

void App::show_home() { show_overview(); }

void App::show_report_file(const std::string &path) { open_report_file(path); }
void App::open_batch_page() { show_batch(); }
void App::open_stats_page() { show_stats(); }
void App::open_library_page() { show_library(); }
void App::queue_batch_path(const std::string &path) {
    batch_add_paths({path}, true);
}
void App::queue_batch_start() {
    g_idle_add_full(
        G_PRIORITY_DEFAULT,
        [](gpointer p) -> gboolean {
            static_cast<App *>(p)->batch_start();
            return G_SOURCE_REMOVE;
        },
        this, nullptr);
}

bool App::start_token_listener() {
    if (token_listener_) return true;
    GError *err = nullptr;
    GSocketListener *listener = g_socket_listener_new();
    GInetAddress *addr = g_inet_address_new_from_string("127.0.0.1");
    GSocketAddress *sock = g_inet_socket_address_new(addr, 47653);
    gboolean ok = g_socket_listener_add_address(
        listener, sock, G_SOCKET_TYPE_STREAM, G_SOCKET_PROTOCOL_TCP, nullptr,
        nullptr, &err);
    g_object_unref(sock);
    g_object_unref(addr);
    if (!ok) {
        std::string msg = err ? err->message : "порт 47653 занят";
        if (err) g_error_free(err);
        g_object_unref(listener);
        if (token_dialog_status_)
            gtk_label_set_text(
                GTK_LABEL(token_dialog_status_),
                ("Не удалось запустить приём токена: " + msg).c_str());
        return false;
    }
    token_listener_ = listener;
    token_cancel_ = g_cancellable_new();
    g_socket_listener_accept_async(listener, token_cancel_, on_token_accept,
                                   this);
    return true;
}

void App::stop_token_wait() {
    if (token_timeout_) {
        g_source_remove(token_timeout_);
        token_timeout_ = 0;
    }
    if (token_wait_timer_) {
        g_source_remove(token_wait_timer_);
        token_wait_timer_ = 0;
    }
    if (token_dialog_stop_) gtk_widget_set_sensitive(token_dialog_stop_, FALSE);
}

void App::stop_token_listener() {
    stop_token_wait();
    if (token_cancel_) {
        g_cancellable_cancel(token_cancel_);
        g_object_unref(token_cancel_);
        token_cancel_ = nullptr;
    }
    if (token_listener_) {
        g_socket_listener_close(token_listener_);
        g_object_unref(token_listener_);
        token_listener_ = nullptr;
    }
}

gboolean App::on_token_tick(gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    if (!self->token_listener_) {
        self->token_wait_timer_ = 0;
        return G_SOURCE_REMOVE;
    }
    if (self->token_dialog_status_) {
        long sec = (long)((g_get_monotonic_time() - self->token_wait_start_us_) /
                          1000000);
        std::string msg =
            "Ожидание токена… " + std::to_string(sec) +
            " с. В этом браузере должен быть установлен обновлённый userscript "
            "amae-history.user.js. На странице amae-koromo нажмите «Я человек» "
            "(Cap) и при необходимости обновите страницу (F5).";
        gtk_label_set_text(GTK_LABEL(self->token_dialog_status_), msg.c_str());
    }
    return G_SOURCE_CONTINUE;
}

void App::on_stop_amae_token(GtkButton *, gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    self->stop_token_wait();
    if (self->token_dialog_status_)
        gtk_label_set_text(GTK_LABEL(self->token_dialog_status_),
                           "Ожидание токена остановлено.");
}

bool App::apply_amae_token(const std::string &raw, const std::string &origin) {
    std::string token = trimmed(raw);
    std::string low = token;
    for (char &c : low) c = (char)std::tolower((unsigned char)c);
    if (low.rfind("bearer ", 0) == 0) token = trimmed(token.substr(7));
    if (token.size() < 16) {
        if (token_dialog_status_)
            gtk_label_set_text(
                GTK_LABEL(token_dialog_status_),
                "Некорректный токен: слишком короткий или пустой.");
        return false;
    }
    std::string path = app_home() + "/amae-token.txt";
    std::string content = token + "\n";
    if (!g_file_set_contents(path.c_str(), content.c_str(),
                             (gssize)content.size(), nullptr)) {
        if (token_dialog_status_)
            gtk_label_set_text(
                GTK_LABEL(token_dialog_status_),
                "Не удалось сохранить токен в ~/mahjong-reviewer/amae-token.txt.");
        return false;
    }
#ifndef G_OS_WIN32
    g_chmod(path.c_str(), 0600);
#endif
    if (token_dialog_token_entry_)
        gtk_entry_set_text(GTK_ENTRY(token_dialog_token_entry_), token.c_str());
    if (token_dialog_status_)
        gtk_label_set_text(
            GTK_LABEL(token_dialog_status_),
            ("Токен получен (" + origin +
             ") и сохранён в ~/mahjong-reviewer/amae-token.txt.")
                .c_str());
    return true;
}

void App::on_token_from_file(GtkButton *, gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    GtkWidget *fc = gtk_file_chooser_dialog_new(
        "Файл токена amae-koromo", GTK_WINDOW(self->window_),
        GTK_FILE_CHOOSER_ACTION_OPEN, "Отмена", GTK_RESPONSE_CANCEL, "Открыть",
        GTK_RESPONSE_ACCEPT, nullptr);
    GtkFileFilter *ff = gtk_file_filter_new();
    gtk_file_filter_set_name(ff, "Текстовые файлы");
    gtk_file_filter_add_pattern(ff, "*.txt");
    gtk_file_filter_add_pattern(ff, "*.token");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(fc), ff);
    GtkFileFilter *all = gtk_file_filter_new();
    gtk_file_filter_set_name(all, "Все файлы");
    gtk_file_filter_add_pattern(all, "*");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(fc), all);
    if (gtk_dialog_run(GTK_DIALOG(fc)) == GTK_RESPONSE_ACCEPT) {
        gchar *fn = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(fc));
        if (fn) {
            gchar *contents = nullptr;
            gsize len = 0;
            if (g_file_get_contents(fn, &contents, &len, nullptr)) {
                std::string text(contents, len);
                g_free(contents);
                if (self->apply_amae_token(text, "файл"))
                    self->stop_token_wait();
            } else if (self->token_dialog_status_) {
                gtk_label_set_text(GTK_LABEL(self->token_dialog_status_),
                                   "Не удалось прочитать выбранный файл.");
            }
            g_free(fn);
        }
    }
    gtk_widget_destroy(fc);
}

void App::on_token_from_clipboard(GtkButton *, gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    GtkClipboard *cb = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
    gchar *text = gtk_clipboard_wait_for_text(cb);
    if (!text) {
        if (self->token_dialog_status_)
            gtk_label_set_text(GTK_LABEL(self->token_dialog_status_),
                               "Буфер обмена пуст или недоступен.");
        return;
    }
    std::string raw = text;
    g_free(text);
    if (self->apply_amae_token(raw, "буфер обмена"))
        self->stop_token_wait();
}

void App::request_amae_token() {
    std::string id = token_dialog_amae_entry_
                         ? trimmed(gtk_entry_get_text(
                               GTK_ENTRY(token_dialog_amae_entry_)))
                         : "";
    if (id.empty()) id = "120152999";
    if (!start_token_listener()) return;
    stop_token_wait();
    token_timeout_ = g_timeout_add_seconds(300, on_token_timeout, this);
    token_wait_start_us_ = g_get_monotonic_time();
    token_wait_timer_ = g_timeout_add(500, on_token_tick, this);
    if (token_dialog_stop_) gtk_widget_set_sensitive(token_dialog_stop_, TRUE);
    if (token_dialog_status_)
        gtk_label_set_text(
            GTK_LABEL(token_dialog_status_),
            "Ожидание токена… Открыта страница amae-koromo. Если появится "
            "кнопка Cap — нажмите «Я человек».");
    std::string url = "https://amae-koromo.sapk.ch/player/" + id + "/9";
    GError *err = nullptr;
    bool launched = false;
    if (!browser_path_.empty()) {
        gchar *argv[] = {(gchar *)browser_path_.c_str(), (gchar *)url.c_str(),
                         nullptr};
        launched = g_spawn_async(
            nullptr, argv, nullptr,
            (GSpawnFlags)(G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL |
                          G_SPAWN_STDERR_TO_DEV_NULL),
            nullptr, nullptr, nullptr, &err);
    } else {
        launched = g_app_info_launch_default_for_uri(url.c_str(), nullptr, &err);
    }
    if (!launched) {
        std::string msg = err ? err->message : "не удалось запустить";
        if (err) g_error_free(err);
        stop_token_wait();
        if (token_dialog_status_)
            gtk_label_set_text(
                GTK_LABEL(token_dialog_status_),
                ("Не удалось открыть браузер (" + msg +
                 "). Проверьте настройку «Браузер (amae-koromo)».")
                    .c_str());
    }
}

void App::on_get_amae_token(GtkButton *, gpointer user_data) {
    static_cast<App *>(user_data)->request_amae_token();
}

gboolean App::on_token_timeout(gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    self->token_timeout_ = 0;
    self->stop_token_wait();
    if (self->token_dialog_status_)
        gtk_label_set_text(GTK_LABEL(self->token_dialog_status_),
                           "Время ожидания токена истекло. Нажмите «Получить "
                           "токен…» ещё раз.");
    return G_SOURCE_REMOVE;
}

void App::on_token_accept(GObject *source, GAsyncResult *res,
                          gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    GError *err = nullptr;
    GSocketConnection *conn = g_socket_listener_accept_finish(
        G_SOCKET_LISTENER(source), res, nullptr, &err);
    if (!conn) {
        if (err) g_error_free(err);
        return;
    }
    if (!self->token_listener_) {
        g_object_unref(conn);
        return;
    }
    GSocket *sock = g_socket_connection_get_socket(conn);
    if (!sock) {
        g_object_unref(conn);
        return;
    }
    g_socket_set_timeout(sock, 2);

    auto send_reply = [&](const char *status, const std::string &body) {
        std::string resp = std::string("HTTP/1.1 ") + status +
                           "\r\nContent-Type: application/json\r\n"
                           "Content-Length: " +
                           std::to_string(body.size()) +
                           "\r\nConnection: close\r\n\r\n" + body;
        size_t off = 0;
        while (off < resp.size()) {
            gssize n = g_socket_send(sock, resp.data() + off,
                                     resp.size() - off, nullptr, nullptr);
            if (n <= 0) break;
            off += (size_t)n;
        }
    };

    std::string req;
    char buf[4096];
    while (req.find("\r\n\r\n") == std::string::npos &&
           req.find("\n\n") == std::string::npos && req.size() < 65536) {
        GError *e = nullptr;
        gssize n = g_socket_receive(sock, buf, sizeof(buf), nullptr, &e);
        if (e) {
            g_error_free(e);
            break;
        }
        if (n <= 0) break;
        req.append(buf, (size_t)n);
    }

    bool req_ok = false;
    size_t hdr_end = req.find("\r\n\r\n");
    size_t sep_len = 4;
    if (hdr_end == std::string::npos) {
        hdr_end = req.find("\n\n");
        sep_len = 2;
    }
    if (hdr_end != std::string::npos) {
        std::string head = req.substr(0, hdr_end);
        size_t body_start = hdr_end + sep_len;
        long content_len = 0;
        bool is_post = false;
        std::string req_path;
        std::istringstream hs(head);
        std::string line;
        if (std::getline(hs, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            auto sp1 = line.find(' ');
            if (sp1 != std::string::npos && line.rfind("POST ", 0) == 0) {
                is_post = true;
                auto sp2 = line.find(' ', sp1 + 1);
                req_path = line.substr(
                    sp1 + 1, sp2 == std::string::npos ? std::string::npos
                                                      : sp2 - sp1 - 1);
                auto q = req_path.find('?');
                if (q != std::string::npos) req_path.resize(q);
            }
        }
        while (std::getline(hs, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            auto colon = line.find(':');
            if (colon == std::string::npos) continue;
            std::string k = trimmed(line.substr(0, colon));
            std::string v = trimmed(line.substr(colon + 1));
            for (char &c : k)
                c = (char)std::tolower((unsigned char)c);
            if (k == "content-length") content_len = std::atol(v.c_str());
        }
        if (content_len < 0 || content_len > 200000) content_len = 0;
        while ((long)(req.size() - body_start) < content_len &&
               req.size() < 262144) {
            GError *e = nullptr;
            gssize n = g_socket_receive(sock, buf, sizeof(buf), nullptr, &e);
            if (e) {
                g_error_free(e);
                break;
            }
            if (n <= 0) break;
            req.append(buf, (size_t)n);
        }
        dbg("local http: path=" + req_path + " post=" +
            std::to_string((int)is_post) + " content_len=" +
            std::to_string(content_len) + " req=" +
            std::to_string(req.size()) + " body_start=" +
            std::to_string(body_start));
        if (is_post && content_len > 0 &&
            req.size() >= body_start + (size_t)content_len) {
            std::string body =
                req.substr(body_start, (size_t)content_len);
            if (req_path == "/amae-token") {
                std::string token;
                try {
                    auto j = nlohmann::json::parse(body);
                    token = trimmed(j.value("token", ""));
                } catch (const std::exception &) {
                }
                std::string low = token;
                for (char &c : low)
                    c = (char)std::tolower((unsigned char)c);
                if (low.rfind("bearer ", 0) == 0)
                    token = trimmed(token.substr(7));
                if (token.size() >= 16) {
                    req_ok = self->apply_amae_token(token, "userscript");
                    if (req_ok) self->stop_token_wait();
                } else if (self->token_dialog_status_) {
                    gtk_label_set_text(
                        GTK_LABEL(self->token_dialog_status_),
                        "Userscript прислал некорректный токен.");
                }
            } else if (req_path == "/amae-games") {
                std::vector<std::string> list;
                try {
                    auto j = nlohmann::json::parse(body);
                    auto u = j.find("uuids");
                    if (u != j.end() && u->is_array()) {
                        for (const auto &v : *u) {
                            if (!v.is_string()) continue;
                            std::string s = trimmed(v.get<std::string>());
                            if (s.size() >= 10 && list.size() < 1000)
                                list.push_back(s);
                        }
                    }
                } catch (const std::exception &) {
                }
                dbg("local http games count=" + std::to_string(list.size()));
                if (!list.empty()) {
                    std::string dir = app_home() + "/downloads";
                    g_mkdir_with_parents(dir.c_str(), 0700);
                    std::string path = dir + "/amae-games.txt";
                    std::string content;
                    for (const auto &s : list) content += s + "\n";
                    if (g_file_set_contents(path.c_str(), content.c_str(),
                                            (gssize)content.size(), nullptr))
                        req_ok = true;
                }
            }
        }
    }
    if (req_ok)
        send_reply("200 OK", "{\"ok\":true}");
    else
        send_reply("400 Bad Request", "{\"ok\":false}");
    g_io_stream_close(G_IO_STREAM(conn), nullptr, nullptr);
    g_object_unref(conn);
    if (self->token_listener_ && self->token_cancel_) {
        g_socket_listener_accept_async(self->token_listener_,
                                       self->token_cancel_, on_token_accept,
                                       self);
    }
}

void App::open_majsoul_dialog() {
    GtkWidget *dialog = gtk_dialog_new_with_buttons(
        "Скачать из Mahjong Soul", GTK_WINDOW(window_), GTK_DIALOG_MODAL,
        "Отмена", GTK_RESPONSE_CANCEL, "Скачать", GTK_RESPONSE_ACCEPT, nullptr);
    gtk_window_set_default_size(GTK_WINDOW(dialog), 760, 500);
    GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(box), 12);
    gtk_container_add(GTK_CONTAINER(area), box);
    GtkWidget *label = gtk_label_new(
        "Вставьте ссылки на реплеи (…?paipu=UUID_…) или UUID — по одной на строку,\n"
        "либо укажите ID игрока amae-koromo и глубину. По умолчанию используется\n"
        "сохранённый список UUID (downloads/amae-games.txt) без запроса к amae;\n"
        "свежий список запрашивается только с флажком «Обновить список amae».\n"
        "Нужен токен запасного аккаунта в ~/mahjong-reviewer/majsoul-token.txt");
    gtk_label_set_xalign(GTK_LABEL(label), 0.0);
    gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
    gtk_box_pack_start(GTK_BOX(box), label, FALSE, FALSE, 0);
    GtkWidget *amae_grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(amae_grid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(amae_grid), 8);
    GtkWidget *amae_lbl = gtk_label_new("ID игрока amae-koromo:");
    gtk_label_set_xalign(GTK_LABEL(amae_lbl), 0.0);
    gtk_grid_attach(GTK_GRID(amae_grid), amae_lbl, 0, 0, 1, 1);
    GtkWidget *amae_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(amae_entry),
                                   "по умолчанию 120152999");
    gtk_widget_set_hexpand(amae_entry, TRUE);
    gtk_widget_set_tooltip_text(amae_entry,
                                "Список последних игр через индекс amae-koromo.sapk.ch");
    gtk_entry_set_text(GTK_ENTRY(amae_entry),
                       (amae_player_.empty() ? std::string("120152999")
                                             : amae_player_)
                           .c_str());
    gtk_grid_attach(GTK_GRID(amae_grid), amae_entry, 1, 0, 1, 1);
    GtkWidget *depth_lbl = gtk_label_new("Глубина (последних игр):");
    gtk_label_set_xalign(GTK_LABEL(depth_lbl), 0.0);
    gtk_grid_attach(GTK_GRID(amae_grid), depth_lbl, 0, 1, 1, 1);
    GtkWidget *depth_spin = gtk_spin_button_new_with_range(1, 500, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(depth_spin),
                              std::clamp(amae_depth_, 1, 500));
    gtk_widget_set_tooltip_text(depth_spin, "Сколько последних игр игрока скачать");
    gtk_grid_attach(GTK_GRID(amae_grid), depth_spin, 1, 1, 1, 1);
    GtkWidget *refresh_amae = gtk_check_button_new_with_label(
        "Обновить список amae (нужен токен)");
    gtk_widget_set_tooltip_text(
        refresh_amae,
        "По умолчанию используется сохранённый список UUID из "
        "downloads/amae-games.txt и amae не опрашивается. Отметьте, чтобы "
        "запросить свежий список (например, чтобы увидеть новые игры).");
    gtk_grid_attach(GTK_GRID(amae_grid), refresh_amae, 2, 1, 1, 1);
    GtkWidget *tok_lbl = gtk_label_new("Токен amae-koromo:");
    gtk_label_set_xalign(GTK_LABEL(tok_lbl), 0.0);
    gtk_grid_attach(GTK_GRID(amae_grid), tok_lbl, 0, 2, 1, 1);
    GtkWidget *tok_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(
        GTK_ENTRY(tok_entry),
        "необязательно; иначе берётся из amae-token.txt");
    gtk_widget_set_hexpand(tok_entry, TRUE);
    gtk_grid_attach(GTK_GRID(amae_grid), tok_entry, 1, 2, 1, 1);
    GtkWidget *tok_btns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GtkWidget *get_tok = gtk_button_new_with_label("Получить токен…");
    gtk_widget_set_tooltip_text(
        get_tok, "Открыть amae-koromo в браузере и принять токен автоматически "
                 "(нужен userscript amae-history.user.js в этом браузере)");
    g_signal_connect(get_tok, "clicked", G_CALLBACK(on_get_amae_token), this);
    GtkWidget *stop_tok = gtk_button_new_with_label("Остановить");
    gtk_widget_set_sensitive(stop_tok, FALSE);
    g_signal_connect(stop_tok, "clicked", G_CALLBACK(on_stop_amae_token), this);
    gtk_box_pack_start(GTK_BOX(tok_btns), get_tok, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(tok_btns), stop_tok, FALSE, FALSE, 0);
    gtk_grid_attach(GTK_GRID(amae_grid), tok_btns, 2, 2, 1, 1);
    GtkWidget *tok_sources = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *tok_from_file = gtk_button_new_with_label("Токен из файла…");
    gtk_widget_set_tooltip_text(
        tok_from_file, "Выбрать amae-token.txt, сохранённый из userscript");
    g_signal_connect(tok_from_file, "clicked", G_CALLBACK(on_token_from_file),
                     this);
    GtkWidget *tok_from_clip =
        gtk_button_new_with_label("Вставить токен из буфера");
    gtk_widget_set_tooltip_text(
        tok_from_clip, "Вставить скопированный Authorization: Bearer … или токен");
    g_signal_connect(tok_from_clip, "clicked",
                     G_CALLBACK(on_token_from_clipboard), this);
    gtk_box_pack_start(GTK_BOX(tok_sources), tok_from_file, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(tok_sources), tok_from_clip, FALSE, FALSE, 0);
    gtk_grid_attach(GTK_GRID(amae_grid), tok_sources, 1, 3, 2, 1);
    GtkWidget *tok_status = gtk_label_new(
        "По умолчанию берётся сохранённый список UUID (amae-token не нужен). "
        "Токен нужен только для обновления списка amae; можно получить "
        "автоматически, из файла или из буфера обмена.");
    gtk_label_set_xalign(GTK_LABEL(tok_status), 0.0);
    gtk_label_set_line_wrap(GTK_LABEL(tok_status), TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(tok_status), "dim");
    gtk_grid_attach(GTK_GRID(amae_grid), tok_status, 0, 4, 3, 1);
    GtkWidget *recheck_unavail = gtk_check_button_new_with_label(
        "Перепроверить недоступные (540/541)");
    gtk_widget_set_tooltip_text(
        recheck_unavail,
        "По умолчанию уже помеченные недоступными старые записи не "
        "запрашиваются у сервера. Отметьте, чтобы проверить их снова.");
    gtk_grid_attach(GTK_GRID(amae_grid), recheck_unavail, 0, 5, 3, 1);
    token_dialog_amae_entry_ = amae_entry;
    token_dialog_token_entry_ = tok_entry;
    token_dialog_status_ = tok_status;
    token_dialog_stop_ = stop_tok;
    gtk_box_pack_start(GTK_BOX(box), amae_grid, FALSE, FALSE, 0);
    GtkWidget *file_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *from_file = gtk_button_new_with_label("Из файла…");
    gtk_box_pack_start(GTK_BOX(file_row), from_file, FALSE, FALSE, 0);
    GtkWidget *file_hint =
        gtk_label_new("majsoul-games.txt из userscript или список ссылок");
    gtk_label_set_xalign(GTK_LABEL(file_hint), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(file_hint), "dim");
    gtk_box_pack_start(GTK_BOX(file_row), file_hint, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), file_row, FALSE, FALSE, 0);
    GtkWidget *scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_widget_set_vexpand(scroll, TRUE);
    GtkWidget *view = gtk_text_view_new();
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
    gtk_container_add(GTK_CONTAINER(scroll), view);
    gtk_box_pack_start(GTK_BOX(box), scroll, TRUE, TRUE, 0);
    g_signal_connect(
        from_file, "clicked",
        G_CALLBACK(+[](GtkButton *, gpointer data) {
            GtkWidget *tv = static_cast<GtkWidget *>(data);
            GtkWidget *fc = gtk_file_chooser_dialog_new(
                "Список игр Mahjong Soul", nullptr,
                GTK_FILE_CHOOSER_ACTION_OPEN, "Отмена", GTK_RESPONSE_CANCEL,
                "Открыть", GTK_RESPONSE_ACCEPT, nullptr);
            GtkFileFilter *ff = gtk_file_filter_new();
            gtk_file_filter_set_name(ff, "Текстовые списки");
            gtk_file_filter_add_pattern(ff, "*.txt");
            gtk_file_filter_add_pattern(ff, "*.list");
            gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(fc), ff);
            if (gtk_dialog_run(GTK_DIALOG(fc)) == GTK_RESPONSE_ACCEPT) {
                gchar *fn = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(fc));
                if (fn) {
                    gchar *contents = nullptr;
                    gsize len = 0;
                    if (g_file_get_contents(fn, &contents, &len, nullptr)) {
                        GtkTextBuffer *b =
                            gtk_text_view_get_buffer(GTK_TEXT_VIEW(tv));
                        gtk_text_buffer_set_text(b, contents, (gint)len);
                        g_free(contents);
                    }
                    g_free(fn);
                }
            }
            gtk_widget_destroy(fc);
        }),
        view);
    gtk_widget_show_all(dialog);
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
        GtkTextIter start, end;
        gtk_text_buffer_get_bounds(buf, &start, &end);
        gchar *text = gtk_text_buffer_get_text(buf, &start, &end, FALSE);
        std::vector<std::string> links;
        if (text) {
            std::istringstream in(text);
            std::string line;
            while (std::getline(in, line)) {
                std::string t = trimmed(line);
                if (!t.empty()) links.push_back(t);
            }
            g_free(text);
        }
        std::string amae_id = trimmed(gtk_entry_get_text(GTK_ENTRY(amae_entry)));
        int depth =
            gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(depth_spin));
        std::string amae_token =
            trimmed(gtk_entry_get_text(GTK_ENTRY(tok_entry)));
        bool refresh_amae =
            gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(refresh_amae));
        bool recheck_unavailable = gtk_toggle_button_get_active(
            GTK_TOGGLE_BUTTON(recheck_unavail));
        if (links.empty() && amae_id.empty()) {
            std::string links_path = app_home() + "/downloads/links.txt";
            std::ifstream lf(links_path);
            std::string line;
            while (std::getline(lf, line)) {
                std::string t = trimmed(line);
                if (!t.empty()) links.push_back(t);
            }
        }
        if (links.empty() && amae_id.empty()) {
            stop_token_wait();
            token_dialog_amae_entry_ = nullptr;
            token_dialog_token_entry_ = nullptr;
            token_dialog_status_ = nullptr;
            token_dialog_stop_ = nullptr;
            gtk_widget_destroy(dialog);
            show_error(
                "Укажите ссылку/UUID, файл или ID игрока amae-koromo "
                "(по умолчанию 120152999).");
            return;
        }
        bool settings_changed = false;
        if (!amae_id.empty() && amae_id != amae_player_) {
            amae_player_ = amae_id;
            settings_changed = true;
        }
        if (depth != amae_depth_) {
            amae_depth_ = depth;
            settings_changed = true;
        }
        if (settings_changed) save_settings();
        stop_token_wait();
        token_dialog_amae_entry_ = nullptr;
        token_dialog_token_entry_ = nullptr;
        token_dialog_status_ = nullptr;
        token_dialog_stop_ = nullptr;
        gtk_widget_destroy(dialog);
        start_majsoul_fetch(links, amae_id, depth, amae_token, refresh_amae,
                            recheck_unavailable);
        return;
    }
    stop_token_wait();
    token_dialog_amae_entry_ = nullptr;
    token_dialog_token_entry_ = nullptr;
    token_dialog_status_ = nullptr;
    token_dialog_stop_ = nullptr;
    gtk_widget_destroy(dialog);
}

void App::append_majsoul_log(const std::string &line) {
    std::string dir = app_home() + "/downloads";
    g_mkdir_with_parents(dir.c_str(), 0700);
    std::ofstream f(dir + "/last-fetch.log",
                    std::ios::app | std::ios::binary);
    if (f) f << line << "\n";
}

void App::start_majsoul_fetch(const std::vector<std::string> &links,
                              const std::string &amae_player, int depth,
                              const std::string &amae_token, bool refresh_amae,
                              bool recheck_unavailable) {
    if (majsoul_proc_ || batch_proc_) {
        show_error("Дождитесь завершения текущего разбора или скачивания.");
        return;
    }
    std::string cli = default_mr_fetch();
    if (!exists(cli)) {
        show_error("Не найден mr-fetch. Соберите tools/mr-fetch.");
        return;
    }
    int limit = depth > 0 ? depth : 20;
    {
        std::string dir = app_home() + "/downloads";
        g_mkdir_with_parents(dir.c_str(), 0700);
        std::ofstream f(dir + "/last-fetch.log",
                        std::ios::trunc | std::ios::binary);
        if (f) {
            f << "START amae_player=" << amae_player
              << " count=" << limit << " links=" << links.size()
              << " token=" << (amae_token.empty() ? "file/env" : "dialog")
              << " refresh=" << (refresh_amae ? 1 : 0)
              << " recheck_unavailable=" << (recheck_unavailable ? 1 : 0)
              << "\n";
        }
    }
    std::vector<std::string> args = {cli, "majsoul", "--json"};
    if (!amae_player.empty()) {
        args.push_back("--amae-player");
        args.push_back(amae_player);
        args.push_back("--count");
        args.push_back(std::to_string(limit));
    }
    if (refresh_amae) args.push_back("--refresh-amae");
    if (recheck_unavailable) args.push_back("--recheck-unavailable");
    if (!amae_token.empty()) {
        args.push_back("--amae-token");
        args.push_back(amae_token);
    }
    for (const auto &l : links) args.push_back(l);
    std::vector<const char *> argv;
    for (const auto &a : args) argv.push_back(a.c_str());
    argv.push_back(nullptr);
    GError *err = nullptr;
    GSubprocessLauncher *launcher =
        g_subprocess_launcher_new((GSubprocessFlags)(
            G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE));
    if (!proxy_.empty()) {
        g_subprocess_launcher_setenv(launcher, "HTTPS_PROXY", proxy_.c_str(), TRUE);
        g_subprocess_launcher_setenv(launcher, "HTTP_PROXY", proxy_.c_str(), TRUE);
        g_subprocess_launcher_setenv(launcher, "MR_PROXY", proxy_.c_str(), TRUE);
    }
    majsoul_proc_ = g_subprocess_launcher_spawnv(launcher, argv.data(), &err);
    g_object_unref(launcher);
    if (!majsoul_proc_) {
        std::string msg = err ? err->message : "не удалось запустить mr-fetch";
        if (err) g_error_free(err);
        show_error(msg);
        return;
    }
    majsoul_added_ = 0;
    majsoul_skipped_ = 0;
    majsoul_failed_ = 0;
    majsoul_unavailable_ = 0;
    majsoul_unavailable_skipped_ = 0;
    majsoul_rate_limited_ = false;
    majsoul_error_.clear();
    majsoul_warning_.clear();
    majsoul_proc_done_ = false;
    majsoul_stream_done_ = false;
    majsoul_finished_ = false;
    majsoul_status_ = "Скачивание из Mahjong Soul…";
    majsoul_start_us_ = g_get_monotonic_time();
    majsoul_total_ = !amae_player.empty() ? (size_t)limit : links.size();
    gtk_widget_set_sensitive(batch_start_button_, FALSE);
    gtk_widget_set_sensitive(batch_stop_button_, TRUE);
    if (batch_majsoul_button_) gtk_widget_set_sensitive(batch_majsoul_button_, FALSE);
    batch_log_clear();
    if (!amae_player.empty())
        batch_log_append("Запуск mr-fetch (amae ID " + amae_player +
                         ", глубина " + std::to_string(limit) + ")…");
    else
        batch_log_append("Запуск mr-fetch…");
    if (batch_label_)
        gtk_label_set_text(GTK_LABEL(batch_label_), majsoul_status_.c_str());
    if (majsoul_timer_) g_source_remove(majsoul_timer_);
    majsoul_timer_ = g_timeout_add(200, on_majsoul_timer, this);
    GInputStream *pipe = g_subprocess_get_stdout_pipe(majsoul_proc_);
    majsoul_stream_ = g_data_input_stream_new(pipe);
    g_data_input_stream_set_newline_type(majsoul_stream_,
                                         G_DATA_STREAM_NEWLINE_TYPE_ANY);
    g_data_input_stream_read_line_async(majsoul_stream_, G_PRIORITY_DEFAULT,
                                        nullptr, on_majsoul_stdout, this);
    g_subprocess_wait_async(majsoul_proc_, nullptr, on_majsoul_wait, this);
}

void App::on_batch_majsoul(GtkButton *, gpointer user_data) {
    static_cast<App *>(user_data)->open_majsoul_dialog();
}

void App::on_majsoul_stdout(GObject *source, GAsyncResult *res,
                            gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    GDataInputStream *stream = G_DATA_INPUT_STREAM(source);
    GError *err = nullptr;
    gchar *line =
        g_data_input_stream_read_line_finish_utf8(stream, res, nullptr, &err);
    if (err) g_error_free(err);
    if (!line) {
        self->majsoul_stream_done_ = true;
        if (self->majsoul_stream_) {
            g_object_unref(self->majsoul_stream_);
            self->majsoul_stream_ = nullptr;
        }
        self->maybe_finish_majsoul();
        return;
    }
    std::string text = line;
    g_free(line);
    self->append_majsoul_log(text);
    nlohmann::json ev;
    try {
        ev = nlohmann::json::parse(text);
    } catch (const std::exception &) {
        g_data_input_stream_read_line_async(stream, G_PRIORITY_DEFAULT, nullptr,
                                            on_majsoul_stdout, self);
        return;
    }
    std::string event = ev.value("event", "");
    auto set_status = [&](const std::string &msg) {
        self->majsoul_status_ = msg;
        if (self->batch_label_) {
            long sec = (long)((g_get_monotonic_time() - self->majsoul_start_us_) / 1000000);
            gtk_label_set_text(GTK_LABEL(self->batch_label_),
                               (msg + " · " + std::to_string(sec) + " с").c_str());
        }
    };
    if (event == "start") {
        self->majsoul_total_ = ev.value("total", (int)self->majsoul_total_);
    } else if (event == "log") {
        std::string msg = ev.value("message", "");
        if (!msg.empty()) {
            self->batch_log_append(msg);
            set_status(msg);
        }
    } else if (event == "amae") {
        int games = ev.value("games", 0);
        bool cached = ev.value("cached", false);
        if (games > 0) self->majsoul_total_ = (size_t)games;
        std::string msg;
        if (cached)
            msg = games > 0
                      ? "Сохранённый список amae: " + std::to_string(games) + " игр"
                      : "Сохранённый список amae пуст";
        else
            msg = games > 0
                      ? "amae-koromo: найдено игр — " + std::to_string(games)
                      : "amae-koromo: игры не найдены";
        self->batch_log_append(msg);
        set_status(msg);
    } else if (event == "downloading") {
        int index = ev.value("index", 0);
        int total = ev.value("total", (int)self->majsoul_total_);
        if (total > 0) self->majsoul_total_ = (size_t)total;
        std::string uuid = ev.value("uuid", "");
        std::string msg = "Скачивание " + std::to_string(index) + "/" +
                          std::to_string(total) + ": " + uuid;
        self->batch_log_append(msg);
        set_status(msg);
    } else if (event == "saved") {
        std::string path = ev.value("file", "");
        int rounds = ev.value("rounds", 0);
        if (!path.empty()) {
            self->append_batch_row(path);
            self->majsoul_added_++;
        }
        std::string msg = "Сохранён " + base_name(path) + " (" +
                          std::to_string(rounds) + " раздач)";
        self->batch_log_append(msg);
        set_status("Скачано: " + std::to_string(self->majsoul_added_) + " из " +
                   std::to_string(self->majsoul_total_));
    } else if (event == "skipped") {
        std::string path = ev.value("file", "");
        int rounds = ev.value("rounds", 0);
        if (!path.empty()) self->majsoul_skipped_++;
        std::string msg = "Уже скачан: " + base_name(path) + " (" +
                          std::to_string(rounds) + " раздач)";
        self->batch_log_append(msg);
        set_status("Уже было: " + std::to_string(self->majsoul_skipped_));
    } else if (event == "warning") {
        std::string w = ev.value("message", "");
        if (!w.empty()) {
            if (self->majsoul_warning_.empty())
                self->majsoul_warning_ = w;
            else if (self->majsoul_warning_.find(w) == std::string::npos)
                self->majsoul_warning_ += "\n" + w;
            self->batch_log_append("Предупреждение: " + w);
            set_status("Предупреждение: " + w);
            dbg("majsoul warning: " + w);
        }
    } else if (event == "rate_limit") {
        std::string e = ev.value("error", "");
        self->majsoul_rate_limited_ = true;
        self->batch_log_append(
            "Превышен лимит получения логов Mahjong Soul (540). "
            "Загрузка остановлена; повторите позже." +
            (e.empty() ? std::string() : (" [" + e + "]")));
        set_status("Лимит получения логов — остановлено");
    } else if (event == "unavailable") {
        std::string e = ev.value("error", "");
        std::string uuid = ev.value("uuid", "");
        if (!uuid.empty()) self->majsoul_unavailable_++;
        self->batch_log_append("Недоступно на сервере: " +
                               (uuid.empty() ? e : (uuid + " (" + e + ")")));
        set_status("Недоступно игр: " +
                   std::to_string(self->majsoul_unavailable_));
    } else if (event == "unavailable_cached") {
        std::string uuid = ev.value("uuid", "");
        std::string code = ev.value("code", "540");
        self->majsoul_unavailable_skipped_++;
        if (!uuid.empty())
            self->batch_log_append("Пропущено (ранее недоступно, " + code +
                                   "): " + uuid);
        set_status("Пропущено недоступных: " +
                   std::to_string(self->majsoul_unavailable_skipped_));
    } else if (event == "error") {
        std::string e = ev.value("error", "");
        std::string uuid = ev.value("uuid", "");
        if (self->majsoul_error_.empty())
            self->majsoul_error_ = uuid.empty() ? e : (uuid + ": " + e);
        self->majsoul_failed_++;
        self->batch_log_append("Ошибка: " +
                               (uuid.empty() ? e : (uuid + ": " + e)));
        set_status("Ошибка скачивания");
        dbg("majsoul fetch error: " + e);
    } else if (event == "summary") {
        int saved = ev.value("saved", 0);
        int skipped = ev.value("skipped", 0);
        int errors = ev.value("errors", 0);
        int unavailable = ev.value("unavailable", 0);
        int unavailable_skipped = ev.value("unavailable_skipped", 0);
        bool rate_limited = ev.value("rate_limited", false);
        self->majsoul_failed_ = (size_t)errors;
        self->majsoul_unavailable_ = (size_t)unavailable;
        self->majsoul_unavailable_skipped_ = (size_t)unavailable_skipped;
        self->majsoul_rate_limited_ = rate_limited;
        std::string msg = "Итог: найдено " + std::to_string(self->majsoul_total_) +
                          " · уже было " + std::to_string(skipped) +
                          " · скачано " + std::to_string(saved) +
                          " · ошибок " + std::to_string(errors);
        int unavailable_total = unavailable + unavailable_skipped;
        if (unavailable_total > 0)
            msg += " · недоступно " + std::to_string(unavailable_total);
        if (unavailable_skipped > 0)
            msg += " (пропущено известных: " +
                   std::to_string(unavailable_skipped) + ")";
        if (rate_limited)
            msg += " · остановлено по лимиту (540)";
        self->batch_log_append(msg);
        set_status(msg);
    }
    g_data_input_stream_read_line_async(stream, G_PRIORITY_DEFAULT, nullptr,
                                        on_majsoul_stdout, self);
}

gboolean App::on_majsoul_timer(gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    if (!self->majsoul_proc_) {
        self->majsoul_timer_ = 0;
        return G_SOURCE_REMOVE;
    }
    if (self->batch_progress_)
        gtk_progress_bar_pulse(GTK_PROGRESS_BAR(self->batch_progress_));
    if (self->batch_label_) {
        long sec = (long)((g_get_monotonic_time() - self->majsoul_start_us_) / 1000000);
        std::string msg = self->majsoul_status_.empty() ? "Скачивание…"
                                                        : self->majsoul_status_;
        gtk_label_set_text(GTK_LABEL(self->batch_label_),
                           (msg + " · " + std::to_string(sec) + " с").c_str());
    }
    return G_SOURCE_CONTINUE;
}

void App::on_majsoul_wait(GObject *source, GAsyncResult *res,
                          gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    GError *err = nullptr;
    g_subprocess_wait_finish(G_SUBPROCESS(source), res, &err);
    if (err) g_error_free(err);
    self->majsoul_proc_done_ = true;
    if (self->majsoul_proc_) {
        g_object_unref(self->majsoul_proc_);
        self->majsoul_proc_ = nullptr;
    }
    self->maybe_finish_majsoul();
}

void App::maybe_finish_majsoul() {
    if (!majsoul_proc_done_ || !majsoul_stream_done_ || majsoul_finished_)
        return;
    majsoul_finished_ = true;
    if (majsoul_timer_) {
        g_source_remove(majsoul_timer_);
        majsoul_timer_ = 0;
    }
    gtk_widget_set_sensitive(batch_start_button_, TRUE);
    gtk_widget_set_sensitive(batch_stop_button_, FALSE);
    if (batch_majsoul_button_)
        gtk_widget_set_sensitive(batch_majsoul_button_, TRUE);
    if (batch_label_ && !majsoul_status_.empty())
        gtk_label_set_text(GTK_LABEL(batch_label_), majsoul_status_.c_str());
    batch_refresh_progress();
    std::string log_path = app_home() + "/downloads/last-fetch.log";
    {
        std::ostringstream end;
        end << "END total=" << majsoul_total_ << " skipped=" << majsoul_skipped_
            << " added=" << majsoul_added_ << " failed=" << majsoul_failed_
            << " unavailable=" << majsoul_unavailable_
            << " unavailable_skipped=" << majsoul_unavailable_skipped_
            << " rate_limited=" << (majsoul_rate_limited_ ? 1 : 0);
        append_majsoul_log(end.str());
    }
    std::ostringstream counts;
    counts << "Найдено: " << majsoul_total_
           << " · уже было: " << majsoul_skipped_
           << " · скачано: " << majsoul_added_
           << " · ошибок: " << majsoul_failed_;
    size_t unavailable_total =
        majsoul_unavailable_ + majsoul_unavailable_skipped_;
    if (unavailable_total > 0)
        counts << " · недоступно: " << unavailable_total;
    if (majsoul_rate_limited_)
        counts << " · остановлено по лимиту (540)";
    if (majsoul_added_ == 0 && (majsoul_failed_ > 0 || !majsoul_error_.empty())) {
        std::string err = majsoul_error_.empty() ? "не удалось сохранить новые игры"
                                                  : majsoul_error_;
        if (err.find("10060") != std::string::npos ||
            err.find("407") != std::string::npos ||
            err.find("connect") != std::string::npos ||
            err.find("подключиться") != std::string::npos) {
            err += "\n\nПроверьте прокси в Настройках (Настройки → Прокси) "
                   "или в файле proxy.txt.";
        }
        show_error("Новые игры не скачаны.\n\n" + counts.str() + "\n\n" + err +
                   "\n\nЖурнал: " + log_path);
        return;
    }
    if (majsoul_added_ > 0) {
        g_timeout_add(
            250,
            [](gpointer p) -> gboolean {
                App *a = static_cast<App *>(p);
                if (!a->batch_proc_) a->batch_start();
                return G_SOURCE_REMOVE;
            },
            this);
    }
    if (majsoul_failed_ > 0) {
        std::string extra = "Не удалось скачать игр: " +
                            std::to_string(majsoul_failed_) + "\nЖурнал: " + log_path;
        if (majsoul_warning_.empty()) majsoul_warning_ = extra;
        else majsoul_warning_ += "\n" + extra;
    }
    if (majsoul_rate_limited_) {
        std::string extra =
            "Mahjong Soul: превышен лимит получения логов на аккаунте-загрузчике "
            "(ошибка 540). Уже скачанное сохранено; повторите загрузку позже.\n" +
            counts.str() + "\nЖурнал: " + log_path;
        if (majsoul_warning_.empty()) majsoul_warning_ = extra;
        else majsoul_warning_ = extra + "\n" + majsoul_warning_;
    }
    if (majsoul_unavailable_ > 0) {
        std::string extra =
            "Недоступно на сервере (старые записи, ошибка 541): " +
            std::to_string(majsoul_unavailable_) + "\nЖурнал: " + log_path;
        if (majsoul_warning_.empty()) majsoul_warning_ = extra;
        else majsoul_warning_ += "\n" + extra;
    }
    if (majsoul_unavailable_skipped_ > 0 &&
        (majsoul_failed_ > 0 || majsoul_unavailable_ > 0)) {
        std::string extra =
            "Пропущено уже известных недоступных: " +
            std::to_string(majsoul_unavailable_skipped_) +
            " (перепроверить можно флажком «Перепроверить недоступные»)";
        if (majsoul_warning_.empty()) majsoul_warning_ = extra;
        else majsoul_warning_ += "\n" + extra;
    }
    if (majsoul_added_ == 0 && majsoul_failed_ == 0 &&
        majsoul_unavailable_ > 0) {
        std::string extra = "Новые игры не скачаны: все найденные игры либо уже "
                            "были, либо недоступны на сервере.\n" +
                            counts.str();
        if (majsoul_warning_.empty()) majsoul_warning_ = extra;
        else majsoul_warning_ = extra + "\n" + majsoul_warning_;
    }
    if (!majsoul_warning_.empty()) {
        g_timeout_add(
            450,
            [](gpointer p) -> gboolean {
                App *a = static_cast<App *>(p);
                if (!a->majsoul_warning_.empty())
                    a->show_warning("Скачивание завершено с предупреждением:\n\n" +
                                    a->majsoul_warning_);
                return G_SOURCE_REMOVE;
            },
            this);
    }
}

void App::on_batch_add_files(GtkButton *, gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    GtkWidget *dialog = gtk_file_chooser_dialog_new(
        "Добавить логи", GTK_WINDOW(self->window_), GTK_FILE_CHOOSER_ACTION_OPEN,
        "Отмена", GTK_RESPONSE_CANCEL, "Добавить", GTK_RESPONSE_ACCEPT, nullptr);
    gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(dialog), TRUE);
    GtkFileFilter *f = gtk_file_filter_new();
    gtk_file_filter_set_name(f, "Логи и отчёты");
    gtk_file_filter_add_pattern(f, "*.json");
    gtk_file_filter_add_pattern(f, "*.jsonl");
    gtk_file_filter_add_pattern(f, "*.html");
    gtk_file_filter_add_pattern(f, "*.htm");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), f);
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        GSList *files = gtk_file_chooser_get_filenames(GTK_FILE_CHOOSER(dialog));
        std::vector<std::string> paths;
        for (GSList *it = files; it; it = it->next) {
            paths.push_back(static_cast<char *>(it->data));
            g_free(it->data);
        }
        g_slist_free(files);
        self->batch_add_paths(paths, false);
    }
    gtk_widget_destroy(dialog);
}

void App::on_batch_add_folder(GtkButton *, gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    GtkWidget *dialog = gtk_file_chooser_dialog_new(
        "Добавить папку", GTK_WINDOW(self->window_),
        GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER, "Отмена", GTK_RESPONSE_CANCEL,
        "Добавить", GTK_RESPONSE_ACCEPT, nullptr);
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        gchar *dir = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
        if (dir) {
            self->batch_add_paths({dir}, true);
            g_free(dir);
        }
    }
    gtk_widget_destroy(dialog);
}

void App::on_batch_start(GtkButton *, gpointer user_data) {
    static_cast<App *>(user_data)->batch_start();
}
void App::on_batch_stop(GtkButton *, gpointer user_data) {
    static_cast<App *>(user_data)->batch_stop();
}
void App::on_batch_stats(GtkButton *, gpointer user_data) {
    static_cast<App *>(user_data)->show_stats();
}
void App::on_open_batch(GtkButton *, gpointer user_data) {
    static_cast<App *>(user_data)->show_batch();
}
void App::on_open_stats(GtkButton *, gpointer user_data) {
    static_cast<App *>(user_data)->show_stats();
}
void App::on_open_library(GtkButton *, gpointer user_data) {
    static_cast<App *>(user_data)->show_library();
}
void App::on_overview_refresh(GtkButton *, gpointer user_data) {
    static_cast<App *>(user_data)->load_overview();
}
void App::on_stats_refresh(GtkButton *, gpointer user_data) {
    static_cast<App *>(user_data)->load_stats();
}
void App::on_stats_row_activated(GtkTreeView *, GtkTreePath *path,
                                 GtkTreeViewColumn *, gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    GtkTreeIter it;
    if (gtk_tree_model_get_iter(GTK_TREE_MODEL(self->stats_store_), &it, path))
        self->open_stats_row(&it);
}
void App::on_stats_open(GtkButton *, gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    GtkTreeSelection *sel =
        gtk_tree_view_get_selection(GTK_TREE_VIEW(self->stats_view_));
    GtkTreeModel *model = nullptr;
    GtkTreeIter it;
    if (gtk_tree_selection_get_selected(sel, &model, &it))
        self->open_stats_row(&it);
    else
        self->show_error("Выберите игру в таблице.");
}
void App::on_library_refresh(GtkButton *, gpointer user_data) {
    static_cast<App *>(user_data)->load_library();
}
void App::on_library_filter_changed(GtkWidget *, gpointer user_data) {
    static_cast<App *>(user_data)->fill_library_store();
}
void App::on_library_row_activated(GtkTreeView *view, GtkTreePath *path,
                                   GtkTreeViewColumn *, gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    GtkTreeIter it;
    if (gtk_tree_model_get_iter(GTK_TREE_MODEL(self->library_store_), &it, path))
        self->open_library_row(&it);
}
void App::on_library_open(GtkButton *, gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    GtkTreeSelection *sel =
        gtk_tree_view_get_selection(GTK_TREE_VIEW(self->library_view_));
    GtkTreeModel *model = nullptr;
    GtkTreeIter it;
    if (gtk_tree_selection_get_selected(sel, &model, &it))
        self->open_library_row(&it);
    else
        self->show_error("Выберите игру в таблице.");
}

void App::on_choose_log(GtkButton *, gpointer user_data) {
    static_cast<App *>(user_data)->choose_log();
}
void App::on_open_report(GtkButton *, gpointer user_data) {
    static_cast<App *>(user_data)->choose_report();
}
void App::on_start(GtkButton *, gpointer user_data) {
    static_cast<App *>(user_data)->start_review();
}
void App::on_cancel(GtkButton *, gpointer user_data) {
    static_cast<App *>(user_data)->cancel_review();
}
void App::on_settings(GtkButton *, gpointer user_data) {
    static_cast<App *>(user_data)->open_settings_dialog();
}
void App::on_back(GtkButton *, gpointer user_data) {
    static_cast<App *>(user_data)->go_back();
}
void App::on_tab_toggled(GtkToggleButton *button, gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    if (self->syncing_tabs_) return;
    if (!gtk_toggle_button_get_active(button)) return;
    const char *name =
        static_cast<const char *>(g_object_get_data(G_OBJECT(button), "tab-name"));
    if (name) self->switch_tab(name);
}
void App::on_recent_clicked(GtkButton *b, gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    const char *path = (const char *)g_object_get_data(G_OBJECT(b), "path");
    if (path) self->open_any_file(path, self->page_origin());
}
void App::on_browse_reviewer(GtkButton *, gpointer) {}
void App::on_browse_akochan(GtkButton *, gpointer) {}
void App::on_browse_tactics(GtkButton *, gpointer) {}

gboolean App::on_key_press(GtkWidget *, GdkEventKey *event, gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    bool ctrl = (event->state & GDK_CONTROL_MASK) != 0;
    if (ctrl && (event->keyval == GDK_KEY_o || event->keyval == GDK_KEY_O)) {
        self->choose_log();
        return TRUE;
    }
    if (ctrl && event->keyval == GDK_KEY_comma) {
        self->open_settings_dialog();
        return TRUE;
    }
    if (event->keyval == GDK_KEY_F5) {
        if (!self->running_) self->start_review();
        return TRUE;
    }
    if (event->keyval == GDK_KEY_Escape) {
        if (self->running_)
            self->cancel_review();
        else
            self->go_back();
        return TRUE;
    }
    if (self->stack_ &&
        std::string(gtk_stack_get_visible_child_name(GTK_STACK(self->stack_))) ==
            "report") {
        if (event->keyval == GDK_KEY_Left) {
            self->report_view_->prev_kyoku();
            return TRUE;
        }
        if (event->keyval == GDK_KEY_Right) {
            self->report_view_->next_kyoku();
            return TRUE;
        }
        if (event->keyval == GDK_KEY_n || event->keyval == GDK_KEY_N) {
            self->report_view_->next_error();
            return TRUE;
        }
        if (event->keyval == GDK_KEY_p || event->keyval == GDK_KEY_P) {
            self->report_view_->prev_error();
            return TRUE;
        }
    }
    return FALSE;
}

void App::on_drag_data(GtkWidget *, GdkDragContext *, gint, gint,
                       GtkSelectionData *data, guint, guint, gpointer user_data) {
    App *self = static_cast<App *>(user_data);
    gchar **uris = gtk_selection_data_get_uris(data);
    if (!uris) return;
    std::vector<std::string> paths;
    for (int i = 0; uris[i]; i++) {
        gchar *path = g_filename_from_uri(uris[i], nullptr, nullptr);
        if (path) {
            paths.emplace_back(path);
            g_free(path);
        }
    }
    g_strfreev(uris);
    if (paths.empty()) return;
    const char *page = gtk_stack_get_visible_child_name(GTK_STACK(self->stack_));
    bool on_import = page && std::string(page) == "batch";
    std::error_code ec;
    bool single_file =
        paths.size() == 1 && std::filesystem::is_regular_file(paths[0], ec);
    if (single_file) {
        BackTarget origin = self->page_origin();
        if (origin == BackTarget::Overview) origin = BackTarget::Import;
        self->open_any_file(paths[0], origin);
    } else {
        self->batch_add_paths(paths, true);
        if (!on_import) self->show_batch();
    }
}
