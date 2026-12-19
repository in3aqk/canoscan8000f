#!/bin/sh
# Installs "CanoScan 8000F.app" in /Applications (run it again to update the app).
# The program, its Python environment and the driver go to
# ~/Library/Application Support/CanoScan8000F, so the app does not need this folder any more.
set -e
cd "$(dirname "$0")"
NAME="CanoScan 8000F"
APP="${APP_DIR:-/Applications}/$NAME.app"
ID=io.github.in3aqk.canoscan8000f
VERSION=1.0.0
SUPPORT="$HOME/Library/Application Support/CanoScan8000F"
CANON=CNQL2403_Library.shlb
VENDOR="vendor/extracted/CanoScan 8000F/MacOS X/ScanGear CS/English/Into Lib_CFMSupport/$CANON"

if pgrep -f "$APP/Contents/MacOS/" >/dev/null; then
    echo "The app is open: quit it and run this script again." >&2; exit 1
fi
if [ -e "$APP" ] && [ "$(defaults read "$APP/Contents/Info" CFBundleIdentifier 2>/dev/null)" != "$ID" ]; then
    echo "$APP exists and is not this app: not touching it." >&2; exit 1
fi
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

echo "Driver…"
cmake -S . -B build >/dev/null
cmake --build build --target cs8000f_c >/dev/null
LIB=libcs8000f_c.dylib
cp "build/$LIB" "$WORK/$LIB"
# own copy of libusb, so that Homebrew updates do not break the app
USB=$(otool -L "$WORK/$LIB" | awk '/libusb/ {print $1; exit}')
cp -L "$USB" "$WORK/libusb-1.0.0.dylib"
chmod u+w "$WORK"/*.dylib
install_name_tool -change "$USB" @loader_path/libusb-1.0.0.dylib "$WORK/$LIB" 2>/dev/null
install_name_tool -id @rpath/libusb-1.0.0.dylib "$WORK/libusb-1.0.0.dylib" 2>/dev/null
codesign -f -s - "$WORK"/*.dylib 2>/dev/null

echo "Python environment…"
mkdir -p "$SUPPORT/app" "$SUPPORT/build"
python3 -m venv "$SUPPORT/venv"
PY="$SUPPORT/venv/bin/python3"
"$PY" -m pip install -q --disable-pip-version-check numpy pillow tifffile
"$PY" -c 'import tkinter, numpy, PIL, tifffile'

echo "App…"
B="$WORK/$NAME.app/Contents"
mkdir -p "$B/MacOS" "$B/Resources"
"$PY" macapp/make_icon.py "$WORK/icon.iconset"
iconutil -c icns -o "$B/Resources/icon.icns" "$WORK/icon.iconset"
cat > "$B/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleName</key><string>$NAME</string>
<key>CFBundleDisplayName</key><string>$NAME</string>
<key>CFBundleExecutable</key><string>$NAME</string>
<key>CFBundleIconFile</key><string>icon</string>
<key>CFBundleIdentifier</key><string>$ID</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleShortVersionString</key><string>$VERSION</string>
<key>CFBundleVersion</key><string>$VERSION</string>
<key>NSHighResolutionCapable</key><true/>
</dict></plist>
PLIST
# the launcher embeds the same Python as the environment above
CFG=$("$PY" -c 'import sys,sysconfig; print(sys.base_prefix + "/bin/python%s-config" % sysconfig.get_python_version())')
cc -O2 macapp/launcher.c -o "$B/MacOS/$NAME" $("$CFG" --includes) $("$CFG" --ldflags --embed) \
   -Wl,-rpath,"$("$PY" -c 'import sys; print(sys.base_prefix)')"
codesign -f -s - "$WORK/$NAME.app" 2>/dev/null

cp "$WORK"/*.dylib "$SUPPORT/build/"
cp app/*.py "$SUPPORT/app/"
if [ ! -f "$SUPPORT/$CANON" ]; then
    if [ -f "$VENDOR" ]; then cp "$VENDOR" "$SUPPORT/"
    else echo "Note: copy Canon's $CANON to $SUPPORT (see README)." >&2; fi
fi
rm -rf "$APP"
cp -R "$WORK/$NAME.app" "$APP"
echo "Installed: $APP"
