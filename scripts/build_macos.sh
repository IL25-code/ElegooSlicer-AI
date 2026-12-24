#!/bin/bash
# SPDX-License-Identifier: AGPL-3.0-only
# Builds ElegooSlicer AI for macOS (Release), on a Mac. .github/workflows/macos.yml runs the same steps.
# Usage: scripts/build_macos.sh deps|app|tests [arm64|x86_64]     (default: this Mac's architecture)
#   deps   the dependencies, once: deps/build/<arch>
#   app    the app with the MCP bridge: build/<arch>/ElegooSlicer_AI_Mac_<arch>_V<version>.dmg
#   tests  after app: builds and runs the C++ tests (this Mac's architecture only)
# Needs Xcode, Rust, and: brew install ninja gettext automake texinfo libtool pkgconf yasm nasm
# JOBS = compilers at once (default: one per core).
# There is no Apple certificate: the app is signed ad hoc, so macOS blocks its first start (see README.md).
set -euo pipefail
STEP=${1:-}
ARCH=${2:-$(uname -m)}
JOBS=${JOBS:-$(sysctl -n hw.ncpu)}
case $ARCH in
  arm64) TRIPLE=aarch64-apple-darwin ;;
  x86_64) TRIPLE=x86_64-apple-darwin ;;
  *) echo "unknown architecture $ARCH" >&2; exit 2 ;;
esac

cd "$(dirname "$0")/.."
REPO=$PWD
DEPS="$REPO/deps/build/$ARCH/ElegooSlicer_dep"
OUT="$REPO/build/$ARCH"
export CMAKE_POLICY_VERSION_MINIMUM=3.5 # CMake 4, also for the dependencies' own CMake runs
CMAKE_ENV="$REPO/deps/build/cmake-4.3.4" # Boost 1.84 does not configure with Homebrew's CMake 4.5; Elegoo uses 4.3 too
COMMON=(
  -DCMAKE_BUILD_TYPE=Release -DELEGOO_INTERNAL_TESTING=0
  -DCMAKE_OSX_ARCHITECTURES="$ARCH" -DCMAKE_OSX_DEPLOYMENT_TARGET=10.15
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5
)

use_cmake() {
  if [ ! -x "$CMAKE_ENV/bin/cmake" ]; then
    python3 -m venv "$CMAKE_ENV"
    "$CMAKE_ENV/bin/python" -m pip install --quiet --disable-pip-version-check cmake==4.3.4
  fi
  export PATH="$CMAKE_ENV/bin:$PATH"
  cmake --version
}

build_deps() {
  mkdir -p "$DEPS"
  cmake -S deps -B "deps/build/$ARCH" -G Ninja "${COMMON[@]}"
  # -k 0: go on after an error, so that one run shows all of them
  cmake --build "deps/build/$ARCH" --config Release --target deps --parallel "$JOBS" -- -k 0
}

# Elegoo's printer web pages (git-ignored; the same release as scripts/download_web_dep.bat) and the
# translations, which the Windows build makes with tools/msgfmt.exe.
prepare_resources() {
  local web=https://github.com/ELEGOO-3D/elegoo-fdm-web/releases/download/20260625 page dir po lang
  mkdir -p "$OUT"
  for page in lan_service_web cloud_service_web; do
    dir=resources/plugins/elegoolink/web/$page
    [ -d "$dir" ] && continue
    curl -fsSL --retry 3 -o "$OUT/$page.zip" "$web/$page.zip"
    mkdir -p "$dir"
    unzip -oq "$OUT/$page.zip" -d "$dir"
  done
  for po in localization/i18n/*/ElegooSlicer_*.po; do
    lang=$(basename "$(dirname "$po")")
    mkdir -p "resources/i18n/$lang"
    msgfmt --check-format -o "resources/i18n/$lang/ElegooSlicer.mo" "$po"
  done
}

build_app() {
  prepare_resources
  (
    cd tools/aislicer-mcp
    MACOSX_DEPLOYMENT_TARGET=10.15 cargo build --release --locked --target $TRIPLE
  )
  cmake -S . -B "$OUT" -G "Ninja Multi-Config" "${COMMON[@]}" \
    -DCMAKE_PREFIX_PATH="$DEPS/usr/local" -DCMAKE_INSTALL_PREFIX="$OUT/ElegooSlicer" \
    -DBBL_RELEASE_TO_PUBLIC=1 -DELEGOO_ENABLE_DEBUG_OUTPUT=0
  cmake --build "$OUT" --config Release --target ElegooSlicer --parallel "$JOBS" -- -k 0
}

pack_app() {
  local app="$OUT/dmg/ElegooSlicer AI.app" version dmg try
  rm -rf "$OUT/dmg"
  mkdir -p "$OUT/dmg"
  cp -pR "$OUT/src/Release/ElegooSlicer.app" "$app"
  rm "$app/Contents/Resources" # in the build tree a link to resources/
  cp -R resources "$app/Contents/Resources"
  cp "tools/aislicer-mcp/target/$TRIPLE/release/aislicer-mcp" "$app/Contents/MacOS/"
  find "$app" -name .DS_Store -delete
  # CMake may find Homebrew's libraries, which other Macs don't have
  if otool -L "$app/Contents/MacOS/ElegooSlicer" | grep -E '/opt/|/usr/local/'; then
    echo "the app needs the Homebrew libraries above" >&2
    exit 1
  fi
  codesign --force --deep --sign - "$app"
  codesign --verify --deep --strict "$app"

  ln -s /Applications "$OUT/dmg/Applications"
  version=$(/usr/libexec/PlistBuddy -c 'Print CFBundleShortVersionString' "$app/Contents/Info.plist")
  dmg="$OUT/ElegooSlicer_AI_Mac_${ARCH}_V$version.dmg"
  for try in 1 2 3; do # hdiutil sometimes fails with "Resource busy" on CI machines
    hdiutil create -volname "ElegooSlicer AI" -srcfolder "$OUT/dmg" -ov -format UDZO "$dmg" && break
    [ "$try" -lt 3 ]
    sleep 10
  done
  echo "Built $dmg"
}

run_tests() {
  local dir
  cmake -S . -B "$OUT" -DBUILD_TESTS=ON
  for dir in "$OUT"/tests/*/; do # the test programs look for Agora's frameworks where an app has them
    ln -sfn "$DEPS/usr/local/bin" "${dir}Frameworks"
  done
  cmake --build "$OUT" --config Release --parallel "$JOBS" -- -k 0
  ctest --test-dir "$OUT" -C Release --output-on-failure --no-tests=error
}

case $STEP in
  deps) use_cmake; build_deps ;;
  app) use_cmake; build_app; pack_app ;;
  tests) use_cmake; run_tests ;;
  *) sed -n '3,10p' "$0"; exit 2 ;;
esac
