#!/bin/bash
# SPDX-License-Identifier: AGPL-3.0-only
# Builds ElegooSlicer AI (Release, x64) with its tests: the dependencies the first time, the printer web
# pages if missing, then the app. Run from Git Bash; output in deps/build and build.
# Usage: scripts/build_windows.sh [--deps] [--fresh | --no-configure]
#   --deps          rebuild the dependencies even if deps/build/ElegooSlicer_dep exists
#   --fresh         configure the app from scratch (cmake --fresh: new CMakeCache.txt and CMakeFiles)
#   --no-configure  skip the app's CMake configure (rebuild only)
# RAM: MP = compiler processes per project (cl /MP), JOBS = projects built at once (MSBuild -m).
# The defaults MP=4 JOBS=1 stay under 24 GB; with less RAM use e.g. MP=2 scripts/build_windows.sh
set -euo pipefail
MP=${MP:-4}
JOBS=${JOBS:-1}
DEPS_AGAIN=0 CONFIGURE=1 FRESH=
for a in "$@"; do
  case $a in
    --deps) DEPS_AGAIN=1 ;;
    --fresh) FRESH=--fresh ;;
    --no-configure) CONFIGURE=0 ;;
    *) echo "unknown option $a" >&2; exit 2 ;;
  esac
done

cd "$(dirname "$0")/.."
REPO=$(pwd -W)
DEPS="$REPO/deps/build/ElegooSlicer_dep"
VS=$("/c/Program Files (x86)/Microsoft Visual Studio/Installer/vswhere.exe" -latest -products '*' \
     -version '[17,18)' -property installationPath | tr -d '\r')
[ -n "$VS" ] || { echo "Visual Studio 2022 not found" >&2; exit 1; }
export PATH="$(cygpath "$VS")/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin:$PATH"
export CMAKE_POLICY_VERSION_MINIMUM=3.5
unset CMAKE_BUILD_PARALLEL_LEVEL

if [ $DEPS_AGAIN = 1 ] || [ ! -d "$DEPS/usr/local" ]; then
  (
    # OpenSSL's build needs Strawberry Perl, not the perl of Git for Windows.
    export PATH="${STRAWBERRY_PERL:-/c/Strawberry/perl/bin}:$PATH"
    mkdir -p deps/build && cd deps/build
    cmake .. -G "Visual Studio 17 2022" -A x64 -DDESTDIR="$DEPS" -DCMAKE_BUILD_TYPE=Release \
      -DDEP_DEBUG=OFF -DORCA_INCLUDE_DEBUG_INFO=OFF -DELEGOO_INTERNAL_TESTING=0
    # one dependency at a time, MP jobs inside it
    CMAKE_BUILD_PARALLEL_LEVEL=$MP CL_MPCount=1 cmake --build . --config Release --target deps -- -m:1
  )
fi

# Elegoo's printer web pages (git-ignored), from their public elegoo-fdm-web release.
[ -d resources/plugins/elegoolink/web/cloud_service_web ] || cmd //c 'scripts\download_web_dep.bat'

mkdir -p build && cd build
if [ $CONFIGURE = 1 ]; then
  cmake .. $FRESH -G "Visual Studio 17 2022" -A x64 -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTS=ON \
    -DCMAKE_PREFIX_PATH="$DEPS/usr/local" -DCMAKE_INSTALL_PREFIX=./ElegooSlicer \
    -DELEGOO_INTERNAL_TESTING=0 -DBBL_RELEASE_TO_PUBLIC=1 -DELEGOO_ENABLE_DEBUG_OUTPUT=0
fi
CL_MPCount=$MP cmake --build . --config Release -- -m:$JOBS -p:CL_MPCount=$MP -v:m
echo "Built $REPO/build/src/Release/elegoo-ai-slicer.exe"
