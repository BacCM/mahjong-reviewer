#include "tiles.hpp"

#include <cairo.h>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <vector>

#ifdef G_OS_WIN32
#include <windows.h>
#endif

namespace {

bool g_large = false;

int tile_w() { return g_large ? 50 : 40; }
int tile_h() { return g_large ? 70 : 56; }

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

std::string asset_dir() {
    static std::string cached;
    static bool resolved = false;
    if (resolved) return cached;
    resolved = true;

    std::string d = exe_dir();
    std::string cwd = g_get_current_dir();
    const char *env = g_getenv("MR_TILES");
    std::vector<std::string> candidates;
    if (env && *env) candidates.push_back(env);
    for (const std::string &base : {d, d + "/..", d + "/../..", cwd}) {
        candidates.push_back(base + "/tiles");
        candidates.push_back(base + "/assets/tiles");
        candidates.push_back(base + "/gui/assets/tiles");
    }
    candidates.push_back(
        "D:/fun_files/mahjong/application/gui/assets/tiles");

    for (const auto &c : candidates) {
        std::string probe = c + "/1m.png";
        if (g_file_test(probe.c_str(), G_FILE_TEST_EXISTS)) {
            cached = c;
            return cached;
        }
    }
    return "";
}

std::string file_for_code(const std::string &code) {
    if (code.empty() || code == "?") return "";
    if (code.size() >= 2 && code[0] >= '1' && code[0] <= '9')
        return code; // 1m, 5pr, ...
    if (code.size() == 1) {
        char c = code[0];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        return std::string(1, c);
    }
    return "";
}

void rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r) {
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);
}

void text_centered(cairo_t *cr, const char *text, double cx, double baseline,
                   double size, bool bold, double r, double g, double b) {
    cairo_select_font_face(cr, "sans", CAIRO_FONT_SLANT_NORMAL,
                           bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, size);
    cairo_text_extents_t ext;
    cairo_text_extents(cr, text, &ext);
    cairo_set_source_rgb(cr, r, g, b);
    cairo_move_to(cr, cx - (ext.width / 2 + ext.x_bearing), baseline);
    cairo_show_text(cr, text);
}

// Simple fallback when an asset is missing.
GdkPixbuf *draw_fallback(const std::string &code, bool highlight) {
    int W = tile_w(), H = tile_h();
    cairo_surface_t *surface =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, W, H);
    cairo_t *cr = cairo_create(surface);

    cairo_set_source_rgb(cr, 0.96, 0.95, 0.90);
    rounded_rect(cr, 0.5, 0.5, W - 1, H - 1, 5);
    cairo_fill_preserve(cr);
    if (highlight) {
        cairo_set_source_rgb(cr, 0.85, 0.55, 0.05);
        cairo_set_line_width(cr, 3.0);
    } else {
        cairo_set_source_rgb(cr, 0.3, 0.3, 0.3);
        cairo_set_line_width(cr, 1.0);
    }
    cairo_stroke(cr);

    std::string label = code.empty() ? "?" : code;
    text_centered(cr, label.c_str(), W / 2.0, H / 2.0 + 5, W / 3.0, true, 0.2,
                  0.2, 0.2);
    cairo_destroy(cr);
    GdkPixbuf *pb = gdk_pixbuf_get_from_surface(surface, 0, 0, W, H);
    cairo_surface_destroy(surface);
    return pb;
}

GdkPixbuf *load_asset(const std::string &code, bool highlight) {
    std::string name = file_for_code(code);
    if (name.empty()) return draw_fallback(code, highlight);
    std::string dir = asset_dir();
    if (dir.empty()) return draw_fallback(code, highlight);
    std::string path = dir + "/" + name + ".png";

    int W = tile_w(), H = tile_h();
    GError *err = nullptr;
    GdkPixbuf *pb =
        gdk_pixbuf_new_from_file_at_scale(path.c_str(), W, H, TRUE, &err);
    if (!pb) {
        if (err) g_error_free(err);
        return draw_fallback(code, highlight);
    }
    if (!highlight) return pb;

    // Highlight: keep the artwork, add a gold rounded border on top.
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, W, H);
    cairo_t *cr = cairo_create(surface);
    gdk_cairo_set_source_pixbuf(cr, pb, 0, 0);
    cairo_paint(cr);
    cairo_set_source_rgb(cr, 0.88, 0.58, 0.05);
    cairo_set_line_width(cr, 3.0);
    rounded_rect(cr, 1.5, 1.5, W - 3, H - 3, 5);
    cairo_stroke(cr);
    cairo_destroy(cr);
    g_object_unref(pb);
    GdkPixbuf *out = gdk_pixbuf_get_from_surface(surface, 0, 0, W, H);
    cairo_surface_destroy(surface);
    return out ? out : nullptr;
}

GdkPixbuf *scale_with_border(GdkPixbuf *src, int w, int h, bool highlight) {
    if (!src) return nullptr;
    GdkPixbuf *scaled = gdk_pixbuf_scale_simple(src, w, h, GDK_INTERP_BILINEAR);
    if (!scaled) return nullptr;
    if (highlight) return scaled;
    cairo_surface_t *surface =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t *cr = cairo_create(surface);
    gdk_cairo_set_source_pixbuf(cr, scaled, 0, 0);
    cairo_paint(cr);
    rounded_rect(cr, 0.5, 0.5, w - 1, h - 1, 4.0);
    cairo_set_source_rgba(cr, 0.38, 0.34, 0.29, 0.65);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
    cairo_destroy(cr);
    GdkPixbuf *out = gdk_pixbuf_get_from_surface(surface, 0, 0, w, h);
    cairo_surface_destroy(surface);
    g_object_unref(scaled);
    return out;
}

std::unordered_map<std::string, GdkPixbuf *> &cache() {
    static std::unordered_map<std::string, GdkPixbuf *> c;
    return c;
}

std::unordered_map<std::string, GdkPixbuf *> &small_cache() {
    static std::unordered_map<std::string, GdkPixbuf *> c;
    return c;
}

std::unordered_map<std::string, GdkPixbuf *> &medium_cache() {
    static std::unordered_map<std::string, GdkPixbuf *> c;
    return c;
}

std::unordered_map<std::string, GdkPixbuf *> &rotated_cache() {
    static std::unordered_map<std::string, GdkPixbuf *> c;
    return c;
}

GdkPixbuf *medium_pixbuf(const std::string &code, bool highlight) {
    std::string key = code + (highlight ? "#hl" : "") + (g_large ? "#L" : "#S");
    auto &c = medium_cache();
    auto it = c.find(key);
    if (it != c.end()) return it->second;
    GdkPixbuf *src = tile_pixbuf(code, highlight);
    GdkPixbuf *pb = scale_with_border(src, 32, 45, highlight);
    c[key] = pb;
    return pb;
}

GdkPixbuf *small_pixbuf(const std::string &code, bool highlight) {
    std::string key = code + (highlight ? "#hl" : "") + (g_large ? "#L" : "#S");
    auto &c = small_cache();
    auto it = c.find(key);
    if (it != c.end()) return it->second;
    GdkPixbuf *src = tile_pixbuf(code, highlight);
    GdkPixbuf *pb = scale_with_border(src, 20, 28, highlight);
    c[key] = pb;
    return pb;
}

GdkPixbuf *small_marked_pixbuf(const std::string &code, bool highlight,
                               bool tsumogiri) {
    if (!tsumogiri) return small_pixbuf(code, highlight);
    std::string key = code + (highlight ? "#hl" : "") + "#y" +
                      (g_large ? "#L" : "#S");
    auto &c = small_cache();
    auto it = c.find(key);
    if (it != c.end()) return it->second;
    GdkPixbuf *base = small_pixbuf(code, highlight);
    const int w = 20, h = 28;
    cairo_surface_t *surface =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t *cr = cairo_create(surface);
    gdk_cairo_set_source_pixbuf(cr, base, 0, 0);
    cairo_paint(cr);
    cairo_set_source_rgb(cr, 0.92, 0.76, 0.12);
    cairo_set_line_width(cr, highlight ? 1.6 : 2.0);
    double inset = highlight ? 3.0 : 1.2;
    rounded_rect(cr, inset, inset, w - 2 * inset, h - 2 * inset, 3.0);
    cairo_stroke(cr);
    cairo_destroy(cr);
    GdkPixbuf *pb = gdk_pixbuf_get_from_surface(surface, 0, 0, w, h);
    cairo_surface_destroy(surface);
    c[key] = pb;
    return pb;
}

std::unordered_map<std::string, GdkPixbuf *> &small_rotated_cache() {
    static std::unordered_map<std::string, GdkPixbuf *> c;
    return c;
}

std::unordered_map<std::string, GdkPixbuf *> &back_cache() {
    static std::unordered_map<std::string, GdkPixbuf *> c;
    return c;
}

GdkPixbuf *rotate_pixbuf(GdkPixbuf *base, int rotation) {
    if (!base) return nullptr;
    rotation = ((rotation % 360) + 360) % 360;
    if (rotation == 0) return g_object_ref(base);
    GdkPixbufRotation r = GDK_PIXBUF_ROTATE_CLOCKWISE;
    if (rotation == 180) r = GDK_PIXBUF_ROTATE_UPSIDEDOWN;
    else if (rotation == 270) r = GDK_PIXBUF_ROTATE_COUNTERCLOCKWISE;
    return gdk_pixbuf_rotate_simple(base, r);
}

GdkPixbuf *back_pixbuf(int w, int h) {
    std::string key = std::to_string(w) + "x" + std::to_string(h);
    auto &c = back_cache();
    auto it = c.find(key);
    if (it != c.end()) return it->second;
    cairo_surface_t *surface =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t *cr = cairo_create(surface);
    cairo_set_source_rgb(cr, 0.16, 0.33, 0.47);
    rounded_rect(cr, 0.5, 0.5, w - 1, h - 1, 4.0);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 0.9, 0.86, 0.72, 0.7);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
    rounded_rect(cr, w * 0.18, h * 0.12, w * 0.64, h * 0.76, 3.0);
    cairo_set_source_rgba(cr, 0.85, 0.82, 0.7, 0.4);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
    cairo_move_to(cr, w * 0.22, h * 0.28);
    cairo_line_to(cr, w * 0.78, h * 0.72);
    cairo_move_to(cr, w * 0.78, h * 0.28);
    cairo_line_to(cr, w * 0.22, h * 0.72);
    cairo_stroke(cr);
    cairo_destroy(cr);
    GdkPixbuf *pb = gdk_pixbuf_get_from_surface(surface, 0, 0, w, h);
    cairo_surface_destroy(surface);
    c[key] = pb;
    return pb;
}

std::string tile_tooltip(const std::string &code) {
    std::string name;
    if (code.size() >= 2 && code[0] >= '1' && code[0] <= '9') {
        char suit = code[1];
        const char *s = suit == 'm' ? "ман" : suit == 'p' ? "пин" : "соу";
        name = std::string(1, code[0]) + " " + s;
        if (code.size() >= 3 && code[2] == 'r') name += " (красная)";
    } else if (code == "E") name = "Восточный ветер";
    else if (code == "S") name = "Южный ветер";
    else if (code == "W") name = "Западный ветер";
    else if (code == "N") name = "Северный ветер";
    else if (code == "P") name = "Белый дракон";
    else if (code == "F") name = "Зелёный дракон";
    else if (code == "C") name = "Красный дракон";
    return name;
}

} // namespace

void tile_set_large(bool large) {
    if (g_large == large) return;
    g_large = large;
    for (auto &kv : cache())
        if (kv.second) g_object_unref(kv.second);
    cache().clear();
    for (auto &kv : small_cache())
        if (kv.second) g_object_unref(kv.second);
    small_cache().clear();
    for (auto &kv : medium_cache())
        if (kv.second) g_object_unref(kv.second);
    medium_cache().clear();
    for (auto &kv : rotated_cache())
        if (kv.second) g_object_unref(kv.second);
    rotated_cache().clear();
    for (auto &kv : small_rotated_cache())
        if (kv.second) g_object_unref(kv.second);
    small_rotated_cache().clear();
}

int tile_pixel_width() { return tile_w(); }
int tile_pixel_height() { return tile_h(); }

GdkPixbuf *tile_pixbuf(const std::string &code, bool highlight) {
    std::string key = code + (highlight ? "#hl" : "") + (g_large ? "#L" : "#S");
    auto &c = cache();
    auto it = c.find(key);
    if (it != c.end()) return it->second;
    GdkPixbuf *pb = load_asset(code, highlight);
    c[key] = pb;
    return pb;
}

GtkWidget *tile_image(const std::string &code, bool highlight) {
    GtkWidget *img = gtk_image_new_from_pixbuf(tile_pixbuf(code, highlight));
    gtk_widget_set_valign(img, GTK_ALIGN_CENTER);

    std::string name = tile_tooltip(code);
    if (!name.empty()) gtk_widget_set_tooltip_text(img, name.c_str());
    return img;
}

GtkWidget *tile_image_small(const std::string &code, bool highlight) {
    GdkPixbuf *pb = small_pixbuf(code, highlight);
    GtkWidget *img = gtk_image_new_from_pixbuf(pb);
    gtk_widget_set_valign(img, GTK_ALIGN_CENTER);
    std::string name = tile_tooltip(code);
    if (!name.empty()) gtk_widget_set_tooltip_text(img, name.c_str());
    return img;
}

GtkWidget *tile_image_medium(const std::string &code, bool highlight) {
    GdkPixbuf *pb = medium_pixbuf(code, highlight);
    GtkWidget *img = gtk_image_new_from_pixbuf(pb);
    gtk_widget_set_valign(img, GTK_ALIGN_CENTER);
    std::string name = tile_tooltip(code);
    if (!name.empty()) gtk_widget_set_tooltip_text(img, name.c_str());
    return img;
}

GtkWidget *tile_image_medium_rotated(const std::string &code, int rotation,
                                     bool highlight) {
    rotation = ((rotation % 360) + 360) % 360;
    if (rotation == 0) return tile_image_medium(code, highlight);
    std::string key = code + (highlight ? "#hl" : "") +
                      (g_large ? "#L" : "#S") + "@" + std::to_string(rotation);
    auto &c = rotated_cache();
    auto it = c.find(key);
    GdkPixbuf *pb = nullptr;
    if (it != c.end()) {
        pb = it->second;
    } else {
        GdkPixbuf *base = medium_pixbuf(code, highlight);
        pb = rotate_pixbuf(base, rotation);
        c[key] = pb;
    }
    GtkWidget *img = gtk_image_new_from_pixbuf(pb);
    gtk_widget_set_valign(img, GTK_ALIGN_CENTER);
    std::string name = tile_tooltip(code);
    if (!name.empty()) gtk_widget_set_tooltip_text(img, name.c_str());
    return img;
}

GtkWidget *tile_image_small_rotated(const std::string &code, int rotation,
                                    bool highlight) {
    rotation = ((rotation % 360) + 360) % 360;
    if (rotation == 0) return tile_image_small(code, highlight);
    std::string key = code + (highlight ? "#hl" : "") +
                      (g_large ? "#L" : "#S") + "@" + std::to_string(rotation);
    auto &c = small_rotated_cache();
    auto it = c.find(key);
    GdkPixbuf *pb = nullptr;
    if (it != c.end()) {
        pb = it->second;
    } else {
        GdkPixbuf *base = small_pixbuf(code, highlight);
        pb = rotate_pixbuf(base, rotation);
        c[key] = pb;
    }
    GtkWidget *img = gtk_image_new_from_pixbuf(pb);
    gtk_widget_set_valign(img, GTK_ALIGN_CENTER);
    std::string name = tile_tooltip(code);
    if (!name.empty()) gtk_widget_set_tooltip_text(img, name.c_str());
    return img;
}

GtkWidget *tile_image_small_rotated_marked(const std::string &code,
                                           int rotation, bool highlight,
                                           bool tsumogiri) {
    if (!tsumogiri)
        return tile_image_small_rotated(code, rotation, highlight);
    rotation = ((rotation % 360) + 360) % 360;
    GdkPixbuf *pb = nullptr;
    if (rotation == 0) {
        pb = small_marked_pixbuf(code, highlight, true);
    } else {
        std::string key = code + (highlight ? "#hl" : "") + "#y" +
                          (g_large ? "#L" : "#S") + "@" +
                          std::to_string(rotation);
        auto &c = small_rotated_cache();
        auto it = c.find(key);
        if (it != c.end()) {
            pb = it->second;
        } else {
            GdkPixbuf *base = small_marked_pixbuf(code, highlight, true);
            pb = rotate_pixbuf(base, rotation);
            c[key] = pb;
        }
    }
    GtkWidget *img = gtk_image_new_from_pixbuf(pb);
    gtk_widget_set_valign(img, GTK_ALIGN_CENTER);
    std::string name = tile_tooltip(code);
    if (!name.empty()) gtk_widget_set_tooltip_text(img, name.c_str());
    return img;
}

GtkWidget *tile_image_medium_back() {
    GtkWidget *img = gtk_image_new_from_pixbuf(back_pixbuf(32, 45));
    gtk_widget_set_valign(img, GTK_ALIGN_CENTER);
    return img;
}

GtkWidget *tile_image_small_back() {
    GtkWidget *img = gtk_image_new_from_pixbuf(back_pixbuf(20, 28));
    gtk_widget_set_valign(img, GTK_ALIGN_CENTER);
    return img;
}

GtkWidget *tile_image_small_back_rotated(int rotation) {
    rotation = ((rotation % 360) + 360) % 360;
    if (rotation == 0) return tile_image_small_back();
    std::string key = "back#" + std::to_string(rotation);
    auto &c = small_rotated_cache();
    auto it = c.find(key);
    GdkPixbuf *pb = nullptr;
    if (it != c.end()) {
        pb = it->second;
    } else {
        pb = rotate_pixbuf(back_pixbuf(20, 28), rotation);
        c[key] = pb;
    }
    GtkWidget *img = gtk_image_new_from_pixbuf(pb);
    gtk_widget_set_valign(img, GTK_ALIGN_CENTER);
    return img;
}

namespace {

GdkPixbuf *riichi_stick_pixbuf() {
    static GdkPixbuf *cached = nullptr;
    if (cached) return cached;
    const int w = 36, h = 12;
    cairo_surface_t *surface =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t *cr = cairo_create(surface);

    // Subtle drop shadow.
    rounded_rect(cr, 1.5, 2.5, w - 3.0, 9.0, 4.5);
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.18);
    cairo_fill(cr);

    // Ivory body with a dark rim and a small highlight.
    rounded_rect(cr, 1.0, 1.0, w - 2.0, 9.0, 4.5);
    cairo_set_source_rgb(cr, 0.97, 0.95, 0.89);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 0.34, 0.31, 0.26, 0.9);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
    cairo_move_to(cr, 5.0, 2.7);
    cairo_line_to(cr, w - 5.0, 2.7);
    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.85);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    // Red 1000-point dot in the center.
    cairo_arc(cr, w / 2.0, 5.5, 2.1, 0, 2 * M_PI);
    cairo_set_source_rgb(cr, 0.76, 0.19, 0.16);
    cairo_fill(cr);

    cairo_destroy(cr);
    cached = gdk_pixbuf_get_from_surface(surface, 0, 0, w, h);
    cairo_surface_destroy(surface);
    return cached;
}

} // namespace

GtkWidget *riichi_stick_image(int rotation) {
    rotation = ((rotation % 360) + 360) % 360;
    GdkPixbuf *pb = riichi_stick_pixbuf();
    if (rotation != 0) {
        static GdkPixbuf *vertical = nullptr;
        static GdkPixbuf *upside_down = nullptr;
        if (rotation == 90 || rotation == 270) {
            if (!vertical)
                vertical = gdk_pixbuf_rotate_simple(
                    pb, GDK_PIXBUF_ROTATE_CLOCKWISE);
            pb = vertical;
        } else if (rotation == 180) {
            if (!upside_down)
                upside_down = gdk_pixbuf_rotate_simple(
                    pb, GDK_PIXBUF_ROTATE_UPSIDEDOWN);
            pb = upside_down;
        }
    }
    GtkWidget *img = gtk_image_new_from_pixbuf(pb);
    gtk_widget_set_valign(img, GTK_ALIGN_CENTER);
    return img;
}
