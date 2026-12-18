# UEFI Repair Guide audit

Source: <https://github.com/ISpillMyDrink/UEFI-Repair-Guide/wiki>, wiki commit
`a3a6a762e23207da961f92e0f9fb565d8a9bff54` (2026-07-18). The fork at
<https://github.com/ISpillMyDrink/UEFITool> was checked as well: its last commit is a 2023 merge of
`LongSoft/UEFITool` `new_engine` (`4abdc32`, parents `4e86082` and `a49a688`), and it adds no repair-specific
code. Its Insyde extraction advice is superseded by the iFlash parser in this tree.

The guide is a wiki, not a specification. Before a claim is repeated in the program it is checked against the
code and, where possible, against a parsed image. The in-app texts in `UEFITool/repairguide.cpp` are original
summaries, not copies of the wiki.

## Pages used by the in-app guide

| Topic | Page | Claim used | Verification |
|-------|------|------------|--------------|
| Extracting updates | `Extracting-Manufacturer-Updates` | OEM updaters often hold a partial image; extract the image before stitching | `common/formats/vendor/vendor_update.cpp` parses iFlash, iFdPacker SFX, PFAT, UCP, TDK, PFS and ThinOS PKG; capsules use the capsule formats; extraction is the existing item export |
| Partial images | `Partial-Images` | Replace the BIOS region, keep the NVRAM volume, save | `ffsops.cpp` replaces/removes regions, volumes, files and sections; `ffsbuilder.cpp` rebuilds and recalculates checksums |
| Boot Guard | `Intel-Converged-Security-and-Manageability-Engine#bootguard` | FIT holds microcode, ACM, Key Manifest and Boot Policy; UEFITool marks IBB red, vendor ranges cyan, partial ranges yellow | `common/formats/intel/intel_fit.cpp` and `intel_boot_guard.cpp` parse the entries and manifests; `common/treemodel.cpp` uses those exact colors; `common/protectedranges.cpp` checks IBB/Post-IBB hashes |
| Flash layout | `Flash-Layout` | Descriptor, ME, GbE, PDR, EC and BIOS regions; IFWI and AMD PSP layouts | `descriptor.cpp` and the region parser in `ffsparser.cpp`; IFWI and AMD parsers are present |
| ME | `Management-Engine-Firmware` | ME has code and data partitions; cleaning replaces them with a stock image and the OEM configuration | `common/formats/intel/intel_fpt.cpp` and `intel_image.cpp` parse ME partitions; the wiki's `ME-Cleaning` page is only a stub linking to plutomaniac's Win-Raid guide, and the program says so |
| AMD PSP | `Platform-Security-Processor` | PSP is AMD's on-die root of trust, firmware in SPI flash | `common/formats/amd/amd_psp_directory.cpp`, `amd_psp_file.cpp` and `amd_efs.cpp`; `Types::PspFile` in `common/types.h` |
| NVRAM | `Non-Volatile-RAM` | NVRAM holds settings and, in some implementations, supervisor-password data | `nvramparser.cpp` parses NVAR/VSS/EVSA; the program does not decode passwords |
| Serial info | `Serial-Information` | ASUS serials and keys can be in `SMBiosFlashData` GUID `FD44820B-F1AB-41C0-AE4E-0C55556EB9BD` | `common/guids.csv` names the GUID; GUIDed sections can be extracted and replaced |
| Corrupt sections | `Identifying-Corrupt-Sections` | Invalid checksums and unexpected non-empty padding are indicators, not proof | The parser reports invalid checksums and shows non-empty padding; the program repeats the warning |
| EC firmware | `Embedded-Controller-Firmware` | EC firmware can be in its own flash or share the SPI ROM | `Subtypes::EcRegion` is parsed and shown; EC images inside supported containers are files |

## Pages deliberately not used

- `ME-Cleaning`, `Updating-the-Management-Engine` and `Secure-Boot` are placeholders (`_TODO_` or one line).
  The program points at `Management-Engine-Firmware` and at the Win-Raid cleaning guide the stub refers to,
  instead of presenting the stub as instructions.
- `Further-Reading` is used as a link collection for ME cleaning, Boot Guard and PSP, not as a technical claim.
- `HP-System-BIOS-Update-Utility` and `Insyde-Flash-Firmware-Tool-(H2OFFT)` describe interactive vendor tools and
  temporary folders, which UEFITool does not reproduce; they are not claimed as features.
- The guide's pictures and long explanations are not copied; the program links to the pages.

## Cross checks

- The Boot Guard color names in the wiki match `common/treemodel.cpp` (`red`, `cyan`, `yellow`).
- The wiki says an update may contain only the BIOS region. This matches the PFS/PKG behaviour where the
  firmware file is a partial image without a descriptor and not a full flash image, so the guide's stitching
  step applies.
- The wiki's ME text and plutomaniac's guide are conceptual; no ME cleaning operation is implemented or claimed.
- The PSP page is short but its two claims (on-die root of trust, firmware in SPI flash) match the AMD layout
  the parser walks.

## External references kept next to this audit

- plutomaniac, "Guide: How To Clean Dumped Intel Engine (CS)ME/(CS)TXE Regions with Data Initialization",
  Win-Raid:
  <https://winraid.level1techs.com/t/guide-clean-dumped-intel-me-txe-regions-with-data-initialization/31277>
- Trammell Hudson, Bootguard: <https://trmm.net/Bootguard/>
- "Dissecting the AMD Platform Security Processor":
  <https://media.ccc.de/v/thms-38-dissecting-the-amd-platform-security-processor>
- platomav/BIOSUtilities: <https://github.com/platomav/BIOSUtilities>
