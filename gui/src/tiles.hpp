#pragma once

#include <gtk/gtk.h>
#include <string>

// Use larger tile images (48x67 instead of 40x56).
void tile_set_large(bool large);
int tile_pixel_width();
int tile_pixel_height();

// Returns a cached pixbuf for an mjai tile code ("1m", "5pr", "E", ...).
GdkPixbuf *tile_pixbuf(const std::string &code, bool highlight = false);

// Returns a GtkImage widget displaying the tile.
GtkWidget *tile_image(const std::string &code, bool highlight = false);
