# AGENTS.md

Instructions for coding agents working on UEFITool (the `new_engine` branch and branches off it).

## Environment

This checkout is the **UEFITool RS** fork. It is not pushed to `LongSoft/UEFITool`; commits stay local unless the
user asks for a push. The only remote is `upstream`, with its push URL disabled; add a fork remote first.

All local data stays inside the repository, under `.local/`, which is gitignored:
- `.local/corpus`: real firmware images and their snapshots (`UEFITOOL_CORPUS`);
- `.local/builds`: build trees (`UEFITOOL_BUILDS`);
- `.local/tools`: external tools and virtual environments (`UEFITOOL_CORPUS_TOOLS`);
- `.local/fuzz`: fuzzing campaigns (`UEFITOOL_FUZZ`).

Code, documentation, skills and scripts must not point outside the repository. Never commit or upload anything
under `.local/`.

## What this is

UEFITool parses UEFI firmware images into a tree. The same engine drives three programs:
- the Qt GUI (`UEFITool/`);
- UEFIExtract (`UEFIExtract/`), which dumps the tree and writes reports;
- UEFIFind (`UEFIFind/`), which searches the tree.

The engine is in `common/`. It builds with Qt types (`QByteArray`, `QString`) or with its own replacements
(`ubytearray.h`, `ustring.h` on bstrlib). Every change must work both ways.

- **`ffsparser.cpp`:**
  - images, capsules, vendor update containers (Insyde iFlash, Insyde iFdPacker SFX, AMI BIOS Guard PFAT, AMI
    UCP, Phoenix TDK packer, Dell PFS and Dell ThinOS PKG), Intel descriptors, volumes, files, sections and raw
    areas;
  - BPDT, CPD and IFWI;
  - the AMD PSP parser (`pspParse*`, `parseAMDImage`).
- **Format parsers:** `meparser.cpp`, `nvramparser.cpp` (NVAR, VSS, EVSA, FTW, Phoenix, Insyde, Apple stores)
  and `fitparser.cpp` (FIT, Boot Guard).
- **Kaitai:** `common/ksy/*.ksy` are the sources of the Kaitai parsers in `common/generated/`. Regenerate
  with `python3 kaitai_regenerate.py` and never edit generated files by hand.
- **Physical and Virtual views:** the GUI parses the opened image with `FfsParser::setVirtualViews(false)`, so
  the Physical tree has no synthetic items. The Virtual tree is built separately from the rebuilt image with
  virtual views on, keeps one root per parsed `Types::Image`, and is read-only; extraction is its context-menu
  action. Derived views such as the PFAT full SPI image exist only there. The command-line tools use the physical
  view.
- **Tree:** `treemodel.*` and `treeitem.*`.
  - An item's header, body and tail never change after it is created; there are deliberately no methods to
    update them.
  - Changes to the tree add new items and mark the old ones for removal (item actions), which keeps the tree's
    state easy to reason about and the future builder simpler to write.
  - Parsers create items from the bytes they find; they never rewrite the bytes of one already in the tree.
- **Parsing data:** `parsingdata.h`, read and written with `TreeModel::parsingData` and `setParsingData`.
  - It keeps facts found while parsing an item, such as a volume's empty byte, FFS version, used space or the
    free space cut off its end, or a file's empty byte.
  - The future image builder reads them from there instead of parsing items again.
  - When a parser finds something the builder will need, store it in the item's parsing data, in a field
    without padding before it (the size asserts in `parsingdata.h` guard that).
- **Tree contract:** `parserinvariants.*` checks it on every parsed image:
  - items match their bytes in the image (base, offset and size);
  - children lie in their parent's body, in offset order, and cover it without gaps;
  - no two items overlap.

  A violation is a parser bug.
- **Image reconstruction (`ffsbuilder.*`, `ffsops.*`):** the builder rebuilds images, capsules, regions, volumes,
  files and sections from the items in the tree. Items are still immutable: a replacement is parsed as a new
  item after the old one, the old item is marked `Remove` and the new one `Replace`, and the builder follows the
  actions. Replacing a region, volume, file or section, copying one from another parsed image, inserting a file
  into a volume, and removing a file or section are supported, together
  with recompressing Tiano, EFI 1.1, LZMA, Zlib and GZip sections. Brotli compressed GUIDed sections can't be
  rebuilt. A volume whose files would move refuses to rebuild when a Volume Top File would move with them;
  FIT table addresses are not updated.

## Building

- **GUI and command-line tools:** `cmake -S . -B build && cmake --build build` (Qt 6), or qmake with
  `UEFITool/uefitool.pro` (Qt 5 or Qt 6).
- **UEFIExtract and UEFIFind alone:** `cmake UEFIExtract`, or `meson`.
- **Tests:** a separate CMake project in `tests/`:
  - unit tests (doctest);
  - snapshot, treecheck and Qt model tests over a local firmware corpus;
  - libFuzzer targets;
  - options `UEFITOOL_TESTS_USE_QT`, `UEFITOOL_TESTS_SANITIZE`, `UEFITOOL_TESTS_FUZZ` and `UEFITOOL_CORPUS`.
- **Corpus:** real firmware lives under `.local/corpus`, inside the checkout but gitignored. Never commit or upload it.
- **GUI smoke checks:** `tools/gui-smoke/run.sh [IMAGE]` against the `gui-qt5` build; see its README.

## Rules for code

- **C++11:** the code must keep building with MSVC v141_xp and Qt 5.6.3 for 32-bit Windows. Use no C++14
  library calls, and do size and offset arithmetic on values from the image in 64 bits, because `size_t` is 32
  bits there.
- **Untrusted input:** every size, count and offset comes from an untrusted image. Check it against the data
  before reading, and bound loops and recursion; nesting limits exist for this.
- **Reading image bytes:** read structures through `ByteReader` (`common/bytereader.h`), which checks the
  range, instead of casting pointers into the data. Structures read from images are packed, because image
  data has no alignment; `readUnaligned` is for plain integers.
- **Casts:** write pointer casts as `reinterpret_cast` or `static_cast`, so a search finds them.
- **Kaitai getters** return byte fields by value. Take a copy once instead of calling a getter per byte.
- **Line length:** new code at most 115 columns. Comments are 2 to 4 lines and explain why.
- **Layout:** `.clang-format` holds the style. Format the lines you change with `git clang-format` (the
  harness's `format` command), and leave older lines as they are.
- **Issue numbers:** don't put them in code.
- **Image parsers:** Intel and AMD image parsers run on whole images and capsule bodies, never on the contents
  of FFS files or sections. Treat both vendors alike. The brute-force mode is the exception: there, raw file
  and section bodies are tried as Intel and AMD images first.

## Workflow

The project skills in `.claude/skills/` hold the procedures, with Python scripts for every step:
- `uefitool-harness`: build, check snapshots, review differences, record baselines, run the suites, commit.
- `uefitool-fuzzing`: libFuzzer campaigns, triage, regression images.
- `firmware-samples`: collecting and adding corpus images.

A parser change is done when:
- every snapshot difference it makes is intended and recorded;
- `harness.py lint` reports nothing;
- no corpus image loses a volume or file;
- the plain, Qt and sanitizer suites pass.

Commits:
- one per fix;
- an imperative title, then a prose body explaining the failure, the input that shows it, and the new
  behavior;
- no AI attribution lines;
- commit only when asked, and push or open pull requests only when asked.
