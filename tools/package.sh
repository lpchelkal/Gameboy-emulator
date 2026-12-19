#!/usr/bin/env bash
set -euo pipefail
build="${1:-build/release}"
out="${2:-dist}"
out="$(mkdir -p "$out" && cd "$out" && pwd)"
case "$(uname -s)" in
  Darwin)
    app="$build/gameboy-color.app"
    test -x "$app/Contents/MacOS/gameboy-color"
    codesign --force --sign - "$app"
    hdiutil create -volname "Game Boy Color" -srcfolder "$app" -ov -format UDZO "$out/GameBoyColor-macOS-$(uname -m).dmg"
    hdiutil verify "$out/GameBoyColor-macOS-$(uname -m).dmg"
    ;;
  Linux)
    case "$(uname -m)" in
      x86_64) arch=x86_64; sha=ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0 ;;
      aarch64) arch=aarch64; sha=f0837e7448a0c1e4e650a93bb3e85802546e60654ef287576f46c71c126a9158 ;;
      *) echo "Unsupported AppImage architecture" >&2; exit 1 ;;
    esac
    temp="$(mktemp -d)"
    trap 'rm -rf "$temp"' EXIT
    stage="$temp/GameBoyColor.AppDir"
    install -Dm755 "$build/gameboy-color" "$stage/usr/bin/gameboy-color"
    for asset in Roboto-Medium.ttf Roboto-LICENSE.txt Roboto-NOTICE.txt; do
      install -Dm644 "$build/$asset" "$stage/usr/bin/$asset"
    done
    install -Dm644 tools/linux/gameboy-color.desktop "$stage/gameboy-color.desktop"
    install -Dm644 tools/linux/gameboy-color.svg "$stage/gameboy-color.svg"
    install -Dm755 tools/linux/AppRun "$stage/AppRun"
    curl --fail --location --silent --show-error --retry 2 -o "$temp/appimagetool" \
      "https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-$arch.AppImage"
    printf "%s  %s\n" "$sha" "$temp/appimagetool" | sha256sum -c
    chmod +x "$temp/appimagetool"
    ARCH="$arch" APPIMAGE_EXTRACT_AND_RUN=1 "$temp/appimagetool" "$stage" "$out/GameBoyColor-Linux-$arch.AppImage"
    ;;
  *) echo "Unsupported platform" >&2; exit 1 ;;
esac
