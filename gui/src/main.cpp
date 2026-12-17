#include <gtk/gtk.h>

#include <cstdlib>
#include <string>

#include "app.hpp"

#ifdef G_OS_WIN32
#include <windows.h>
#endif

namespace {

void ensure_hidden_console() {
#ifdef G_OS_WIN32
    if (GetConsoleWindow() == nullptr) {
        if (AllocConsole()) ShowWindow(GetConsoleWindow(), SW_HIDE);
    }
#endif
}

} // namespace

int main(int argc, char **argv) {
    ensure_hidden_console();
    gtk_init(&argc, &argv);

    App app;
    bool autostart = false;
    bool report_loaded = false;
    bool log_loaded = false;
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
        } else if (!arg.empty() && arg[0] != '-') {
            app.set_log_path(arg);
            log_loaded = true;
        }
    }

    gtk_widget_show_all(app.window());
    if (!autostart && !report_loaded && !log_loaded) app.show_home();
    if (autostart) app.queue_auto_start();
    gtk_main();
    return 0;
}
