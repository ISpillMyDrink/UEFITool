# UEFITool RS

UEFITool RS is a repair-shop fork of UEFITool, a viewer and editor of firmware images conforming to UEFI Platform
Interface (PI) Specifications. The fork stays local and is not pushed to the upstream repository. The command-line
tool names and the engine keep the `UEFITool` names for compatibility.

![UEFITool RS icon](UEFITool/icons/uefitool_64x64.png "UEFITool RS icon")


## Very Brief Introduction to UEFI

Unified Extensible Firmware Interface or UEFI is a post-BIOS firmware specification originally written by Intel for Itanium architecture and then adapted for X86 systems.  
The first EFI-compatible x86 firmwares were used on Apple Macintosh systems in 2006, PC motherboard vendors started putting UEFI-compatible firmwares on their boards in 2011.  
Today there are numerous systems using UEFI-compatible firmware including PCs, Intel-based Macs, Tablets and Smartphones on x86, x86-64, arm64 and RISC-V architectures.  
More information on UEFI is available on [UEFI Forum official site](https://uefi.org/faq) and in [Wikipedia](https://en.wikipedia.org/wiki/Unified_Extensible_Firmware_Interface).  
  
## Very Brief Introduction to UEFITool

UEFITool is a cross-platform open source application written in C++/Qt, that parses UEFI-compatible firmware image into a tree structure, verifies its integrity and provides a GUI to manipulate its elements.  
Project development started in the middle of 2013 because of the lack of cross-platform open source utilities for tinkering with UEFI images.  

In the beginning of 2015 the major refactoring round was started to make the program compatible with newer UEFI features including FFSv3 volumes and fixed image elements. 
The new engine (NE) is released as versions A1 and newer, with the following features still missing:
* Console tools for image modification (UEFIPatch and UEFIReplace exist only for the old engine)

The missing parts are in development.

## Image editing

The new engine can rebuild an image in the tree after items were replaced or removed, and save the result:
* **Replace** a region, volume, file or section as is, or replace the body of a file or section with another file. Every region type has a replacement path, including EC and microcode regions.
* **Replace with item from image** copies a region, volume, file or section from another parsed image: the donor is opened in a tree dialog, only the same item type can be picked, and a different subtype is confirmed before the copy.
* **Insert an FFS file** into a volume, before an existing file or before its free space. The file header checksum, sizes and body checksums are rebuilt, the volume aligns it and the free space absorbs it; inserting before a Volume Top File is refused.
* **Remove** a file or section. The freed space becomes free space at the end of its volume, and the image keeps its size.
* **Erase in place** fills a file or section with the volume's empty byte and keeps its size, so every later offset, VTF address and FIT target stays where it was.
* **Patch bytes** in the full or body hex view of a volume, file, section or region, and apply the patch through the same parser the builder uses.
* **Rebuild** marks an item and its parents for reconstruction without changing anything else.
* **Save modified image** writes the rebuilt image to a file, recalculating file and volume checksums and recompressing LZMA and Tiano compressed sections. The result is parsed again and checked before it is written: parser status, tree invariants and item count must hold, and the protected ranges and Boot Guard structures are compared with the opened image.
* **File > Identity information** decodes the MSDM Windows product key, SMBIOS BIOS/system/baseboard/chassis/OEM fields and the GbE MAC, with their image offsets and source items, and copies one value or the whole table.
* **Transplant block from image** copies a GbE region, EC region or padding block from another parsed image. A GbE transplant keeps the checksum-valid donor bank, fills the spare bank with it and repairs both NVM checksums to 0xBABA; the status bar reports the target and donor offsets.
* **File > Compare with image** lists the items added, removed, moved or changed between the opened image and another parsed image, by base address or tree path, with Copy all.

The image keeps its size, as flash images must. Replacing with larger data is possible when the free space of the volume has room for it. Sections compressed with Brotli can't be rebuilt.

An edit inside a range that Boot Guard or the vendor hashes asks for confirmation before the build. An edit that moves a FIT target updates the FIT row and checksum, and the VTF pointer when the table moves; a changed protected hash is reported by the post-build check. Removing a file or changing its size moves the files after it; the builder refuses that when a Volume Top File would move, as its fixed address would change.

**File > Verify image** runs the same checks on the current edits without writing a file. The title shows a star while edits are unsaved, closing the window offers to save, discard or cancel, and the status bar counts the image's regions, volumes, files and edits.

## UEFI variables and setup visibility

**Action → UEFI settings...** parses the HII forms packages of the PE32 setup modules and lists every setup
form, question and menu reference next to its live NVRAM value and the `SuppressIf`, `GrayOutIf` or
`DisableIf` scope that controls it. The current value is read from the same varstore the setup browser uses,
so a hidden item says why it is hidden and which question value would reveal it. A `SuppressIf True` entry is
reported as unconditionally hidden; changing it needs the setup module, not a variable. For a conditional
scope the details panel names the first single variable change that would reveal the item.

The value editor handles OneOf, CheckBox and fixed-size Numeric questions. It writes the new value into every
live copy of the variable, leaves the default (`StdDefaults`) copies alone unless **Also update default copies**
is checked, and refuses authenticated variables and length changes. The image is marked as edited, so the usual
**Save image file** path writes the result. This path does not change the measured firmware code and is the one
to use when Boot Guard prevents flashing a modified setup module.

## Physical and Virtual views

The Structure dock has two trees. **Physical** is the opened image exactly as it is on flash: no synthetic nodes,
and all editing happens there. **Virtual** is the rebuilt physical image after pending edits, plus derived roots
assembled from containers such as the full SPI image of a PFAT. It is read-only and has one root per parsed
image. Its context menu is the Physical menu for the item's type, with the editing actions that need physical
bytes disabled; the hex views show the virtual item's bytes read-only, and **Extract** saves them, for a derived
root the assembled flashable image.

Derived roots are assembled from a container and badged `[derived]`; rebuilt roots come from the physical image
or its pending edits, and the items whose bytes a rebuild changed are badged `[changed]`. **Only changes** hides
the unchanged parts while keeping their parents. Selecting a virtual root highlights its physical source or
container and shows the transformation details in the Information dock. Command-line tools keep the physical
view; Virtual is a GUI feature.

A root item whose type the automatic detection misses can be parsed again as an Intel image, AMD image, UEFI image (FFS), GbE, ME, BIOS, EC or microcode region from **Parse image as** in its context menu. The chosen parser still validates the bytes, and a parse that finds nothing restores the automatic tree.

## Update files and capsules

Besides UEFI capsules, Aptio capsules and Toshiba capsules, the parser recognizes the update containers flash tools write:
* **Insyde iFlash** (`$_IFLASH`) images, including files that hold several images, such as the BIOS and ME images. Tags padded with underscores are read, and a driver image such as `_DRV_IMG` that carries the real update inside its body is opened down to the BIOS, INI and EC images it holds.
* **Insyde iFdPacker SFX** executables, with their 7-Zip archive unpacked in memory, obfuscation removed, every file listed, and the inner iFlash image parsed. Encrypted SFX archives are detected but not unpacked; 7-Zip with the Insyde password is needed for those.
* **AMI BIOS Guard PFAT** (`_AMIPFAT`) updates, with their blocks, BIOS Guard scripts, data and signatures, and the full SPI image assembled from the primary files in flash order.
* **AMI UCP** (`@UAF`/`@HPU`) utility update files, with their modules, compressed modules decompressed into the tree, and nested UCP, PFAT and Insyde updates parsed in place.
* **Phoenix TDK packer** (`$PACK`) executables, with their files, LZMA-compressed firmware decompressed into the tree, and `.cap` firmware parsed as capsules.
* **Dell PFS** updates, with their zlib sections decompressed, PFS volumes, entries, file names, versions and metadata parsed, and nested PFS volumes and firmware images parsed in place.
* **EC firmware** in an Intel descriptor EC region or in the first BIOS padding, labelled with its ITE A5A5, ENE or Microchip marker and its version and size.
* **ME/CSME metadata** in the region info: the MFS file system state (Initialized, Configured or Unconfigured), a partition-derived family and SKU hint, the manifest TCB SVN, and the FPT and FITC versions.
* **AMD PSP metadata** in the AMD image info: the bootloader firmware version from its `$PS1` header, the number of PSP directory entries and how many are writable.
* **Legacy option ROMs** in Compatibility16 sections, with their declared size and PCIR vendor, device, class code and image size.
* **PE resources** in PE32 and PE32+ sections: the fixed file and product versions and the StringFileInfo company, description, internal and original file names, copyright and product name.
* **Dell ThinOS PKG** packages, with their 7zXZ sections decompressed to the TAR they hold, MSZIP and stored CAB files unpacked, and the PFS images inside parsed in place.

Vendor executables that carry an update after their PE image are scanned for UCP, PFAT and iFlash updates, and the bytes before the update are kept as padding under a vendor-update item.

The blocks and images are tree items, so they can be extracted one by one or rebuilt with the image. Vendor update containers themselves are not rebuilt: extract the image they hold and edit it on its own.

## UEFI Repair Guide

The GUI has a **Help → UEFI Repair Guide** window and a **Repair Guide for Selected Item** action in the tree's
context menu. It shows short summaries for extracting vendor updates, stitching partial images, Boot Guard and
the FIT, flash regions, ME and PSP, NVRAM, serial information, corrupt sections and EC firmware, with links to
the matching pages of [ISpillMyDrink's UEFI Repair Guide](https://github.com/ISpillMyDrink/UEFI-Repair-Guide/wiki).
The selected item opens the topic that fits it: Boot Guard markings open the Boot Guard page, ME and AMD
directory regions open theirs, NVRAM stores open the NVRAM page, and other items open the update extraction page.

The summaries are original text and are checked against this tree; the wiki itself is not copied or bundled.
The audit, including which pages are only placeholders and which claims are not used, is in
`.claude/skills/uefitool-harness/references/repair-guide.md`.

## Derived projects

There are some other projects that use UEFITool's engine:
* UEFIExtract, which uses ffsParser to parse supplied firmware image into a tree structure and dumps the parsed structure recursively on the FS. Jethro Beekman's [tree](https://github.com/jethrogb/uefireverse) utility can be used to work with the extracted tree. Its `--diff BEFORE AFTER` mode prints the items added, removed, moved or changed between two images as tab-separated change, type, name, base/path and detail lines.
* UEFIFind, which uses ffsParser to find image elements containing a specified pattern. It was developed for [UBU](https://winraid.level1techs.com/t/tool-guide-news-uefi-bios-updater-ubu/30357) project.

## Alternatives

Right now there are some alternatives to UEFITool that you could find useful too:
* **[FMMT](https://github.com/tianocore/edk2/tree/master/BaseTools/Source/Python/FMMT)** by TianoCore. Python-based open source toolset for modifying EDK2-based UEFI firmware images. Does not support any IBV customizations, but is _official_, and lives in EDK2 repository.
* **[Fiano](https://github.com/linuxboot/fiano)** by Google and Facebook. Go-based cross-platform open source toolset for modifying UEFI firmware images.
* **[PhoenixTool](https://forums.mydigitallife.net/threads/tool-to-insert-replace-slic-in-phoenix-insyde-dell-efi-bioses.13194)** by [AndyP](https://forums.mydigitallife.net/members/andyp.39295). Windows-only freeware GUI application written in C#. Used mostly for SLIC-related modifications, but it is not limited to this task. Requires Microsoft .NET 3.5 to work properly. Supports unpacking firmware images from various vendor-specific formats like encrypted HP update files and Dell installers.
* **[uefi-firmware-parser](https://github.com/theopolis/uefi-firmware-parser)** by [Teddy Reed](https://github.com/theopolis). Cross-platform open source console application written in Python. Very tinker-friendly due to use of Python. Can be used in scripts to automate firmware patching.
* **[Chipsec](https://github.com/chipsec/chipsec)** by Intel. Cross-platform partially open source console application written in Python and C. Can be used to test Intel-based platforms for various security-related misconfigurations, but also has NVRAM parser and other components aimed to firmware modification.
* **[CERT UEFI Parser](https://pypi.org/project/cert-uefi-parser/)** by CERT. Open source toolset for parsing firmware images written in Python.

## Installation

You can either use [pre-built binaries](https://github.com/LongSoft/UEFITool/releases) or build the binaries yourself.  
* To build a binary that uses Qt library (UEFITool) you need a C++ compiler and an instance of [Qt5 or Qt6](https://www.qt.io) library. Install both of them, get the sources, generate makefiles using qmake in a separate build folder (`mkdir build && cd build && qmake ../UEFITool/uefitool.pro`) and use your system's make command on that generated files (i.e. `nmake release`, `make release` and so on). If qmake runs in the repository root on Linux, the `UEFITool` binary goes into `bin`, because the `UEFITool` folder there has its name. Qt6-based builds can also use CMAKE as an alternative build system (`cmake -S . -B build && cmake --build build`).
* To build a binary that doesn't use Qt (UEFIExtract, UEFIFind), you need a C++ compiler and [CMAKE](https://cmake.org) utility to generate a makefile for your OS and build environment. Install both of them, get the sources, generate makefiles using cmake in a separate build folder (`cmake -S UEFIExtract -B build-uefiextract`) and build with `cmake --build build-uefiextract`, which runs your system's make command on the generated files. Don't build in the repository root: the `UEFIExtract` binary would then get the name of the `UEFIExtract` folder. Non-Qt builds can also use Meson as an alternative build system.

## Known issues

* Image editing rebuilds the image from the tree, so a replacement must fit the free space of its volume, and sections compressed with Brotli can't be rebuilt. FIT rows whose targets moved are rewritten with the new addresses, the table checksum is repaired, and the VTF pointer follows a moved table; a protected FIT table or VTF is refused. Adding, removing or growing table rows is not supported yet. The old engine (`old_engine` branch) and the tools based on it (`UEFIReplace`, `UEFIPatch`) remain an alternative for their patch format and command-line interface.
* Some vendor-specific firmware update files can be opened incorrectly or can't be opened at all. This includes encrypted HP update files, Dell HDR containers, Dell EXE files that are not PFS or PKG, NSIS installers that carry a PFAT (extract the PFAT with 7-Zip first), some InsydeFlash FD files and so on. Enabling support for such files will require massive amount of reverse-engineering which is almost pointless because the updated image can be obtained from BIOS chip where it's already decrypted and unpacked.
* Intel Firmware Interface Table (FIT) entries are relocated when an edit moves the components they point at, including the VTF pointer and table checksum. Adding, removing or growing rows is not supported yet. FIT contains pointers to various image components that must be loaded before executing the first CPU instruction from the BIOS chip. Those components include CPU microcode updates, binaries and settings used by BIOS Guard and Boot Guard technologies and some other stuff. More information on FIT can be obtained [here](https://edc.intel.com/content/www/us/en/design/products-and-solutions/software-and-services/firmware-and-bios/firmware-interface-table/firmware-interface-table/).
* Windows builds of `UEFIExtract` and `UEFIFind` might encounter an issue with folder paths being longer than 260 bytes (`MAX_PATH`) on some input files (see [issue #363](https://github.com/LongSoft/UEFITool/issues/363)). This is a [known Windows limitation](https://learn.microsoft.com/en-us/windows/win32/fileio/maximum-file-path-limitation?tabs=registry), that can be fixed by enabling long paths support via Windows Registry and adding a manifest to the executable file that requires such support. `UEFIExtract` has the required manifest additions since version `A67`, and the required registry file is provided by Microsoft on the page linked above, but this workaround is only available starting with Windows 10 version 1607.   

## GUID Database

Every new release includes an update to the database of known UEFI-related GUIDs build with help of [Linux Vendor Firmware Service](https://fwupd.org).

You can download the up-to-date version of that database using [this link](https://fwupd.org/lvfs/shards/export/csv).
