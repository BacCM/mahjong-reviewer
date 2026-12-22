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

// Compact tile (20x28) for discards and melds in the table overview.
GtkWidget *tile_image_small(const std::string &code, bool highlight = false);

// Medium tile (32x45) for report hands and candidate rows.
GtkWidget *tile_image_medium(const std::string &code, bool highlight = false);

// Medium tile rotated clockwise by rotation (0/90/180/270 degrees).
GtkWidget *tile_image_medium_rotated(const std::string &code, int rotation,
                                     bool highlight = false);

// Compact tile rotated clockwise by rotation (0/90/180/270 degrees).
GtkWidget *tile_image_small_rotated(const std::string &code, int rotation,
                                    bool highlight = false);

// Compact river tile: optional gold highlight and yellow tsumogiri frame.
GtkWidget *tile_image_small_rotated_marked(const std::string &code,
                                           int rotation, bool highlight,
                                           bool tsumogiri);

// Face-down tile backs (medium 32x45 and small 20x28).
GtkWidget *tile_image_medium_back();
GtkWidget *tile_image_small_back();
GtkWidget *tile_image_small_back_rotated(int rotation);

// Small 1000-point riichi stick used by the table overview, rotated clockwise
// by rotation (0 = horizontal, 90 = vertical).
GtkWidget *riichi_stick_image(int rotation = 0);
