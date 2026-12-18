#!/usr/bin/env bash
# Builds and runs the small GUI checks against the local gui-qt5 build.
#
#   tools/gui-smoke/run.sh [IMAGE]
#
# Without IMAGE only the Help/context action and dialog check runs. With IMAGE the repair guide topic mapping
# is printed for the item types the image contains. Everything, including the test binaries, stays under
# the build directory, so the script never writes into the source tree.

set -euo pipefail

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO=$(CDPATH= cd -- "$HERE/../.." && pwd)
BUILD="${UEFITOOL_GUI_BUILD:-${UEFITOOL_BUILDS:-$HOME/UEFITool-builds}/gui-qt5}"
OUT="$BUILD/gui-smoke"
STAMP="$OUT/.built"
CXX="${CXX:-c++}"
LTO_JOBS="${LTO_JOBS:-$(nproc)}"
FORCE_REBUILD=0
if [ "${1:-}" = "--rebuild" ]; then
    FORCE_REBUILD=1
    shift
fi

if [ ! -f "$BUILD/Makefile" ]; then
    echo "no gui-qt5 build at $BUILD; run:" >&2
    echo "  python3 -I .claude/skills/uefitool-harness/scripts/harness.py build --only gui-qt5" >&2
    exit 2
fi

mkdir -p "$OUT"

if command -v pkg-config >/dev/null 2>&1 && pkg-config --exists Qt5Widgets; then
    read -r -a QT_CFLAGS <<< "$(pkg-config --cflags Qt5Widgets)"
    read -r -a QT_LIBS <<< "$(pkg-config --libs Qt5Widgets)"
else
    QMAKE="${QMAKE:-qmake-qt5}"
    QT_HEADERS=$("$QMAKE" -query QT_INSTALL_HEADERS)
    QT_LIBS_DIR=$("$QMAKE" -query QT_INSTALL_LIBS)
    QT_CFLAGS=(-DQT_CORE_LIB -DQT_GUI_LIB -DQT_WIDGETS_LIB
               -I"$QT_HEADERS" -I"$QT_HEADERS/QtWidgets" -I"$QT_HEADERS/QtGui" -I"$QT_HEADERS/QtCore")
    QT_LIBS=(-L"$QT_LIBS_DIR" -lQt5Widgets -lQt5Gui -lQt5Core)
fi

COMMON_FLAGS=(-std=gnu++11 -flto -fPIC "${QT_CFLAGS[@]}"
              -I"$REPO/UEFITool" -I"$REPO/UEFITool/QHexView/include" -I"$REPO/common" -I"$BUILD")

NEEDS_BUILD=$FORCE_REBUILD
if [ "$NEEDS_BUILD" -eq 0 ]; then
    if [ ! -f "$STAMP" ] || [ ! -x "$OUT/gui_smoke" ] || [ ! -x "$OUT/map_smoke" ] \
        || [ ! -x "$OUT/virtual_smoke" ] || [ ! -x "$OUT/variable_smoke" ]; then
        NEEDS_BUILD=1
    else
        for source in "$HERE"/*.cpp "$BUILD"/Makefile; do
            if [ "$source" -nt "$STAMP" ]; then NEEDS_BUILD=1; break; fi
        done
        if [ "$NEEDS_BUILD" -eq 0 ]; then
            for object in "$BUILD"/*.o; do
                if [ "$object" -nt "$STAMP" ]; then NEEDS_BUILD=1; break; fi
            done
        fi
    fi
fi

if [ "$NEEDS_BUILD" -eq 1 ]; then
    "$CXX" "${COMMON_FLAGS[@]}" -c "$HERE/gui_smoke.cpp" -o "$OUT/gui_smoke.o"
    "$CXX" "${COMMON_FLAGS[@]}" -c "$HERE/map_smoke.cpp" -o "$OUT/map_smoke.o"
    "$CXX" "${COMMON_FLAGS[@]}" -c "$HERE/virtual_smoke.cpp" -o "$OUT/virtual_smoke.o"
    "$CXX" "${COMMON_FLAGS[@]}" -c "$HERE/variable_smoke.cpp" -o "$OUT/variable_smoke.o"

    OBJECTS=()
    for object in "$BUILD"/*.o; do
        case "$object" in
            */uefitool_main.o|*/gui_smoke.o|*/map_smoke.o|*/virtual_smoke.o|*/variable_smoke.o) continue ;;
        esac
        OBJECTS+=("$object")
    done

    "$CXX" -flto=${LTO_JOBS} -o "$OUT/gui_smoke" "$OUT/gui_smoke.o" "${OBJECTS[@]}" "${QT_LIBS[@]}" -lGL -lpthread
    "$CXX" -flto=${LTO_JOBS} -o "$OUT/map_smoke" "$OUT/map_smoke.o" "${OBJECTS[@]}" "${QT_LIBS[@]}" -lGL -lpthread
    "$CXX" -flto=${LTO_JOBS} -o "$OUT/virtual_smoke" "$OUT/virtual_smoke.o" "${OBJECTS[@]}" "${QT_LIBS[@]}" -lGL -lpthread
    "$CXX" -flto=${LTO_JOBS} -o "$OUT/variable_smoke" "$OUT/variable_smoke.o" "${OBJECTS[@]}" "${QT_LIBS[@]}" -lGL -lpthread
    touch "$STAMP"
fi

QT_QPA_PLATFORM=offscreen "$OUT/gui_smoke"
QT_QPA_PLATFORM=offscreen "$OUT/variable_smoke"
if [ "$#" -ge 1 ]; then
    QT_QPA_PLATFORM=offscreen "$OUT/map_smoke" "$1"
    QT_QPA_PLATFORM=offscreen "$OUT/virtual_smoke" "$1" "${@:2}"
    QT_QPA_PLATFORM=offscreen "$OUT/variable_smoke" "$1"
fi
