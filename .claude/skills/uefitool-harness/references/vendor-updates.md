# Vendor update containers

The parser recognizes the update files that vendor flash tools write, besides the UEFI capsules it always knew.
Their layouts were taken from the AMI and Insyde extractors of platomav's BIOSUtilities, whose checks are cited
below. Read this beside `common/formats/vendor/vendor_update.cpp` before touching `parseVendorUpdate`,
`parseInsydeIflash` or `parseAmiPfat`.

## Insyde iFlash

A file the Insyde flash tool (H2OFFT) writes, often with a `.fd` or `.bin` name, is one or more images behind a
24h-byte header:

| Offset | Size | Field |
|--------|------|-------|
| 00h | 8 | signature `$_IFLASH` |
| 08h | 8 | image tag: `BIOSIMG`, `ME_IMG`, `EC_IMG`, `PDT_IMG`, ..., padded to 8 bytes with `_` |
| 10h | 4 | total size after the header: image and padding |
| 14h | 4 | image size after the header |

`TotalSize` must not be smaller than `ImageSize`, both must be nonzero, and the image must fit the file. Images
follow one another at `18h + TotalSize`. A file with one image is a capsule item with the image as its body and
the padding as its tail; a file with several images, or bytes after the last one, gets a container capsule with
one capsule item per image and a padding item for the rest.

A tag is read with its `_` padding removed, so `_BIOSIMG` and `_DRV_IMG` are `BIOSIMG` and `DRV_IMG`. The
`BIOSIMG` body is parsed as an image (an Intel image, an AMD image or a UEFI image with volumes), and `ME_IMG`
as an ME region. A driver image such as `_DRV_IMG` can carry the real update inside its body: any other tag is
scanned for the next `$_IFLASH` header, the bytes before it become padding, and the nested update is parsed as
its own file. A package can therefore hold the BIOS, INI, EC and other images inside one driver image.

## AMI BIOS Guard PFAT

A PFAT update carries blocks of a firmware image and the script that writes each block to flash:

```
AMI_PFAT_HEADER:
  00h  4  header size, including the text
  04h  4  checksum (not checked)
  08h  8  tag `_AMIPFAT`
  10h  1  flags
  11h  -  text, starting with "AMI_BIOS_GUARD_FLASH_CONFIGURATIONS"
```

The text has one line per file after its title: `flags parameter blockCount;name`. The sum of the block counts
must match the blocks in the file. Every block starts at the end of the header or of the previous block:

```
INTEL_BIOS_GUARD_HEADER:
  00h  2  version major
  02h  2  version minor
  04h 10h platform ID (ASCII, often a GUID in text)
  14h  4  attributes: bit 0 is the signed flash address map (SFAM)
  18h  2  script version major
  1Ah  2  script version minor
  1Ch  4  script size
  20h  4  data size
  24h  4  BIOS SVN
  28h  4  EC SVN
  2Ch  4  vendor information
```

Then the script, the data, and, when SFAM is set, a signature. The signature has an 8-byte header whose first
word is 1 for a 2048-bit RSA block (204h bytes) and 2 or 3 for a 3072-bit one (304h bytes). When the word is
neither, the size is taken from whichever candidate ends at a valid next block or at the end of the file.

A PFAT can hold another PFAT after its blocks, for example the out-of-bounds data an AMI tool appends. The
trailing bytes are parsed as a nested capsule when they start with a PFAT tag, and as padding otherwise. Nested
PFATs are bounded by the parser's nesting limit.

The header lines are in flash order, and a file whose flags have bit 3 set (08h, 09h) is a backup copy of a region
that is already in the primary layout. The parser joins the data of the files without that bit, in header order,
into the full SPI image. The joined bytes are not contiguous in the update, so they become the uncompressed data
of a zero-size `Full SPI image` item at the end of the PFAT; the parsed image tree is below it. This is a virtual
view: `FfsParser::setVirtualViews(true)` is needed to add it, and the GUI turns it on only for its read-only
Virtual tree. The physical tree and the command-line tools show the PFAT blocks only. The item is added when
every named block was read, there are at least two primary files, the result is at least 1 MiB, and it starts
with an Intel descriptor signature or holds an `_FVH` volume.

Gigabyte notebook updates are NSIS installers that carry a PFAT (often named `*.FBxx`) together with AFU and a
batch script. NSIS is a general installer format, not a firmware container, so UEFITool does not unpack it;
extract the PFAT with 7-Zip and open that file. The parser then assembles the 32 MiB SPI image from the primary
files.

## AMI UCP

A UCP update is a file of utility modules used to flash a BIOS. The first 10h-byte header names the whole file:

| Offset | Size | Field |
|--------|------|-------|
| 00h | 4 | tag `@UAF` or `@HPU` |
| 04h | 4 | size of the whole update |
| 08h | 2 | checksum |
| 0Ah | 2 | unknown |
| 0Ch | 4 | reserved |

The 16-bit little-endian sum of all words of a valid update is zero. The modules follow the first header at
offset 10h, each with a 10h-byte header of the same shape, an 8-byte `UAF_MODULE` (`CompressSize`,
`OriginalSize`) and the payload:

- when the two sizes are equal, the payload is raw data, longer only by padding;
- when they differ, the payload is EFI/Tiano compressed data behind its 8-byte Tiano header, and the two sizes
  are that header's fields. The decompressed data is what the module holds.

Tags name the contents: `@UII` utility information, `@NAL` a text name list, `@ROM`/`@R0*` a BIOS image or a
PFAT, `@ME*` an ME image, `@EC*` an EC image, `@INS` a nested Insyde update. A module can hold another UCP,
which is parsed as a nested capsule. The module's decompressed bytes are the tree item's uncompressed data, so
`UEFIExtract -m unc_data` and the GUI's uncompressed extraction return them.

A UCP can hold another UCP, a PFAT or an Insyde update; each is parsed in place. Vendor executables often carry the
update after their PE image, so a file that starts with `MZ` is scanned for the largest valid UCP, then for a
PFAT or an iFlash image, and the bytes before the update become a padding item under a vendor-update wrapper.

## Insyde iFdPacker SFX

An iFdPacker update is a Windows 7-Zip SFX executable. The archive follows the text `;!@InstallEnd@!` and a CRLF.
It starts either with the 7z signature `37 7A BC AF 27 1C` or with `6E F4 79 5F 4E`, in which case every byte
of the archive is obfuscated as `(byte >> 1) | ((byte & 1) ? 0x80 : 0)` and must be transformed back first.

The parser locates the archive, removes the obfuscation, and unpacks every file in memory through the vendored
7-Zip C decoder. The SFX item's uncompressed data is the files one after another, and each file is a tree item.
A 7-Zip start header gives the archive end, so the SFX wrapper can keep the bytes after it as padding. Files
named `.bin`, `.fd`, `.rom` or `.cap`, and PE files that contain an Insyde iFlash update, are parsed further.
Encrypted archives are detected but the C decoder has no AES support; they return a message and the archive
stays extractable for 7-Zip.

## Phoenix TDK packer

A Phoenix TDK packer executable ends with a `$PACK` index that names the files before it:

```
PHOENIX_TDK_HEADER:
  00h  8  tag "$PACK"
  08h  4  index size: 10h + 200h + entryCount * 110h
  0Ch  4  entry count
  then 200h bytes of zero placeholder data
  then entryCount entries of 110h bytes:
    Name[256], Offset (from the MZ header of the packer), Size, Compressed, Reserved
```

`Compressed` is 0 for raw data and 1 for LZMA. LZMA data is a `.lzma` alone stream, whose 13-byte header is the
same as the EFI custom LZMA header, so the tree item gets the decompressed bytes as its uncompressed data. The
entry offsets count from the MZ header of the packer executable, which is the last valid PE image before the
index; when there is none, the offsets are absolute.

The parser adds a vendor-update wrapper over the whole file, padding for the bytes between the index and the
files, one item per file, and the index itself. A `.cap`, `.rom` or `.fd` file, or one named after a BIOS, is
parsed as a capsule first and as an image otherwise, so the BIOS inside a TDK packer appears as a normal tree.

## Dell PFS

A Dell PFS update is a vendor executable or a bare image of one or more zlib sections. Each section has a
16-byte header, a zlib stream and a 16-byte footer:

| Offset | Size | Field |
|--------|------|-------|
| header 00h | 4 | compressed stream size |
| header 04h | 1 | section type: AAh firmware, BBh utilities |
| header 05h | 10 | `EE AA 76 1B EC BB 20 F1 E6 51` |
| header 0Fh | 1 | XOR-8 of header bytes 0..E |
| 10h | - | zlib stream |
| footer 00h | 4 | compressed stream size |
| footer 04h | 11 | `EE AA EE 8F 49 1B E8 AE 14 37 90` |
| footer 0Fh | 1 | XOR-8 of footer bytes 0..E |

The decompressed data is a PFS volume: a `PFS.HDR.` header (version, payload size), a payload and a `PFS.FTR.`
footer (payload size, CRC32 of the payload complemented, tag). The payload holds entries with a 38h-byte base
header, extended to 48h in revision 1 and 58h in revision 2:

```
GUID[16], HeaderVersion, VersionType[4], Version[4], Reserved,
DataSize, DataSignatureSize, MetadataSize, MetadataSignatureSize
```

The data, data signature, metadata and metadata signature follow the entry header in that order. A filename
information entry (GUID E0717CE3A9BB25824B9F0DC8FD041960 or B033CB16EC9B45A14055F80E4D583FD3) maps entry GUIDs
to UTF-16 names and versions. Model information, signature information and nested PFS entries have their own
GUIDs. Metadata of 3C0h bytes carries model IDs, file name/version, date, brand and model fields.

The parser adds a vendor-update wrapper, one item per zlib section, the PFS volume, every entry and its four
parts, and parses nested PFS volumes, zlib sections, vendor updates and BIOS images. The entry data is also
checked against the zlib header and footer checksums, the PFS footer CRC32, and the entry sizes.

## Dell ThinOS PKG

A Dell ThinOS PKG is a chain of 30h-byte section headers. A section that starts with 72h (raw) or 73h
(LVFS/FWUPD CAB) and has the `13 55 00` tag at offset 1 holds a 7zXZ stream:

| Offset | Size | Field |
|--------|------|-------|
| 00h | 1 | section type: 72h raw, 73h LVFS/FWUPD CAB |
| 01h | 3 | `13 55 00` |
| 10h | 4 | XZ stream size |
| 14h | 4 | version or flags |
| 18h | 4 | `DELL` in the package header |
| 20h | 10 | checksum placeholders, often `md5-is-not-defin` |
| 30h | n | XZ stream; the next section follows it |

The XZ stream decompresses to a TAR. The TAR is read with its 512-byte headers, octal or base-256 sizes, long
names (`L`), PAX paths (`x`) and 512-byte data padding. A TAR file that starts with `MSCF` is a Microsoft
Cabinet: the parser supports stored and MSZIP folders, keeps the last 32 KiB of each folder as the dictionary
for the next MSZIP block, and lists every member. A file that holds a `PFS.HDR.` volume or one or more PFS zlib
sections is handed to the PFS parser, which is why the PKG path reuses the Dell PFS code instead of a second
implementation.

The tree has a vendor-update wrapper over the whole package, a padding item for the bytes before the first
section, one item per XZ section with the TAR as its uncompressed data, a TAR-header item and a file item for
every entry, CAB member items under their CAB, and the PFS tree under every firmware file. Recognized files
with a firmware extension that are not PFS or CAB are parsed as images.

## Checks that keep false positives out

- The PFAT tag alone is not enough: the header size must hold the configuration text, and the text must start
  with `AMI_BIOS_GUARD_FLASH_CONFIGURATIONS`.
- A block is accepted only when its script and data fit the file. The signature length is checked against the
  next block or the end of the data.
- The iFlash sizes are checked against the file, and images have to start with `$_IFLASH` one after another. A
  nested update is only taken where a full header passes the same size checks, with a nesting limit.
- A UCP starts with `@UAF`/`@HPU`, has a module after its first header, and its whole first module sums to zero.
  A module is accepted only when its size fits the update and its tag starts with `@`.

## References

- platomav/BIOSUtilities: `biosutilities/ami_pfat_extract.py`, `biosutilities/insyde_ifd_extract.py`,
  `biosutilities/ami_ucp_extract.py`, `biosutilities/phoenix_tdk_extract.py`,
  `biosutilities/dell_pfs_extract.py`, `biosutilities/common/patterns.py`. The ThinOS PKG extraction is in
  `dell_pfs_extract.py` (`_re_pfs_pkg`, `_thinos_pkg_extract`), which also documents the 0x72/0x73 section
  types and the TAR-then-CAB-then-PFS order.
- The Insyde iFdPacker SFX and the Dell ThinOS PKG both use the 7-Zip C decoder vendored in
  `common/third-party/7z`; the XZ decoder is built from it with `Z7_ST`
  (`common/third-party/7z/XzDecSt.c`), so no thread pool is needed.
