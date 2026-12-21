#!/usr/bin/env bash
# Best-effort portable Windows bundle: GTK runtime + mjai-reviewer + akochan.
set -e
export PATH=/mingw64/bin:/usr/bin:/bin:$PATH

ROOT=/d/fun_files/mahjong/application
DIST="$ROOT/dist"
BIN="$DIST/bin"

rm -rf "$DIST"
mkdir -p "$BIN"

# --- app + engine ---
cp "$ROOT/gui/build/mahjong-reviewer-gtk.exe" "$BIN/"
cp "$ROOT/third_party/mjai-reviewer/target/release/mjai-reviewer.exe" "$BIN/"
cp "$ROOT/third_party/mjai-reviewer/tactics.json" "$BIN/"
cp "$ROOT/gui/assets/icon.png" "$BIN/"
cp "$ROOT/gui/assets/app.ico" "$BIN/"
if [ -f "$ROOT/tools/mr-import/target/release/mr-import.exe" ]; then
    cp "$ROOT/tools/mr-import/target/release/mr-import.exe" "$BIN/"
fi
if [ -f "$ROOT/tools/mr-batch/target/release/mr-batch.exe" ]; then
    cp "$ROOT/tools/mr-batch/target/release/mr-batch.exe" "$BIN/"
fi
if [ -f "$ROOT/tools/mr-fetch/target/release/mr-fetch.exe" ]; then
    cp "$ROOT/tools/mr-fetch/target/release/mr-fetch.exe" "$BIN/"
fi

# --- browser userscript for collecting Mahjong Soul game UUIDs ---
if [ -f "$ROOT/tools/majsoul-userscript/majsoul-history.user.js" ]; then
    mkdir -p "$DIST/userscripts"
    cp "$ROOT/tools/majsoul-userscript/majsoul-history.user.js" "$DIST/userscripts/"
fi

mkdir -p "$BIN/akochan"
cp "$ROOT/third_party/akochan/system.exe" "$BIN/akochan/"
cp "$ROOT/third_party/akochan/ai.dll" "$BIN/akochan/"
cp -r "$ROOT/third_party/akochan/params" "$BIN/akochan/"

# --- tile images ---
mkdir -p "$BIN/tiles"
cp "$ROOT/gui/assets/tiles"/*.png "$BIN/tiles/"

copy_dlls() {
    local exe="$1"
    local dest="${2:-$BIN}"
    ldd "$exe" 2>/dev/null | awk '/\/mingw64\/bin\/.*\.dll/{print $3}' | sort -u |
        while read -r dll; do
            [ -f "$dest/$(basename "$dll")" ] || cp "$dll" "$dest/"
        done
}

copy_dlls "$BIN/mahjong-reviewer-gtk.exe"
copy_dlls "$BIN/mjai-reviewer.exe"
copy_dlls "$BIN/akochan/system.exe" "$BIN/akochan"
copy_dlls "$BIN/akochan/ai.dll" "$BIN/akochan"

# --- gdk-pixbuf loaders (png/svg) ---
LOADERS="$DIST/lib/gdk-pixbuf-2.0/2.10.0/loaders"
mkdir -p "$LOADERS"
cp /mingw64/lib/gdk-pixbuf-2.0/2.10.0/loaders/*.dll "$LOADERS/"
for f in "$LOADERS"/*.dll; do copy_dlls "$f"; done
GDK_PIXBUF_MODULEDIR="$LOADERS" gdk-pixbuf-query-loaders > "$DIST/lib/gdk-pixbuf-2.0/2.10.0/loaders.cache"

# --- GSettings schemas (essential) ---
mkdir -p "$DIST/share/glib-2.0/schemas"
cp /mingw64/share/glib-2.0/schemas/gschemas.compiled "$DIST/share/glib-2.0/schemas/"

# --- GLib spawn helpers (required by GSubprocess on Windows) ---
cp /mingw64/bin/gspawn-*.exe "$BIN/" 2>/dev/null || true

# --- icons (optional but nice for dialogs) ---
if [ -d /mingw64/share/icons/Adwaita ]; then
    mkdir -p "$DIST/share/icons"
    cp -r /mingw64/share/icons/Adwaita "$DIST/share/icons/"
fi

cat > "$DIST/run.bat" <<'EOF'
@echo off
start "" "%~dp0bin\mahjong-reviewer-gtk.exe" %*
EOF

echo "OK: $DIST"
du -sh "$DIST"
