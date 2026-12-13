#!/usr/bin/env bash
# Builds and runs the small GUI checks against the local gui-qt5 build.
#
#   tools/gui-smoke/run.sh [IMAGE]
#
# Without IMAGE only the Help/context action and dialog check runs. With IMAGE the repair guide topic mapping
# is printed for the item types the image contains. Everything, including the test binaries, stays under
# .local/builds/gui-qt5, so the script never writes outside the repository.

set -euo pipefail

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO=$(CDPATH= cd -- "$HERE/../.." && pwd)
BUILD="${UEFITOOL_GUI_BUILD:-$REPO/.local/builds/gui-qt5}"
OUT="$BUILD/gui-smoke"
CXX="${CXX:-c++}"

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

"$CXX" "${COMMON_FLAGS[@]}" -c "$HERE/gui_smoke.cpp" -o "$OUT/gui_smoke.o"
"$CXX" "${COMMON_FLAGS[@]}" -c "$HERE/map_smoke.cpp" -o "$OUT/map_smoke.o"

OBJECTS=()
for object in "$BUILD"/*.o; do
    case "$object" in
        */uefitool_main.o|*/gui_smoke.o|*/map_smoke.o) continue ;;
    esac
    OBJECTS+=("$object")
done

"$CXX" -flto -o "$OUT/gui_smoke" "$OUT/gui_smoke.o" "${OBJECTS[@]}" "${QT_LIBS[@]}" -lGL -lpthread
"$CXX" -flto -o "$OUT/map_smoke" "$OUT/map_smoke.o" "${OBJECTS[@]}" "${QT_LIBS[@]}" -lGL -lpthread

QT_QPA_PLATFORM=offscreen "$OUT/gui_smoke"
if [ "$#" -ge 1 ]; then
    QT_QPA_PLATFORM=offscreen "$OUT/map_smoke" "$1"
fi
