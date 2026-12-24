#!/usr/bin/env bash
# build_pengvin.sh — Build OStimGTA as a native Linux PengVIn ELF shared library (libostimgta.so).
# Requires g++ (GCC 11+ / C++20) on x86_64 Linux. Does NOT affect Windows build.bat / OStimGTA.asi.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT_DIR="${SCRIPT_DIR}/dist/pengvin/ostimgta"
SDK_INCLUDE="${PENGVIN_SDK_INCLUDE:-${SCRIPT_DIR}/pengvin/include}"
if [[ ! -f "$SDK_INCLUDE/pengvin_mod.h" ]]; then
    echo "PengVIn SDK header missing: $SDK_INCLUDE/pengvin_mod.h" >&2
    exit 1
fi
mkdir -p "${OUT_DIR}"
OBJ_DIR="$(mktemp -d "${SCRIPT_DIR}/dist/pengvin/.build.XXXXXXXX")"
trap 'rm -rf -- "$OBJ_DIR"' EXIT

CXX="${CXX:-g++}"
CXXFLAGS=(
    -std=c++20
    -O2
    -fPIC
    -fno-gnu-unique
    -fvisibility=hidden
    -maccumulate-outgoing-args
    -DOSTIM_PENGVIN
    -I"${SCRIPT_DIR}/pengvin/compat"
    -I"${SDK_INCLUDE}"
    -I"${SCRIPT_DIR}/sdk"
    -I"${SCRIPT_DIR}/src"
    -Wall
    -Wno-unused-function
    -Wno-unused-variable
    -Wno-unknown-pragmas
    -Wno-missing-field-initializers
)

echo "[PengVIn] Compiling pengvin/pengvin_host.cpp..."
"${CXX}" "${CXXFLAGS[@]}" -c "${SCRIPT_DIR}/pengvin/pengvin_host.cpp" -o "${OBJ_DIR}/pengvin_host.o"

echo "[PengVIn] Compiling src/OStimGTA.cpp..."
"${CXX}" "${CXXFLAGS[@]}" -c "${SCRIPT_DIR}/src/OStimGTA.cpp" -o "${OBJ_DIR}/OStimGTA.o"

echo "[PengVIn] Linking libostimgta.so..."
"${CXX}" -shared -fPIC -fno-gnu-unique -Wl,-z,defs \
    "${OBJ_DIR}/pengvin_host.o" "${OBJ_DIR}/OStimGTA.o" \
    -o "${OBJ_DIR}/libostimgta.so" \
    -ldl -lpthread -lm

mv -f "${OBJ_DIR}/libostimgta.so" "${OUT_DIR}/libostimgta.so"
cp -f "${SCRIPT_DIR}/pengvin/mod.toml" "${OUT_DIR}/mod.toml"

echo "[PengVIn] Built ${OUT_DIR}/libostimgta.so"
echo "[PengVIn] Install: copy dist/pengvin/ostimgta/ into your PengVIn mods/ folder, plus your OStimGTA/ assets folder alongside libostimgta.so."
