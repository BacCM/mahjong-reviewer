#include <gtk/gtk.h>

#include <cstdlib>
#include <string>
#include <vector>

#include "app.hpp"

#ifdef G_OS_WIN32
#include <windows.h>
extern "C" HRESULT WINAPI SetCurrentProcessExplicitAppUserModelID(PCWSTR);
#endif

namespace {

void ensure_hidden_console() {
#ifdef G_OS_WIN32
    if (GetConsoleWindow() == nullptr) {
        if (AllocConsole()) ShowWindow(GetConsoleWindow(), SW_HIDE);
    }
#endif
}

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

void apply_icon() {
    const char *env = g_getenv("MR_ICON");
    std::string d = exe_dir();
    std::string cwd = g_get_current_dir();
    std::vector<std::string> candidates;
    if (env && *env) candidates.push_back(env);
    for (const std::string &base : {d, d + "/..", d + "/../..", cwd}) {
        candidates.push_back(base + "/icon.png");
        candidates.push_back(base + "/assets/icon.png");
        candidates.push_back(base + "/gui/assets/icon.png");
    }
    for (const auto &p : candidates) {
        if (g_file_test(p.c_str(), G_FILE_TEST_EXISTS)) {
            gtk_window_set_default_icon_from_file(p.c_str(), nullptr);
            break;
        }
    }
}

} // namespace

int main(int argc, char **argv) {
    ensure_hidden_console();
#ifdef G_OS_WIN32
    SetCurrentProcessExplicitAppUserModelID(L"BacCM.MahjongReviewer");
#endif
    gtk_init(&argc, &argv);
    apply_icon();

    App app;
    bool autostart = false;
    bool report_loaded = false;
    bool log_loaded = false;
    bool page_loaded = false;
    bool batch_run = false;
    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "--log" && i + 1 < argc) {
            app.set_log_path(argv[++i]);
            log_loaded = true;
        } else if (arg == "--report" && i + 1 < argc) {
            app.show_report_file(argv[++i]);
            report_loaded = true;
        } else if (arg == "--player" && i + 1 < argc) {
            app.set_player(std::atoi(argv[++i]));
        } else if (arg == "--kyoku" && i + 1 < argc) {
            app.set_kyoku_filter(argv[++i]);
        } else if (arg == "--auto") {
            autostart = true;
        } else if (arg == "--batch") {
            app.open_batch_page();
            page_loaded = true;
        } else if (arg == "--games") {
            app.open_library_page();
            page_loaded = true;
        } else if (arg == "--batch-add" && i + 1 < argc) {
            app.open_batch_page();
            app.queue_batch_path(argv[++i]);
            page_loaded = true;
        } else if (arg == "--batch-run") {
            batch_run = true;
        } else if (arg == "--stats") {
            app.open_stats_page();
            page_loaded = true;
        } else if (!arg.empty() && arg[0] != '-') {
            app.set_log_path(arg);
            log_loaded = true;
        }
    }

    gtk_widget_show_all(app.window());
    if (!autostart && !report_loaded && !log_loaded && !page_loaded)
        app.show_home();
    if (autostart) app.queue_auto_start();
    if (batch_run) app.queue_batch_start();
    gtk_main();
    return 0;
}
