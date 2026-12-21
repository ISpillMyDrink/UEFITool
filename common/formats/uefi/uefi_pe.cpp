/* uefi_pe.cpp

 Copyright (c) 2026, Nikolaj Schlej. All rights reserved.
 This program and the accompanying materials
 are licensed and made available under the terms and conditions of the BSD License
 which accompanies this distribution.  The full text of the license may be found at
 http://opensource.org/licenses/bsd-license.php

 THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
 WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

 The parsers of PE32 and TE images.
 */

#include "uefi_pe.h"

#include <algorithm>
#include <set>
#include <vector>

#include "../../bytereader.h"
#include "../../iteminfo.h"
#include "../../parsercontext.h"
#include "../../rawarea.h"
#include "../../records.h"
#include "../../treemodel.h"
#include "../../types.h"
#include "../../utility.h"
#include "../amd/amd_microcode.h"
#include "../misc/pictures.h"
#include "../msi/msi_data.h"
#include "uefi_build_path.h"
#include "uefi_file.h"
#include "uefi_option_rom.h"
#include "uefi_trusted_key_hash.h"

static bool keptByScrambling(const UINT8 byte)
{
    for (size_t i = 0; i < sizeof(PE_SCRAMBLE_KEPT_BYTES); i++) {
        if (byte == PE_SCRAMBLE_KEPT_BYTES[i])
            return true;
    }
    return false;
}

// The same step applied again restores the bytes
static void unscramble(UINT8* data, const size_t size)
{
    for (size_t i = 0; i < size; i++) {
        const UINT8 byte = data[i];
        if (!keptByScrambling(byte))
            data[i] = (UINT8) ~((byte >> 4) | (byte << 4));
    }
}

// Any data can be unscrambled, so it is a PE image only if the header found leads to a PE signature
static bool isScrambledPeImage(const UByteArray & body)
{
    const ByteReader reader(body);
    EFI_IMAGE_DOS_HEADER dosHeader;
    if (!reader.read(0, dosHeader) || dosHeader.e_magic == EFI_IMAGE_DOS_SIGNATURE)
        return false;
    unscramble(reinterpret_cast<UINT8*>(&dosHeader), sizeof(dosHeader));
    EFI_IMAGE_PE_HEADER peHeader;
    if (!reader.read(dosHeader.e_lfanew, peHeader))
        return false;
    unscramble(reinterpret_cast<UINT8*>(&peHeader), sizeof(peHeader));
    return peHeader.Signature == EFI_IMAGE_PE_SIGNATURE;
}

// The file an image section belongs to says whether it is SEC code, and only x86 SEC code needs a VTF. Coreboot
// images start from a boot block, and the SEC code in their files is that of an FSP
// Whether an image runs in the firmware. Firmware also carries programs that it hands to an operating system
static bool isEfiSubsystem(const UINT16 subsystem)
{
    return subsystem >= EFI_IMAGE_SUBSYSTEM_EFI_APPLICATION && subsystem <= EFI_IMAGE_SUBSYSTEM_SAL_RUNTIME_DRIVER;
}

static void noteSecCoreMachine(ParserContext & context, const UModelIndex & index, const UINT16 machine)
{
    if (machine != EFI_IMAGE_FILE_MACHINE_I386 && machine != EFI_IMAGE_FILE_MACHINE_AMD64)
        return;
    if (context.model->findParentOfType(index, Types::CbfsFile).isValid())
        return;
    const UModelIndex file = context.model->findParentOfType(index, Types::File);
    if (file.isValid() && context.model->subtype(file) == EFI_FV_FILETYPE_SECURITY_CORE)
        context.imageState.x86SecCoreFound = true;
}

// Some vendors put a legacy option ROM into a PE32 section. Its size byte counts 512-byte blocks, and the PCI data
// structure it points to names the device
static void addLegacyOptionRom(ParserContext & context, const UModelIndex & index, const ByteReader & reader,
                               const UINT16 signature)
{
    UINT8 blocks = 0;
    (void)reader.read(sizeof(UINT16), blocks);
    const UINT32 size = (UINT32)blocks * PCI_EXPANSION_ROM_BLOCK_SIZE;
    UString romSize = usprintf("%02Xh (%Xh bytes)", blocks, size);
    if (!reader.fits(0, size))
        romSize += UString(", more than the section holds");
    ItemInfo info;
    info.text("DOS signature", usprintf("%04Xh, a legacy option ROM's", signature));
    info.phrases("Option ROM size", romSize);
    info.add(optionRomDeviceInfo(reader, 0));
    context.model->setText(index, UString("Legacy option ROM"));
    context.msgWarning(PeMessages::LegacyOptionRom, UString("PE32 image section holds a legacy option ROM"),
                       index);
    context.model->addInfo(index, info.below());
}

// MSI keeps pictures and data of its boards in PE32 sections
static bool addOtherContent(ParserContext & context, const UModelIndex & index, const UByteArray & body)
{
    UString text;
    ItemInfo info;
    if (!isMsiData(body, text, info) && !isPicture(body, text, info))
        return false;
    context.model->setText(index, text);
    context.model->addInfo(index, info.below());
    return true;
}

// A header that is broken or not in the data ends the parse, with what was read of the image in its info. A probe
// only learns that it isn't an image
static USTATUS endWithError(ParserContext & context, const UModelIndex & index, const ItemInfo & info,
                            const bool probe, const UINT32 message, const char* text)
{
    if (probe)
        return U_INVALID_IMAGE;
    context.msgError(message, UString(text), index);
    context.model->addInfo(index, info.below());
    return U_SUCCESS;
}

// The fields shown of an optional header, which has one of two layouts
struct OptionalHeader {
    UINT16 magic;
    UINT16 subsystem;
    UINT32 entryPoint;
    UINT32 baseOfCode;
    UINT64 imageBase;
    EFI_IMAGE_DATA_DIRECTORY relocations;
    EFI_IMAGE_DATA_DIRECTORY debug;
    EFI_IMAGE_DATA_DIRECTORY resource;
};

template <typename T> static void takeOptionalHeader(const T & header, OptionalHeader & fields)
{
    fields.subsystem = header.Subsystem;
    fields.entryPoint = header.AddressOfEntryPoint;
    fields.baseOfCode = header.BaseOfCode;
    fields.imageBase = header.ImageBase;
    if (header.NumberOfRvaAndSizes > EFI_IMAGE_DIRECTORY_ENTRY_BASERELOC)
        fields.relocations = header.DataDirectory[EFI_IMAGE_DIRECTORY_ENTRY_BASERELOC];
    if (header.NumberOfRvaAndSizes > EFI_IMAGE_DIRECTORY_ENTRY_DEBUG)
        fields.debug = header.DataDirectory[EFI_IMAGE_DIRECTORY_ENTRY_DEBUG];
    if (header.NumberOfRvaAndSizes > EFI_IMAGE_DIRECTORY_ENTRY_RESOURCE)
        fields.resource = header.DataDirectory[EFI_IMAGE_DIRECTORY_ENTRY_RESOURCE];
}

// The header of a PE32+ image is longer than that of a PE32 one, and the signature says which one must fit. With
// an unknown signature the shorter one must, and its fields stay unset, as their layout would be a guess
static bool readOptionalHeader(const ByteReader & reader, const UINT64 offset, OptionalHeader & fields)
{
    if (!reader.read(offset, fields.magic))
        return false;
    if (fields.magic == EFI_IMAGE_PE_OPTIONAL_HDR64_MAGIC) {
        EFI_IMAGE_OPTIONAL_HEADER64 header64;
        if (!reader.read(offset, header64))
            return false;
        takeOptionalHeader(header64, fields);
        return true;
    }
    EFI_IMAGE_OPTIONAL_HEADER32 header32;
    if (!reader.read(offset, header32))
        return false;
    if (fields.magic == EFI_IMAGE_PE_OPTIONAL_HDR32_MAGIC)
        takeOptionalHeader(header32, fields);
    return true;
}

// The image base and the relocations say whether a builder may move the image, once the second pass knows where it
// lies; an image whose linker stripped the relocations can't be rebased, whatever directory is left
static void addPeRecords(ParserContext & context, const UModelIndex & index, const UINT16 characteristics,
                         const OptionalHeader & optional)
{
    PE32_IMAGE_SECTION_RECORD peRecord = { };
    peRecord.imageBase = optional.imageBase;
    (void)context.addRecord(index, peRecord);
    IMAGE_RELOCATIONS_RECORD relocationsRecord = { };
    if (characteristics & EFI_IMAGE_FILE_RELOCS_STRIPPED)
        relocationsRecord.relocations = ImageRelocations::Stripped;
    else if (optional.relocations.Size != 0)
        relocationsRecord.relocations = ImageRelocations::Present;
    (void)context.addRecord(index, relocationsRecord);
}

// What else the data of an image holds, whether its headers could be read or not
static void parseImageData(ParserContext & context, const UModelIndex & index, const UByteArray & image)
{
    checkTrustedKeyHashes(context, index, image);
    // Some images keep AMD microcode
    searchForAmdMicrocode(context, index);
    splitExecutableAtBiosInfo(context, index);
}

// The version resource of a PE image: its fixed file/product versions and the StringFileInfo values
struct PeVersionInfo {
    UString fileVersion;
    UString productVersion;
    std::vector<std::pair<UString, UString>> strings;
};

const UINT32 PE_VERSION_BLOCK_HEADER_SIZE = 6;
const UINT32 PE_VERSION_VALUE_LENGTH_OFFSET = 2;
const UINT32 PE_VERSION_TYPE_OFFSET = 4;
const UINT32 PE_VERSION_KEY_OFFSET = 6;
const UINT32 PE_VERSION_FIXED_SIZE = 52;
const UINT16 PE_VERSION_TEXT_TYPE = 1;
const UINT32 PE_VERSION_FIXED_SIGNATURE = 0xFEEF04BD;
const UINT32 PE_VERSION_FILE_MS_OFFSET = 8;
const UINT32 PE_VERSION_FILE_LS_OFFSET = 12;
const UINT32 PE_VERSION_PRODUCT_MS_OFFSET = 16;
const UINT32 PE_VERSION_PRODUCT_LS_OFFSET = 20;
const UINT32 PE_VERSION_PART_MASK = 0xFFFF;
const UINT32 PE_RESOURCE_DIRECTORY_SIZE = 16;
const UINT32 PE_RESOURCE_ENTRY_SIZE = 8;
const UINT32 PE_RESOURCE_DATA_ENTRY_SIZE = 16;
const UINT32 PE_RESOURCE_NAMED_OFFSET = 12;
const UINT32 PE_RESOURCE_IDS_OFFSET = 14;
const UINT32 PE_RESOURCE_MAX_DEPTH = 3;
const UINT32 PE_RESOURCE_MAX_ENTRIES = 0x1000;
const UINT32 PE_RESOURCE_MAX_TOTAL_ENTRIES = 0x10000;
const UINT32 PE_RESOURCE_DIRECTORY_BIT = 0x80000000;
const UINT32 PE_RESOURCE_OFFSET_MASK = 0x7FFFFFFF;

UINT16 peRead16(const UByteArray & data, const UINT32 offset)
{
    UINT16 value = 0;
    (void)ByteReader(data).read(offset, value);
    return value;
}

UINT32 peRead32(const UByteArray & data, const UINT32 offset)
{
    UINT32 value = 0;
    (void)ByteReader(data).read(offset, value);
    return value;
}

static UINT32 peUtf16ByteLength(const UByteArray & data, const UINT32 offset, const UINT32 maxBytes)
{
    UINT32 length = 0;
    while (length + 1 < maxBytes && (data[(int)(offset + length)] != 0 || data[(int)(offset + length + 1)] != 0))
        length += 2;
    return length;
}

UString peUtf16(const UByteArray & data, const UINT32 offset, const UINT32 maxBytes)
{
    return uFromUcs2(data.constData() + offset, peUtf16ByteLength(data, offset, maxBytes));
}

struct PeVersionBlock {
    UINT32 start;
    UINT32 length;
    UINT16 valueLength;
    UINT16 type;
    UString key;
    UINT32 valueOffset;
    UINT32 childrenStart;
    UINT32 end;
};

bool peReadVersionBlock(const UByteArray & data, const UINT32 offset, const UINT32 limit, PeVersionBlock & block)
{
    if ((UINT64)offset + PE_VERSION_BLOCK_HEADER_SIZE > (UINT64)limit)
        return false;
    block.start = offset;
    block.length = peRead16(data, offset);
    block.valueLength = peRead16(data, offset + PE_VERSION_VALUE_LENGTH_OFFSET);
    block.type = peRead16(data, offset + PE_VERSION_TYPE_OFFSET);
    if (block.length < PE_VERSION_BLOCK_HEADER_SIZE || (UINT64)offset + block.length > (UINT64)limit)
        return false;
    block.key = peUtf16(data, offset + PE_VERSION_KEY_OFFSET, block.length - PE_VERSION_KEY_OFFSET);
    const UINT32 keyUnits =
        peUtf16ByteLength(data, offset + PE_VERSION_KEY_OFFSET, block.length - PE_VERSION_KEY_OFFSET) / 2;
    block.valueOffset = ALIGN4((UINT32)(offset + PE_VERSION_KEY_OFFSET + (keyUnits + 1) * 2));
    const UINT32 valueBytes =
        block.type == PE_VERSION_TEXT_TYPE ? (UINT32)block.valueLength * 2 : block.valueLength;
    if ((UINT64)block.valueOffset + valueBytes > (UINT64)offset + block.length)
        return false;
    block.childrenStart = ALIGN4(block.valueOffset + valueBytes);
    block.end = offset + block.length;
    return true;
}

void peCollectVersionChildren(const UByteArray & data, const UINT32 start, const UINT32 end, const int depth,
                              PeVersionInfo & info)
{
    UINT32 offset = start;
    while (offset + PE_VERSION_BLOCK_HEADER_SIZE <= end) {
        PeVersionBlock block;
        if (!peReadVersionBlock(data, offset, end, block))
            break;
        if (depth == 0 && block.key == UString("StringFileInfo"))
            peCollectVersionChildren(data, block.childrenStart, block.end, 1, info);
        else if (depth == 1)
            peCollectVersionChildren(data, block.childrenStart, block.end, 2, info);
        else if (depth == 2 && block.type == PE_VERSION_TEXT_TYPE) {
            const UString value = peUtf16(data, block.valueOffset, (UINT32)block.valueLength * 2);
            if (!block.key.isEmpty() && !value.isEmpty())
                info.strings.push_back(std::make_pair(block.key, value));
        }
        offset = ALIGN4(block.start + block.length);
    }
}

bool peRvaToOffset(const std::vector<EFI_IMAGE_SECTION_HEADER> & sections, const UINT32 rva, UINT32 & offset)
{
    for (size_t i = 0; i < sections.size(); i++) {
        const EFI_IMAGE_SECTION_HEADER & section = sections[i];
        const UINT32 size = std::max((UINT32)section.Misc.VirtualSize, (UINT32)section.SizeOfRawData);
        if (rva >= section.VirtualAddress && rva - section.VirtualAddress < size) {
            const UINT64 fileOffset = (UINT64)section.PointerToRawData + (rva - section.VirtualAddress);
            if (fileOffset > UINT32_MAX)
                return false;
            offset = (UINT32)fileOffset;
            return true;
        }
    }
    return false;
}

void peWalkResource(const UByteArray & data, const UINT32 resourceBase, const UINT32 directoryOffset,
                    const int depth, const std::vector<EFI_IMAGE_SECTION_HEADER> & sections,
                    std::set<UINT32> & seen, UINT32 & entryBudget, PeVersionInfo & info)
{
    const UINT64 absolute64 = (UINT64)resourceBase + directoryOffset;
    if (depth > (int)PE_RESOURCE_MAX_DEPTH || absolute64 + PE_RESOURCE_DIRECTORY_SIZE > (UINT64)data.size())
        return;
    const UINT32 absolute = (UINT32)absolute64;
    if (!seen.insert(absolute).second)
        return;
    const UINT16 named = peRead16(data, absolute + PE_RESOURCE_NAMED_OFFSET);
    const UINT16 ids = peRead16(data, absolute + PE_RESOURCE_IDS_OFFSET);
    const UINT32 count = std::min((UINT32)named + ids, PE_RESOURCE_MAX_ENTRIES);
    for (UINT32 i = 0; i < count && entryBudget > 0; i++, entryBudget--) {
        const UINT64 entry64 = (UINT64)absolute + PE_RESOURCE_DIRECTORY_SIZE + (UINT64)i * PE_RESOURCE_ENTRY_SIZE;
        if (entry64 + PE_RESOURCE_ENTRY_SIZE > (UINT64)data.size())
            break;
        const UINT32 entry = (UINT32)entry64;
        const UINT32 target = peRead32(data, entry + sizeof(UINT32));
        if (target & PE_RESOURCE_DIRECTORY_BIT)
            peWalkResource(data, resourceBase, target & PE_RESOURCE_OFFSET_MASK, depth + 1, sections, seen,
                           entryBudget, info);
        else {
            const UINT64 dataEntry64 = (UINT64)resourceBase + (target & PE_RESOURCE_OFFSET_MASK);
            if (dataEntry64 + PE_RESOURCE_DATA_ENTRY_SIZE > (UINT64)data.size())
                continue;
            const UINT32 dataEntry = (UINT32)dataEntry64;
            UINT32 offset = 0;
            const UINT32 dataRva = peRead32(data, dataEntry);
            const UINT32 dataSize = peRead32(data, dataEntry + sizeof(UINT32));
            if (dataSize < PE_VERSION_BLOCK_HEADER_SIZE
                || !peRvaToOffset(sections, dataRva, offset)
                || (UINT64)offset + dataSize > (UINT64)data.size())
                continue;
            PeVersionBlock root;
            if (!peReadVersionBlock(data, offset, offset + dataSize, root)
                || root.key != UString("VS_VERSION_INFO"))
                continue;
            const bool fixedVersion = root.valueLength >= PE_VERSION_FIXED_SIZE
                && root.type == 0
                && peRead32(data, root.valueOffset) == PE_VERSION_FIXED_SIGNATURE;
            if (fixedVersion) {
                const UINT32 fileMs = peRead32(data, root.valueOffset + PE_VERSION_FILE_MS_OFFSET);
                const UINT32 fileLs = peRead32(data, root.valueOffset + PE_VERSION_FILE_LS_OFFSET);
                const UINT32 productMs = peRead32(data, root.valueOffset + PE_VERSION_PRODUCT_MS_OFFSET);
                const UINT32 productLs = peRead32(data, root.valueOffset + PE_VERSION_PRODUCT_LS_OFFSET);
                info.fileVersion = usprintf("%u.%u.%u.%u", fileMs >> 16, fileMs & PE_VERSION_PART_MASK,
                                            fileLs >> 16, fileLs & PE_VERSION_PART_MASK);
                info.productVersion = usprintf("%u.%u.%u.%u", productMs >> 16, productMs & PE_VERSION_PART_MASK,
                                               productLs >> 16, productLs & PE_VERSION_PART_MASK);
            }
            peCollectVersionChildren(data, root.childrenStart, root.end, 0, info);
        }
    }
}

bool peReadVersionInfo(const UByteArray & data, PeVersionInfo & info)
{
    const ByteReader reader(data);
    EFI_IMAGE_DOS_HEADER dosHeader;
    EFI_IMAGE_PE_HEADER peHeader;
    EFI_IMAGE_FILE_HEADER fileHeader;
    if (!reader.read(0, dosHeader)
        || dosHeader.e_magic != EFI_IMAGE_DOS_SIGNATURE
        || !reader.read(dosHeader.e_lfanew, peHeader)
        || peHeader.Signature != EFI_IMAGE_PE_SIGNATURE)
        return false;
    const UINT64 fileHeaderOffset = (UINT64)dosHeader.e_lfanew + sizeof(EFI_IMAGE_PE_HEADER);
    if (!reader.read(fileHeaderOffset, fileHeader))
        return false;
    const UINT64 optionalOffset = fileHeaderOffset + sizeof(EFI_IMAGE_FILE_HEADER);
    OptionalHeader optional = { };
    if (!readOptionalHeader(reader, optionalOffset, optional))
        return false;
    const bool pe32 = optional.magic == EFI_IMAGE_PE_OPTIONAL_HDR32_MAGIC;
    const bool pe64 = optional.magic == EFI_IMAGE_PE_OPTIONAL_HDR64_MAGIC;
    if (!pe32 && !pe64)
        return false;
    const EFI_IMAGE_DATA_DIRECTORY & resource = optional.resource;
    if (resource.VirtualAddress == 0 || resource.Size < PE_RESOURCE_DIRECTORY_SIZE)
        return false;

    const UINT64 sectionTable = optionalOffset + fileHeader.SizeOfOptionalHeader;
    std::vector<EFI_IMAGE_SECTION_HEADER> sections;
    for (UINT16 i = 0; i < fileHeader.NumberOfSections; i++) {
        EFI_IMAGE_SECTION_HEADER section;
        if (!reader.read(sectionTable + (UINT64)i * sizeof(EFI_IMAGE_SECTION_HEADER), section))
            return false;
        sections.push_back(section);
    }
    UINT32 resourceBase = 0;
    if (!peRvaToOffset(sections, resource.VirtualAddress, resourceBase)
        || (UINT64)resourceBase + PE_RESOURCE_DIRECTORY_SIZE > (UINT64)data.size())
        return false;
    std::set<UINT32> seen;
    UINT32 entryBudget = PE_RESOURCE_MAX_TOTAL_ENTRIES;
    peWalkResource(data, resourceBase, 0, 0, sections, seen, entryBudget, info);
    return !info.strings.empty() || !info.fileVersion.isEmpty() || !info.productVersion.isEmpty();
}

void addPeVersionInfo(const UByteArray & body, ItemInfo & info)
{
    PeVersionInfo versionInfo;
    if (!peReadVersionInfo(body, versionInfo))
        return;
    if (!versionInfo.fileVersion.isEmpty())
        info.text("File version", versionInfo.fileVersion);
    if (!versionInfo.productVersion.isEmpty())
        info.text("Product version", versionInfo.productVersion);
    const char* const names[] = { "CompanyName",    "FileDescription",  "InternalName",
                                  "LegalCopyright", "OriginalFilename", "ProductName" };
    const char* const labels[] = { "Company",   "Description",       "Internal name",
                                   "Copyright", "Original filename", "Product name" };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        for (size_t j = 0; j < versionInfo.strings.size(); j++) {
            if (versionInfo.strings[j].first == UString(names[i])) {
                info.text(labels[i], versionInfo.strings[j].second);
                break;
            }
        }
    }
}

USTATUS parsePeImageSectionBody(ParserContext & context, const UModelIndex & index, const bool probe)
{
    TreeModel* model = context.model;
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    UByteArray body = model->wholeBody(index);
    const bool scrambled = isScrambledPeImage(body);
    if (scrambled)
        unscramble(reinterpret_cast<UINT8*>(body.data()), (size_t)body.size());
    const ByteReader reader(body);
    ItemInfo info;
    EFI_IMAGE_DOS_HEADER dosHeader;
    if (!reader.read(0, dosHeader)) {
        return endWithError(context, index, info, probe, PeMessages::SmallerThanDosHeader,
                            "Section body size is smaller than DOS header size");
    }
    if (dosHeader.e_magic == PCI_EXPANSION_ROM_SIGNATURE && !probe) {
        addLegacyOptionRom(context, index, reader, dosHeader.e_magic);
        return U_SUCCESS;
    }
    if (dosHeader.e_magic != EFI_IMAGE_DOS_SIGNATURE && !scrambled) {
        if (!probe && addOtherContent(context, index, body))
            return U_SUCCESS;
        info.text("DOS signature", usprintf("%04Xh, invalid", dosHeader.e_magic));
        return endWithError(context, index, info, probe, PeMessages::DosSignatureInvalid,
                            "PE32 image with invalid DOS signature");
    }

    EFI_IMAGE_PE_HEADER peHeader;
    if (!reader.read(dosHeader.e_lfanew, peHeader)) {
        info.result("DOS header", false);
        return endWithError(context, index, info, probe, PeMessages::DosHeaderInvalid,
                            "PE32 image with invalid DOS header");
    }
    if (peHeader.Signature != EFI_IMAGE_PE_SIGNATURE) {
        info.text("PE signature", usprintf("%08Xh, invalid", peHeader.Signature));
        return endWithError(context, index, info, probe, PeMessages::PeSignatureInvalid,
                            "PE32 image with invalid PE signature");
    }
    const UINT64 imageFileHeaderOffset = (UINT64)dosHeader.e_lfanew + sizeof(EFI_IMAGE_PE_HEADER);
    EFI_IMAGE_FILE_HEADER imageFileHeader;
    if (!reader.read(imageFileHeaderOffset, imageFileHeader)) {
        info.result("PE header", false);
        return endWithError(context, index, info, probe, PeMessages::PeHeaderInvalid,
                            "PE32 image with invalid PE header");
    }
    noteSecCoreMachine(context, index, imageFileHeader.Machine);

    if (scrambled) {
        std::vector<UString> kept;
        for (size_t i = 0; i < sizeof(PE_SCRAMBLE_KEPT_BYTES); i++)
            kept.push_back(usprintf("%02Xh", PE_SCRAMBLE_KEPT_BYTES[i]));
        info.text("Scrambled", UString("Yes, bytes inverted and their nibbles swapped"));
        info.numbers("  Bytes left as they are", kept);
    }
    UString dosSignature = usprintf("%04Xh", dosHeader.e_magic);
    if (dosHeader.e_magic == 0)
        dosSignature += UString(", erased");
    info.text("DOS signature", dosSignature);
    info.hex("PE signature", peHeader.Signature, 8);
    info.text("Machine type", machineTypeToUString(imageFileHeader.Machine));
    info.number("Number of sections", imageFileHeader.NumberOfSections);
    info.hex("Characteristics", imageFileHeader.Characteristics, 4);

    const UINT64 optionalHeaderOffset = imageFileHeaderOffset + sizeof(EFI_IMAGE_FILE_HEADER);
    OptionalHeader optional = { };
    if (!readOptionalHeader(reader, optionalHeaderOffset, optional)) {
        info.result("PE optional header", false);
        return endWithError(context, index, info, probe, PeMessages::OptionalHeaderInvalid,
                            "PE32 image with invalid PE optional header");
    }
    const bool pe32 = optional.magic == EFI_IMAGE_PE_OPTIONAL_HDR32_MAGIC;
    const bool knownLayout = pe32 || optional.magic == EFI_IMAGE_PE_OPTIONAL_HDR64_MAGIC;
    if (knownLayout) {
        info.hex("Optional header signature", optional.magic, 4);
        info.hex("Subsystem", optional.subsystem, 4);
        info.hex("Address of entry point", optional.entryPoint);
        info.hex("Base of code", optional.baseOfCode);
        info.hex("Image base", optional.imageBase);
    }
    else {
        if (probe)
            return U_INVALID_IMAGE;
        info.text("Optional header signature", usprintf("%04Xh, unknown", optional.magic));
        context.msgError(PeMessages::OptionalHeaderSignatureInvalid,
                         UString("PE32 image with invalid optional PE header signature"), index);
    }
    addPeVersionInfo(body, info);
    model->addInfo(index, info.below());
    addBuildPath(context, index,
                 buildPathOfPe(reader, optionalHeaderOffset + imageFileHeader.SizeOfOptionalHeader,
                               imageFileHeader.NumberOfSections, optional.debug));

    if (knownLayout && isEfiSubsystem(optional.subsystem))
        context.verifyLater(ItemLists::EfiExecutables, index);
    // In a scrambled image the relocations don't apply to the bytes it has
    if (!scrambled && knownLayout)
        addPeRecords(context, index, imageFileHeader.Characteristics, optional);
    parseImageData(context, index, body);
    return U_SUCCESS;
}

USTATUS parseTeImageSectionBody(ParserContext & context, const UModelIndex & index, const bool probe)
{
    TreeModel* model = context.model;
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    const UByteArray body = model->body(index);
    EFI_IMAGE_TE_HEADER teHeader;
    if (!ByteReader(body).read(0, teHeader)) {
        if (probe)
            return U_INVALID_IMAGE;
        context.msgError(PeMessages::SmallerThanTeHeader,
                         UString("Section body size is smaller than TE header size"), index);
        return U_SUCCESS;
    }
    const bool valid = teHeader.Signature == EFI_IMAGE_TE_SIGNATURE;
    if (!valid && probe)
        return U_INVALID_IMAGE;

    // The addresses in the image count from the start of the PE32 image it was made from, so its TE header lies
    // where the bytes it replaced ended
    const UINT64 adjustedImageBase = teHeader.ImageBase + teHeader.StrippedSize - sizeof(EFI_IMAGE_TE_HEADER);
    TE_IMAGE_SECTION_RECORD teRecord = { };
    teRecord.originalImageBase = (UINT32)teHeader.ImageBase;
    teRecord.adjustedImageBase = (UINT32)adjustedImageBase;
    model->addRecord(index, teRecord);
    ItemInfo info;
    if (!valid) {
        info.text("Signature", usprintf("%04Xh, invalid", teHeader.Signature));
        context.msgError(PeMessages::TeSignatureInvalid, UString("TE image with invalid TE signature"), index);
        model->addInfo(index, info.below());
        parseImageData(context, index, body);
        return U_SUCCESS;
    }

    noteSecCoreMachine(context, index, teHeader.Machine);
    // The header has no flag for stripped relocations. An image without any to apply keeps the address of their
    // directory, with a size of 0, and one that lost them has neither
    const EFI_IMAGE_DATA_DIRECTORY relocations = teHeader.DataDirectory[EFI_IMAGE_TE_DIRECTORY_ENTRY_BASERELOC];
    IMAGE_RELOCATIONS_RECORD relocationsRecord = { };
    if (relocations.Size != 0)
        relocationsRecord.relocations = ImageRelocations::Present;
    else if (relocations.VirtualAddress == 0)
        relocationsRecord.relocations = ImageRelocations::Stripped;
    (void)context.addRecord(index, relocationsRecord);

    info.hex("Signature", teHeader.Signature, 4);
    info.text("Machine type", machineTypeToUString(teHeader.Machine));
    info.number("Number of sections", teHeader.NumberOfSections);
    info.hex("Subsystem", teHeader.Subsystem, 2);
    info.size("Stripped size", teHeader.StrippedSize);
    info.hex("Base of code", teHeader.BaseOfCode);
    info.hex("Address of entry point", teHeader.AddressOfEntryPoint);
    info.hex("Image base", teHeader.ImageBase);
    info.hex("Adjusted image base", adjustedImageBase);
    model->addInfo(index, info.below());
    addBuildPath(context, index, buildPathOfTe(ByteReader(body), teHeader));
    if (isEfiSubsystem(teHeader.Subsystem))
        context.verifyLater(ItemLists::EfiExecutables, index);
    parseImageData(context, index, body);
    return U_SUCCESS;
}

UString machineTypeToUString(UINT16 machineType)
{
    switch (machineType) {
        case EFI_IMAGE_FILE_MACHINE_AMD64:       return UString("x86-64");
        case EFI_IMAGE_FILE_MACHINE_ARM:         return UString("ARM");
        case EFI_IMAGE_FILE_MACHINE_ARMNT:       return UString("ARMv7");
        case EFI_IMAGE_FILE_MACHINE_APPLE_ARM:   return UString("Apple ARM");
        case EFI_IMAGE_FILE_MACHINE_AARCH64:     return UString("AArch64");
        case EFI_IMAGE_FILE_MACHINE_EBC:         return UString("EBC");
        case EFI_IMAGE_FILE_MACHINE_I386:        return UString("x86");
        case EFI_IMAGE_FILE_MACHINE_IA64:        return UString("IA64");
        case EFI_IMAGE_FILE_MACHINE_POWERPC:     return UString("PowerPC");
        case EFI_IMAGE_FILE_MACHINE_POWERPCFP:   return UString("PowerPC FP");
        case EFI_IMAGE_FILE_MACHINE_THUMB:       return UString("ARM Thumb");
        case EFI_IMAGE_FILE_MACHINE_RISCV32:     return UString("RISC-V 32-bit");
        case EFI_IMAGE_FILE_MACHINE_RISCV64:     return UString("RISC-V 64-bit");
        case EFI_IMAGE_FILE_MACHINE_RISCV128:    return UString("RISC-V 128-bit");
        case EFI_IMAGE_FILE_MACHINE_LOONGARCH32: return UString("LoongArch 32-bit");
        case EFI_IMAGE_FILE_MACHINE_LOONGARCH64: return UString("LoongArch 64-bit");
    }
    return usprintf("Unknown %04Xh", machineType);
}
