/* vendor_update.h

 Copyright (c) 2026, Nikolaj Schlej. All rights reserved.
 This program and the accompanying materials
 are licensed and made available under the terms and conditions of the BSD License
 which accompanies this distribution.  The full text of the license may be found at
 http://opensource.org/licenses/bsd-license.php

 THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
 WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

 The vendor update containers flash tools write: Insyde iFlash and iFdPacker SFX, AMI BIOS Guard PFAT and
 UCP, Phoenix TDK packers, and Dell PFS and ThinOS PKG updates.
 */

#ifndef VENDOR_UPDATE_H
#define VENDOR_UPDATE_H

#include "../../basetypes.h"
#include "../../messages.h"
#include "../../treemodel.h"
#include "../../ubytearray.h"
#include "../../ustring.h"

struct ParserContext;

// Make sure we use right packing rules
#pragma pack(push, 1)

// Insyde iFlash/iFdPacker update image, which wraps the images an Insyde flash tool writes
#define INSYDE_IFLASH_HEADER_SIZE 0x18
typedef struct INSYDE_IFLASH_HEADER_ {
    UINT8 Signature[8];  // "$_IFLASH"
    UINT8 ImageTag[8];   // "BIOSIMG", "ME_IMG", "EC_IMG", ...
    LE_UINT32 TotalSize; // image and padding after the header
    LE_UINT32 ImageSize; // image after the header
} INSYDE_IFLASH_HEADER;

extern const UByteArray INSYDE_IFLASH_SIGNATURE; // "$_IFLASH"

// AMI BIOS Guard PFAT update file, which wraps the blocks an AMI flash tool applies
typedef struct AMI_PFAT_HEADER_ {
    LE_UINT32 Size; // header and its text
    LE_UINT32 Checksum;
    UINT8 Tag[8]; // "_AMIPFAT"
    UINT8 Flags;
    //UINT8 Text[]; // Size - sizeof(AMI_PFAT_HEADER) bytes, entries end in their file names
} AMI_PFAT_HEADER;

extern const UByteArray AMI_PFAT_TAG;         // "_AMIPFAT"
extern const UByteArray AMI_PFAT_HEADER_TEXT; // "AMI_BIOS_GUARD_FLASH_CONFIGURATIONS"

// Intel BIOS Guard header at the start of every PFAT block
#define INTEL_BIOS_GUARD_HEADER_SIZE 0x30
typedef struct INTEL_BIOS_GUARD_HEADER_ {
    LE_UINT16 VersionMajor;
    LE_UINT16 VersionMinor;
    UINT8 PlatformId[16];
    LE_UINT32 Attributes;
    LE_UINT16 ScriptVersionMajor;
    LE_UINT16 ScriptVersionMinor;
    LE_UINT32 ScriptSize;
    LE_UINT32 DataSize;
    LE_UINT32 BiosSvn;
    LE_UINT32 EcSvn;
    LE_UINT32 VendorInfo;
} INTEL_BIOS_GUARD_HEADER;

// The signed flash address map follows a block's data. Its header tells the RSA key size
#define INTEL_BIOS_GUARD_ATTRIBUTE_SFAM        0x00000001
#define INTEL_BIOS_GUARD_SIGNATURE_HEADER_SIZE 8
#define INTEL_BIOS_GUARD_SIGNATURE_RSA2K_SIZE  0x204
#define INTEL_BIOS_GUARD_SIGNATURE_RSA3K_SIZE  0x304
// A file entry with this flag is a backup copy of a region already in the primary flash layout
#define PFAT_FILE_FLAG_BACKUP 0x08

typedef struct INTEL_BIOS_GUARD_SIGNATURE_HEADER_ {
    LE_UINT32 Unknown0; // 1 for a 2048-bit key, 2 or 3 for a 3072-bit one
    LE_UINT32 Unknown1;
} INTEL_BIOS_GUARD_SIGNATURE_HEADER;

// AMI UCP update file, which wraps the utility modules a flash tool applies. The first module names the whole
// file with its size and tag, and the modules after it follow one another
#define UCP_MODULE_HEADER_SIZE 0x10
// The module header and the compressed and original sizes that follow it
#define UCP_MODULE_FILE_HEADER_SIZE 0x18

typedef struct UAF_HEADER_ {
    UINT8 ModuleTag[4]; // "@UAF" or "@HPU", then "@UII", "@ROM", ...
    LE_UINT32 ModuleSize;
    LE_UINT16 Checksum;
    UINT8 Unknown0;
    UINT8 Unknown1;
    UINT8 Reserved[4];
} UAF_HEADER;

typedef struct UAF_MODULE_ {
    LE_UINT32 CompressSize;
    LE_UINT32 OriginalSize;
} UAF_MODULE;

extern const UByteArray UCP_CONTAINER_TAG_UAF; // "@UAF"
extern const UByteArray UCP_CONTAINER_TAG_HPU; // "@HPU"
extern const UByteArray UCP_MODULE_TAG_UII;    // "@UII"
extern const UByteArray UCP_MODULE_TAG_NAL;    // "@NAL"

// Phoenix TDK packer index, which follows the files it names in a vendor executable. Entry offsets count from the
// executable's MZ header, and the index is 10h + 200h placeholder bytes + Count entries of 110h bytes
#define PHOENIX_TDK_INDEX_HEADER_SIZE 0x10
#define PHOENIX_TDK_INDEX_DUMMY_SIZE  0x200
#define PHOENIX_TDK_ENTRY_SIZE        0x110
#define PHOENIX_TDK_COMPRESSION_NONE  0
#define PHOENIX_TDK_COMPRESSION_LZMA  1

typedef struct PHOENIX_TDK_HEADER_ {
    UINT8 Tag[8]; // "$PACK"
    LE_UINT32 Size;
    LE_UINT32 Count;
} PHOENIX_TDK_HEADER;

typedef struct PHOENIX_TDK_ENTRY_ {
    UINT8 Name[256];
    LE_UINT32 Offset; // from the MZ header of the packer executable
    LE_UINT32 Size;
    LE_UINT32 Compressed; // 0 none, 1 LZMA
    LE_UINT32 Reserved;
} PHOENIX_TDK_ENTRY;

extern const UByteArray PHOENIX_TDK_SIGNATURE; // "$PACK"

//*****************************************************************************
// Dell PFS update images
//*****************************************************************************
// A Dell PFS update is one or more zlib sections. A section header is 10h bytes, then the zlib stream, then a
// 10h-byte footer. The decompressed data is a PFS volume: a 10h-byte header, a payload of entries and a footer
#define DELL_PFS_ZLIB_HEADER_SIZE   0x10
#define DELL_PFS_ZLIB_FOOTER_SIZE   0x10
#define DELL_PFS_VOLUME_HEADER_SIZE 0x10
#define DELL_PFS_VOLUME_FOOTER_SIZE 0x10
#define DELL_PFS_ENTRY_R1_SIZE      0x48
#define DELL_PFS_ENTRY_R2_SIZE      0x58
#define DELL_PFS_ENTRY_BASE_SIZE    0x38
#define DELL_PFS_INFO_SIZE          0x14
#define DELL_PFS_NAME_SIZE          0x0E
#define DELL_PFS_METADATA_SIZE      0x3C0

typedef struct DELL_PFS_VOLUME_HEADER_ {
    UINT8 Tag[8]; // "PFS.HDR."
    LE_UINT32 HeaderVersion;
    LE_UINT32 PayloadSize;
} DELL_PFS_VOLUME_HEADER;

typedef struct DELL_PFS_VOLUME_FOOTER_ {
    LE_UINT32 PayloadSize;
    LE_UINT32 Checksum; // ~crc32 of the payload
    UINT8 Tag[8];       // "PFS.FTR."
} DELL_PFS_VOLUME_FOOTER;

typedef struct DELL_PFS_ENTRY_BASE_ {
    UINT8 Guid[16];
    LE_UINT32 HeaderVersion;
    UINT8 VersionType[4];
    LE_UINT16 Version[4];
    LE_UINT64 Reserved;
    LE_UINT32 DataSize;
    LE_UINT32 DataSignatureSize;
    LE_UINT32 MetadataSize;
    LE_UINT32 MetadataSignatureSize;
} DELL_PFS_ENTRY_BASE;

typedef struct DELL_PFS_INFO_ {
    LE_UINT32 HeaderVersion;
    UINT8 Guid[16];
} DELL_PFS_INFO;

typedef struct DELL_PFS_NAME_ {
    LE_UINT16 Version[4];
    UINT8 VersionType[4];
    LE_UINT16 CharacterCount;
} DELL_PFS_NAME;

typedef struct DELL_PFS_METADATA_ {
    UINT8 ModelIds[501];
    UINT8 FileName[100];
    UINT8 FileVersion[33];
    UINT8 Date[33];
    UINT8 Brand[80];
    UINT8 ModelFile[80];
    UINT8 ModelName[100];
    UINT8 ModelVersion[33];
} DELL_PFS_METADATA;

extern const UByteArray DELL_PFS_SECTION_SIGNATURE; // header bytes 5..14
extern const UByteArray DELL_PFS_FOOTER_SIGNATURE;  // footer bytes 4..14
extern const UByteArray DELL_PFS_VOLUME_HEADER_TAG; // "PFS.HDR."
extern const UByteArray DELL_PFS_VOLUME_FOOTER_TAG; // "PFS.FTR."

//*****************************************************************************
// Dell ThinOS PKG update images
//*****************************************************************************
// A PKG is a chain of 30h-byte section headers. A 7zXZ section compresses a TAR that holds the update files,
// among them the PFS images. The next section follows the compressed data
#define DELL_PKG_HEADER_SIZE      0x30
#define DELL_PKG_XZ_LENGTH_OFFSET 0x10
#define DELL_PKG_XZ_STREAM_OFFSET 0x30
#define DELL_PKG_TAR_BLOCK_SIZE   512
#define DELL_CAB_HEADER_SIZE      0x24
#define DELL_CAB_FOLDER_SIZE      0x08
#define DELL_CAB_DATA_HEADER_SIZE 0x08

extern const UByteArray DELL_PKG_SECTION_SIGNATURE; // header bytes 1..3
extern const UByteArray DELL_PKG_XZ_SIGNATURE;      // "7zXZ" after the FD byte
extern const UByteArray DELL_CAB_SIGNATURE;         // "MSCF"

// Restore previous packing rules
#pragma pack(pop)

namespace VendorUpdateMessages {
enum VendorUpdateMessage {
    InsydeIflashSizeInvalid = MessageFormats::VendorUpdate + 1,
    AmiPfatHeaderSizeInvalid = MessageFormats::VendorUpdate + 2,
    PfatBlockInvalid = MessageFormats::VendorUpdate + 3,
    PfatBlockSignatureSizeUnknown = MessageFormats::VendorUpdate + 4,
    PfatBlockSignatureCut = MessageFormats::VendorUpdate + 5,
    PfatBlockCountMismatch = MessageFormats::VendorUpdate + 6,
    AmiUcpModuleSizeInvalid = MessageFormats::VendorUpdate + 7,
    AmiUcpChecksumInvalid = MessageFormats::VendorUpdate + 8,
    AmiUcpDecompressionFailed = MessageFormats::VendorUpdate + 9,
    AmiUcpModuleChecksumInvalid = MessageFormats::VendorUpdate + 10,
    AmiUcpModuleInvalid = MessageFormats::VendorUpdate + 11,
    PhoenixTdkOverlap = MessageFormats::VendorUpdate + 12,
    PhoenixTdkLzmaFailed = MessageFormats::VendorUpdate + 13,
    DellPfsPayloadChecksumInvalid = MessageFormats::VendorUpdate + 14,
    DellPfsEntryInvalid = MessageFormats::VendorUpdate + 15,
    DellPfsSectionOverlap = MessageFormats::VendorUpdate + 16,
    DellPfsZlibFailed = MessageFormats::VendorUpdate + 17,
    DellPkgSectionOverlap = MessageFormats::VendorUpdate + 18,
    DellPkgTarFailed = MessageFormats::VendorUpdate + 19,
    DellPkgTarHeaderInvalid = MessageFormats::VendorUpdate + 20,
    DellPkgCabFailed = MessageFormats::VendorUpdate + 21,
    InsydeSfxSignatureInvalid = MessageFormats::VendorUpdate + 22,
    InsydeSfxExtractFailed = MessageFormats::VendorUpdate + 23,
    VendorUpdateUnparsed = MessageFormats::VendorUpdate + 24,
};
}

// Parses a vendor update container if the buffer starts with one. U_ITEM_NOT_FOUND otherwise
USTATUS parseVendorUpdate(ParserContext & context, const UByteArray & buffer, const UINT32 localOffset,
                          const UModelIndex & parent, UModelIndex & index);

#endif // VENDOR_UPDATE_H
