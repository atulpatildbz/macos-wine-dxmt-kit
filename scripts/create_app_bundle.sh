#!/usr/bin/env bash
# Generate a minimal, ad-hoc signed macOS .app launcher bundle for a Wine + DXMT game.
set -euo pipefail

APP_NAME=""
BUNDLE_ID=""
RUNTIME_DIR=""
PREFIX_DIR=""
GAME_DIR=""
GAME_EXE=""
OVERRIDES="mscoree,mshtml="
ICON_ICNS=""
OUT_DIR="$HOME/Applications"

usage() {
  cat <<EOF
Usage: $0 --name "Game Name" --runtime /path/to/wine --prefix /path/to/prefix \\
          --game-dir "/path/inside/drive_c" --exe game.exe [options]

Options:
  --name NAME          Display name of the .app bundle (required)
  --bundle-id ID       CFBundleIdentifier (default: local.wine.<slug>)
  --runtime DIR        Private Wine root containing bin/wine and lib/ (required)
  --prefix DIR         WINEPREFIX directory (required)
  --game-dir DIR       Working directory of the game (Unix path inside prefix) (required)
  --exe FILE           Executable filename inside --game-dir (required)
  --overrides STR      WINEDLLOVERRIDES value (default: "mscoree,mshtml=")
  --icon FILE          Optional .icns file for the app icon
  --out-dir DIR        Output directory (default: ~/Applications)
EOF
  exit 1
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --name) APP_NAME="$2"; shift 2 ;;
    --bundle-id) BUNDLE_ID="$2"; shift 2 ;;
    --runtime) RUNTIME_DIR="$2"; shift 2 ;;
    --prefix) PREFIX_DIR="$2"; shift 2 ;;
    --game-dir) GAME_DIR="$2"; shift 2 ;;
    --exe) GAME_EXE="$2"; shift 2 ;;
    --overrides) OVERRIDES="$2"; shift 2 ;;
    --icon) ICON_ICNS="$2"; shift 2 ;;
    --out-dir) OUT_DIR="$2"; shift 2 ;;
    -h|--help) usage ;;
    *) echo "Unknown arg: $1" >&2; usage ;;
  esac
done

[[ -n "$APP_NAME" && -n "$RUNTIME_DIR" && -n "$PREFIX_DIR" && -n "$GAME_DIR" && -n "$GAME_EXE" ]] || usage

SLUG="$(printf '%s' "$APP_NAME" | tr '[:upper:]' '[:lower:]' | tr -cd 'a-z0-9')"
EXEC_NAME="$(printf '%s' "$APP_NAME" | tr -cd 'A-Za-z0-9')"
[[ -n "$BUNDLE_ID" ]] || BUNDLE_ID="local.wine.${SLUG}"

APP_PATH="${OUT_DIR}/${APP_NAME}.app"
mkdir -p "${APP_PATH}/Contents/MacOS" "${APP_PATH}/Contents/Resources"

ICON_KEY=""
if [[ -n "$ICON_ICNS" && -f "$ICON_ICNS" ]]; then
  cp -f "$ICON_ICNS" "${APP_PATH}/Contents/Resources/AppIcon.icns"
  ICON_KEY=$'\t<key>CFBundleIconFile</key><string>AppIcon</string>\n'
fi

cat > "${APP_PATH}/Contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleName</key><string>${APP_NAME}</string>
	<key>CFBundleDisplayName</key><string>${APP_NAME}</string>
	<key>CFBundleIdentifier</key><string>${BUNDLE_ID}</string>
	<key>CFBundleExecutable</key><string>${EXEC_NAME}</string>
${ICON_KEY}	<key>CFBundlePackageType</key><string>APPL</string>
	<key>CFBundleVersion</key><string>1.0</string>
	<key>CFBundleShortVersionString</key><string>1.0</string>
	<key>LSMinimumSystemVersion</key><string>13.0</string>
	<key>NSHighResolutionCapable</key><true/>
	<key>LSApplicationCategoryType</key><string>public.app-category.games</string>
	<key>LSSupportsGameMode</key><true/>
	<key>NSAppSleepDisabled</key><true/>
	<key>NSSupportsAutomaticGraphicsSwitching</key><false/>
</dict>
</plist>
EOF

cat > "${APP_PATH}/Contents/MacOS/${EXEC_NAME}" <<EOF
#!/bin/bash
set -e
RUNTIME="${RUNTIME_DIR}"
export WINEPREFIX="${PREFIX_DIR}"
export WINEDLLOVERRIDES="${OVERRIDES}"
export WINEDEBUG=-all
export DXMT_LOG_LEVEL=none
export DXMT_SHADER_CACHE=1
export VK_ICD_FILENAMES=/dev/null
export MVK_CONFIG_LOG_LEVEL=0
if [[ -f "\$RUNTIME/lib/libdxmt_view_fix.dylib" ]]; then
  export DYLD_INSERT_LIBRARIES="\$RUNTIME/lib/libdxmt_view_fix.dylib"
fi
cd "${GAME_DIR}" || { osascript -e 'display alert "${APP_NAME} directory not found"'; exit 1; }
exec "\$RUNTIME/bin/wine" "${GAME_EXE}"
EOF

chmod +x "${APP_PATH}/Contents/MacOS/${EXEC_NAME}"
codesign -f -s - "${APP_PATH}"
echo "Created and signed: ${APP_PATH}"
