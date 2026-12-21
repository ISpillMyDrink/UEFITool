/* vendor_update.cpp

 Copyright (c) 2026, Nikolaj Schlej. All rights reserved.
 This program and the accompanying materials
 are licensed and made available under the terms and conditions of the BSD License
 which accompanies this distribution.  The full text of the license may be found at
 http://opensource.org/licenses/bsd-license.php

 THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
 WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

 The parsers of the update containers flash tools write, and of the formats they hold.
 */

#include "vendor_update.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "../../bytereader.h"
#include "../../parsercontext.h"
#include "../../rawarea.h"
#include "../../sevenzip.h"
#include "../../third-party/LZMA/LzmaDecompress.h"
#include "../../types.h"
#include "../../utility.h"
#include "../intel/intel_flash_descriptor.h"
#include "../intel/intel_image.h"
#include "../uefi/uefi_capsule.h"
#include "../uefi/uefi_section.h"

#define PFAT_HEADER_TOKEN_COUNT                3
#define PFAT_FILE_COUNT_LIMIT                  1024
// Vendor tools trim or pad a few bytes of a compressed module stream; bound the zero fill made for the trim
#define UCP_TRAILING_PADDING_LIMIT             0x100
#define INTEL_BIOS_GUARD_SIGNATURE_RSA3K_TYPE  3
#define RSA2K_KEY_BITS                         2048
#define RSA3K_KEY_BITS                         3072
#define DELL_PFS_GUID_SIZE                     16
#define DELL_PFS_VERSION_TYPE_DECIMAL          0x4E
#define DELL_PFS_SIGNATURE_OFFSET              5
#define DELL_PFS_ZLIB_HEADER_OFFSET            11
#define DELL_PFS_ZLIB_HEADER_MODULUS           31
#define DELL_PFS_TYPE_FIRMWARE                 0xAA
#define DELL_PFS_TYPE_UTILITIES                0xBB
#define TAR_NAME_SIZE                          100
#define TAR_SIZE_OFFSET                        124
#define TAR_SIZE_LENGTH                        12
#define TAR_CHECKSUM_OFFSET                    148
#define TAR_CHECKSUM_LENGTH                    8
#define TAR_TYPE_OFFSET                        156
#define TAR_MAGIC_OFFSET                       257
#define TAR_MAGIC_SIZE                         5
#define TAR_BASE256_MASK                       0x7F
#define TAR_PAX_DECIMAL_BASE                   10
#define TAR_PAX_RECORD_MIN_SIZE                3
#define DELL_PKG_SECTION_RAW                   0x72
#define DELL_PKG_SECTION_LVFS                  0x73
#define DELL_PKG_XZ_MAGIC_FIRST                0xFD
#define DELL_CAB_FOLDERS_OFFSET                26
#define DELL_CAB_FILES_OFFSET                  28
#define DELL_CAB_FLAGS_OFFSET                  30
#define DELL_CAB_FOLDER_BLOCKS_OFFSET          4
#define DELL_CAB_FOLDER_METHOD_OFFSET          6
#define DELL_CAB_DATA_COMPRESSED_SIZE_OFFSET   4
#define DELL_CAB_DATA_UNCOMPRESSED_SIZE_OFFSET 6
#define SEVEN_ZIP_NEXT_HEADER_OFFSET           12
#define SEVEN_ZIP_NEXT_HEADER_SIZE_OFFSET      20

const UByteArray INSYDE_IFLASH_SIGNATURE("$_IFLASH", 8);
const UByteArray AMI_PFAT_TAG("_AMIPFAT", 8);
const UByteArray AMI_PFAT_HEADER_TEXT("AMI_BIOS_GUARD_FLASH_CONFIGURATIONS", 35);
const UByteArray UCP_CONTAINER_TAG_UAF("@UAF", 4);
const UByteArray UCP_CONTAINER_TAG_HPU("@HPU", 4);
const UByteArray UCP_MODULE_TAG_UII("@UII", 4);
const UByteArray UCP_MODULE_TAG_NAL("@NAL", 4);
const UByteArray PHOENIX_TDK_SIGNATURE("$PACK", 5);
const UByteArray DELL_PFS_SECTION_SIGNATURE("\xEE\xAA\x76\x1B\xEC\xBB\x20\xF1\xE6\x51", 10);
const UByteArray DELL_PFS_FOOTER_SIGNATURE("\xEE\xAA\xEE\x8F\x49\x1B\xE8\xAE\x14\x37\x90", 11);
const UByteArray DELL_PFS_VOLUME_HEADER_TAG("PFS.HDR.", 8);
const UByteArray DELL_PFS_VOLUME_FOOTER_TAG("PFS.FTR.", 8);
const UByteArray DELL_PKG_SECTION_SIGNATURE("\x13\x55\x00", 3);
const UByteArray DELL_PKG_XZ_SIGNATURE("7zXZ", 4);
const UByteArray DELL_CAB_SIGNATURE("MSCF", 4);

static USTATUS parseDellPfsSections(ParserContext & context, const UByteArray & buffer,
                                    const UModelIndex & parent);
static USTATUS parseDellPfs(ParserContext & context, const UByteArray & buffer, const UINT32 localOffset,
                            const UModelIndex & parent, UModelIndex & index, const bool embeddedSections = false);
static USTATUS parseDellPkgTar(ParserContext & context, const UByteArray & tar, const UINT32 localOffset,
                               const UModelIndex & parent);
static USTATUS parseDellPkgFile(ParserContext & context, const UByteArray & data, const UString & name,
                                const UModelIndex & parent);
static USTATUS parseDellPkgCab(ParserContext & context, const UByteArray & cab, const UModelIndex & parent);

// Decodes a fixed-width image field up to its NUL character, such as an iFlash image tag
static UString asciiField(const UINT8* data, const size_t size)
{
    size_t length = 0;
    while (length < size && data[length] != 0)
        length++;
    return uFromLatin1(reinterpret_cast<const char*>(data), length);
}

// iFlash pads a tag to its eight bytes with underscores, sometimes on both sides, so _BIOSIMG and BIOSIMG are
// the same image kind
static UString trimTagPadding(UString tag)
{
    while (tag.length() > 0 && tag[0] == '_')
        tag = tag.mid(1, tag.length() - 1);
    while (tag.length() > 0 && tag[tag.length() - 1] == '_')
        tag = tag.left(tag.length() - 1);
    return tag;
}

template <size_t N> static bool containsAny(const UString & text, const char* const (&values)[N])
{
    for (size_t i = 0; i < N; i++) {
        if (text.contains(UString(values[i])))
            return true;
    }
    return false;
}

template <size_t N> static bool endsWithAny(const UString & text, const char* const (&values)[N])
{
    for (size_t i = 0; i < N; i++) {
        if (text.endsWith(UString(values[i])))
            return true;
    }
    return false;
}

static bool isBiosFirmwareName(const UString & name)
{
    static const char* const words[] = { "BIOS", "bios", "UEFI", "uefi" };
    static const char* const suffixes[] = { ".CAP", ".cap", ".ROM", ".rom", ".FD", ".fd", ".bin", ".BIN" };
    return containsAny(name, words) || endsWithAny(name, suffixes);
}

static bool isTdkFirmwareName(const UString & name)
{
    static const char* const words[] = { "SPI", "spi" };
    return isBiosFirmwareName(name) || containsAny(name, words);
}

static bool isTdkUtilityName(const UString & name)
{
    static const char* const words[] = { "FLASH", "flash" };
    static const char* const suffixes[] = { ".EXE", ".exe", ".EFI", ".efi", ".DLL", ".dll" };
    return containsAny(name, words) || endsWithAny(name, suffixes);
}

static bool hasFirmwareSuffix(const UString & name)
{
    static const char* const suffixes[] = { ".bin", ".BIN", ".fd", ".FD", ".rom", ".ROM", ".cap", ".CAP" };
    return endsWithAny(name, suffixes);
}

// The files a PFAT header text names, each with the number of blocks it takes
struct PFAT_FILE_INFO {
    std::string name;
    UINT32 blockCount;
    UINT32 flags;
    UINT32 parameter;
};

static std::string trimSpaces(const std::string & text)
{
    const size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return std::string();
    const size_t last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

// A PFAT header holds one line per file after its title: a flags value, a parameter, the block count, and the
// file name after a semicolon
static void parsePfatHeaderText(const std::string & text, std::vector<PFAT_FILE_INFO> & files)
{
    size_t lineStart = 0;
    bool firstLine = true;
    while (lineStart < text.size() && files.size() < PFAT_FILE_COUNT_LIMIT) {
        size_t lineEnd = text.find('\n', lineStart);
        if (lineEnd == std::string::npos)
            lineEnd = text.size();
        std::string line = trimSpaces(text.substr(lineStart, lineEnd - lineStart));
        lineStart = lineEnd + 1;
        if (firstLine) {
            firstLine = false;
            continue; // the title
        }
        const size_t semicolon = line.find(';');
        if (semicolon == std::string::npos)
            continue;
        std::string before = line.substr(0, semicolon);
        PFAT_FILE_INFO file;
        file.name = trimSpaces(line.substr(semicolon + 1));
        std::vector<std::string> tokens;
        size_t tokenStart = 0;
        while (tokenStart < before.size()) {
            tokenStart = before.find_first_not_of(" \t", tokenStart);
            if (tokenStart == std::string::npos)
                break;
            size_t tokenEnd = before.find_first_of(" \t", tokenStart);
            if (tokenEnd == std::string::npos)
                tokenEnd = before.size();
            tokens.push_back(before.substr(tokenStart, tokenEnd - tokenStart));
            tokenStart = tokenEnd;
        }
        if (tokens.size() < PFAT_HEADER_TOKEN_COUNT || file.name.empty())
            continue;
        file.flags = (UINT32)strtoul(tokens[0].c_str(), NULL, 0);
        file.parameter = (UINT32)strtoul(tokens[1].c_str(), NULL, 0);
        file.blockCount = (UINT32)strtoul(tokens[2].c_str(), NULL, 0);
        if (file.blockCount == 0)
            continue;
        files.push_back(file);
    }
}

// The header of a PFAT block is valid when its script and data fit the file it is in. The next block of a file
// follows the previous one, so a candidate signature length can be checked by reading what comes after it
static bool pfatBlockHeaderAt(const UByteArray & buffer, const UINT32 offset, INTEL_BIOS_GUARD_HEADER & header)
{
    if ((UINT64)offset + INTEL_BIOS_GUARD_HEADER_SIZE > (UINT64)buffer.size())
        return false;
    if (!ByteReader(buffer).read(offset, header))
        return false;
    if (header.ScriptSize == 0 || header.DataSize == 0)
        return false;
    const UINT64 end = (UINT64)offset + INTEL_BIOS_GUARD_HEADER_SIZE + header.ScriptSize + header.DataSize;
    return end <= (UINT64)buffer.size();
}

// An Insyde iFlash update wraps one or more images, each with its own header. The flash tool writes the BIOS
// image, and on some platforms the ME, EC and other images, one after another
static USTATUS parseInsydeIflash(ParserContext & context, const UByteArray & buffer, const UINT32 localOffset,
                                 const UModelIndex & parent, UModelIndex & index)
{
    if (parent.isValid() && context.nestedTooDeep(parent))
        return U_SUCCESS;

    // Read the first image header, and the ones that follow it at their declared sizes
    struct IFLASH_IMAGE {
        UINT32 offset;
        INSYDE_IFLASH_HEADER header;
    };
    std::vector<IFLASH_IMAGE> images;
    UINT32 offset = 0;
    while ((UINT64)offset + INSYDE_IFLASH_HEADER_SIZE <= (UINT64)buffer.size()) {
        IFLASH_IMAGE image;
        image.offset = offset;
        if (!ByteReader(buffer).read(offset, image.header)
            || UByteArray(reinterpret_cast<const char*>(image.header.Signature), 8) != INSYDE_IFLASH_SIGNATURE)
            break;
        if (image.header.TotalSize == 0
            || image.header.ImageSize == 0
            || image.header.TotalSize < image.header.ImageSize
            || (UINT64)offset + INSYDE_IFLASH_HEADER_SIZE + image.header.TotalSize > (UINT64)buffer.size()) {
            if (images.empty()) {
                context.msgError(VendorUpdateMessages::InsydeIflashSizeInvalid,
                                 usprintf("Insyde iFlash image size of %Xh (%u) bytes is invalid",
                                          image.header.TotalSize, image.header.TotalSize));
                return U_INVALID_CAPSULE;
            }
            break;
        }
        images.push_back(image);
        offset += INSYDE_IFLASH_HEADER_SIZE + image.header.TotalSize;
    }

    if (images.empty())
        return U_ITEM_NOT_FOUND;

    // The image fields of an iFlash file are not at the start of the item when another one comes first, so a
    // file with several images gets a container item that holds them all
    UModelIndex containerIndex;
    UModelIndex firstIndex;
    const bool wrapped = images.size() > 1 || offset != (UINT32)buffer.size();
    UModelIndex parentIndex = parent;
    UINT32 baseOffset = localOffset;
    if (wrapped) {
        containerIndex = context.model->addItem(localOffset, Types::Capsule, Subtypes::InsydeIflashCapsule,
                                                UString("Insyde iFlash update file"), UString(), UString(),
                                                UByteArray(), buffer, UByteArray(), Fixed, parent);
        parentIndex = containerIndex;
        baseOffset = 0;
    }

    for (size_t i = 0; i < images.size(); i++) {
        const IFLASH_IMAGE & image = images[i];
        const UByteArray header = buffer.mid(image.offset, INSYDE_IFLASH_HEADER_SIZE);
        const UByteArray body = buffer.mid(image.offset + INSYDE_IFLASH_HEADER_SIZE, image.header.ImageSize);
        const UByteArray tail = buffer.mid(image.offset + INSYDE_IFLASH_HEADER_SIZE + image.header.ImageSize,
                                           image.header.TotalSize - image.header.ImageSize);
        const UString tag = trimTagPadding(asciiField(image.header.ImageTag, 8));
        UString info = UString("Image tag: ") + tag;
        info += UString("\n") + usprintf("Image size: %Xh (%u)", image.header.ImageSize, image.header.ImageSize);
        info += UString("\n")
            + usprintf("Padding size: %Xh (%u)", image.header.TotalSize - image.header.ImageSize,
                       image.header.TotalSize - image.header.ImageSize);

        UModelIndex imageIndex = context.model->addItem(
            baseOffset + image.offset, Types::Capsule, Subtypes::InsydeIflashCapsule,
            UString("Insyde iFlash image"), tag, info, header, body, tail, Fixed, parentIndex);
        if (!imageIndex.isValid())
            return U_OUT_OF_RESOURCES;
        if (!firstIndex.isValid())
            firstIndex = imageIndex;

        // The BIOS image of an iFlash update is a whole image or a BIOS region, as the flash tool writes it. The
        // ME and EC images are raw data that other parsers read if they can
        UModelIndex parsedIndex;
        if (tag == UString("BIOSIMG")) {
            (void)parseImage(context, body, INSYDE_IFLASH_HEADER_SIZE, imageIndex, parsedIndex);
        }
        else if (tag == UString("ME_IMG")) {
            (void)parseMeRegion(context, body, INSYDE_IFLASH_HEADER_SIZE, imageIndex, parsedIndex);
        }
        else {
            // A driver image can carry the update itself: one sampled package puts BIOSIMG, the INI, EC and
            // other images inside _DRV_IMG, where the outer size hides them as one opaque body
            const int nestedOffset = body.indexOf(INSYDE_IFLASH_SIGNATURE);
            if (nestedOffset >= 0) {
                if (nestedOffset > 0)
                    addPadding(context.model, INSYDE_IFLASH_HEADER_SIZE, body.left(nestedOffset), imageIndex);
                UModelIndex nestedIndex;
                (void)parseInsydeIflash(context, body.mid(nestedOffset),
                                        INSYDE_IFLASH_HEADER_SIZE + (UINT32)nestedOffset, imageIndex, nestedIndex);
            }
        }
    }

    // The bytes after a single image belong to no image, and a file with several images has a container item
    if (wrapped && offset < (UINT32)buffer.size()) {
        const UByteArray rest = buffer.mid(offset);
        context.model->addItem(baseOffset + offset, Types::Padding, getPaddingType(rest), UString("Padding"),
                               UString(), UString(), UByteArray(), rest, UByteArray(), Fixed, parentIndex);
    }

    index = wrapped ? containerIndex : firstIndex;
    return U_SUCCESS;
}

// An AMI BIOS Guard PFAT update holds blocks of a firmware image, each with the script that writes it to flash.
// The header text tells the files the blocks make up, in flash address order
static USTATUS parseAmiPfat(ParserContext & context, const UByteArray & buffer, const UINT32 localOffset,
                            const UModelIndex & parent, UModelIndex & index)
{
    // A PFAT can hold another PFAT in its trailing data, and a malformed one can nest deeply
    if (parent.isValid() && context.nestedTooDeep(parent))
        return U_SUCCESS;

    AMI_PFAT_HEADER header;
    if (!ByteReader(buffer).read(0, header)
        || UByteArray(reinterpret_cast<const char*>(header.Tag), 8) != AMI_PFAT_TAG)
        return U_ITEM_NOT_FOUND;

    // The tag alone is too short to tell an update from a driver that holds it as data: the text names the
    // configuration, and the header has to hold it
    if (header.Size < sizeof(AMI_PFAT_HEADER) + AMI_PFAT_HEADER_TEXT.size()
        || header.Size > (UINT32)buffer.size()
        || buffer.mid(sizeof(AMI_PFAT_HEADER), AMI_PFAT_HEADER_TEXT.size()) != AMI_PFAT_HEADER_TEXT) {
        context.msgError(
            VendorUpdateMessages::AmiPfatHeaderSizeInvalid,
            usprintf("AMI BIOS Guard PFAT header size of %Xh (%u) bytes is invalid", header.Size, header.Size));
        return U_INVALID_CAPSULE;
    }

    // Read the file entries of the header text, and the block count they add up to
    std::string headerText(reinterpret_cast<const char*>(buffer.constData()) + sizeof(AMI_PFAT_HEADER),
                           (size_t)header.Size - sizeof(AMI_PFAT_HEADER));
    std::vector<PFAT_FILE_INFO> files;
    parsePfatHeaderText(headerText, files);
    UINT64 declaredBlockCount = 0;
    for (size_t i = 0; i < files.size(); i++)
        declaredBlockCount += files[i].blockCount;
    const UINT32 declaredBlocks = declaredBlockCount > UINT32_MAX ? UINT32_MAX : (UINT32)declaredBlockCount;

    const UByteArray body = buffer.mid(header.Size);
    UString info;
    if (!files.empty())
        info += usprintf("Files: %u", (unsigned)files.size());
    if (!files.empty() && declaredBlocks)
        info += UString("\n") + usprintf("Blocks: %u", declaredBlocks);

    // Add the update item before its blocks, so they can be found under it
    index = context.model->addItem(localOffset, Types::Capsule, Subtypes::AmiPfatCapsule,
                                   UString("AMI BIOS Guard PFAT"), UString(), info, buffer.left(header.Size), body,
                                   UByteArray(), Fixed, parent);
    if (!index.isValid())
        return U_OUT_OF_RESOURCES;

    // Walk the blocks from the end of the header. The files are laid out in the order of the header entries
    std::vector<UByteArray> fileData(files.size());
    std::vector<std::vector<UINT32>> fileBlockOffsets(files.size());
    UINT32 blockOffset = header.Size;
    UINT32 blockNumber = 0;
    UINT32 fileIndex = UINT32_MAX;
    UINT32 fileBlock = 0;
    while (blockOffset < (UINT32)buffer.size()) {
        // Bytes after the last block may be another PFAT, such as the OOB data of a flash tool, or padding
        if ((UINT64)blockOffset + sizeof(AMI_PFAT_HEADER) <= (UINT64)buffer.size()) {
            AMI_PFAT_HEADER next;
            if (ByteReader(buffer).read(blockOffset, next)
                && UByteArray(reinterpret_cast<const char*>(next.Tag), 8) == AMI_PFAT_TAG) {
                UModelIndex nested;
                (void)parseAmiPfat(context, buffer.mid(blockOffset), blockOffset, index, nested);
                if (nested.isValid())
                    break;
            }
        }

        INTEL_BIOS_GUARD_HEADER blockHeader;
        if (!pfatBlockHeaderAt(buffer, blockOffset, blockHeader)) {
            // Not a block: keep the rest as data that nothing explains, with a note when a block was expected
            const UByteArray rest = buffer.mid(blockOffset);
            context.model->addItem(blockOffset, Types::Padding, getPaddingType(rest), UString("Padding"),
                                   UString(), UString(), UByteArray(), rest, UByteArray(), Fixed, index);
            if (blockNumber < declaredBlocks && !files.empty()) {
                context.msgError(
                    VendorUpdateMessages::PfatBlockInvalid,
                    usprintf("PFAT block %u is missing or invalid at offset %Xh", blockNumber, blockOffset),
                    index);
            }
            break;
        }

        const UINT32 scriptOffset = blockOffset + INTEL_BIOS_GUARD_HEADER_SIZE;
        const UINT32 dataOffset = scriptOffset + blockHeader.ScriptSize;
        UINT32 blockEnd = dataOffset + blockHeader.DataSize;

        // A signed flash address map keeps a signature after the data, whose header gives the RSA key size
        UINT32 signatureLength = 0;
        if (blockHeader.Attributes & INTEL_BIOS_GUARD_ATTRIBUTE_SFAM) {
            INTEL_BIOS_GUARD_SIGNATURE_HEADER signatureHeader;
            if (ByteReader(buffer).read(dataOffset + blockHeader.DataSize, signatureHeader)) {
                if (signatureHeader.Unknown0 == 1)
                    signatureLength =
                        INTEL_BIOS_GUARD_SIGNATURE_HEADER_SIZE + INTEL_BIOS_GUARD_SIGNATURE_RSA2K_SIZE;
                else if (signatureHeader.Unknown0 == 2
                         || signatureHeader.Unknown0 == INTEL_BIOS_GUARD_SIGNATURE_RSA3K_TYPE)
                    signatureLength =
                        INTEL_BIOS_GUARD_SIGNATURE_HEADER_SIZE + INTEL_BIOS_GUARD_SIGNATURE_RSA3K_SIZE;
            }
            if (signatureLength == 0) {
                // Some tools leave the key size fields zero, so take the size whose end holds a block or the end
                // of the file
                const UINT32 candidates[2] = {
                    INTEL_BIOS_GUARD_SIGNATURE_HEADER_SIZE + INTEL_BIOS_GUARD_SIGNATURE_RSA2K_SIZE,
                    INTEL_BIOS_GUARD_SIGNATURE_HEADER_SIZE + INTEL_BIOS_GUARD_SIGNATURE_RSA3K_SIZE
                };
                for (size_t c = 0; c < 2; c++) {
                    const UINT64 candidateEnd = (UINT64)dataOffset + blockHeader.DataSize + candidates[c];
                    INTEL_BIOS_GUARD_HEADER nextBlock;
                    if (candidateEnd == (UINT64)buffer.size()
                        || (candidateEnd <= (UINT64)buffer.size()
                            && pfatBlockHeaderAt(buffer, (UINT32)candidateEnd, nextBlock))) {
                        signatureLength = candidates[c];
                        break;
                    }
                }
            }
            if (signatureLength == 0) {
                signatureLength = INTEL_BIOS_GUARD_SIGNATURE_HEADER_SIZE + INTEL_BIOS_GUARD_SIGNATURE_RSA3K_SIZE;
                context.msgError(
                    VendorUpdateMessages::PfatBlockSignatureSizeUnknown,
                    usprintf("PFAT block %u signature size is unknown, assuming 3072 bits", blockNumber), index);
            }
            if ((UINT64)blockEnd + signatureLength > (UINT64)buffer.size()) {
                context.msgError(VendorUpdateMessages::PfatBlockSignatureCut,
                                 usprintf("PFAT block %u signature runs past the end of the file", blockNumber),
                                 index);
                const UINT32 available = (UINT32)buffer.size() - blockEnd;
                signatureLength = available > INTEL_BIOS_GUARD_SIGNATURE_HEADER_SIZE ? available : 0;
            }
            blockEnd += signatureLength;
        }

        // Name the block after its file, and say which of the file's blocks it is
        UString fileName;
        UINT32 remaining = blockNumber;
        fileIndex = UINT32_MAX;
        fileBlock = 0;
        for (size_t i = 0; i < files.size(); i++) {
            if (remaining < files[i].blockCount) {
                fileIndex = (UINT32)i;
                fileBlock = remaining;
                fileName = uFromLatin1(files[i].name.c_str(), files[i].name.size());
                break;
            }
            remaining -= files[i].blockCount;
        }

        UString blockInfo = usprintf("Version: %u.%u", blockHeader.VersionMajor, blockHeader.VersionMinor);
        blockInfo += UString("\n")
            + usprintf("Script version: %u.%u", blockHeader.ScriptVersionMajor, blockHeader.ScriptVersionMinor);
        blockInfo +=
            UString("\n") + usprintf("Script size: %Xh (%u)", blockHeader.ScriptSize, blockHeader.ScriptSize);
        blockInfo += UString("\n") + usprintf("Data size: %Xh (%u)", blockHeader.DataSize, blockHeader.DataSize);
        blockInfo += UString("\n") + usprintf("BIOS SVN: %u", blockHeader.BiosSvn);
        blockInfo += UString("\n") + usprintf("EC SVN: %u", blockHeader.EcSvn);
        if (!fileName.isEmpty()) {
            blockInfo += UString("\n") + UString("File: ") + fileName;
            blockInfo += UString("\n") + usprintf("Block: %u of %u", fileBlock + 1, files[fileIndex].blockCount);
            if (fileIndex < files.size() && (files[fileIndex].flags & PFAT_FILE_FLAG_BACKUP))
                blockInfo += UString("\n") + UString("Backup: yes");
        }
        if (signatureLength)
            blockInfo += UString("\n") + usprintf("Signature size: %Xh (%u)", signatureLength, signatureLength);

        const UByteArray blockBody = buffer.mid(scriptOffset, blockEnd - scriptOffset);
        const UModelIndex blockIndex = context.model->addItem(
            blockOffset, Types::PfatBlock, Subtypes::PfatUpdateBlock, UString("BIOS Guard block"), fileName,
            blockInfo, buffer.mid(blockOffset, INTEL_BIOS_GUARD_HEADER_SIZE), blockBody, UByteArray(), Fixed,
            index);
        if (!blockIndex.isValid())
            return U_OUT_OF_RESOURCES;

        // The script, the data it writes, and the signature over both
        const UByteArray script = buffer.mid(scriptOffset, blockHeader.ScriptSize);
        context.model->addItem(INTEL_BIOS_GUARD_HEADER_SIZE, Types::PfatBlock, Subtypes::PfatScript,
                               UString("BIOS Guard script"), UString(),
                               usprintf("Opcode count: %u", blockHeader.ScriptSize / 8), UByteArray(), script,
                               UByteArray(), Fixed, blockIndex);

        const UByteArray data = buffer.mid(dataOffset, blockHeader.DataSize);
        context.model->addItem(INTEL_BIOS_GUARD_HEADER_SIZE + blockHeader.ScriptSize, Types::PfatBlock,
                               Subtypes::PfatData, UString("BIOS Guard data"), fileName, UString(), UByteArray(),
                               data, UByteArray(), Fixed, blockIndex);
        if (fileIndex < fileData.size() && fileBlock < files[fileIndex].blockCount) {
            fileData[fileIndex] += data;
            fileBlockOffsets[fileIndex].push_back(blockOffset);
        }

        if (signatureLength) {
            const UINT32 signatureOffset = dataOffset + blockHeader.DataSize;
            const UINT32 rsaSize = signatureLength - INTEL_BIOS_GUARD_SIGNATURE_HEADER_SIZE;
            UINT32 keyBits = RSA2K_KEY_BITS;
            if (rsaSize == INTEL_BIOS_GUARD_SIGNATURE_RSA3K_SIZE)
                keyBits = RSA3K_KEY_BITS;
            context.model->addItem(INTEL_BIOS_GUARD_HEADER_SIZE + blockHeader.ScriptSize + blockHeader.DataSize,
                                   Types::PfatBlock, Subtypes::PfatSignature, UString("BIOS Guard signature"),
                                   UString(), usprintf("Key size: %u bits", keyBits),
                                   buffer.mid(signatureOffset, INTEL_BIOS_GUARD_SIGNATURE_HEADER_SIZE),
                                   buffer.mid(signatureOffset + INTEL_BIOS_GUARD_SIGNATURE_HEADER_SIZE, rsaSize),
                                   UByteArray(), Fixed, blockIndex);
        }

        blockOffset = blockEnd;
        blockNumber++;
    }

    if (!files.empty() && (UINT64)blockNumber != declaredBlockCount)
        context.msgError(VendorUpdateMessages::PfatBlockCountMismatch,
                         usprintf("PFAT header names %u blocks, the file holds %u", declaredBlocks, blockNumber),
                         index);

    // The blocks of the files without the backup flag make up the primary flash image, in header order. It is
    // kept as uncompressed data of a zero-size item, because its bytes are not contiguous in the update file
    if (context.virtualViews && !files.empty() && (UINT64)blockNumber == declaredBlockCount && blockNumber > 0) {
        UByteArray primary;
        UINT32 primaryFiles = 0;
        UINT32 backupFiles = 0;
        for (size_t i = 0; i < files.size(); i++) {
            if (files[i].flags & PFAT_FILE_FLAG_BACKUP) {
                backupFiles++;
                continue;
            }
            primary += fileData[i];
            primaryFiles++;
        }

        UINT32 descriptorSignature = 0;
        const bool hasDescriptor = ByteReader(primary).read(0x10, descriptorSignature)
            && descriptorSignature == FLASH_DESCRIPTOR_SIGNATURE;
        if (primaryFiles >= 2
            && primary.size() >= 0x100000
            && (hasDescriptor || primary.indexOf(UByteArray("_FVH", 4)) >= 0)) {
            UString sourceBlocks = "Source blocks:";
            for (size_t i = 0; i < files.size(); i++) {
                if (files[i].flags & PFAT_FILE_FLAG_BACKUP)
                    continue;
                for (size_t b = 0; b < fileBlockOffsets[i].size(); b++)
                    sourceBlocks += usprintf(" %Xh", fileBlockOffsets[i][b]);
            }
            UString imageInfo = usprintf("Virtual view: assembled from %u primary files, %u backup files skipped",
                                         primaryFiles, backupFiles);
            imageInfo +=
                UString("\n") + usprintf("Size: %Xh (%u)", (UINT32)primary.size(), (UINT32)primary.size());
            imageInfo += UString("\n") + sourceBlocks;
            const UModelIndex imageIndex = context.model->addItem(
                (UINT32)buffer.size(), Types::Image, Subtypes::VirtualImage, UString("Full SPI image"), UString(),
                imageInfo, UByteArray(), UByteArray(), UByteArray(), Fixed, index, CREATE_MODE_APPEND, true);
            if (!imageIndex.isValid())
                return U_OUT_OF_RESOURCES;
            context.model->setUncompressedData(imageIndex, primary);
            context.model->setCompressed(imageIndex, true);
            UModelIndex nestedIndex;
            (void)parseImage(context, primary, 0, imageIndex, nestedIndex);
        }
    }

    return U_SUCCESS;
}

// Sum of 16-bit little-endian words, zero for a valid UCP module
static UINT16 ucpChecksum16(const UByteArray & data, const UINT32 offset, const UINT32 size)
{
    UINT32 sum = 0;
    for (UINT32 i = 0; i + 1 < size; i += 2)
        sum += (UINT8)data.at(offset + i) | ((UINT8)data.at(offset + i + 1) << 8);
    if (size & 1)
        sum += (UINT8)data.at(offset + size - 1);
    return (UINT16)sum;
}

static bool ucpTagAt(const UByteArray & data, const UINT32 offset, const UByteArray & tag)
{
    return (UINT64)offset + 4 <= (UINT64)data.size() && data.mid(offset, 4) == tag;
}

// Whether a whole AMI UCP update starts at an offset, and how long it is. Used to find one inside a vendor
// executable, where the update follows the PE image. The work budget keeps a file full of tags from making the
// checksum checks quadratic
static bool ucpUpdateAt(const UByteArray & buffer, const UINT32 offset, UINT32 & size, UINT64 & work)
{
    UAF_HEADER header;
    if (!ByteReader(buffer).read(offset, header))
        return false;
    const UByteArray tag(reinterpret_cast<const char*>(header.ModuleTag), 4);
    if (tag != UCP_CONTAINER_TAG_UAF && tag != UCP_CONTAINER_TAG_HPU)
        return false;
    if (header.ModuleSize < UCP_MODULE_FILE_HEADER_SIZE
        || (UINT64)offset + header.ModuleSize > (UINT64)buffer.size()
        || (UINT64)offset + UCP_MODULE_HEADER_SIZE >= (UINT64)buffer.size()
        || buffer[offset + UCP_MODULE_HEADER_SIZE] != '@')
        return false;
    if (work < header.ModuleSize)
        return false;
    work -= header.ModuleSize;
    if (ucpChecksum16(buffer, offset, header.ModuleSize) != 0)
        return false;
    size = header.ModuleSize;
    return true;
}

// Whether an AMI BIOS Guard PFAT update starts at an offset, and the end of its header
static bool pfatUpdateAt(const UByteArray & buffer, const UINT32 offset, UINT32 & headerEnd)
{
    AMI_PFAT_HEADER header;
    if (!ByteReader(buffer).read(offset, header))
        return false;
    if (UByteArray(reinterpret_cast<const char*>(header.Tag), 8) != AMI_PFAT_TAG)
        return false;
    if (header.Size < sizeof(AMI_PFAT_HEADER) + AMI_PFAT_HEADER_TEXT.size()
        || (UINT64)offset + header.Size > (UINT64)buffer.size())
        return false;
    if (buffer.mid(offset + sizeof(AMI_PFAT_HEADER), AMI_PFAT_HEADER_TEXT.size()) != AMI_PFAT_HEADER_TEXT)
        return false;
    INTEL_BIOS_GUARD_HEADER block;
    if (!pfatBlockHeaderAt(buffer, offset + header.Size, block))
        return false;
    headerEnd = offset + header.Size;
    return true;
}

// Whether an Insyde iFlash image starts at an offset
static bool iflashUpdateAt(const UByteArray & buffer, const UINT32 offset, UINT32 & size)
{
    INSYDE_IFLASH_HEADER header;
    if (!ByteReader(buffer).read(offset, header)
        || UByteArray(reinterpret_cast<const char*>(header.Signature), 8) != INSYDE_IFLASH_SIGNATURE)
        return false;
    if (header.TotalSize < header.ImageSize
        || header.ImageSize == 0
        || (UINT64)offset + INSYDE_IFLASH_HEADER_SIZE + header.TotalSize > (UINT64)buffer.size())
        return false;
    size = INSYDE_IFLASH_HEADER_SIZE + header.TotalSize;
    return true;
}

// Finds the update container a vendor executable carries after its PE image. The largest valid UCP wins, as a
// UCP can hold other update files and its tags can appear in their data too
static bool findEmbeddedVendorUpdate(const UByteArray & buffer, UINT32 & offset, UINT8 & kind)
{
    UINT32 bestUcpOffset = 0;
    UINT32 bestUcpSize = 0;
    UINT64 work = 4 * (UINT64)buffer.size() + 0x100000;
    UINT32 candidates = 0;
    const UINT32 maxCandidates = 1024;
    const UByteArray tags[2] = { UCP_CONTAINER_TAG_UAF, UCP_CONTAINER_TAG_HPU };
    for (size_t t = 0; t < 2; t++) {
        int pos = 0;
        while ((pos = buffer.indexOf(tags[t], pos)) >= 0) {
            if (candidates >= maxCandidates)
                break;
            candidates++;
            UINT32 size = 0;
            if (ucpUpdateAt(buffer, (UINT32)pos, size, work) && size > bestUcpSize) {
                bestUcpSize = size;
                bestUcpOffset = (UINT32)pos;
            }
            pos++;
        }
    }
    if (bestUcpSize) {
        offset = bestUcpOffset;
        kind = 2;
        return true;
    }

    // PFAT and iFlash have no total size in their first header that a scanner can compare, so the first valid one
    // wins
    int pos = 0;
    UINT32 pfatCandidates = 0;
    while ((pos = buffer.indexOf(AMI_PFAT_TAG, pos)) >= 0) {
        if (pfatCandidates >= 1024)
            break;
        pfatCandidates++;
        if (pos >= 8) {
            UINT32 headerEnd = 0;
            if (pfatUpdateAt(buffer, (UINT32)pos - 8, headerEnd)) {
                offset = (UINT32)pos - 8;
                kind = 0;
                return true;
            }
        }
        pos++;
    }

    pos = 0;
    UINT32 iflashCandidates = 0;
    while ((pos = buffer.indexOf(INSYDE_IFLASH_SIGNATURE, pos)) >= 0) {
        if (iflashCandidates >= 1024)
            break;
        iflashCandidates++;
        UINT32 size = 0;
        if (iflashUpdateAt(buffer, (UINT32)pos, size)) {
            offset = (UINT32)pos;
            kind = 1;
            return true;
        }
        pos++;
    }

    return false;
}

// An AMI UCP update wraps utility modules. The first module names the whole file, and the modules after its
// header follow one another, each with a tag such as @UII, @NAL, @ROM or @ME
static USTATUS parseAmiUcp(ParserContext & context, const UByteArray & buffer, const UINT32 localOffset,
                           const UModelIndex & parent, UModelIndex & index)
{
    if (parent.isValid() && context.nestedTooDeep(parent))
        return U_SUCCESS;

    UAF_HEADER header;
    if (!ByteReader(buffer).read(0, header))
        return U_ITEM_NOT_FOUND;

    const UByteArray tag(reinterpret_cast<const char*>(header.ModuleTag), 4);
    if (tag != UCP_CONTAINER_TAG_UAF && tag != UCP_CONTAINER_TAG_HPU)
        return U_ITEM_NOT_FOUND;

    // The first module spans the whole update, and the modules after its header start with their tag
    const bool sizeFits = header.ModuleSize >= UCP_MODULE_FILE_HEADER_SIZE
        && header.ModuleSize > UCP_MODULE_HEADER_SIZE
        && header.ModuleSize <= (UINT32)buffer.size();
    const bool hasTag = (UINT32)buffer.size() > UCP_MODULE_HEADER_SIZE && buffer[UCP_MODULE_HEADER_SIZE] == '@';
    if (!sizeFits || !hasTag) {
        context.msgError(
            VendorUpdateMessages::AmiUcpModuleSizeInvalid,
            usprintf("AMI UCP module size of %Xh (%u) bytes is invalid", header.ModuleSize, header.ModuleSize));
        return U_INVALID_CAPSULE;
    }

    const UINT16 sum = ucpChecksum16(buffer, 0, header.ModuleSize);
    UString info = UString("Tag: ") + uFromLatin1(reinterpret_cast<const char*>(header.ModuleTag), 4);
    info += UString("\n") + usprintf("Module size: %Xh (%u)", header.ModuleSize, header.ModuleSize);
    info += UString("\n") + usprintf("Checksum: %04Xh", header.Checksum);
    if (sum == 0)
        info += UString(", valid");
    else {
        info += UString(", invalid");
        context.msgError(VendorUpdateMessages::AmiUcpChecksumInvalid,
                         UString("AMI UCP module checksum is invalid"));
        return U_INVALID_CAPSULE;
    }

    // The header is the first module's header, the body holds the modules, and data after the update is a tail
    index = context.model->addItem(localOffset, Types::Capsule, Subtypes::AmiUcpCapsule, UString("AMI UCP update"),
                                   UString(), info, buffer.left(UCP_MODULE_HEADER_SIZE),
                                   buffer.mid(UCP_MODULE_HEADER_SIZE, header.ModuleSize - UCP_MODULE_HEADER_SIZE),
                                   buffer.mid(header.ModuleSize), Fixed, parent);
    if (!index.isValid())
        return U_OUT_OF_RESOURCES;

    // Walk the modules after the container header
    UINT32 offset = UCP_MODULE_HEADER_SIZE;
    UINT32 moduleCount = 0;
    while (offset < header.ModuleSize) {
        if (buffer[offset] != '@')
            break;

        UAF_HEADER moduleHeader;
        if (!ByteReader(buffer).read(offset, moduleHeader)
            || moduleHeader.ModuleSize < UCP_MODULE_FILE_HEADER_SIZE
            || (UINT64)offset + moduleHeader.ModuleSize > (UINT64)header.ModuleSize)
            break;

        UAF_MODULE moduleFile;
        if (!ByteReader(buffer).read(offset + UCP_MODULE_HEADER_SIZE, moduleFile))
            break;

        UString moduleTag = uFromLatin1(reinterpret_cast<const char*>(moduleHeader.ModuleTag), 4);
        const UINT16 moduleSum = ucpChecksum16(buffer, offset, moduleHeader.ModuleSize);
        UString moduleInfo = UString("Tag: ") + moduleTag;
        moduleInfo +=
            UString("\n") + usprintf("Module size: %Xh (%u)", moduleHeader.ModuleSize, moduleHeader.ModuleSize);
        moduleInfo += UString("\n")
            + usprintf("Compressed size: %Xh (%u)", moduleFile.CompressSize, moduleFile.CompressSize);
        moduleInfo +=
            UString("\n") + usprintf("Original size: %Xh (%u)", moduleFile.OriginalSize, moduleFile.OriginalSize);
        moduleInfo += UString("\n") + usprintf("Checksum: %04Xh", moduleHeader.Checksum);
        moduleInfo += moduleSum == 0 ? UString(", valid") : UString(", invalid");

        // The payload follows the module header. A module whose sizes differ holds EFI/Tiano compressed data
        UByteArray payload = buffer.mid(offset + UCP_MODULE_FILE_HEADER_SIZE,
                                        moduleHeader.ModuleSize - UCP_MODULE_FILE_HEADER_SIZE);
        UByteArray content;
        bool compressed = moduleFile.CompressSize != moduleFile.OriginalSize;
        bool decompressed = false;
        if (compressed) {
            const UINT32 payloadSize = (UINT32)payload.size();
            const bool paddedWithinLimit = moduleFile.CompressSize <= payloadSize
                || moduleFile.CompressSize - payloadSize <= UCP_TRAILING_PADDING_LIMIT;
            if (paddedWithinLimit) {
                UByteArray compressedData = buffer.mid(offset + UCP_MODULE_HEADER_SIZE, sizeof(UAF_MODULE));
                const UINT32 copySize =
                    moduleFile.CompressSize < payloadSize ? (UINT32)moduleFile.CompressSize : payloadSize;
                compressedData += payload.left(copySize);
                if (copySize < moduleFile.CompressSize)
                    compressedData += UByteArray((int)(moduleFile.CompressSize - copySize), '\x00');
                UINT8 algorithm = COMPRESSION_ALGORITHM_UNKNOWN;
                UINT32 dictionarySize = 0;
                if (decompress(compressedData, EFI_STANDARD_COMPRESSION, algorithm, dictionarySize, content)
                        == U_SUCCESS
                    && (UINT32)content.size() == moduleFile.OriginalSize)
                    decompressed = true;
            }
            if (!decompressed) {
                content.clear();
                context.msgError(VendorUpdateMessages::AmiUcpDecompressionFailed,
                                 UString("Decompression of ") + moduleTag + UString(" module failed"), index);
            }
        }
        else {
            UINT32 contentSize = (UINT32)payload.size();
            if (moduleFile.OriginalSize < contentSize)
                contentSize = moduleFile.OriginalSize;
            content = payload.left(contentSize);
        }

        // Name the module after its tag and what it holds
        UINT8 moduleSubtype = Subtypes::UcpGenericModule;
        UString moduleName("UCP module");
        if (moduleTag == UString("@UII")) {
            moduleSubtype = Subtypes::UcpInfoModule;
            moduleName = UString("UCP info");
        }
        else if (moduleTag == UString("@NAL")) {
            moduleSubtype = Subtypes::UcpNameListModule;
            moduleName = UString("UCP name list");
        }
        else if (moduleTag.startsWith("@ME")) {
            moduleSubtype = Subtypes::UcpMeModule;
            moduleName = UString("UCP ME image");
        }
        else if (moduleTag.startsWith("@EC")) {
            moduleSubtype = Subtypes::UcpEcModule;
            moduleName = UString("UCP EC image");
        }
        else if (moduleTag.startsWith("@INS")) {
            moduleSubtype = Subtypes::UcpInsydeModule;
            moduleName = UString("UCP Insyde update");
        }
        else if (moduleTag.startsWith("@ROM") || moduleTag.startsWith("@R0")) {
            moduleSubtype = Subtypes::UcpBiosModule;
            moduleName = UString("UCP BIOS image");
        }

        if (ucpTagAt(content, 0, UCP_CONTAINER_TAG_UAF) || ucpTagAt(content, 0, UCP_CONTAINER_TAG_HPU)) {
            moduleSubtype = Subtypes::UcpNestedUcpModule;
            moduleName = UString("UCP nested update");
        }

        const UModelIndex moduleIndex = context.model->addItem(
            offset, Types::UcpModule, moduleSubtype, moduleName, moduleTag, moduleInfo,
            buffer.mid(offset, UCP_MODULE_FILE_HEADER_SIZE), payload, UByteArray(), Fixed, index);
        if (!moduleIndex.isValid())
            return U_OUT_OF_RESOURCES;

        if (moduleSum != 0)
            context.msgError(VendorUpdateMessages::AmiUcpModuleChecksumInvalid,
                             UString("The ") + moduleTag + UString(" module checksum is invalid"), moduleIndex);

        // A compressed module carries its data decompressed, which the tree contract treats like a compressed
        // section: children tile the decompressed bytes from the end of the module header
        if (decompressed) {
            context.model->setUncompressedData(moduleIndex, content);
            context.model->setCompressed(moduleIndex, true);
        }

        // Parse what the module holds, when it is a structure UEFITool knows
        UModelIndex nestedIndex;
        if (ucpTagAt(content, 0, UCP_CONTAINER_TAG_UAF) || ucpTagAt(content, 0, UCP_CONTAINER_TAG_HPU))
            (void)parseAmiUcp(context, content, UCP_MODULE_FILE_HEADER_SIZE, moduleIndex, nestedIndex);
        else if (content.startsWith(INSYDE_IFLASH_SIGNATURE))
            (void)parseInsydeIflash(context, content, UCP_MODULE_FILE_HEADER_SIZE, moduleIndex, nestedIndex);
        else if (content.size() >= 16 && content.mid(8, AMI_PFAT_TAG.size()) == AMI_PFAT_TAG)
            (void)parseAmiPfat(context, content, UCP_MODULE_FILE_HEADER_SIZE, moduleIndex, nestedIndex);
        else if (moduleTag.startsWith("@ME"))
            (void)parseMeRegion(context, content, UCP_MODULE_FILE_HEADER_SIZE, moduleIndex, nestedIndex);
        else if (moduleTag.startsWith("@ROM") || moduleTag.startsWith("@R0"))
            (void)parseImage(context, content, UCP_MODULE_FILE_HEADER_SIZE, moduleIndex, nestedIndex);

        // An uncompressed module can keep bytes after its data, which nothing explains. Only a parsed child
        // leaves a gap to fill; a module with no children is a leaf that keeps all its bytes
        if (!compressed && nestedIndex.isValid() && content.size() < (int)payload.size()) {
            const UByteArray rest = payload.mid(content.size());
            context.model->addItem(UCP_MODULE_FILE_HEADER_SIZE + content.size(), Types::Padding,
                                   getPaddingType(rest), UString("Padding"), UString(), UString(), UByteArray(),
                                   rest, UByteArray(), Fixed, moduleIndex);
        }

        offset += moduleHeader.ModuleSize;
        moduleCount++;
    }

    if (offset < header.ModuleSize) {
        const UByteArray rest = buffer.mid(offset, header.ModuleSize - offset);
        context.model->addItem(offset, Types::Padding, getPaddingType(rest), UString("Padding"), UString(),
                               UString(), UByteArray(), rest, UByteArray(), Fixed, index);
        context.msgError(VendorUpdateMessages::AmiUcpModuleInvalid,
                         usprintf("AMI UCP module at offset %Xh is invalid, the rest is kept as data", offset),
                         index);
    }

    context.model->addInfoLine(index, usprintf("Modules: %u", moduleCount));
    return U_SUCCESS;
}

// The Phoenix TDK packer index follows the files it names. Its entries count their offsets from the MZ header of
// the packer executable, which is the last PE image before the index
static UINT32 phoenixTdkBase(const UByteArray & buffer, const UINT32 packOffset)
{
    const UByteArray mz("MZ", 2);
    const UByteArray pe("PE\x00\x00", 4);
    int pos = buffer.lastIndexOf(mz, (int)packOffset);
    UINT32 candidates = 0;
    const ByteReader reader(buffer);
    while (pos >= 0 && candidates < 64) {
        candidates++;
        UINT32 peOffset = 0;
        const bool hasPeHeader =
            (UINT64)pos + 0x40 <= (UINT64)packOffset && reader.read((UINT32)pos + 0x3C, peOffset);
        const bool peFits = peOffset != 0
            && (UINT64)pos + peOffset + 4 <= (UINT64)packOffset
            && buffer.mid((UINT32)pos + peOffset, 4) == pe;
        if (hasPeHeader && peFits)
            return (UINT32)pos;
        pos = pos > 0 ? buffer.lastIndexOf(mz, pos - 1) : -1;
    }
    return 0;
}

static bool phoenixTdkAt(const UByteArray & buffer, const UINT32 offset, UINT32 & size, UINT32 & count)
{
    PHOENIX_TDK_HEADER header;
    if (!ByteReader(buffer).read(offset, header)
        || buffer.mid(offset, PHOENIX_TDK_SIGNATURE.size()) != PHOENIX_TDK_SIGNATURE)
        return false;
    if (header.Count == 0
        || header.Count > 4096
        || header.Size
            != PHOENIX_TDK_INDEX_HEADER_SIZE + PHOENIX_TDK_INDEX_DUMMY_SIZE + header.Count * PHOENIX_TDK_ENTRY_SIZE
        || (UINT64)offset + header.Size > (UINT64)buffer.size())
        return false;
    size = header.Size;
    count = header.Count;
    return true;
}

struct TDK_RANGE {
    UINT32 start;
    UINT32 size;
    bool index;
    UINT32 entry;
    bool operator<(const TDK_RANGE & other) const { return start < other.start; }
};

// A Phoenix TDK packer executable keeps its files before a $PACK index at its end. The index names each file,
// which can be LZMA compressed, and its offset counts from the MZ header of the packer
static USTATUS parsePhoenixTdk(ParserContext & context, const UByteArray & buffer, const UINT32 localOffset,
                               const UModelIndex & parent, UModelIndex & index)
{
    if (parent.isValid() && context.nestedTooDeep(parent))
        return U_SUCCESS;

    // Find the index, which is the only part that has a signature and a size check
    UINT32 packOffset = 0;
    UINT32 size = 0;
    UINT32 count = 0;
    int pos = 0;
    UINT32 candidates = 0;
    while ((pos = buffer.indexOf(PHOENIX_TDK_SIGNATURE, pos)) >= 0) {
        if (candidates >= 1024)
            return U_ITEM_NOT_FOUND;
        candidates++;
        if (phoenixTdkAt(buffer, (UINT32)pos, size, count)) {
            packOffset = (UINT32)pos;
            break;
        }
        pos++;
    }
    if (packOffset == 0 && !phoenixTdkAt(buffer, 0, size, count))
        return U_ITEM_NOT_FOUND;

    const UINT32 base = phoenixTdkBase(buffer, packOffset);
    if (base > packOffset)
        return U_ITEM_NOT_FOUND;

    // A packer is an executable, so its index is not at the start of a firmware image that happens to hold one
    if (packOffset != 0 && base == 0 && !buffer.startsWith(UByteArray("MZ", 2)))
        return U_ITEM_NOT_FOUND;

    // Collect the index and the files it names, keeping the ones that fit the file
    std::vector<TDK_RANGE> ranges;
    TDK_RANGE indexRange;
    indexRange.start = packOffset;
    indexRange.size = size;
    indexRange.index = true;
    indexRange.entry = 0;
    ranges.push_back(indexRange);

    std::vector<PHOENIX_TDK_ENTRY> entries;
    std::vector<UString> names;
    UINT32 valid = 0;
    for (UINT32 i = 0; i < count; i++) {
        PHOENIX_TDK_ENTRY entry;
        if (!ByteReader(buffer).read(packOffset
                                         + PHOENIX_TDK_INDEX_HEADER_SIZE
                                         + PHOENIX_TDK_INDEX_DUMMY_SIZE
                                         + i * PHOENIX_TDK_ENTRY_SIZE,
                                     entry))
            break;
        const UINT64 start = (UINT64)base + entry.Offset;
        if (entry.Size == 0 || start + entry.Size > (UINT64)buffer.size())
            continue;
        TDK_RANGE range;
        range.start = (UINT32)start;
        range.size = entry.Size;
        range.index = false;
        range.entry = (UINT32)entries.size();
        ranges.push_back(range);
        entries.push_back(entry);
        UString name = asciiField(entry.Name, sizeof(entry.Name));
        if (name.isEmpty())
            name = usprintf("Entry %u", i + 1);
        names.push_back(name);
        valid++;
    }
    if (valid == 0)
        return U_ITEM_NOT_FOUND;

    std::sort(ranges.begin(), ranges.end());

    UString info = usprintf("Index offset: %Xh (%u)", packOffset, packOffset);
    info += UString("\n") + usprintf("Index size: %Xh (%u)", size, size);
    info += UString("\n") + usprintf("Entries: %u", count);
    if (base)
        info += UString("\n") + usprintf("Packer base: %Xh (%u)", base, base);

    UModelIndex wrapper = context.model->addItem(localOffset, Types::Capsule, Subtypes::VendorUpdateCapsule,
                                                 UString("Phoenix TDK packer"), UString(), info, UByteArray(),
                                                 buffer, UByteArray(), Fixed, parent);
    if (!wrapper.isValid())
        return U_OUT_OF_RESOURCES;

    // Add the ranges in offset order, with padding for the bytes between them
    UINT32 expected = 0;
    for (size_t i = 0; i < ranges.size(); i++) {
        const TDK_RANGE & range = ranges[i];
        if (range.start < expected) {
            context.msgError(VendorUpdateMessages::PhoenixTdkOverlap,
                             usprintf("Phoenix TDK item at offset %Xh overlaps the one before it", range.start),
                             wrapper);
            continue;
        }
        if (range.start > expected) {
            const UByteArray padding = buffer.mid(expected, range.start - expected);
            context.model->addItem(expected, Types::Padding, getPaddingType(padding), UString("Padding"),
                                   UString(), UString(), UByteArray(), padding, UByteArray(), Fixed, wrapper);
        }

        if (range.index) {
            UString indexInfo = UString("Tag: $PACK");
            indexInfo += UString("\n") + usprintf("Size: %Xh (%u)", size, size);
            indexInfo += UString("\n") + usprintf("Entries: %u", count);
            context.model->addItem(
                range.start, Types::PhoenixTdkIndex, Subtypes::TdkIndexEntry, UString("Phoenix TDK index"),
                UString(), indexInfo, buffer.mid(range.start, PHOENIX_TDK_INDEX_HEADER_SIZE),
                buffer.mid(range.start + PHOENIX_TDK_INDEX_HEADER_SIZE, size - PHOENIX_TDK_INDEX_HEADER_SIZE),
                UByteArray(), Fixed, wrapper);
        }
        else {
            const PHOENIX_TDK_ENTRY & entry = entries[range.entry];
            UString name = names[range.entry];
            const UByteArray data = buffer.mid(range.start, range.size);

            UString entryInfo = UString("Name: ") + name;
            entryInfo += UString("\n") + usprintf("Offset: %Xh (%u)", range.start, range.start);
            entryInfo += UString("\n") + usprintf("Size: %Xh (%u)", range.size, range.size);
            UString compressionName = usprintf("Unknown (%u)", (UINT32)entry.Compressed);
            if (entry.Compressed == PHOENIX_TDK_COMPRESSION_LZMA)
                compressionName = UString("LZMA");
            else if (entry.Compressed == PHOENIX_TDK_COMPRESSION_NONE)
                compressionName = UString("None");
            entryInfo += UString("\n") + UString("Compression: ") + compressionName;

            // A TDK file is firmware, a flashing utility, or data that another vendor format may wrap
            UINT8 subtype = Subtypes::TdkDataEntry;
            if (isTdkFirmwareName(name))
                subtype = Subtypes::TdkFirmwareEntry;
            else if (isTdkUtilityName(name))
                subtype = Subtypes::TdkUtilityEntry;

            UByteArray content = data;
            bool decompressed = false;
            if (entry.Compressed == PHOENIX_TDK_COMPRESSION_LZMA) {
                UINT32 decodedSize = 0;
                const UINT64 limit = (UINT64)data.size() * 256 + (128ULL << 20);
                if (LzmaGetInfo(data.constData(), (UINT32)data.size(), &decodedSize) == U_SUCCESS
                    && decodedSize > 0
                    && decodedSize <= limit
                    && decodedSize <= (UINT32)INT32_MAX) {
                    UByteArray decoded(decodedSize, '\x00');
                    if (LzmaDecompress(data.constData(), (UINT32)data.size(), decoded.data()) == U_SUCCESS) {
                        content = decoded;
                        decompressed = true;
                    }
                }
                if (!decompressed) {
                    context.msgError(VendorUpdateMessages::PhoenixTdkLzmaFailed,
                                     UString("LZMA decompression of ") + name + UString(" failed"), wrapper);
                    content.clear();
                }
            }

            const UModelIndex entryIndex =
                context.model->addItem(range.start, Types::PhoenixTdkEntry, subtype, UString("Phoenix TDK entry"),
                                       name, entryInfo, UByteArray(), data, UByteArray(), Fixed, wrapper);
            if (!entryIndex.isValid())
                return U_OUT_OF_RESOURCES;

            if (decompressed) {
                context.model->setUncompressedData(entryIndex, content);
                context.model->setCompressed(entryIndex, true);
            }

            // Parse the vendor formats the file can hold, and BIOS images by their name
            UModelIndex nestedIndex;
            if (!content.isEmpty()) {
                if (ucpTagAt(content, 0, UCP_CONTAINER_TAG_UAF) || ucpTagAt(content, 0, UCP_CONTAINER_TAG_HPU))
                    (void)parseAmiUcp(context, content, 0, entryIndex, nestedIndex);
                else if (content.startsWith(INSYDE_IFLASH_SIGNATURE))
                    (void)parseInsydeIflash(context, content, 0, entryIndex, nestedIndex);
                else if (content.size() >= 16 && content.mid(8, AMI_PFAT_TAG.size()) == AMI_PFAT_TAG)
                    (void)parseAmiPfat(context, content, 0, entryIndex, nestedIndex);
                else if (subtype == Subtypes::TdkFirmwareEntry) {
                    const USTATUS capsuleResult = parseCapsule(context, content, 0, entryIndex, nestedIndex);
                    if (capsuleResult != U_SUCCESS && !nestedIndex.isValid())
                        (void)parseImage(context, content, 0, entryIndex, nestedIndex);
                }
            }
        }

        expected = range.start + range.size;
    }

    if (expected < (UINT32)buffer.size()) {
        const UByteArray padding = buffer.mid(expected);
        context.model->addItem(expected, Types::Padding, getPaddingType(padding), UString("Padding"), UString(),
                               UString(), UByteArray(), padding, UByteArray(), Fixed, wrapper);
    }

    index = wrapper;
    return U_SUCCESS;
}

// XOR of bytes, which a Dell PFS zlib section header and footer end with
static UINT8 xor8(const UByteArray & data, const UINT32 offset, const UINT32 size)
{
    UINT8 value = 0;
    for (UINT32 i = 0; i < size; i++)
        value ^= (UINT8)data.at(offset + i);
    return value;
}

// Dell prints a PFS GUID as the little-endian integer of its 16 bytes
static UString pfsGuidString(const UINT8* guid)
{
    UString out;
    for (int i = DELL_PFS_GUID_SIZE - 1; i >= 0; i--)
        out += usprintf("%02X", guid[i]);
    return out;
}

// Version fields of a PFS entry: 0x41 is hexadecimal, 0x4E decimal, 0 or space unused
static UString pfsVersionString(const LE_UINT16* fields, const UINT8* types)
{
    UString version;
    for (int i = 0; i < 4; i++) {
        if (types[i] == 0 || types[i] == 0x20)
            break;
        if (!version.isEmpty())
            version += UString(".");
        if (types[i] == DELL_PFS_VERSION_TYPE_DECIMAL)
            version += usprintf("%u", fields[i]);
        else
            version += usprintf("%X", fields[i]);
    }
    return version;
}

struct DELL_PFS_SECTION {
    UINT32 start;
    UINT32 compressedStart;
    UINT32 compressedEnd;
    UINT32 end;
    UINT32 compressedSize;
    UINT8 type;
    bool operator<(const DELL_PFS_SECTION & other) const { return start < other.start; }
};

// A Dell PFS section header is 16 bytes, then the zlib stream, then a 16-byte footer. The signature sits at
// header offset 5 and the zlib magic follows it
static bool dellPfsSectionAt(const UByteArray & buffer, const UINT32 signaturePos, DELL_PFS_SECTION & section)
{
    const UINT32 zlibHeaderSize = sizeof(UINT16);
    if (signaturePos < DELL_PFS_SIGNATURE_OFFSET
        || (UINT64)signaturePos + DELL_PFS_ZLIB_HEADER_OFFSET + zlibHeaderSize > (UINT64)buffer.size())
        return false;
    const UINT32 start = signaturePos - DELL_PFS_SIGNATURE_OFFSET;
    if ((UINT64)start + DELL_PFS_ZLIB_HEADER_SIZE > (UINT64)buffer.size())
        return false;
    const UByteArray header = buffer.mid(start, DELL_PFS_ZLIB_HEADER_SIZE);
    const UINT16 zlibHeader = (UINT16)(((UINT8)buffer[signaturePos + DELL_PFS_ZLIB_HEADER_OFFSET] << 8)
                                       | (UINT8)buffer[signaturePos + DELL_PFS_ZLIB_HEADER_OFFSET + 1]);
    const UINT32 xorOffset = DELL_PFS_ZLIB_HEADER_SIZE - 1;
    if (header.mid(DELL_PFS_SIGNATURE_OFFSET, DELL_PFS_SECTION_SIGNATURE.size()) != DELL_PFS_SECTION_SIGNATURE
        || zlibHeader % DELL_PFS_ZLIB_HEADER_MODULUS != 0
        || header[xorOffset] != (char)xor8(header, 0, xorOffset))
        return false;

    UINT32 compressedSize = 0;
    if (!ByteReader(header).read(0, compressedSize))
        return false;
    const UINT32 compressedStart = signaturePos + DELL_PFS_ZLIB_HEADER_OFFSET;
    if ((UINT64)compressedStart + compressedSize + DELL_PFS_ZLIB_FOOTER_SIZE > (UINT64)buffer.size())
        return false;
    const UINT32 footerStart = compressedStart + compressedSize;
    const UByteArray footer = buffer.mid(footerStart, DELL_PFS_ZLIB_FOOTER_SIZE);
    const UINT32 footerXorOffset = DELL_PFS_ZLIB_HEADER_SIZE - 1;
    if (footer.mid(4, DELL_PFS_FOOTER_SIGNATURE.size()) != DELL_PFS_FOOTER_SIGNATURE
        || footer[footerXorOffset] != (char)xor8(footer, 0, footerXorOffset))
        return false;
    UINT32 footerSize = 0;
    if (!ByteReader(footer).read(0, footerSize) || footerSize != compressedSize)
        return false;

    section.start = start;
    section.compressedStart = compressedStart;
    section.compressedEnd = footerStart;
    section.end = footerStart + DELL_PFS_ZLIB_FOOTER_SIZE;
    section.compressedSize = compressedSize;
    section.type = (UINT8)header[4];
    return true;
}

static void findDellPfsSections(const UByteArray & buffer, std::vector<DELL_PFS_SECTION> & sections)
{
    int pos = 0;
    UINT32 candidates = 0;
    while ((pos = buffer.indexOf(DELL_PFS_SECTION_SIGNATURE, pos)) >= 0) {
        if (candidates >= 256)
            break;
        candidates++;
        DELL_PFS_SECTION section;
        if (dellPfsSectionAt(buffer, (UINT32)pos, section))
            sections.push_back(section);
        pos++;
    }
    std::sort(sections.begin(), sections.end());

    // A section inside another one is its nested data, not another top-level section
    std::vector<DELL_PFS_SECTION> unique;
    for (size_t i = 0; i < sections.size(); i++) {
        bool nested = false;
        for (size_t j = 0; j < sections.size() && !nested; j++)
            nested = i != j && sections[i].start >= sections[j].start && sections[i].start < sections[j].end;
        if (!nested)
            unique.push_back(sections[i]);
    }
    sections.swap(unique);
}

struct PFS_NAME_INFO {
    UByteArray guid;
    UString name;
    UString version;
};

static void parseDellPfsNameInfo(const UByteArray & data, std::vector<PFS_NAME_INFO> & names)
{
    UINT32 offset = 0;
    while ((UINT64)offset + DELL_PFS_INFO_SIZE + DELL_PFS_NAME_SIZE <= (UINT64)data.size()) {
        UINT32 infoVersion = 0;
        if (!ByteReader(data).read(offset, infoVersion) || infoVersion != 1)
            break;
        DELL_PFS_INFO info;
        if (!ByteReader(data).read(offset, info))
            break;
        DELL_PFS_NAME nameHeader;
        if (!ByteReader(data).read(offset + DELL_PFS_INFO_SIZE, nameHeader))
            break;
        const UINT32 nameStart = offset + DELL_PFS_INFO_SIZE + DELL_PFS_NAME_SIZE;
        const UINT32 nameSize = (UINT32)nameHeader.CharacterCount * 2;
        if ((UINT64)nameStart + nameSize > (UINT64)data.size())
            break;
        PFS_NAME_INFO nameInfo;
        nameInfo.guid = UByteArray(reinterpret_cast<const char*>(info.Guid), sizeof(info.Guid));
        nameInfo.name = uFromUcs2(data.constData() + nameStart, nameSize);
        nameInfo.version = pfsVersionString(nameHeader.Version, nameHeader.VersionType);
        names.push_back(nameInfo);
        offset = nameStart + nameSize + 2;
    }
}

static UString pfsField(const UINT8* data, const UINT32 size)
{
    UINT32 length = 0;
    while (length < size && data[length] != 0)
        length++;
    std::string text(reinterpret_cast<const char*>(data), length);
    text = trimSpaces(text);
    return uFromLatin1(text.c_str(), text.size());
}

static UString pfsMetadataInfo(const UByteArray & data)
{
    if ((UINT32)data.size() < DELL_PFS_METADATA_SIZE)
        return UString();
    DELL_PFS_METADATA metadata;
    if (!ByteReader(data).read(0, metadata))
        return UString();
    UString info = UString("Model IDs: ") + pfsField(metadata.ModelIds, sizeof(metadata.ModelIds));
    info += UString("\n") + UString("File name: ") + pfsField(metadata.FileName, sizeof(metadata.FileName));
    info +=
        UString("\n") + UString("File version: ") + pfsField(metadata.FileVersion, sizeof(metadata.FileVersion));
    info += UString("\n") + UString("Date: ") + pfsField(metadata.Date, sizeof(metadata.Date));
    info += UString("\n") + UString("Brand: ") + pfsField(metadata.Brand, sizeof(metadata.Brand));
    info += UString("\n") + UString("Model name: ") + pfsField(metadata.ModelName, sizeof(metadata.ModelName));
    info += UString("\n")
        + UString("Model version: ")
        + pfsField(metadata.ModelVersion, sizeof(metadata.ModelVersion));
    return info;
}

// Reads the name information entry before the other entries, so every entry gets its file name
static bool dellPfsEntryAt(const UByteArray & payload, const UINT32 offset, DELL_PFS_ENTRY_BASE & entry,
                           UINT32 & headerSize, UINT32 & totalSize)
{
    if (!ByteReader(payload).read(offset, entry))
        return false;
    headerSize = entry.HeaderVersion == 1 ? DELL_PFS_ENTRY_R1_SIZE : DELL_PFS_ENTRY_R2_SIZE;
    const UINT64 total = (UINT64)headerSize
        + entry.DataSize
        + entry.DataSignatureSize
        + entry.MetadataSize
        + entry.MetadataSignatureSize;
    if ((UINT64)offset + total > (UINT64)payload.size())
        return false;
    totalSize = (UINT32)total;
    return true;
}

// A Dell PFS volume: a PFS.HDR. header, a payload of entries and a PFS.FTR. footer
static USTATUS parseDellPfsVolume(ParserContext & context, const UByteArray & buffer, const UINT32 localOffset,
                                  const UModelIndex & parent, UModelIndex & index)
{
    DELL_PFS_VOLUME_HEADER header;
    if (!ByteReader(buffer).read(0, header)
        || UByteArray(reinterpret_cast<const char*>(header.Tag), 8) != DELL_PFS_VOLUME_HEADER_TAG)
        return U_ITEM_NOT_FOUND;
    if (header.HeaderVersion != 1 && header.HeaderVersion != 2)
        return U_INVALID_VOLUME;

    const UINT64 footerOffset = DELL_PFS_VOLUME_HEADER_SIZE + (UINT64)header.PayloadSize;
    const UINT64 totalSize = footerOffset + DELL_PFS_VOLUME_FOOTER_SIZE;
    if (totalSize > (UINT64)buffer.size())
        return U_INVALID_VOLUME;

    DELL_PFS_VOLUME_FOOTER footer;
    if (!ByteReader(buffer).read((UINT32)footerOffset, footer)
        || UByteArray(reinterpret_cast<const char*>(footer.Tag), 8) != DELL_PFS_VOLUME_FOOTER_TAG)
        return U_INVALID_VOLUME;
    const UByteArray payload = buffer.mid(DELL_PFS_VOLUME_HEADER_SIZE, header.PayloadSize);
    const UINT32 crc =
        (UINT32)~crc32(0, reinterpret_cast<const UINT8*>(payload.constData()), (uInt)payload.size());

    UString info = usprintf("Header version: %u", header.HeaderVersion);
    info += UString("\n") + usprintf("Payload size: %Xh (%u)", header.PayloadSize, header.PayloadSize);
    info += UString("\n") + usprintf("Payload checksum: %08Xh", footer.Checksum);
    info +=
        footer.Checksum == crc ? UString(", valid") : UString(", invalid, should be ") + usprintf("%08Xh", crc);

    index = context.model->addItem(localOffset, Types::DellPfsVolume, 0, UString("Dell PFS volume"), UString(),
                                   info, buffer.left(DELL_PFS_VOLUME_HEADER_SIZE), payload,
                                   buffer.mid((UINT32)footerOffset, DELL_PFS_VOLUME_FOOTER_SIZE), Fixed, parent);
    if (!index.isValid())
        return U_OUT_OF_RESOURCES;
    if (footer.Checksum != crc)
        context.msgError(VendorUpdateMessages::DellPfsPayloadChecksumInvalid,
                         UString("Dell PFS payload checksum is invalid"), index);

    // Read the name information first, so the entries can take their names from it
    std::vector<PFS_NAME_INFO> names;
    UINT32 nameOffset = 0;
    while (nameOffset < (UINT32)payload.size()) {
        DELL_PFS_ENTRY_BASE entry = { };
        UINT32 headerSize = 0;
        UINT32 totalSize = 0;
        if (!dellPfsEntryAt(payload, nameOffset, entry, headerSize, totalSize))
            break;
        const UString guid = pfsGuidString(entry.Guid);
        if (guid == UString("E0717CE3A9BB25824B9F0DC8FD041960")
            || guid == UString("B033CB16EC9B45A14055F80E4D583FD3")) {
            const UByteArray nameData = payload.mid(nameOffset + headerSize, entry.DataSize);
            parseDellPfsNameInfo(nameData, names);
        }
        nameOffset += totalSize;
    }

    // Add the entries
    UINT32 entryOffset = 0;
    UINT32 entryNumber = 0;
    while (entryOffset < (UINT32)payload.size()) {
        DELL_PFS_ENTRY_BASE entry = { };
        UINT32 headerSize = 0;
        UINT32 totalSize = 0;
        if (!dellPfsEntryAt(payload, entryOffset, entry, headerSize, totalSize)) {
            const UByteArray rest = payload.mid(entryOffset);
            context.model->addItem(DELL_PFS_VOLUME_HEADER_SIZE + entryOffset, Types::Padding, getPaddingType(rest),
                                   UString("Padding"), UString(), UString(), UByteArray(), rest, UByteArray(),
                                   Fixed, index);
            context.msgError(
                VendorUpdateMessages::DellPfsEntryInvalid,
                usprintf("Dell PFS entry at offset %Xh is invalid, the rest is kept as data", entryOffset), index);
            entryOffset = (UINT32)payload.size();
            break;
        }

        const UByteArray guid(reinterpret_cast<const char*>(entry.Guid), sizeof(entry.Guid));
        const UString guidString = pfsGuidString(entry.Guid);
        UString entryName;
        UString entryVersion = pfsVersionString(entry.Version, entry.VersionType);
        for (size_t i = 0; i < names.size(); i++) {
            if (names[i].guid == guid) {
                entryName = names[i].name;
                if (!names[i].version.isEmpty())
                    entryVersion = names[i].version;
                break;
            }
        }
        if (entryName.isEmpty()) {
            if (guidString == UString("E0717CE3A9BB25824B9F0DC8FD041960")
                || guidString == UString("B033CB16EC9B45A14055F80E4D583FD3"))
                entryName = UString("Filename Information");
            else if (guidString == UString("6F1D619A22A6CB924FD4DA68233AE3FB"))
                entryName = UString("Model Information");
            else if (guidString == UString("D086AFEE3ADBAEA94D5CED583C880BB7"))
                entryName = UString("Signature Information");
            else if (guidString == UString("900FAE60437F3AB14055F456AC9FDA84"))
                entryName = UString("Nested PFS");
        }
        if (entryName.isEmpty())
            entryName = usprintf("Entry %u", entryNumber + 1);

        UString entryInfo = UString("GUID: ") + guidString;
        entryInfo += UString("\n") + UString("Version: ") + entryVersion;
        entryInfo += UString("\n") + usprintf("Header version: %u", entry.HeaderVersion);
        entryInfo += UString("\n") + usprintf("Data size: %Xh (%u)", entry.DataSize, entry.DataSize);
        entryInfo += UString("\n") + usprintf("Data signature size: %Xh", entry.DataSignatureSize);
        entryInfo += UString("\n") + usprintf("Metadata size: %Xh", entry.MetadataSize);
        entryInfo += UString("\n") + usprintf("Metadata signature size: %Xh", entry.MetadataSignatureSize);
        if (entry.MetadataSize >= DELL_PFS_METADATA_SIZE) {
            const UString metadataInfo = pfsMetadataInfo(payload.mid(
                entryOffset + headerSize + entry.DataSize + entry.DataSignatureSize, entry.MetadataSize));
            if (!metadataInfo.isEmpty())
                entryInfo += UString("\n") + metadataInfo;
        }
        else if (guidString == UString("6F1D619A22A6CB924FD4DA68233AE3FB")
                 && entry.DataSize >= DELL_PFS_METADATA_SIZE) {
            const UString metadataInfo = pfsMetadataInfo(payload.mid(entryOffset + headerSize, entry.DataSize));
            if (!metadataInfo.isEmpty())
                entryInfo += UString("\n") + metadataInfo;
        }

        const UByteArray entryBody = payload.mid(entryOffset + headerSize, totalSize - headerSize);
        const UModelIndex entryIndex =
            context.model->addItem(DELL_PFS_VOLUME_HEADER_SIZE + entryOffset, Types::DellPfsEntry,
                                   Subtypes::PfsEntryBase, UString("Dell PFS entry"), entryName, entryInfo,
                                   payload.mid(entryOffset, headerSize), entryBody, UByteArray(), Fixed, index);
        if (!entryIndex.isValid())
            return U_OUT_OF_RESOURCES;

        // The entry body holds the data, its signature, the metadata and its signature
        UINT32 componentOffset = headerSize;
        UModelIndex dataIndex;
        const struct {
            UINT32 size;
            UINT8 subtype;
            const char* name;
        } components[4] = {
            { entry.DataSize, Subtypes::PfsEntryData, "PFS data" },
            { entry.DataSignatureSize, Subtypes::PfsEntryDataSignature, "PFS data signature" },
            { entry.MetadataSize, Subtypes::PfsEntryMetadata, "PFS metadata" },
            { entry.MetadataSignatureSize, Subtypes::PfsEntryMetadataSignature, "PFS metadata signature" },
        };
        for (size_t c = 0; c < 4; c++) {
            if (components[c].size == 0)
                continue;
            const UByteArray component = entryBody.mid(componentOffset - headerSize, components[c].size);
            UString componentInfo;
            if (components[c].subtype == Subtypes::PfsEntryMetadata)
                componentInfo = pfsMetadataInfo(component);
            UString componentText;
            if (components[c].subtype == Subtypes::PfsEntryData)
                componentText = entryName;
            const UModelIndex componentIndex = context.model->addItem(
                componentOffset, Types::DellPfsEntry, components[c].subtype, UString(components[c].name),
                componentText, componentInfo, UByteArray(), component, UByteArray(), Fixed, entryIndex);
            if (components[c].subtype == Subtypes::PfsEntryData)
                dataIndex = componentIndex;
            componentOffset += components[c].size;
        }

        // Parse the entry data, which can hold another PFS, zlib sections, a vendor update or firmware
        if (dataIndex.isValid() && entry.DataSize > 0) {
            const UByteArray data = payload.mid(entryOffset + headerSize, entry.DataSize);
            UModelIndex nestedIndex;
            if (data.startsWith(DELL_PFS_VOLUME_HEADER_TAG))
                (void)parseDellPfsVolume(context, data, 0, dataIndex, nestedIndex);
            else {
                std::vector<DELL_PFS_SECTION> sections;
                findDellPfsSections(data, sections);
                if (!sections.empty())
                    (void)parseDellPfsSections(context, data, dataIndex);
                else if (ucpTagAt(data, 0, UCP_CONTAINER_TAG_UAF) || ucpTagAt(data, 0, UCP_CONTAINER_TAG_HPU))
                    (void)parseAmiUcp(context, data, 0, dataIndex, nestedIndex);
                else if (data.startsWith(INSYDE_IFLASH_SIGNATURE))
                    (void)parseInsydeIflash(context, data, 0, dataIndex, nestedIndex);
                else if (data.size() >= 16 && data.mid(8, AMI_PFAT_TAG.size()) == AMI_PFAT_TAG)
                    (void)parseAmiPfat(context, data, 0, dataIndex, nestedIndex);
                else if (isBiosFirmwareName(entryName))
                    (void)parseImage(context, data, 0, dataIndex, nestedIndex);
            }
        }

        entryOffset += totalSize;
        entryNumber++;
    }

    if (entryOffset < (UINT32)payload.size()) {
        const UByteArray rest = payload.mid(entryOffset);
        context.model->addItem(DELL_PFS_VOLUME_HEADER_SIZE + entryOffset, Types::Padding, getPaddingType(rest),
                               UString("Padding"), UString(), UString(), UByteArray(), rest, UByteArray(), Fixed,
                               index);
    }

    // Bytes after the footer are kept as padding of the parent
    if (totalSize < (UINT64)buffer.size())
        context.model->addItem(localOffset + (UINT32)totalSize, Types::Padding,
                               getPaddingType(buffer.mid((UINT32)totalSize)), UString("Padding"), UString(),
                               UString(), UByteArray(), buffer.mid((UINT32)totalSize), UByteArray(), Fixed,
                               parent);

    return U_SUCCESS;
}

// Adds the Dell PFS zlib sections of a buffer below parent, with padding for the bytes between them
static USTATUS parseDellPfsSections(ParserContext & context, const UByteArray & buffer, const UModelIndex & parent)
{
    std::vector<DELL_PFS_SECTION> sections;
    findDellPfsSections(buffer, sections);
    if (sections.empty())
        return U_ITEM_NOT_FOUND;

    UINT32 expected = 0;
    for (size_t i = 0; i < sections.size(); i++) {
        const DELL_PFS_SECTION & section = sections[i];
        if (section.start < expected) {
            context.msgError(VendorUpdateMessages::DellPfsSectionOverlap,
                             usprintf("Dell PFS section at offset %Xh overlaps the one before it", section.start),
                             parent);
            continue;
        }
        if (section.start > expected) {
            const UByteArray padding = buffer.mid(expected, section.start - expected);
            context.model->addItem(expected, Types::Padding, getPaddingType(padding), UString("Padding"),
                                   UString(), UString(), UByteArray(), padding, UByteArray(), Fixed, parent);
        }

        const UByteArray sectionData = buffer.mid(section.start, section.end - section.start);
        const UByteArray compressed = buffer.mid(section.compressedStart, section.compressedSize);
        UString sectionName;
        if (section.type == DELL_PFS_TYPE_FIRMWARE)
            sectionName = UString("Firmware");
        else if (section.type == DELL_PFS_TYPE_UTILITIES)
            sectionName = UString("Utilities");
        else
            sectionName = usprintf("Unknown (%02Xh)", section.type);

        UByteArray decompressed;
        const USTATUS result = zlibDecompress(compressed, decompressed);
        UString info = UString("Type: ") + sectionName;
        info +=
            UString("\n") + usprintf("Compressed size: %Xh (%u)", section.compressedSize, section.compressedSize);
        if (result == U_SUCCESS)
            info += UString("\n")
                + usprintf("Decompressed size: %Xh (%u)", (UINT32)decompressed.size(),
                           (UINT32)decompressed.size());

        const UModelIndex sectionIndex =
            context.model->addItem(section.start, Types::DellPfsSection, 0, UString("Dell PFS section"),
                                   sectionName, info, UByteArray(), sectionData, UByteArray(), Fixed, parent);
        if (!sectionIndex.isValid())
            return U_OUT_OF_RESOURCES;
        if (result != U_SUCCESS) {
            context.msgError(VendorUpdateMessages::DellPfsZlibFailed,
                             UString("Zlib decompression failed with error ") + errorCodeToUString(result),
                             sectionIndex);
        }
        else {
            context.model->setUncompressedData(sectionIndex, decompressed);
            context.model->setCompressed(sectionIndex, true);
            UModelIndex volumeIndex;
            (void)parseDellPfsVolume(context, decompressed, 0, sectionIndex, volumeIndex);
        }

        expected = section.end;
    }

    if (expected < (UINT32)buffer.size()) {
        const UByteArray padding = buffer.mid(expected);
        context.model->addItem(expected, Types::Padding, getPaddingType(padding), UString("Padding"), UString(),
                               UString(), UByteArray(), padding, UByteArray(), Fixed, parent);
    }
    return U_SUCCESS;
}

// A Dell update is a vendor executable with zlib-compressed PFS volumes, or a bare PFS volume
static USTATUS parseDellPfs(ParserContext & context, const UByteArray & buffer, const UINT32 localOffset,
                            const UModelIndex & parent, UModelIndex & index, const bool embeddedSections)
{
    if (parent.isValid() && context.nestedTooDeep(parent))
        return U_SUCCESS;

    std::vector<DELL_PFS_SECTION> sections;
    findDellPfsSections(buffer, sections);
    const bool bareVolume = buffer.startsWith(DELL_PFS_VOLUME_HEADER_TAG);
    if (sections.empty() && !bareVolume)
        return U_ITEM_NOT_FOUND;

    // A PFS is a vendor executable or begins with its first zlib section, not a firmware image that holds one.
    // A file of a PKG is known to be an update, so its sections may start anywhere
    if (!embeddedSections && !bareVolume && !buffer.startsWith(UByteArray("MZ", 2)) && sections[0].start != 0)
        return U_ITEM_NOT_FOUND;

    UModelIndex wrapper = context.model->addItem(
        localOffset, Types::Capsule, Subtypes::VendorUpdateCapsule, UString("Dell PFS update"), UString(),
        usprintf("Sections: %u", (unsigned)sections.size()), UByteArray(), buffer, UByteArray(), Fixed, parent);
    if (!wrapper.isValid())
        return U_OUT_OF_RESOURCES;

    if (!sections.empty()) {
        const USTATUS result = parseDellPfsSections(context, buffer, wrapper);
        if (result)
            return result;
    }
    else {
        UModelIndex volumeIndex;
        const USTATUS result = parseDellPfsVolume(context, buffer, 0, wrapper, volumeIndex);
        if (result)
            return result;
    }

    index = wrapper;
    return U_SUCCESS;
}

// A Dell ThinOS PKG is a chain of 30h-byte section headers whose 7zXZ section holds a TAR with the update files.
// The XZ length is at header offset 10h and the stream starts at 30h
struct DELL_PKG_SECTION {
    UINT32 start;
    UINT32 end;
    UINT32 xzSize;
    UINT8 type;
};

// A TAR number is octal, or base 256 with the high bit of its first byte set
static bool dellPkgTarNumber(const UByteArray & tar, const UINT32 offset, const UINT32 length, UINT64 & value)
{
    if ((UINT64)offset + length > (UINT64)tar.size())
        return false;
    const UINT8* field = reinterpret_cast<const UINT8*>(tar.constData()) + offset;
    if (field[0] & 0x80) {
        value = field[0] & TAR_BASE256_MASK;
        for (UINT32 i = 1; i < length; i++) {
            if (value > (UINT64_MAX >> 8))
                return false;
            value = (value << 8) | field[i];
        }
        return true;
    }

    value = 0;
    bool any = false;
    for (UINT32 i = 0; i < length; i++) {
        const UINT8 c = field[i];
        if (c == 0 || c == ' ') {
            if (any)
                break;
            continue;
        }
        if (c < '0' || c > '7')
            return false;
        const UINT64 digit = (UINT64)(c - '0');
        if (value > (UINT64_MAX - digit) / 8)
            return false;
        value = value * 8 + digit;
        any = true;
    }
    return any;
}

// The checksum is the sum of the 512 header bytes with its own field taken as spaces
static bool dellPkgTarHeaderAt(const UByteArray & tar, const UINT32 offset, UINT64 & dataSize, UINT8 & type)
{
    if ((UINT64)offset + DELL_PKG_TAR_BLOCK_SIZE > (UINT64)tar.size())
        return false;
    UINT64 stored = 0;
    if (!dellPkgTarNumber(tar, offset + TAR_CHECKSUM_OFFSET, TAR_CHECKSUM_LENGTH, stored))
        return false;
    UINT64 sum = 0;
    for (UINT32 i = 0; i < DELL_PKG_TAR_BLOCK_SIZE; i++) {
        const UINT8 c = (UINT8)tar[offset + i];
        sum += (i >= TAR_CHECKSUM_OFFSET && i < TAR_CHECKSUM_OFFSET + TAR_CHECKSUM_LENGTH) ? ' ' : c;
    }
    if (sum != stored || !dellPkgTarNumber(tar, offset + TAR_SIZE_OFFSET, TAR_SIZE_LENGTH, dataSize))
        return false;
    type = (UINT8)tar[offset + TAR_TYPE_OFFSET];
    return true;
}

static bool dellPkgTarLooksValid(const UByteArray & tar)
{
    UINT64 dataSize = 0;
    UINT8 type = 0;
    if (!dellPkgTarHeaderAt(tar, 0, dataSize, type))
        return false;
    if (tar.mid(TAR_MAGIC_OFFSET, TAR_MAGIC_SIZE) == UByteArray("ustar", TAR_MAGIC_SIZE))
        return true;
    return type == 0 || type == '0';
}

static UString dellPkgTarText(const UByteArray & tar, const UINT32 offset, const UINT32 size)
{
    UINT32 length = 0;
    while (length < size && tar[offset + length] != 0)
        length++;
    while (length > 0 && tar[offset + length - 1] == ' ')
        length--;
    return uFromLatin1(tar.constData() + offset, length);
}

static UString dellPkgTarName(const UByteArray & tar, const UINT32 offset, const UINT8 type)
{
    UString name = dellPkgTarText(tar, offset, TAR_NAME_SIZE);
    if (type == '5' && !name.isEmpty() && !name.endsWith("/"))
        name += UString("/");
    const UString prefix = dellPkgTarText(tar, offset + 345, 155);
    if (!prefix.isEmpty())
        name = prefix + UString("/") + name;
    return name;
}

// A PAX extended header holds records of a decimal length, a space, a key, '=' and a value
static UString dellPkgPaxPath(const UByteArray & data)
{
    UINT32 offset = 0;
    while ((UINT64)offset + 2 <= (UINT64)data.size()) {
        UINT64 length = 0;
        UINT32 i = offset;
        while (i < (UINT32)data.size() && data[i] >= '0' && data[i] <= '9') {
            const UINT64 digit = (UINT64)(data[i] - '0');
            if (digit > (UINT64)data.size() || length > ((UINT64)data.size() - digit) / TAR_PAX_DECIMAL_BASE) {
                length = 0;
                break;
            }
            length = length * TAR_PAX_DECIMAL_BASE + digit;
            i++;
        }
        if (length < TAR_PAX_RECORD_MIN_SIZE || (UINT64)offset + length > (UINT64)data.size())
            break;
        const UINT32 recordEnd = offset + (UINT32)length;
        if (i < recordEnd && data[i] == ' ') {
            const UINT32 keyStart = i + 1;
            UINT32 valueStart = keyStart;
            while (valueStart < recordEnd && data[valueStart] != '=')
                valueStart++;
            if (valueStart + 1 < recordEnd
                && UByteArray(data.constData() + keyStart, (int)(valueStart - keyStart))
                    == UByteArray("path", 4)) {
                UINT32 valueEnd = valueStart + 1;
                while (valueEnd < recordEnd && data[valueEnd] != '\n')
                    valueEnd++;
                return uFromLatin1(data.constData() + valueStart + 1, valueEnd - valueStart - 1);
            }
        }
        offset = recordEnd;
    }
    return UString();
}

static bool dellPkgSectionAt(const UByteArray & buffer, const UINT32 start, DELL_PKG_SECTION & section)
{
    if ((UINT64)start + DELL_PKG_HEADER_SIZE > (UINT64)buffer.size())
        return false;
    const UINT8 type = (UINT8)buffer[start];
    if (type != DELL_PKG_SECTION_RAW && type != DELL_PKG_SECTION_LVFS)
        return false;
    if (buffer.mid(start + 1, DELL_PKG_SECTION_SIGNATURE.size()) != DELL_PKG_SECTION_SIGNATURE)
        return false;
    UINT32 xzSize = 0;
    if (!ByteReader(buffer).read(start + DELL_PKG_XZ_LENGTH_OFFSET, xzSize) || xzSize < 32)
        return false;
    if ((UINT64)start + DELL_PKG_XZ_STREAM_OFFSET + xzSize > (UINT64)buffer.size())
        return false;
    const UINT32 stream = start + DELL_PKG_XZ_STREAM_OFFSET;
    if ((UINT8)buffer[stream] != DELL_PKG_XZ_MAGIC_FIRST
        || buffer.mid(stream + 1, DELL_PKG_XZ_SIGNATURE.size()) != DELL_PKG_XZ_SIGNATURE)
        return false;
    // An XZ stream ends with the footer magic, which keeps random data from passing as one
    if ((UINT8)buffer[stream + xzSize - 2] != 'Y' || (UINT8)buffer[stream + xzSize - 1] != 'Z')
        return false;

    section.start = start;
    section.end = stream + xzSize;
    section.xzSize = xzSize;
    section.type = type;
    return true;
}

static void findDellPkgSections(const UByteArray & buffer, std::vector<DELL_PKG_SECTION> & sections)
{
    int pos = 0;
    UINT32 candidates = 0;
    while ((pos = buffer.indexOf(DELL_PKG_SECTION_SIGNATURE, pos)) >= 0) {
        if (candidates >= 64)
            break;
        candidates++;
        if (pos > 0) {
            DELL_PKG_SECTION section;
            if (dellPkgSectionAt(buffer, (UINT32)pos - 1, section))
                sections.push_back(section);
        }
        pos++;
    }
    std::sort(sections.begin(), sections.end(),
              [](const DELL_PKG_SECTION & a, const DELL_PKG_SECTION & b) { return a.start < b.start; });

    // The section length chains the headers together, so overlapping ones are inside the previous section
    std::vector<DELL_PKG_SECTION> unique;
    UINT32 expected = 0;
    for (size_t i = 0; i < sections.size() && unique.size() < 16; i++) {
        if (sections[i].start < expected)
            continue;
        unique.push_back(sections[i]);
        expected = sections[i].end;
    }
    sections.swap(unique);
}

static bool dellPkgFirmwareName(UString name)
{
    return hasFirmwareSuffix(name);
}

// A Dell PKG update is a chain of section headers, and the 7zXZ sections hold TAR files
static USTATUS parseDellPkg(ParserContext & context, const UByteArray & buffer, const UINT32 localOffset,
                            const UModelIndex & parent, UModelIndex & index)
{
    if (parent.isValid() && context.nestedTooDeep(parent))
        return U_SUCCESS;

    std::vector<DELL_PKG_SECTION> sections;
    findDellPkgSections(buffer, sections);
    if (sections.empty())
        return U_ITEM_NOT_FOUND;

    // Only a section that decompresses to a TAR makes the buffer a PKG, so firmware data is not taken for one
    std::vector<UByteArray> tars(sections.size());
    bool found = false;
    for (size_t i = 0; i < sections.size(); i++) {
        const UByteArray xz = buffer.mid(sections[i].start + DELL_PKG_XZ_STREAM_OFFSET, sections[i].xzSize);
        if (sevenZipXzDecompress(xz, tars[i]) == U_SUCCESS && dellPkgTarLooksValid(tars[i]))
            found = true;
        else
            tars[i].clear();
    }
    if (!found)
        return U_ITEM_NOT_FOUND;

    const UModelIndex wrapper = context.model->addItem(
        localOffset, Types::Capsule, Subtypes::VendorUpdateCapsule, UString("Dell PKG update"), UString(),
        usprintf("Sections: %u", (unsigned)sections.size()), UByteArray(), buffer, UByteArray(), Fixed, parent);
    if (!wrapper.isValid())
        return U_OUT_OF_RESOURCES;

    UINT32 expected = 0;
    for (size_t i = 0; i < sections.size(); i++) {
        const DELL_PKG_SECTION & section = sections[i];
        if (section.start < expected) {
            context.msgError(VendorUpdateMessages::DellPkgSectionOverlap,
                             usprintf("Dell PKG section at offset %Xh overlaps the one before it", section.start),
                             wrapper);
            continue;
        }
        if (section.start > expected) {
            const UByteArray padding = buffer.mid(expected, section.start - expected);
            context.model->addItem(expected, Types::Padding, getPaddingType(padding), UString("Padding"),
                                   UString(), UString(), UByteArray(), padding, UByteArray(), Fixed, wrapper);
        }

        const UByteArray sectionData = buffer.mid(section.start, section.end - section.start);
        UString sectionName = UString("LVFS/FWUPD CAB");
        if (section.type == DELL_PKG_SECTION_RAW)
            sectionName = UString("Raw");
        UString info = UString("Type: ") + sectionName;
        info += UString("\n") + usprintf("XZ size: %Xh (%u)", section.xzSize, section.xzSize);
        if (!tars[i].isEmpty())
            info += UString("\n") + usprintf("TAR size: %Xh (%u)", (UINT32)tars[i].size(), (UINT32)tars[i].size());

        const UModelIndex sectionIndex =
            context.model->addItem(section.start, Types::DellPkgSection, 0, UString("Dell PKG section"),
                                   sectionName, info, UByteArray(), sectionData, UByteArray(), Fixed, wrapper);
        if (!sectionIndex.isValid())
            return U_OUT_OF_RESOURCES;
        if (!tars[i].isEmpty()) {
            context.model->setUncompressedData(sectionIndex, tars[i]);
            context.model->setCompressed(sectionIndex, true);
            const USTATUS result = parseDellPkgTar(context, tars[i], 0, sectionIndex);
            if (result)
                context.msgError(VendorUpdateMessages::DellPkgTarFailed,
                                 UString("TAR parsing failed with error ") + errorCodeToUString(result),
                                 sectionIndex);
        }
        expected = section.end;
    }

    if (expected < (UINT32)buffer.size()) {
        const UByteArray padding = buffer.mid(expected);
        context.model->addItem(expected, Types::Padding, getPaddingType(padding), UString("Padding"), UString(),
                               UString(), UByteArray(), padding, UByteArray(), Fixed, wrapper);
    }

    index = wrapper;
    return U_SUCCESS;
}

// Adds the TAR entries below a PKG section item. The header of every entry and the padding around its data
// are items of their own, so the children cover the decompressed TAR without gaps
static USTATUS parseDellPkgTar(ParserContext & context, const UByteArray & tar, const UINT32 localOffset,
                               const UModelIndex & parent)
{
    UINT32 offset = 0;
    UINT32 entries = 0;
    UString longName;
    while ((UINT64)offset + DELL_PKG_TAR_BLOCK_SIZE <= (UINT64)tar.size() && entries < 4096) {
        entries++;
        bool empty = true;
        for (UINT32 i = 0; i < DELL_PKG_TAR_BLOCK_SIZE && empty; i++)
            empty = tar[offset + i] == 0;
        if (empty)
            break;

        UINT64 dataSize = 0;
        UINT8 type = 0;
        if (!dellPkgTarHeaderAt(tar, offset, dataSize, type)) {
            context.msgError(
                VendorUpdateMessages::DellPkgTarHeaderInvalid,
                usprintf("TAR header at offset %Xh is invalid, the rest is kept as data", offset + localOffset),
                parent);
            break;
        }

        const UINT32 dataStart = offset + DELL_PKG_TAR_BLOCK_SIZE;
        const UINT64 available = (UINT64)tar.size() - dataStart;
        const UINT64 dataLength64 = dataSize > available ? available : dataSize;
        UINT64 paddedLength64 = available;
        if (dataSize <= available) {
            const UINT64 padded =
                (dataSize + DELL_PKG_TAR_BLOCK_SIZE - 1) & ~(UINT64)(DELL_PKG_TAR_BLOCK_SIZE - 1);
            paddedLength64 = padded < available ? padded : available;
        }
        const UINT32 dataLength = (UINT32)dataLength64;
        const UINT32 paddedLength = (UINT32)paddedLength64;
        const UByteArray data = tar.mid(dataStart, dataLength);

        UString name = dellPkgTarName(tar, offset, type);
        if (!longName.isEmpty()) {
            name = longName;
            longName.clear();
        }

        UString info = usprintf("Size: %Xh (%u)", (UINT32)dataSize, (UINT32)dataSize);
        char typeChar = '0';
        if (type != 0)
            typeChar = (char)type;
        info += UString("\n") + usprintf("Type: %c", typeChar);
        const UModelIndex headerIndex = context.model->addItem(
            localOffset + offset, Types::DellPkgFile, Subtypes::PkgTarHeader, UString("Dell PKG TAR header"), name,
            info, UByteArray(), tar.mid(offset, DELL_PKG_TAR_BLOCK_SIZE), UByteArray(), Fixed, parent);
        if (!headerIndex.isValid())
            return U_OUT_OF_RESOURCES;

        const bool regular = type == 0 || type == '0' || type == '7';
        if (regular && dataLength > 0) {
            const UModelIndex fileIndex = context.model->addItem(
                localOffset + dataStart, Types::DellPkgFile, Subtypes::PkgTarFile, UString("Dell PKG file"), name,
                usprintf("Size: %Xh (%u)", dataLength, dataLength), UByteArray(), data, UByteArray(), Fixed,
                parent);
            if (!fileIndex.isValid())
                return U_OUT_OF_RESOURCES;
            (void)parseDellPkgFile(context, data, name, fileIndex);
        }
        else if (type == 'L') {
            UINT32 length = 0;
            while (length < dataLength && data[length] != 0)
                length++;
            longName = uFromLatin1(data.constData(), length);
        }
        else if (type == 'x') {
            const UString path = dellPkgPaxPath(data);
            if (!path.isEmpty())
                longName = path;
        }

        // The data of a directory, link or long name is not a file, and the entry padding is not data either
        if (!regular) {
            const UByteArray payload = tar.mid(dataStart, paddedLength);
            if (!payload.isEmpty())
                context.model->addItem(localOffset + dataStart, Types::Padding, getPaddingType(payload),
                                       UString("Padding"), UString(), UString(), UByteArray(), payload,
                                       UByteArray(), Fixed, parent);
        }
        else if (paddedLength > dataLength) {
            const UByteArray padding = tar.mid(dataStart + dataLength, paddedLength - dataLength);
            context.model->addItem(localOffset + dataStart + dataLength, Types::Padding, getPaddingType(padding),
                                   UString("Padding"), UString(), UString(), UByteArray(), padding, UByteArray(),
                                   Fixed, parent);
        }
        offset = dataStart + paddedLength;
    }

    if (offset < (UINT32)tar.size()) {
        const UByteArray padding = tar.mid(offset);
        context.model->addItem(localOffset + offset, Types::Padding, getPaddingType(padding), UString("Padding"),
                               UString(), UString(), UByteArray(), padding, UByteArray(), Fixed, parent);
    }
    return U_SUCCESS;
}

// Parses what a PKG TAR or CAB file holds
static USTATUS parseDellPkgFile(ParserContext & context, const UByteArray & data, const UString & name,
                                const UModelIndex & parent)
{
    if (parent.isValid() && context.nestedTooDeep(parent))
        return U_SUCCESS;

    UModelIndex nestedIndex;
    if (data.startsWith(DELL_CAB_SIGNATURE))
        return parseDellPkgCab(context, data, parent);
    if (data.startsWith(DELL_PFS_VOLUME_HEADER_TAG))
        return parseDellPfs(context, data, 0, parent, nestedIndex, true);

    std::vector<DELL_PFS_SECTION> sections;
    findDellPfsSections(data, sections);
    if (!sections.empty())
        return parseDellPfs(context, data, 0, parent, nestedIndex, true);

    if (data.startsWith(UByteArray("MZ", 2))) {
        const USTATUS result = parseVendorUpdate(context, data, 0, parent, nestedIndex);
        if (result == U_SUCCESS && nestedIndex.isValid())
            return U_SUCCESS;
    }
    // A utility or a script is not firmware, so only a firmware name gets an image tree
    if (dellPkgFirmwareName(name))
        return parseImage(context, data, 0, parent, nestedIndex);
    return U_ITEM_NOT_FOUND;
}

struct DELL_CAB_MEMBER {
    UString name;
    UByteArray data;
};

static USTATUS dellPkgCabInflate(const UByteArray & compressed, const UINT32 size, UByteArray & out)
{
    if (compressed.size() < 2 || compressed[0] != 'C' || compressed[1] != 'K')
        return U_INVALID_IMAGE;

    z_stream stream;
    memset(&stream, 0, sizeof(stream));
    if (inflateInit2(&stream, -15) != Z_OK)
        return U_OUT_OF_RESOURCES;
    if (!out.isEmpty()) {
        const UINT32 history = (UINT32)out.size() < 32768 ? (UINT32)out.size() : 32768;
        if (inflateSetDictionary(&stream, reinterpret_cast<const Bytef*>(out.constData()) + out.size() - history,
                                 history)
            != Z_OK) {
            inflateEnd(&stream);
            return U_STANDARD_DECOMPRESSION_FAILED;
        }
    }

    UByteArray block((int)size, '\0');
    stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(compressed.constData()) + 2);
    stream.avail_in = (uInt)compressed.size() - 2;
    stream.next_out = reinterpret_cast<Bytef*>(block.data());
    stream.avail_out = (uInt)size;
    const int result = inflate(&stream, Z_FINISH);
    inflateEnd(&stream);
    if (result != Z_STREAM_END || stream.avail_out != 0)
        return U_STANDARD_DECOMPRESSION_FAILED;
    out += block;
    return U_SUCCESS;
}

// A Microsoft Cabinet holds one or more folders of stored or MSZIP blocks and the files cut from them
static USTATUS dellPkgCabExtract(const UByteArray & cab, std::vector<DELL_CAB_MEMBER> & members)
{
    if (cab.size() < DELL_CAB_HEADER_SIZE || !cab.startsWith(DELL_CAB_SIGNATURE))
        return U_INVALID_IMAGE;

    const ByteReader reader(cab);
    UINT32 cabinetSize = 0;
    UINT32 filesOffset = 0;
    UINT16 foldersCount = 0;
    UINT16 filesCount = 0;
    UINT16 flags = 0;
    const bool headerFits = reader.read(8, cabinetSize)
        && reader.read(16, filesOffset)
        && reader.read(DELL_CAB_FOLDERS_OFFSET, foldersCount)
        && reader.read(DELL_CAB_FILES_OFFSET, filesCount);
    if (!headerFits || !reader.read(DELL_CAB_FLAGS_OFFSET, flags))
        return U_INVALID_IMAGE;
    const UINT64 total = cabinetSize && cabinetSize <= (UINT32)cab.size() ? cabinetSize : (UINT32)cab.size();
    if (foldersCount == 0 || foldersCount > 256 || filesCount == 0 || filesCount > 4096)
        return U_INVALID_IMAGE;

    UINT32 folderOffset = DELL_CAB_HEADER_SIZE;
    if ((flags & 4) != 0)
        folderOffset += 4;
    if ((UINT64)folderOffset + (UINT64)foldersCount * DELL_CAB_FOLDER_SIZE > total)
        return U_INVALID_IMAGE;

    std::vector<UByteArray> folderData(foldersCount);
    for (UINT32 i = 0; i < foldersCount; i++) {
        UINT32 dataOffset = 0;
        UINT16 blocks = 0;
        UINT16 method = 0;
        const UINT32 entry = folderOffset + i * DELL_CAB_FOLDER_SIZE;
        if (!reader.read(entry, dataOffset)
            || !reader.read(entry + DELL_CAB_FOLDER_BLOCKS_OFFSET, blocks)
            || !reader.read(entry + DELL_CAB_FOLDER_METHOD_OFFSET, method))
            return U_INVALID_IMAGE;

        UINT64 position = dataOffset;
        for (UINT32 b = 0; b < blocks; b++) {
            if (position + DELL_CAB_DATA_HEADER_SIZE > total)
                return U_INVALID_IMAGE;
            UINT16 compressedSize = 0;
            UINT16 uncompressedSize = 0;
            if (!reader.read(position + DELL_CAB_DATA_COMPRESSED_SIZE_OFFSET, compressedSize)
                || !reader.read(position + DELL_CAB_DATA_UNCOMPRESSED_SIZE_OFFSET, uncompressedSize))
                return U_INVALID_IMAGE;
            position += DELL_CAB_DATA_HEADER_SIZE;
            if (position + compressedSize > total)
                return U_INVALID_IMAGE;
            const UByteArray block = cab.mid((UINT32)position, compressedSize);
            position += compressedSize;

            USTATUS result = U_SUCCESS;
            if (method == 0)
                folderData[i] += block;
            else if (method == 1)
                result = dellPkgCabInflate(block, uncompressedSize, folderData[i]);
            else
                return U_NOT_IMPLEMENTED;
            if (result)
                return result;
        }
    }

    UINT64 position = filesOffset;
    for (UINT32 i = 0; i < filesCount; i++) {
        if (position + 16 > total)
            return U_INVALID_IMAGE;
        UINT32 fileSize = 0;
        UINT32 fileOffset = 0;
        UINT16 folder = 0;
        if (!reader.read(position, fileSize)
            || !reader.read(position + 4, fileOffset)
            || !reader.read(position + 8, folder))
            return U_INVALID_IMAGE;
        position += 16;

        UINT32 nameLength = 0;
        while (position + nameLength < total && cab[(UINT32)position + nameLength] != 0)
            nameLength++;
        if (position + nameLength >= total
            || folder >= foldersCount
            || (UINT64)fileOffset + fileSize > (UINT64)folderData[folder].size())
            return U_INVALID_IMAGE;

        DELL_CAB_MEMBER member;
        member.name = uFromLatin1(cab.constData() + position, nameLength);
        member.data = folderData[folder].mid(fileOffset, fileSize);
        members.push_back(member);
        position += nameLength + 1;
    }
    return U_SUCCESS;
}

// Adds the members of a PKG CAB below its file item, replacing its bytes with the decompressed data
static USTATUS parseDellPkgCab(ParserContext & context, const UByteArray & cab, const UModelIndex & parent)
{
    std::vector<DELL_CAB_MEMBER> members;
    const USTATUS result = dellPkgCabExtract(cab, members);
    if (result) {
        UString message = UString("CAB extraction failed with error ") + errorCodeToUString(result);
        if (result == U_NOT_IMPLEMENTED)
            message += UString(", the CAB uses an unsupported compression method");
        context.msgError(VendorUpdateMessages::DellPkgCabFailed, message, parent);
        return result;
    }

    UByteArray uncompressed;
    std::vector<UINT32> offsets;
    for (size_t i = 0; i < members.size(); i++) {
        offsets.push_back((UINT32)uncompressed.size());
        uncompressed += members[i].data;
    }
    context.model->setUncompressedData(parent, uncompressed);
    context.model->setCompressed(parent, true);

    for (size_t i = 0; i < members.size(); i++) {
        if (members[i].data.isEmpty())
            continue;
        const UModelIndex memberIndex = context.model->addItem(
            offsets[i], Types::DellPkgFile, Subtypes::PkgCabFile, UString("Dell PKG CAB file"), members[i].name,
            usprintf("Size: %Xh (%u)", (UINT32)members[i].data.size(), (UINT32)members[i].data.size()),
            UByteArray(), members[i].data, UByteArray(), Fixed, parent);
        if (!memberIndex.isValid())
            return U_OUT_OF_RESOURCES;
        (void)parseDellPkgFile(context, members[i].data, members[i].name, memberIndex);
    }
    return U_SUCCESS;
}

// An Insyde iFdPacker update is a 7-Zip SFX executable. Its archive follows the SFX marker, sometimes with
// every byte obfuscated, and holds the iFlash image among utilities
static USTATUS parseInsydeSfx(ParserContext & context, const UByteArray & buffer, const UINT32 localOffset,
                              const UModelIndex & parent, UModelIndex & index)
{
    if (parent.isValid() && context.nestedTooDeep(parent))
        return U_SUCCESS;

    const UByteArray marker(";!@InstallEnd@!", 15);
    const UByteArray sevenZipSignature("\x37\x7A\xBC\xAF\x27\x1C", 6);
    const UByteArray obfuscatedSignature("\x6E\xF4\x79\x5F\x4E", 5);
    UINT32 archiveStart = 0;
    bool found = false;
    int pos = 0;
    UINT32 candidates = 0;
    while ((pos = buffer.indexOf(marker, pos)) >= 0) {
        if (candidates >= 64)
            break;
        candidates++;
        UINT32 start = (UINT32)pos + (UINT32)marker.size();
        if (start + 2 <= (UINT32)buffer.size() && buffer.mid(start, 2) == UByteArray("\r\n", 2))
            start += 2;
        if (start + sevenZipSignature.size() <= (UINT32)buffer.size()
            && (buffer.mid(start, sevenZipSignature.size()) == sevenZipSignature
                || buffer.mid(start, obfuscatedSignature.size()) == obfuscatedSignature)) {
            archiveStart = start;
            found = true;
            break;
        }
        pos++;
    }
    if (!found)
        return U_ITEM_NOT_FOUND;

    // An iFdPacker update is a Windows SFX executable, so a firmware image that holds the marker as data is not
    // taken for one
    if (!buffer.startsWith(UByteArray("MZ", 2)))
        return U_ITEM_NOT_FOUND;

    UByteArray archive = buffer.mid(archiveStart);
    const bool obfuscated = archive.startsWith(obfuscatedSignature);
    if (obfuscated) {
        for (int i = 0; i < archive.size(); i++) {
            const UINT8 byte = (UINT8)archive[i];
            UINT8 transformed = (UINT8)(byte >> 1);
            if ((byte & 1) != 0)
                transformed |= 0x80;
            archive[i] = (char)transformed;
        }
    }
    if (!archive.startsWith(sevenZipSignature)) {
        context.msgError(VendorUpdateMessages::InsydeSfxSignatureInvalid,
                         UString("Insyde SFX archive signature is invalid"));
        return U_INVALID_CAPSULE;
    }

    // The start header gives the end of the archive: the header follows the packed data
    UINT64 archiveEnd = (UINT64)archive.size();
    if (archive.size() >= 0x20) {
        UINT64 headerOffset = 0;
        UINT64 headerSize = 0;
        const ByteReader archiveReader(archive);
        const bool headerRead = archiveReader.read(SEVEN_ZIP_NEXT_HEADER_OFFSET, headerOffset)
            && archiveReader.read(SEVEN_ZIP_NEXT_HEADER_SIZE_OFFSET, headerSize);
        const UINT64 payloadSize = (UINT64)archive.size() - 0x20;
        if (headerRead && headerOffset <= payloadSize && headerSize <= payloadSize - headerOffset)
            archiveEnd = 0x20 + headerOffset + headerSize;
    }

    std::vector<SevenZipFile> files;
    USTATUS result = sevenZipExtract(archive, files);

    UString info = usprintf("Archive offset: %Xh (%u)", archiveStart, archiveStart);
    info += UString("\n") + usprintf("Archive size: %Xh (%u)", (UINT32)archiveEnd, (UINT32)archiveEnd);
    info += UString("\n");
    info += obfuscated ? UString("Obfuscation: removed") : UString("Obfuscation: none");
    if (result == U_SUCCESS)
        info += UString("\n") + usprintf("Files: %u", (unsigned)files.size());
    else
        info += UString("\n") + UString("Files: none, 7-Zip extraction failed");

    UModelIndex wrapper = context.model->addItem(localOffset, Types::Capsule, Subtypes::VendorUpdateCapsule,
                                                 UString("Insyde iFdPacker SFX"), UString(), info, UByteArray(),
                                                 buffer, UByteArray(), Fixed, parent);
    if (!wrapper.isValid())
        return U_OUT_OF_RESOURCES;

    if (archiveStart > 0) {
        const UByteArray prefix = buffer.left(archiveStart);
        context.model->addItem(0, Types::Padding, getPaddingType(prefix), UString("Padding"), UString(), UString(),
                               UByteArray(), prefix, UByteArray(), Fixed, wrapper);
    }

    UByteArray uncompressed;
    std::vector<UINT32> offsets;
    for (size_t i = 0; i < files.size(); i++) {
        offsets.push_back((UINT32)uncompressed.size());
        uncompressed += files[i].data;
    }

    const UByteArray archiveData = buffer.mid(archiveStart, (UINT32)archiveEnd);
    const UModelIndex sfxIndex =
        context.model->addItem(archiveStart, Types::InsydeSfx, 0, UString("Insyde SFX archive"), UString(),
                               UString(), UByteArray(), archiveData, UByteArray(), Fixed, wrapper);
    if (!sfxIndex.isValid())
        return U_OUT_OF_RESOURCES;

    if (result == U_SUCCESS) {
        context.model->setUncompressedData(sfxIndex, uncompressed);
        context.model->setCompressed(sfxIndex, true);

        for (size_t i = 0; i < files.size(); i++) {
            if (files[i].data.isEmpty())
                continue;
            UString fileName = files[i].name;
            const UModelIndex fileIndex = context.model->addItem(
                offsets[i], Types::InsydeSfxFile, 0, UString("SFX file"), fileName,
                usprintf("Size: %Xh (%u)", (UINT32)files[i].data.size(), (UINT32)files[i].data.size()),
                UByteArray(), files[i].data, UByteArray(), Fixed, sfxIndex);
            if (!fileIndex.isValid())
                return U_OUT_OF_RESOURCES;

            UModelIndex nestedIndex;
            if (files[i].data.startsWith(UByteArray("MZ", 2))) {
                (void)parseVendorUpdate(context, files[i].data, 0, fileIndex, nestedIndex);
                // A PE utility is not firmware, so only a firmware name gets an image tree
                if (!nestedIndex.isValid() && isBiosFirmwareName(fileName))
                    (void)parseImage(context, files[i].data, 0, fileIndex, nestedIndex);
            }
            else if (files[i].data.startsWith(DELL_PFS_VOLUME_HEADER_TAG))
                (void)parseDellPfsVolume(context, files[i].data, 0, fileIndex, nestedIndex);
            else if (files[i].data.startsWith(INSYDE_IFLASH_SIGNATURE))
                (void)parseInsydeIflash(context, files[i].data, 0, fileIndex, nestedIndex);
            else if (files[i].data.startsWith(PHOENIX_TDK_SIGNATURE))
                (void)parsePhoenixTdk(context, files[i].data, 0, fileIndex, nestedIndex);
            else if (files[i].data.startsWith(DELL_PFS_SECTION_SIGNATURE))
                (void)parseDellPfs(context, files[i].data, 0, fileIndex, nestedIndex);
            else if (hasFirmwareSuffix(fileName))
                (void)parseImage(context, files[i].data, 0, fileIndex, nestedIndex);
        }
    }
    else {
        UString message = UString("7-Zip extraction failed with error ") + errorCodeToUString(result);
        if (result == U_NOT_IMPLEMENTED)
            message += UString(", the archive is encrypted or uses an unsupported method");
        context.msgError(VendorUpdateMessages::InsydeSfxExtractFailed, message, sfxIndex);
    }

    if (archiveStart + (UINT32)archiveEnd < (UINT32)buffer.size()) {
        const UByteArray tail = buffer.mid(archiveStart + (UINT32)archiveEnd);
        context.model->addItem(archiveStart + (UINT32)archiveEnd, Types::Padding, getPaddingType(tail),
                               UString("Padding"), UString(), UString(), UByteArray(), tail, UByteArray(), Fixed,
                               wrapper);
    }

    index = wrapper;
    return U_SUCCESS;
}

// An update file is a vendor container around the images a flash tool writes, not a UEFI capsule
USTATUS parseVendorUpdate(ParserContext & context, const UByteArray & buffer, const UINT32 localOffset,
                          const UModelIndex & parent, UModelIndex & index)
{
    USTATUS result = parseInsydeIflash(context, buffer, localOffset, parent, index);
    if (result == U_SUCCESS || index.isValid())
        return result;
    result = parseAmiPfat(context, buffer, localOffset, parent, index);
    if (result == U_SUCCESS || index.isValid())
        return result;
    result = parseAmiUcp(context, buffer, localOffset, parent, index);
    if (result == U_SUCCESS || index.isValid())
        return result;
    result = parsePhoenixTdk(context, buffer, localOffset, parent, index);
    if (result == U_SUCCESS || index.isValid())
        return result;
    result = parseDellPfs(context, buffer, localOffset, parent, index);
    if (result == U_SUCCESS || index.isValid())
        return result;
    result = parseDellPkg(context, buffer, localOffset, parent, index);
    if (result == U_SUCCESS || index.isValid())
        return result;
    result = parseInsydeSfx(context, buffer, localOffset, parent, index);
    if (result == U_SUCCESS || index.isValid())
        return result;

    // A vendor update can follow a PE image in the executable a vendor ships. The wrapper covers the whole file,
    // with the bytes before the update as padding. Other files are images, which can hold these tags as data
    if (!buffer.startsWith(UByteArray("MZ", 2)))
        return U_ITEM_NOT_FOUND;
    UINT32 embeddedOffset = 0;
    UINT8 kind = 0;
    if (!findEmbeddedVendorUpdate(buffer, embeddedOffset, kind) || embeddedOffset == 0)
        return U_ITEM_NOT_FOUND;

    UModelIndex wrapper = context.model->addItem(localOffset, Types::Capsule, Subtypes::VendorUpdateCapsule,
                                                 UString("Vendor update file"), UString(), UString(), UByteArray(),
                                                 buffer, UByteArray(), Fixed, parent);
    if (!wrapper.isValid())
        return U_OUT_OF_RESOURCES;
    context.model->addItem(0, Types::Padding, getPaddingType(buffer.left(embeddedOffset)), UString("Padding"),
                           UString(), UString(), UByteArray(), buffer.left(embeddedOffset), UByteArray(), Fixed,
                           wrapper);

    UModelIndex child;
    const UByteArray update = buffer.mid(embeddedOffset);
    if (kind == 2)
        result = parseAmiUcp(context, update, embeddedOffset, wrapper, child);
    else if (kind == 1)
        result = parseInsydeIflash(context, update, embeddedOffset, wrapper, child);
    else
        result = parseAmiPfat(context, update, embeddedOffset, wrapper, child);
    if (!child.isValid()) {
        context.model->addItem(embeddedOffset, Types::Padding, getPaddingType(update), UString("Padding"),
                               UString(), UString(), UByteArray(), update, UByteArray(), Fixed, wrapper);
        context.msgError(VendorUpdateMessages::VendorUpdateUnparsed,
                         usprintf("Vendor update at offset %Xh could not be parsed", embeddedOffset), wrapper);
        index = wrapper;
        return U_SUCCESS;
    }
    index = wrapper;
    return U_SUCCESS;
}
