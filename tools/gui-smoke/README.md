# GUI smoke checks

Small checks that the GUI builds the repair guide entries and that the guide topics match parsed items. They
use the local `gui-qt5` build and write their binaries under `.local/builds/gui-qt5/gui-smoke`, so nothing
leaves the repository.

```sh
python3 -I .claude/skills/uefitool-harness/scripts/harness.py build --only gui-qt5
tools/gui-smoke/run.sh
tools/gui-smoke/run.sh .local/corpus/images/ucp-hp-083C6F24.exe
```

The first form checks the Help menu action, the tree context action and that the dialogs construct. The
variable editor smoke constructs an empty tree and, with an image, counts the setup forms and NVRAM variables
and edits a known fixed-size setting in memory. The second form also prints the topic chosen for NVRAM, PSP, ME,
padding and file items that the image contains, and checks the Physical/Virtual split, the Virtual context menu,
derived/changed badges and the only-changes filter. Add `--edit` after the image to replace one file body and
verify the changed-item badges and filter.

`run.sh` uses `UEFITOOL_GUI_BUILD` to find another GUI build, and `QMAKE` for the Qt 5 qmake when `pkg-config`
has no `Qt5Widgets`.
