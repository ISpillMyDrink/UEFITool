/* ffsparser_tests.cpp

 Copyright (c) 2026, Nikolaj Schlej. All rights reserved.
 This program and the accompanying materials
 are licensed and made available under the terms and conditions of the BSD License
 which accompanies this distribution.  The full text of the license may be found at
 http://opensource.org/licenses/bsd-license.php

 THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
 WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

 Small FFS images built in the test, parsed with and without the brute-force mode.
 */

#include <string>
#include <vector>

#include "unit_tests.h"
#include "../../common/ffs.h"
#include "../../common/ffsbuilder.h"
#include "../../common/ffsops.h"
#include "../../common/ffsparser.h"
#include "../../common/ffsreport.h"
#include "../../common/me.h"
#include "../../common/meparser.h"
#include "../../common/parserinvariants.h"
#include "../../common/peimage.h"
#include "../../common/treemodel.h"
#include "../../common/utility.h"
#include "../../common/types.h"
#include "../../common/Tiano/EfiTianoCompress.h"
#include "../../common/LZMA/LzmaCompress.h"
#include "../../common/zlib/zlib.h"

static void put(std::string & bytes, const size_t offset, const UINT64 value, const size_t size)
{
    for (size_t i = 0; i < size; i++)
        bytes[offset + i] = (char)((value >> (8 * i)) & 0xFF);
}

static UByteArray toBytes(const std::string & bytes)
{
    return UByteArray(bytes.data(), (int)bytes.size());
}

static std::string ffsSection(const UINT8 type, const std::string & body)
{
    std::string section(4, '\0');
    put(section, 0, 4 + body.size(), 3);
    section[3] = (char)type;
    return section + body;
}

static std::string zlibData(const std::string & body)
{
    uLongf size = compressBound((uLong)body.size());
    std::string compressed(size, '\0');
    const int status =
        compress2(reinterpret_cast<Bytef*>(&compressed[0]), &size, reinterpret_cast<const Bytef*>(body.data()),
                  (uLong)body.size(), Z_DEFAULT_COMPRESSION);
    if (status != Z_OK)
        return std::string();
    compressed.resize(size);
    return compressed;
}

static std::string gzipData(const std::string & body)
{
    z_stream stream = { };
    if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK)
        return std::string();
    std::string compressed(deflateBound(&stream, (uLong)body.size()), '\0');
    stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(body.data()));
    stream.avail_in = (uInt)body.size();
    stream.next_out = reinterpret_cast<Bytef*>(&compressed[0]);
    stream.avail_out = (uInt)compressed.size();
    const int status = deflate(&stream, Z_FINISH);
    compressed.resize(stream.total_out);
    (void)deflateEnd(&stream);
    return status == Z_STREAM_END ? compressed : std::string();
}

// A GUIDed section compressed with one of the GUIDs the builder can rebuild
static std::string compressedSection(const UByteArray & guid, const std::string & body, const bool amdHeader)
{
    const std::string compressed = amdHeader ? zlibData(body) : gzipData(body);
    const UINT32 dataOffset = 4
        + (UINT32)sizeof(EFI_GUID_DEFINED_SECTION)
        + (amdHeader ? (UINT32)sizeof(EFI_AMD_ZLIB_SECTION_HEADER) : 0);
    std::string section(dataOffset, '\0');
    put(section, 0, dataOffset + compressed.size(), 3);
    section[3] = (char)EFI_SECTION_GUID_DEFINED;
    section.replace(4, 16, std::string(guid.constData(), guid.size()));
    put(section, 20, 4 + sizeof(EFI_GUID_DEFINED_SECTION), 2); // DataOffset points past the GUID header
    put(section, 22, EFI_GUIDED_SECTION_PROCESSING_REQUIRED, 2);
    if (amdHeader)
        put(section, 4 + sizeof(EFI_GUID_DEFINED_SECTION) + 0x14, compressed.size(), 4);
    return section + compressed;
}

// A 55h-byte MSDM ACPI table with a 25-character product key
static std::string msdmTable(const std::string & key)
{
    std::string table(0x55, '\0');
    table.replace(0, 4, "MSDM");
    put(table, 4, 0x55, 4);
    table.replace(0x38, key.size(), key);
    return table;
}

// The strings of an SMBIOS structure, each NUL-terminated and followed by the empty string
static std::string smbiosStrings(const std::vector<std::string> & strings)
{
    std::string result;
    for (size_t i = 0; i < strings.size(); i++)
        result += strings[i] + std::string(1, '\0');
    result += std::string(1, '\0');
    return result;
}

// An SMBIOS entry point followed by type 0 and type 1 structures, which carry the identity strings
static std::string smbiosBlob()
{
    std::string zero(0x1A, '\0');
    zero[1] = 0x1A;
    zero[4] = 1; // Vendor
    zero[5] = 2; // Version
    zero[8] = 3; // Release date
    const std::string zeroStrings = smbiosStrings({ "VendorX", "VersionY", "DateZ" });

    std::string one(0x1B, '\0');
    one[0] = 1;
    one[1] = 0x1B;
    one[4] = 1; // Manufacturer
    one[5] = 2; // Product
    one[6] = 3; // Version
    one[7] = 4; // Serial number
    for (int i = 0; i < 16; i++)
        one[8 + i] = (char)(0x10 + i);
    one[0x19] = 5; // SKU
    one[0x1A] = 6; // Family
    const std::string oneStrings =
        smbiosStrings({ "MfgX", "ProductX", "VersionZ", "Serial-X", "SKU-X", "Family-X" });

    std::string terminator(4, '\0');
    terminator[0] = 0x7F;
    terminator[1] = 4;
    const std::string terminatorStrings(2, '\0');

    const std::string structures = zero + zeroStrings + one + oneStrings + terminator + terminatorStrings;
    std::string entry(0x1F, '\0');
    entry.replace(0, 4, "_SM_");
    entry[5] = 0x1F;
    entry.replace(0x10, 5, "_DMI_");
    put(entry, 0x16, structures.size(), 2);
    return entry + structures;
}

static void putArray(UByteArray & bytes, const size_t offset, const UINT64 value, const size_t size)
{
    for (size_t i = 0; i < size; i++)
        bytes[(int)(offset + i)] = (char)((value >> (8 * i)) & 0xFF);
}

// A UTF-16LE string with its terminating NUL
static std::string peUtf16String(const std::string & text)
{
    std::string out;
    for (size_t i = 0; i < text.size(); i++) {
        out += text[i];
        out += '\0';
    }
    out += std::string(2, '\0');
    return out;
}

// A VS_VERSIONINFO block: header, UTF-16 key, value and children, padded to a DWORD
static std::string peVersionBlock(const std::string & key, const UINT16 type, const UINT16 valueLength,
                                  const std::string & value, const std::string & children)
{
    std::string block(6, '\0');
    block += peUtf16String(key);
    while (block.size() % 4)
        block += '\0';
    block += value;
    while (block.size() % 4)
        block += '\0';
    block += children;
    while (block.size() % 4)
        block += '\0';
    put(block, 0, block.size(), 2);
    put(block, 2, valueLength, 2);
    put(block, 4, type, 2);
    return block;
}

// A PE32 image with one .rsrc section holding a VS_VERSION_INFO resource for product "Board X", version
// 1.2.3.4 (file) and 5.6.7.8 (product)
static std::string peImageWithVersionResource()
{
    std::string image(0x800, '\0');
    image[0] = 'M';
    image[1] = 'Z';
    put(image, 0x3C, 0x80, 4);
    put(image, 0x80, 0x00004550, 4);
    EFI_IMAGE_FILE_HEADER fileHeader = { };
    fileHeader.Machine = 0x014C;
    fileHeader.NumberOfSections = 1;
    fileHeader.SizeOfOptionalHeader = sizeof(EFI_IMAGE_OPTIONAL_HEADER32);
    memcpy(&image[0x84], &fileHeader, sizeof(fileHeader));
    EFI_IMAGE_OPTIONAL_HEADER32 optional = { };
    optional.Magic = EFI_IMAGE_PE_OPTIONAL_HDR32_MAGIC;
    optional.NumberOfRvaAndSizes = EFI_IMAGE_NUMBER_OF_DIRECTORY_ENTRIES;
    optional.DataDirectory[EFI_IMAGE_DIRECTORY_ENTRY_RESOURCE].VirtualAddress = 0x1000;
    optional.DataDirectory[EFI_IMAGE_DIRECTORY_ENTRY_RESOURCE].Size = 0x200;
    memcpy(&image[0x98], &optional, sizeof(optional));
    EFI_IMAGE_SECTION_HEADER section = { };
    memcpy(section.Name, ".rsrc", 5);
    section.VirtualAddress = 0x1000;
    section.SizeOfRawData = 0x400;
    section.PointerToRawData = 0x200;
    memcpy(&image[0x98 + sizeof(optional)], &section, sizeof(section));

    // Resource directory: type 16, name 1, language 409, data entry at 60h
    put(image, 0x20E, 1, 2);
    put(image, 0x210, 16, 4);
    put(image, 0x214, 0x80000020, 4);
    put(image, 0x22E, 1, 2);
    put(image, 0x230, 1, 4);
    put(image, 0x234, 0x80000040, 4);
    put(image, 0x24E, 1, 2);
    put(image, 0x250, 0x409, 4);
    put(image, 0x254, 0x60, 4);

    const std::string stringBlock = peVersionBlock("ProductName", 1, 8, peUtf16String("Board X"), std::string());
    const std::string stringTable = peVersionBlock("040904B0", 1, 0, std::string(), stringBlock);
    const std::string stringFileInfo = peVersionBlock("StringFileInfo", 1, 0, std::string(), stringTable);
    std::string fixed(52, '\0');
    put(fixed, 0, 0xFEEF04BD, 4);
    put(fixed, 4, 0x00010000, 4);
    put(fixed, 8, 0x00010002, 4);
    put(fixed, 12, 0x00030004, 4);
    put(fixed, 16, 0x00050006, 4);
    put(fixed, 20, 0x00070008, 4);
    const std::string version = peVersionBlock("VS_VERSION_INFO", 0, 52, fixed, stringFileInfo);
    put(image, 0x260, 0x1100, 4);
    put(image, 0x264, version.size(), 4);
    image.replace(0x300, version.size(), version);
    return image;
}

// A minimal AMD ROM whose PSP directory has one writable bootloader entry with a $PS1 version header
static UByteArray amdPspImage()
{
    std::string image(0x40000, '\xFF');
    put(image, 0x20000, 0x55AA55AA, 4);
    put(image, 0x20010, 0xFFFC0000 + 0x21000, 4);

    std::string table("$PSP", 4);
    table += std::string(12, '\0'); // checksum, one entry, reserved
    put(table, 8, 1, 4);
    std::string entry(16, '\0');
    entry[0] = 1;          // PSP bootloader
    put(entry, 2, 0x4, 2); // writable
    put(entry, 4, 0x100, 4);
    put(entry, 8, 0xFFFC0000 + 0x22000, 8);
    table += entry;
    put(table, 4, fletcher32(toBytes(table).mid(8)), 4);
    image.replace(0x21000, table.size(), table);

    std::string header(0x100, '\0');
    header.replace(0x10, 4, "$PS1");
    put(header, 0x60, 0x00080174, 4); // version bytes 74 01 08 00
    put(header, 0x6C, 0x100, 4);
    image.replace(0x22000, header.size(), header);
    return toBytes(image);
}

// The chunk index of the CSE file system, used to build a one-page MFS for the state test
static UINT16 testMfsIndex(const UINT16 value, UINT16 crc)
{
    static UINT16 table[256];
    static bool ready = false;
    if (!ready) {
        for (UINT32 i = 0; i < 256; i++) {
            UINT32 v = i << 8;
            for (UINT32 bit = 0; bit < 8; bit++)
                v = ((v << 1) ^ ((v & 0x8000) ? 0x1021 : 0)) & 0xFFFF;
            table[i] = (UINT16)v;
        }
        ready = true;
    }
    const UINT8 bytes[2] = { (UINT8)(value & 0xFF), (UINT8)(value >> 8) };
    for (UINT32 i = 0; i < 2; i++)
        crc = (UINT16)((table[bytes[i] ^ (crc >> 8)] ^ (crc << 8)) & 0x3FFF);
    return crc;
}

// A one-page MFS whose volume has 16 file IDs and the given low-level file present with one chunk
static UByteArray mfsWithFile(const UINT16 file)
{
    UByteArray volume(0x400, '\0');
    putArray(volume, 0, 0x724F6201, 4);
    putArray(volume, 4, 1, 4);
    putArray(volume, 8, 0x400, 4);
    putArray(volume, 0x0C, 16, 2);
    putArray(volume, 0x0E + file * 2, 1, 2);

    UByteArray page(0x2000, '\0');
    putArray(page, 0, 0xAA557887, 4);
    UINT16 previous = 0;
    for (UINT32 i = 0; i < 16; i++) {
        const UINT16 id = (UINT16)(testMfsIndex(previous, 0x3FFF) ^ i);
        putArray(page, 0x12 + i * 2, id, 2);
        for (UINT32 b = 0; b < 0x40; b++)
            page[0x104 + i * 0x42 + b] = volume[i * 0x40 + b];
        previous = (UINT16)i;
    }
    putArray(page, 0x12 + 16 * 2, 0xFFFF, 2);
    return page;
}

// A file with a GUID of 16 copies of one byte, a valid header checksum, no data checksum, and the state of a
// valid file for erase polarity 1
// An ACPI description table with a zero checksum, which the parser accepts as not set
static std::string acpiTable(const std::string & signature, const std::string & body)
{
    std::string table(36, '\0');
    table.replace(0, 4, signature);
    put(table, 4, 36 + body.size(), 4);
    table[8] = 2;
    table.replace(10, 4, "TEST");
    table.replace(16, 8, "TABLE123");
    put(table, 24, 1, 4);
    table.replace(28, 4, "INTL");
    put(table, 32, 0x20240101, 4);
    return table + body;
}

static std::string ffsFile(const UINT8 guidByte, const UINT8 type, const std::string & body)
{
    std::string header(24, '\0');
    for (size_t i = 0; i < 16; i++)
        header[i] = (char)guidByte;
    header[18] = (char)type;
    put(header, 20, 24 + body.size(), 3);
    UINT8 sum = 0;
    for (size_t i = 0; i < header.size(); i++)
        sum = (UINT8)(sum + (UINT8)header[i]);
    header[16] = (char)(0x100 - sum);
    header[17] = (char)0xAA;
    header[23] = (char)0xF8;
    return header + body;
}

// A file with the given GUID bytes, a valid header checksum, no data checksum, and the state of a valid file
// for erase polarity 1
static std::string ffsFileGuid(const std::string & guid, const UINT8 type, const std::string & body)
{
    std::string header(24, '\0');
    for (size_t i = 0; i < 16; i++)
        header[i] = guid[i];
    header[18] = (char)type;
    put(header, 20, 24 + body.size(), 3);
    UINT8 sum = 0;
    for (size_t i = 0; i < header.size(); i++)
        sum = (UINT8)(sum + (UINT8)header[i]);
    header[16] = (char)(0x100 - sum);
    header[17] = (char)0xAA;
    header[23] = (char)0xF8;
    return header + body;
}

// An FFSv2 volume of erase polarity 1 with one block, holding the files at 8-byte steps
static std::string ffsVolume(const std::vector<std::string> & files)
{
    std::string body;
    for (size_t i = 0; i < files.size(); i++)
        body += files[i] + std::string((8 - files[i].size() % 8) % 8, '\xFF');
    const size_t size = (0x48 + body.size() + 0x40 + 0xFF) & ~(size_t)0xFF;

    std::string header(0x48, '\0');
    const UINT8 ffs2Guid[16] = { 0x78, 0xE5, 0x8C, 0x8C, 0x3D, 0x8A, 0x1C, 0x4F,
                                 0x99, 0x35, 0x89, 0x61, 0x85, 0xC3, 0x2D, 0xD3 };
    for (size_t i = 0; i < 16; i++)
        header[0x10 + i] = (char)ffs2Guid[i];
    put(header, 0x20, size, 8);
    header.replace(0x28, 4, "_FVH");
    put(header, 0x2C, 0x0004FEFF, 4);
    put(header, 0x30, 0x48, 2);
    header[0x37] = 2;
    put(header, 0x38, 1, 4);
    put(header, 0x3C, size, 4);
    UINT16 sum = 0;
    for (size_t i = 0; i < header.size(); i += 2)
        sum = (UINT16)(sum + (UINT8)header[i] + ((UINT8)header[i + 1] << 8));
    put(header, 0x32, (UINT16)(0x10000 - sum), 2);
    return header + body + std::string(size - 0x48 - body.size(), '\xFF');
}

// One valid Intel microcode update, with a zeroed data area and the checksum that makes its words sum to zero
static std::string intelMicrocodeUpdate(const size_t totalSize = 0x60)
{
    std::string update(totalSize, '\0');
    put(update, 0, 1, 4);                 // Header type
    put(update, 4, 1, 4);                 // Update revision
    put(update, 8, 0x2024, 2);            // Date year, BCD
    update[10] = 0x01;                    // Date day, BCD
    update[11] = 0x01;                    // Date month, BCD
    put(update, 12, 0x306A0, 4);          // Processor signature
    put(update, 20, 1, 4);                // Loader revision
    put(update, 24, 0x22, 4);             // Platform IDs
    put(update, 28, totalSize - 0x30, 4); // Data size
    put(update, 32, totalSize, 4);        // Total size
    UINT32 sum = 0;
    for (size_t i = 0; i < update.size(); i += 4)
        sum += (UINT32)(UINT8)update[i]
            | ((UINT32)(UINT8)update[i + 1] << 8)
            | ((UINT32)(UINT8)update[i + 2] << 16)
            | ((UINT32)(UINT8)update[i + 3] << 24);
    put(update, 16, (UINT32)(0 - sum), 4);
    return update;
}

// A 16 KB Intel image with a descriptor, a BIOS region, an EC region and a microcode region; the BIOS holds a
// volume, so the image parses as a whole one, and the EC holds plain bytes with no parser to break them up
static std::string intelImageWithEcRegion()
{
    std::string image(0x4000, '\xFF');
    image.replace(0x10, 4, "\x5A\xA5\xF0\x0F", 4); // Descriptor signature
    // FLMAP0: component base 3, region base 0x54, four regions. FLMAP1: master base 4
    put(image, 0x14, 3 | (0x54 << 16) | (3 << 24), 4);
    put(image, 0x18, 4, 4);
    image[0x32] = 2; // A non-zero read clock makes it a version 2 descriptor, which has regions past microcode
    // Region section at 0x540: descriptor 0, BIOS 1, EC 2, microcode 3, one 4 KB block each
    put(image, 0x540, 0, 2);
    put(image, 0x544, 1, 2);
    put(image, 0x546, 1, 2);
    put(image, 0x55C, 3, 2);
    put(image, 0x55E, 3, 2);
    put(image, 0x560, 2, 2);
    put(image, 0x562, 2, 2);
    // The region bodies
    const std::string bios = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x')))));
    image.replace(0x1000, bios.size(), bios);
    image.replace(0x2000, 0x1000, std::string(0x1000, 'E'));
    image.replace(0x3000, 0x1000, intelMicrocodeUpdate() + std::string(0x1000 - 0x60, '\xFF'));
    return image;
}

static int countItems(const TreeModel & model, const UINT8 type, const UModelIndex & index = UModelIndex())
{
    int count = index.isValid() && model.type(index) == type ? 1 : 0;
    for (int i = 0; i < model.rowCount(index); i++)
        count += countItems(model, type, model.index(i, 0, index));
    return count;
}

static bool hasMessage(const FfsParser & parser, const std::string & text)
{
    const std::vector<std::pair<UString, UModelIndex>> messages = parser.getMessages();
    for (size_t i = 0; i < messages.size(); i++)
        if (str(messages[i].first).find(text) != std::string::npos)
            return true;
    return false;
}

static bool hasBuilderMessage(const FfsBuilder & builder, const std::string & text)
{
    const std::vector<std::pair<UString, UModelIndex>> messages = builder.getMessages();
    for (size_t i = 0; i < messages.size(); i++)
        if (str(messages[i].first).find(text) != std::string::npos)
            return true;
    return false;
}

static UModelIndex findItem(const TreeModel & model, const UINT8 type, const UINT8 subtype,
                            const UModelIndex & index);

// An FPT 2.1 store behind a 16-byte FF vector, with one TEST partition at 1000h. The CRC32 covers the
// header and entries, as the CSME 12+ EXTR images lay them out
static std::string fpt21AfterFfVector()
{
    std::string fpt(0x2000, '\xFF');
    put(fpt, 0x10, 0x54504624, 4); // $FPT
    put(fpt, 0x14, 1, 4);
    fpt[0x18] = 0x21; // Header version
    fpt[0x19] = 0x10; // Entry version
    fpt[0x1A] = 0x20; // Header length
    fpt[0x1B] = 0;    // Flags
    put(fpt, 0x24, 0, 4);
    fpt.replace(0x30, 4, "TEST");
    put(fpt, 0x34, 0xFFFFFFFF, 4);
    put(fpt, 0x38, 0x1000, 4);
    put(fpt, 0x3C, 0x100, 4);
    fpt[0x30 + 31] = 0; // EntryValid
    fpt.replace(0x1000, 16, "PARTITION DATA!!");
    const UINT32 crc = (UINT32)crc32(0, reinterpret_cast<const Bytef*>(fpt.data() + 0x10), 0x40);
    put(fpt, 0x24, crc, 4);
    return fpt;
}

TEST_CASE("The brute-force search starts an FPT 2.1 store at its FF vector")
{
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x11, EFI_FV_FILETYPE_FREEFORM, ffsSection(0x30, fpt21AfterFfVector())))));

    TreeModel model;
    FfsParser parser(&model);
    parser.setBruteForce(true);
    REQUIRE(parser.parse(image) == U_SUCCESS);

    const UModelIndex section = findItem(model, Types::Section, 0x30, UModelIndex());
    const UModelIndex store = findItem(model, Types::FptStore, 0xFF, UModelIndex());
    const UModelIndex partition = findItem(model, Types::FptPartition, 0xFF, UModelIndex());
    REQUIRE(section.isValid());
    REQUIRE(store.isValid());
    REQUIRE(partition.isValid());
    const UINT32 bodyBase = model.base(section) + model.headerSize(section);
    CHECK(model.base(store) == bodyBase);
    CHECK(model.base(partition) == bodyBase + 0x1000);
    CHECK(std::string(model.body(partition).constData(), 16) == "PARTITION DATA!!");
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("The brute-force search finds a volume inside an unknown section, and only with the mode on")
{
    // Section type 30h is unknown, so the section is a leaf the normal parse leaves alone
    const std::string inner = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(64, 'x')))));
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x11, EFI_FV_FILETYPE_FREEFORM, ffsSection(0x30, std::string(16, 'j') + inner)))));

    TreeModel normalModel;
    FfsParser normal(&normalModel);
    REQUIRE(normal.parse(image) == U_SUCCESS);
    CHECK(countItems(normalModel, Types::Volume) == 1);
    CHECK_FALSE(hasMessage(normal, "brute-force search found"));

    TreeModel bfModel;
    FfsParser bf(&bfModel);
    bf.setBruteForce(true);
    REQUIRE(bf.parse(image) == U_SUCCESS);
    CHECK(countItems(bfModel, Types::Volume) == 2);
    CHECK(countItems(bfModel, Types::File) == 2);
    CHECK(hasMessage(bf, "brute-force search found"));
    CHECK(ParserInvariants(&bfModel).verify(image).empty());

    // The volume found was parsed over once, in hundredths of the leaf's size, and no detector ran out
    CHECK(normal.getBruteForceWork().empty());
    const std::vector<std::pair<UString, UINT32>> work = bf.getBruteForceWork();
    REQUIRE(work.size() == 10);
    CHECK(str(work[0].first) == "volumes and stores");
    CHECK(work[0].second == 100 * inner.size() / (16 + inner.size()));
    for (size_t i = 0; i < work.size(); i++)
        CHECK(work[i].second < 6400);
}

// The brute-force search only adds items below leaves, so the items of the normal parse keep their rows
static bool sameFixedFlags(const TreeModel & normalModel, const UModelIndex & normalIndex,
                           const TreeModel & bfModel, const UModelIndex & bfIndex)
{
    if (normalIndex.isValid() && normalModel.fixed(normalIndex) != bfModel.fixed(bfIndex))
        return false;
    for (int i = 0; i < normalModel.rowCount(normalIndex); i++)
        if (!sameFixedFlags(normalModel, normalModel.index(i, 0, normalIndex), bfModel,
                            bfModel.index(i, 0, bfIndex)))
            return false;
    return true;
}

TEST_CASE("The brute-force search leaves the fixed flags of the normal items alone")
{
    // The padding before the find is fixed, which would fix the section and everything above it
    const std::string inner = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(64, 'x')))));
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x11, EFI_FV_FILETYPE_FREEFORM, ffsSection(0x30, std::string(16, 'j') + inner)))));

    TreeModel normalModel;
    FfsParser normal(&normalModel);
    REQUIRE(normal.parse(image) == U_SUCCESS);
    TreeModel bfModel;
    FfsParser bf(&bfModel);
    bf.setBruteForce(true);
    REQUIRE(bf.parse(image) == U_SUCCESS);
    REQUIRE(countItems(bfModel, Types::Volume) == 2);
    CHECK(sameFixedFlags(normalModel, UModelIndex(), bfModel, UModelIndex()));
}

TEST_CASE("The brute-force search skips a volume header whose checksum is wrong")
{
    // Drivers carry volume header templates they fill in at run time, with a checksum that doesn't match
    std::string inner = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(64, 'x')))));
    inner[0x32] = (char)(inner[0x32] ^ 0x01);
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x11, EFI_FV_FILETYPE_FREEFORM, ffsSection(0x30, std::string(16, 'j') + inner)))));

    TreeModel bfModel;
    FfsParser bf(&bfModel);
    bf.setBruteForce(true);
    REQUIRE(bf.parse(image) == U_SUCCESS);
    CHECK(countItems(bfModel, Types::Volume) == 1);
    // The file in the skipped volume is found on its own, as files outside volumes are
    CHECK(countItems(bfModel, Types::File) == 2);
}

struct ProgressCall {
    UINT8 phase;
    UINT64 done;
    UINT64 total;
};

struct ProgressLog {
    std::vector<ProgressCall> calls;
    bool stopInBruteForce;
};

static bool recordProgress(void* context, const UINT8 phase, const UINT64 done, const UINT64 total)
{
    ProgressLog* log = static_cast<ProgressLog*>(context);
    const ProgressCall call = { phase, done, total };
    log->calls.push_back(call);
    return !(log->stopInBruteForce && phase == FfsParser::ParsePhaseBruteForce);
}

static int countPhase(const ProgressLog & log, const UINT8 phase)
{
    int count = 0;
    for (size_t i = 0; i < log.calls.size(); i++)
        count += log.calls[i].phase == phase ? 1 : 0;
    return count;
}

TEST_CASE("Progress phases come in order and done never exceeds total")
{
    const std::string inner = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(64, 'x')))));
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x11, EFI_FV_FILETYPE_FREEFORM, ffsSection(0x30, std::string(16, 'j') + inner)))));

    TreeModel model;
    FfsParser parser(&model);
    parser.setBruteForce(true);
    ProgressLog log = { std::vector<ProgressCall>(), false };
    parser.setProgressCallback(recordProgress, &log);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    REQUIRE_FALSE(log.calls.empty());
    CHECK(log.calls.front().phase == FfsParser::ParsePhaseFirstPass);
    CHECK(log.calls.back().phase == FfsParser::ParsePhaseTreeCheck);
    CHECK(countPhase(log, FfsParser::ParsePhaseBruteForce) > 0);
    for (size_t i = 0; i < log.calls.size(); i++) {
        CHECK(log.calls[i].done <= log.calls[i].total);
        if (i > 0)
            CHECK(log.calls[i - 1].phase <= log.calls[i].phase);
    }
}

TEST_CASE("Stopping in the brute-force phase keeps a valid tree")
{
    const std::string inner = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(64, 'x')))));
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x11, EFI_FV_FILETYPE_FREEFORM, ffsSection(0x30, std::string(16, 'j') + inner)))));

    TreeModel model;
    FfsParser parser(&model);
    parser.setBruteForce(true);
    ProgressLog log = { std::vector<ProgressCall>(), true };
    parser.setProgressCallback(recordProgress, &log);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    // The search stops at its first report, and the tree check still runs
    CHECK(countPhase(log, FfsParser::ParsePhaseBruteForce) == 1);
    CHECK(countPhase(log, FfsParser::ParsePhaseTreeCheck) > 0);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("Stopping in the middle of a leaf keeps the finds before it and a valid tree")
{
    const std::string inner = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(64, 'x')))));
    // A leaf reports progress every 10000h bytes searched, so the first report, which stops the search, comes
    // after the first volume and before the second, which a search that went on would find too
    const std::string data = std::string(16, 'j') + inner + std::string(0x10000, 'j') + inner;
    const UByteArray image = toBytes(
        ffsVolume(std::vector<std::string>(1, ffsFile(0x11, EFI_FV_FILETYPE_FREEFORM, ffsSection(0x30, data)))));

    TreeModel model;
    FfsParser parser(&model);
    parser.setBruteForce(true);
    ProgressLog log = { std::vector<ProgressCall>(), true };
    parser.setProgressCallback(recordProgress, &log);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    CHECK(countItems(model, Types::Volume) == 2);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("A parse without a callback is the same as one with it")
{
    const std::string inner = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(64, 'x')))));
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x11, EFI_FV_FILETYPE_FREEFORM, ffsSection(0x30, std::string(16, 'j') + inner)))));

    TreeModel plainModel;
    FfsParser plain(&plainModel);
    plain.setBruteForce(true);
    REQUIRE(plain.parse(image) == U_SUCCESS);
    TreeModel reportedModel;
    FfsParser reported(&reportedModel);
    reported.setBruteForce(true);
    ProgressLog log = { std::vector<ProgressCall>(), false };
    reported.setProgressCallback(recordProgress, &log);
    REQUIRE(reported.parse(image) == U_SUCCESS);
    CHECK(countItems(plainModel, Types::Volume) == countItems(reportedModel, Types::Volume));
    CHECK(countItems(plainModel, Types::File) == countItems(reportedModel, Types::File));
}

TEST_CASE("The brute-force search lists each find once, and only the item a search found")
{
    const std::string inner = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(64, 'x')))));
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x11, EFI_FV_FILETYPE_FREEFORM, ffsSection(0x30, std::string(16, 'j') + inner)))));

    TreeModel normalModel;
    FfsParser normal(&normalModel);
    REQUIRE(normal.parse(image) == U_SUCCESS);
    CHECK(normal.getBruteForceFinds().empty());

    // The volume is listed, and the file in it is not, as it opens from the volume
    TreeModel bfModel;
    FfsParser bf(&bfModel);
    bf.setBruteForce(true);
    REQUIRE(bf.parse(image) == U_SUCCESS);
    const std::vector<UModelIndex> finds = bf.getBruteForceFinds();
    REQUIRE(finds.size() == 1);
    CHECK(bfModel.type(finds[0]) == Types::Volume);
}

static bool reportHas(const std::vector<UString> & report, const std::string & text)
{
    for (size_t i = 0; i < report.size(); i++)
        if (str(report[i]).find(text) != std::string::npos)
            return true;
    return false;
}

TEST_CASE("The report lists brute-force finds after the tree, with the item each was found in")
{
    const std::string inner = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(64, 'x')))));
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x11, EFI_FV_FILETYPE_FREEFORM, ffsSection(0x30, std::string(16, 'j') + inner)))));

    TreeModel model;
    FfsParser parser(&model);
    parser.setBruteForce(true);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    FfsReport report(&model);
    CHECK_FALSE(reportHas(report.generate(), "Items found by brute-force search"));
    const std::vector<UString> lines = report.generate(parser.getBruteForceFinds());
    CHECK(reportHas(lines, "Items found by brute-force search"));
    // The found volume sits in the unknown section of the outer file
    const std::vector<UModelIndex> finds = parser.getBruteForceFinds();
    REQUIRE(finds.size() == 1);
    CHECK(reportHas(lines, " | found in " + str(model.name(finds[0].parent()))));
}

// A brute-force search on an unknown section that holds two files after three bytes, the second one at the given
// offset past the end of the first
static void bruteForceTwoFiles(const size_t gap, FfsParser & parser, UByteArray & image)
{
    const std::string first =
        ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(36, 'x')));
    const std::string second =
        ffsFile(0x33, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(36, 'y')));
    const std::string body = std::string(3, 'j') + first + std::string(gap, 'k') + second + std::string(5, 'z');
    image = toBytes(
        ffsVolume(std::vector<std::string>(1, ffsFile(0x11, EFI_FV_FILETYPE_FREEFORM, ffsSection(0x30, body)))));
    parser.setBruteForce(true);
    REQUIRE(parser.parse(image) == U_SUCCESS);
}

TEST_CASE("The brute-force search counts the steps between files from the first file of a run")
{
    // The first file is 40h bytes long, at an offset that is not a multiple of 4. The next one right after it is
    // on its run's 8-byte step, and the one a byte further is only on a step counted from the start of the data
    for (size_t gap = 0; gap < 2; gap++) {
        TreeModel model;
        FfsParser parser(&model);
        UByteArray image;
        bruteForceTwoFiles(gap, parser, image);
        CHECK(ParserInvariants(&model).verify(image).empty());
        CHECK(countItems(model, Types::File) == 3);
        CHECK(parser.getBruteForceFinds().size() == 2);
    }
}

static std::string iflashImage(const std::string & tag, const std::string & data, const size_t padding)
{
    std::string header(INSYDE_IFLASH_HEADER_SIZE, '\0');
    for (size_t i = 0; i < 8; i++)
        header[i] = "$_IFLASH"[i];
    for (size_t i = 0; i < tag.size() && i < 8; i++)
        header[8 + i] = tag[i];
    put(header, 0x10, data.size() + padding, 4);
    put(header, 0x14, data.size(), 4);
    return header + data + std::string(padding, '\0');
}

static std::string biosGuardBlockData(const UINT32 scriptSize, const std::string & data, const bool signedBlock,
                                      const UINT32 modulusSize)
{
    std::string header(INTEL_BIOS_GUARD_HEADER_SIZE, '\0');
    put(header, 0x00, 1, 2);
    put(header, 0x02, 2, 2);
    header.replace(0x04, 4, "TEST");
    put(header, 0x14, signedBlock ? 1 : 0, 4);
    put(header, 0x18, 1, 2);
    put(header, 0x1A, 0, 2);
    put(header, 0x1C, scriptSize, 4);
    put(header, 0x20, data.size(), 4);
    std::string script(scriptSize, '\0');
    script[0] = 1;
    script[scriptSize - 8] = (char)0xFF;
    std::string signature;
    if (signedBlock) {
        std::string signatureHeader(INTEL_BIOS_GUARD_SIGNATURE_HEADER_SIZE, '\0');
        put(signatureHeader, 0, modulusSize == 384 ? 3 : 1, 4);
        put(signatureHeader, 4, modulusSize == 384 ? 6 : 1, 4);
        signature = signatureHeader + std::string(modulusSize + 4 + modulusSize, 'S');
    }
    return header + script + data + signature;
}

static std::string biosGuardBlock(const UINT32 scriptSize, const UINT32 dataSize, const bool signedBlock,
                                  const UINT32 modulusSize)
{
    return biosGuardBlockData(scriptSize, std::string(dataSize, 'D'), signedBlock, modulusSize);
}

static std::string pfatFile(const std::string & entries, const std::vector<std::string> & blocks)
{
    const std::string text = std::string("AMI_BIOS_GUARD_FLASH_CONFIGURATIONS\n") + entries;
    std::string header(sizeof(AMI_PFAT_HEADER), '\0');
    put(header, 0, sizeof(AMI_PFAT_HEADER) + text.size(), 4);
    header.replace(8, 8, "_AMIPFAT");
    header += text;
    std::string file = header;
    for (size_t i = 0; i < blocks.size(); i++)
        file += blocks[i];
    return file;
}

static UINT16 sum16(const std::string & bytes)
{
    UINT32 sum = 0;
    for (size_t i = 0; i + 1 < bytes.size(); i += 2)
        sum += (UINT8)bytes[i] | ((UINT8)bytes[i + 1] << 8);
    if (bytes.size() & 1)
        sum += (UINT8)bytes[bytes.size() - 1];
    return (UINT16)sum;
}

static std::string ucpModule(const std::string & tag, const UINT32 compressedSize, const UINT32 originalSize,
                             const std::string & payload)
{
    std::string module(UCP_MODULE_FILE_HEADER_SIZE + payload.size(), '\0');
    module.replace(0, 4, tag);
    put(module, 4, module.size(), 4);
    put(module, 0x10, compressedSize, 4);
    put(module, 0x14, originalSize, 4);
    module.replace(UCP_MODULE_FILE_HEADER_SIZE, payload.size(), payload);
    put(module, 8, (UINT16)(0 - sum16(module)), 2);
    return module;
}

static std::string ucpFile(const std::vector<std::string> & modules)
{
    std::string body;
    for (size_t i = 0; i < modules.size(); i++)
        body += modules[i];
    std::string file(UCP_MODULE_HEADER_SIZE, '\0');
    file.replace(0, 4, "@UAF");
    put(file, 4, UCP_MODULE_HEADER_SIZE + body.size(), 4);
    file += body;
    put(file, 8, (UINT16)(0 - sum16(file)), 2);
    return file;
}

static int countSubtype(const TreeModel & model, const UINT8 type, const UINT8 subtype,
                        const UModelIndex & index = UModelIndex())
{
    int count = index.isValid() && model.type(index) == type && model.subtype(index) == subtype ? 1 : 0;
    for (int i = 0; i < model.rowCount(index); i++)
        count += countSubtype(model, type, subtype, model.index(i, 0, index));
    return count;
}

TEST_CASE("An Insyde iFlash update is a capsule, and the BIOS image in it is parsed")
{
    const std::string bios = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x')))));
    const UByteArray image = toBytes(iflashImage("BIOSIMG", bios, 0x10));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    REQUIRE(model.rowCount() == 1);
    const UModelIndex root = model.index(0, 0);
    CHECK(model.type(root) == Types::Capsule);
    CHECK(model.subtype(root) == Subtypes::InsydeIflashCapsule);
    CHECK(model.text(root) == "BIOSIMG");
    CHECK(countSubtype(model, Types::Image, Subtypes::UefiImage) == 1);
    CHECK(countItems(model, Types::Volume) == 1);
    CHECK(countItems(model, Types::File) == 1);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("An Insyde iFlash file with several images keeps each one under the update item")
{
    const std::string bios = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x')))));
    const UByteArray image = toBytes(iflashImage("BIOSIMG", bios, 0)
                                     + iflashImage("ME_IMG", std::string(64, 'm'), 8)
                                     + std::string(16, '\xFF'));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    REQUIRE(model.rowCount() == 1);
    const UModelIndex root = model.index(0, 0);
    CHECK(model.type(root) == Types::Capsule);
    CHECK(model.subtype(root) == Subtypes::InsydeIflashCapsule);
    CHECK(model.headerSize(root) == 0);
    CHECK(model.rowCount(root) == 3);
    CHECK(countSubtype(model, Types::Capsule, Subtypes::InsydeIflashCapsule) == 3); // the update and two images
    CHECK(model.text(model.index(0, 0, root)) == "BIOSIMG");
    CHECK(model.text(model.index(1, 0, root)) == "ME_IMG");
    CHECK(model.type(model.index(2, 0, root)) == Types::Padding);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("An iFlash driver image that carries an update has its images parsed")
{
    const std::string bios = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x')))));
    const std::string update = iflashImage("_BIOSIMG", bios, 0);
    const UByteArray image = toBytes(iflashImage("_DRV_IMG", std::string(32, 'd') + update, 0));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    CHECK(countItems(model, Types::Volume) == 1);
    CHECK(countItems(model, Types::File) == 1);
    // The outer tag loses its padding, and the image inside the driver reaches the tree as a BIOSIMG
    bool foundNested = false;
    for (int i = 0; i < model.rowCount(); i++) {
        const UModelIndex root = model.index(i, 0);
        if (model.text(root) == "DRV_IMG")
            foundNested = model.rowCount(root) == 2;
    }
    CHECK(foundNested);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

static UModelIndex findItem(const TreeModel & model, const UINT8 type, const UINT8 subtype,
                            const UModelIndex & index = UModelIndex())
{
    if (index.isValid() && model.type(index) == type && (subtype == 0xFF || model.subtype(index) == subtype))
        return index;
    for (int i = 0; i < model.rowCount(index); i++) {
        const UModelIndex found = findItem(model, type, subtype, model.index(i, 0, index));
        if (found.isValid())
            return found;
    }
    return UModelIndex();
}

static UModelIndex findFileGuid(const TreeModel & model, const std::string & guid,
                                const UModelIndex & index = UModelIndex())
{
    if (index.isValid()
        && model.type(index) == Types::File
        && model.header(index).size() >= 16
        && model.header(index).left(16) == UByteArray(guid.data(), 16))
        return index;
    for (int i = 0; i < model.rowCount(index); i++) {
        const UModelIndex found = findFileGuid(model, guid, model.index(i, 0, index));
        if (found.isValid())
            return found;
    }
    return UModelIndex();
}

// A FIT header and one microcode row, with a valid whole-table checksum
static std::string fitTableWithMicrocode(const UINT64 address)
{
    std::string fit(0x20, '\0');
    fit.replace(0, 8, "_FIT_   ");
    put(fit, 8, 2, 4);       // Number of entries, header included
    put(fit, 12, 0x0100, 2); // FIT version
    fit[14] = (char)0x80;    // Header type and ChecksumValid
    put(fit, 0x10, address, 8);
    put(fit, 0x18, 0, 4); // Microcode size is not used
    put(fit, 0x1C, 0x0100, 2);
    fit[0x1E] = 0x01; // Microcode
    fit[0x1F] = 0;
    fit[15] = 0;
    fit[15] = (char)calculateChecksum8(reinterpret_cast<const UINT8*>(fit.data()), (UINT32)fit.size());
    return fit;
}

// One 4 KB GbE bank with an NVM area at its start, a valid checksum and the given last MAC byte
static std::string gbeBank(const UINT8 macLast)
{
    std::string bank(0x800, '\0');
    const UINT8 mac[6] = { 0x00, 0x11, 0x22, 0x33, 0x44, macLast };
    bank.replace(0, sizeof(mac), std::string(mac, mac + sizeof(mac)));
    bank[0x0A] = 0x21; // Version 1.2
    bank[0x0B] = 0x01;
    put(bank, 0x1A, 0x15B8, 2); // Device ID of an I219-V
    UINT16 sum = 0;
    for (size_t i = 0; i < 0x7E; i += 2)
        sum = (UINT16)(sum + ((UINT8)bank[i] | ((UINT8)bank[i + 1] << 8)));
    put(bank, 0x7E, (UINT16)(0xBABA - sum), 2);
    return bank;
}

// A 12 KB Intel image with a descriptor, a GbE region with two banks and a BIOS region with a volume
static std::string intelImageWithGbeRegion()
{
    std::string image(0x3000, '\xFF');
    image.replace(0x10, 4, "\x5A\xA5\xF0\x0F", 4); // Descriptor signature
    // FLMAP0: component base 3, region base 0x54, two regions. FLMAP1: master base 4
    put(image, 0x14, 3 | (0x54 << 16) | (2 << 24), 4);
    put(image, 0x18, 4, 4);
    // Region section at 0x540: descriptor 0, BIOS 2, GbE 1, one 4 KB block each
    put(image, 0x540, 0, 2);
    put(image, 0x544, 2, 2);
    put(image, 0x546, 2, 2);
    put(image, 0x54C, 1, 2);
    put(image, 0x54E, 1, 2);
    std::string invalidBank = gbeBank(0x66);
    put(invalidBank, 0x7E, 0, 2); // The unchanged checksum word no longer balances the other one
    image.replace(0x1000, 0x1000, gbeBank(0x55) + invalidBank);
    const std::string bios = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x')))));
    image.replace(0x2000, bios.size(), bios);
    return image;
}

TEST_CASE("A GbE region reports its NVM banks and controller")
{
    const UByteArray image = toBytes(intelImageWithGbeRegion());

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex gbe = findItem(model, Types::Region, Subtypes::GbeRegion);
    REQUIRE(gbe.isValid());
    const std::string info = str(model.info(gbe));
    CHECK(info.find("Device ID: 15B8h (I219-V)") != std::string::npos);
    CHECK(info.find("Bank 0: checksum word") != std::string::npos);
    CHECK(info.find("Bank 1: checksum word") != std::string::npos);
    CHECK(info.find("invalid, should be BABAh") != std::string::npos);
    CHECK(hasMessage(parser, "NVM bank 1 checksum is invalid"));
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("A buffer can be parsed as a structure the automatic detection misses")
{
    const std::string gbe = gbeBank(0x55) + gbeBank(0x55);
    const UByteArray bytes = toBytes(gbe);

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parseAs(bytes, FfsParser::ForcedParseGbeRegion) == U_SUCCESS);
    REQUIRE(model.rowCount() == 1);
    const UModelIndex root = model.index(0, 0);
    CHECK(model.type(root) == Types::Region);
    CHECK(model.subtype(root) == Subtypes::GbeRegion);
    CHECK(model.offset(root) == 0);
    CHECK(model.fullSize(root) == (UINT32)gbe.size());
    CHECK(ParserInvariants(&model).verify(bytes).empty());
}

TEST_CASE("A region without a parser of its own can be replaced")
{
    const UByteArray image = toBytes(intelImageWithEcRegion());

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    CHECK(countItems(model, Types::IntelMicrocode) == 1);
    const UModelIndex ec = findItem(model, Types::Region, Subtypes::EcRegion);
    REQUIRE(ec.isValid());

    FfsOperations operations(&model);
    UByteArray replacement(0x1000, 'Z');
    REQUIRE(operations.replace(ec, replacement, REPLACE_MODE_AS_IS) == U_SUCCESS);
    REQUIRE(operations.getLastReplacement().isValid());
    CHECK(model.subtype(operations.getLastReplacement()) == Subtypes::EcRegion);

    FfsBuilder builder(&model);
    UByteArray built;
    REQUIRE(builder.build(model.index(0, 0), built) == U_SUCCESS);
    CHECK(built.size() == image.size());
    CHECK(built.indexOf(replacement) >= 0);

    TreeModel builtModel;
    FfsParser builtParser(&builtModel);
    REQUIRE(builtParser.parse(built) == U_SUCCESS);
    CHECK(ParserInvariants(&builtModel).verify(built).empty());
}

TEST_CASE("A volume inside an AMI ROM hole file is parsed")
{
    const std::string inner = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x33, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'y')))));
    const UINT8 holeGuid[16] = { 0xFC, 0x01, 0xCA, 0x05, 0xC1, 0x0F, 0xDC, 0x11,
                                 0x90, 0x11, 0x00, 0x17, 0x31, 0x53, 0xEB, 0xA8 };
    const std::string hole(holeGuid, holeGuid + sizeof(holeGuid));
    const UByteArray image =
        toBytes(ffsVolume(std::vector<std::string>(1, ffsFileGuid(hole, EFI_FV_FILETYPE_RAW, inner))));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex romHole = findItem(model, Types::File, EFI_FV_FILETYPE_RAW);
    REQUIRE(romHole.isValid());
    CHECK(model.text(romHole) == "AMI ROM hole");
    CHECK(model.rowCount(romHole) == 1);
    CHECK(model.type(model.index(0, 0, romHole)) == Types::Volume);
    CHECK(countItems(model, Types::Volume) == 2);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("An AMI BIOS Guard PFAT update holds its blocks, script, data and signature")
{
    const UByteArray image = toBytes(pfatFile(
        "0 0 2;BIOS\n",
        std::vector<std::string>(1, biosGuardBlock(16, 32, true, 256) + biosGuardBlock(8, 16, false, 0))));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    REQUIRE(model.rowCount() == 1);
    const UModelIndex root = model.index(0, 0);
    CHECK(model.type(root) == Types::Capsule);
    CHECK(model.subtype(root) == Subtypes::AmiPfatCapsule);
    CHECK(countSubtype(model, Types::PfatBlock, Subtypes::PfatUpdateBlock) == 2);
    CHECK(countSubtype(model, Types::PfatBlock, Subtypes::PfatScript) == 2);
    CHECK(countSubtype(model, Types::PfatBlock, Subtypes::PfatData) == 2);
    CHECK(countSubtype(model, Types::PfatBlock, Subtypes::PfatSignature) == 1);
    // The first block is the first of the two blocks of the BIOS file
    const UModelIndex firstBlock = model.index(0, 0, root);
    CHECK(model.text(firstBlock) == "BIOS");
    CHECK(model.rowCount(firstBlock) == 3);
    const UModelIndex signature = findItem(model, Types::PfatBlock, Subtypes::PfatSignature);
    REQUIRE(signature.isValid());
    CHECK(str(model.info(signature)).find("2048") != std::string::npos);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("A PFAT update assembles its primary files into the full SPI image")
{
    std::string descriptor(0x80000, '\0');
    descriptor.replace(0x10, 4, "\x5A\xA5\xF0\x0F", 4);
    const std::string bios(0x80000, 'B');
    const std::string backup(0x80000, 'X');
    const std::string expected = descriptor + bios;
    const UByteArray image =
        toBytes(pfatFile("0 0 1;DESC\n0 0 1;BIOS\n8 0 1;BACKUP\n",
                         std::vector<std::string>({ biosGuardBlockData(8, descriptor, false, 0),
                                                    biosGuardBlockData(8, bios, false, 0),
                                                    biosGuardBlockData(8, backup, false, 0) })));

    TreeModel model;
    FfsParser parser(&model);
    parser.setVirtualViews(true);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex full = findItem(model, Types::Image, Subtypes::VirtualImage);
    REQUIRE(full.isValid());
    CHECK(model.name(full) == "Full SPI image");
    CHECK(model.compressed(full));
    CHECK(model.hasEmptyBody(full));
    CHECK(model.uncompressedData(full) == UByteArray(expected.data(), (int)expected.size()));
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("A PFAT update with another PFAT after its blocks nests it under the outer one")
{
    const std::string inner = pfatFile("0 0 1;ME\n", std::vector<std::string>(1, biosGuardBlock(8, 16, false, 0)));
    const UByteArray image =
        toBytes(pfatFile("0 0 1;BIOS\n", std::vector<std::string>(1, biosGuardBlock(8, 16, false, 0) + inner)));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    CHECK(countSubtype(model, Types::Capsule, Subtypes::AmiPfatCapsule) == 2);
    CHECK(countSubtype(model, Types::PfatBlock, Subtypes::PfatUpdateBlock) == 2);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("A file that only holds the PFAT tag is not taken for an update")
{
    std::string file = std::string(8, 'j') + "_AMIPFAT" + std::string(64, 'j');
    const UByteArray image = toBytes(file);

    TreeModel model;
    FfsParser parser(&model);
    (void)parser.parse(image);
    CHECK(countItems(model, Types::Capsule) == 0);
}

TEST_CASE("Building an image with no changes returns its bytes")
{
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x'))))));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);

    FfsBuilder builder(&model);
    UByteArray built;
    REQUIRE(builder.build(model.index(0, 0), built) == U_SUCCESS);
    CHECK(built == image);
}

TEST_CASE("Replacing a section body changes it, and the built image parses again")
{
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(64, 'x'))))));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex section = findItem(model, Types::Section, EFI_SECTION_RAW);
    REQUIRE(section.isValid());

    FfsOperations operations(&model);
    UByteArray replacement(64, 'y');
    REQUIRE(operations.replace(section, replacement, REPLACE_MODE_BODY) == U_SUCCESS);
    CHECK(operations.getLastReplacement().isValid());

    FfsBuilder builder(&model);
    UByteArray built;
    REQUIRE(builder.build(model.index(0, 0), built) == U_SUCCESS);
    CHECK(built.size() == image.size());
    CHECK(built != image);

    TreeModel builtModel;
    FfsParser builtParser(&builtModel);
    REQUIRE(builtParser.parse(built) == U_SUCCESS);
    CHECK(countItems(builtModel, Types::File) == 1);
    CHECK(ParserInvariants(&builtModel).verify(built).empty());
    CHECK(!hasMessage(builtParser, "checksum"));
    // The replacement bytes are in the built image
    CHECK(built.indexOf(UByteArray(64, 'y')) >= 0);
}

TEST_CASE("Removing a file keeps the volume and image sizes, and the freed bytes are empty")
{
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        { ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x'))),
          ffsFile(0x33, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'y'))) })));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    CHECK(countItems(model, Types::File) == 2);
    const UModelIndex firstFile = findItem(model, Types::File, 0xFF);
    REQUIRE(firstFile.isValid());

    FfsOperations operations(&model);
    REQUIRE(operations.remove(firstFile) == U_SUCCESS);

    FfsBuilder builder(&model);
    UByteArray built;
    REQUIRE(builder.build(model.index(0, 0), built) == U_SUCCESS);
    CHECK(built.size() == image.size());
    CHECK(model.action(firstFile) == Actions::Remove);
    CHECK(model.action(firstFile.parent()) == Actions::Rebuild);
    CHECK(model.action(firstFile.parent().parent()) == Actions::Rebuild);
    CHECK(built != image);
    CHECK(built.indexOf(UByteArray(32, 'x')) < 0);
    CHECK(built.indexOf(UByteArray(32, 'y')) >= 0);

    TreeModel builtModel;
    FfsParser builtParser(&builtModel);
    REQUIRE(builtParser.parse(built) == U_SUCCESS);
    CHECK(countItems(builtModel, Types::File) == 1);
    CHECK(ParserInvariants(&builtModel).verify(built).empty());
}

TEST_CASE("Replacing a whole file keeps its place and the built image parses again")
{
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x'))))));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex file = findItem(model, Types::File, 0xFF);
    REQUIRE(file.isValid());

    const std::string replacementFile =
        ffsFile(0x55, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'q')));
    UByteArray replacement = toBytes(replacementFile);
    FfsOperations operations(&model);
    REQUIRE(operations.replace(file, replacement, REPLACE_MODE_AS_IS) == U_SUCCESS);

    FfsBuilder builder(&model);
    UByteArray built;
    REQUIRE(builder.build(model.index(0, 0), built) == U_SUCCESS);
    CHECK(built.size() == image.size());

    TreeModel builtModel;
    FfsParser builtParser(&builtModel);
    REQUIRE(builtParser.parse(built) == U_SUCCESS);
    CHECK(countItems(builtModel, Types::File) == 1);
    const UModelIndex builtSection = findItem(builtModel, Types::Section, EFI_SECTION_RAW);
    REQUIRE(builtSection.isValid());
    CHECK(builtModel.body(builtSection) == UByteArray(32, 'q'));
}

TEST_CASE("A larger replacement file fits into the free space of its volume")
{
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x'))))));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex file = findItem(model, Types::File, 0xFF);
    REQUIRE(file.isValid());

    const std::string replacementFile =
        ffsFile(0x55, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(128, 'q')));
    UByteArray replacement = toBytes(replacementFile);
    FfsOperations operations(&model);
    REQUIRE(operations.replace(file, replacement, REPLACE_MODE_AS_IS) == U_SUCCESS);

    FfsBuilder builder(&model);
    UByteArray built;
    REQUIRE(builder.build(model.index(0, 0), built) == U_SUCCESS);
    CHECK(built.size() == image.size());

    TreeModel builtModel;
    FfsParser builtParser(&builtModel);
    REQUIRE(builtParser.parse(built) == U_SUCCESS);
    CHECK(countItems(builtModel, Types::File) == 1);
    const UModelIndex builtSection = findItem(builtModel, Types::Section, EFI_SECTION_RAW);
    REQUIRE(builtSection.isValid());
    CHECK(builtModel.body(builtSection) == UByteArray(128, 'q'));
}

static std::string tianoCompressData(const std::string & input)
{
    UINT32 size = 0;
    if (TianoCompress(input.data(), (UINT32)input.size(), NULL, &size) != U_BUFFER_TOO_SMALL)
        return std::string();
    std::string output(size, '\0');
    if (TianoCompress(input.data(), (UINT32)input.size(), &output[0], &size) != U_SUCCESS)
        return std::string();
    output.resize(size);
    return output;
}

static std::string tianoSection(const std::string & data)
{
    const std::string compressed = tianoCompressData(data);
    std::string header(9, '\0');
    put(header, 0, 4 + 5 + compressed.size(), 3);
    header[3] = EFI_SECTION_COMPRESSION;
    put(header, 4, data.size(), 4);
    header[8] = EFI_STANDARD_COMPRESSION;
    return header + compressed;
}

TEST_CASE("An AMI UCP update holds its modules, and the BIOS module is parsed")
{
    const std::string bios = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x')))));
    const UByteArray image = toBytes(ucpFile(std::vector<std::string>(
        { ucpModule("@UII", 8, 8, "UCP test"), ucpModule("@NAL", 16, 16, "@/BIOS:BIOS.bin\n"),
          ucpModule("@ROM", (UINT32)bios.size(), (UINT32)bios.size(), bios) })));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    REQUIRE(model.rowCount() == 1);
    const UModelIndex root = model.index(0, 0);
    CHECK(model.type(root) == Types::Capsule);
    CHECK(model.subtype(root) == Subtypes::AmiUcpCapsule);
    CHECK(model.rowCount(root) == 3);
    CHECK(countSubtype(model, Types::UcpModule, Subtypes::UcpInfoModule) == 1);
    CHECK(countSubtype(model, Types::UcpModule, Subtypes::UcpNameListModule) == 1);
    CHECK(countSubtype(model, Types::UcpModule, Subtypes::UcpBiosModule) == 1);
    CHECK(countItems(model, Types::Volume) == 1);
    CHECK(countItems(model, Types::File) == 1);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("A compressed AMI UCP module is decompressed and its volume parsed")
{
    const std::string bios = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x')))));
    const std::string compressed = tianoCompressData(bios);
    REQUIRE(compressed.size() > 8);
    UINT32 compressedSize = 0, originalSize = 0;
    for (int i = 0; i < 4; i++)
        compressedSize |= (UINT8)compressed[i] << (8 * i);
    for (int i = 0; i < 4; i++)
        originalSize |= (UINT8)compressed[4 + i] << (8 * i);
    REQUIRE(compressedSize != originalSize);

    const UByteArray image = toBytes(ucpFile(
        std::vector<std::string>({ ucpModule("@UII", 8, 8, "UCP test"),
                                   ucpModule("@ROM", compressedSize, originalSize, compressed.substr(8)) })));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex root = model.index(0, 0);
    REQUIRE(model.subtype(root) == Subtypes::AmiUcpCapsule);
    const UModelIndex biosModule = findItem(model, Types::UcpModule, Subtypes::UcpBiosModule);
    REQUIRE(biosModule.isValid());
    CHECK(model.compressed(biosModule));
    CHECK_FALSE(model.hasEmptyUncompressedData(biosModule));
    CHECK(countItems(model, Types::Volume) == 1);
    CHECK(countItems(model, Types::File) == 1);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("A nested AMI UCP update is kept under its module")
{
    const UByteArray inner = toBytes(ucpFile(std::vector<std::string>(1, ucpModule("@UII", 5, 5, "inner"))));
    const UByteArray image = toBytes(
        ucpFile(std::vector<std::string>({ ucpModule("@UII", 5, 5, "outer"),
                                           ucpModule("@UAF", (UINT32)inner.size(), (UINT32)inner.size(),
                                                     std::string(inner.constData(), (size_t)inner.size())) })));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    CHECK(countSubtype(model, Types::Capsule, Subtypes::AmiUcpCapsule) == 2);
    CHECK(countSubtype(model, Types::UcpModule, Subtypes::UcpNestedUcpModule) == 1);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("A file that starts with the UCP tag but fails its checksum is not a UCP update")
{
    std::string file = std::string(0x10, '\0');
    file.replace(0, 4, "@UAF");
    put(file, 4, 0x40, 4);
    file += std::string(0x30, 'x');
    const UByteArray image = toBytes(file);

    TreeModel model;
    FfsParser parser(&model);
    (void)parser.parse(image);
    CHECK(countItems(model, Types::Capsule) == 0);
}

TEST_CASE("An AMI UCP update that starts with the HPU tag is parsed the same way")
{
    std::string hp = ucpFile(std::vector<std::string>(1, ucpModule("@UII", 8, 8, "HP test")));
    hp.replace(0, 4, "@HPU");
    put(hp, 8, 0, 2);
    put(hp, 8, (UINT16)(0 - sum16(hp)), 2);
    const UByteArray image = toBytes(hp);

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex root = model.index(0, 0);
    CHECK(model.subtype(root) == Subtypes::AmiUcpCapsule);
    CHECK(countSubtype(model, Types::UcpModule, Subtypes::UcpInfoModule) == 1);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("A PFAT inside an AMI UCP BIOS module is parsed under it")
{
    const std::string pfat =
        pfatFile("0 0 1;BIOS\n", std::vector<std::string>(1, biosGuardBlock(8, 16, false, 0)));
    const UByteArray image = toBytes(
        ucpFile(std::vector<std::string>({ ucpModule("@UII", 8, 8, "UCP test"),
                                           ucpModule("@ROM", (UINT32)pfat.size(), (UINT32)pfat.size(), pfat) })));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex root = model.index(0, 0);
    CHECK(model.subtype(root) == Subtypes::AmiUcpCapsule);
    const UModelIndex biosModule = findItem(model, Types::UcpModule, Subtypes::UcpBiosModule);
    REQUIRE(biosModule.isValid());
    CHECK(model.rowCount(biosModule) == 1);
    CHECK(model.subtype(model.index(0, 0, biosModule)) == Subtypes::AmiPfatCapsule);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("A UCP update after a PE image is found and wrapped with the bytes before it")
{
    const std::string ucp = ucpFile(std::vector<std::string>(1, ucpModule("@UII", 8, 8, "UCP test")));
    const UByteArray image = toBytes(std::string("MZ") + std::string(0x3E, '\0') + ucp);

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    REQUIRE(model.rowCount() == 1);
    const UModelIndex root = model.index(0, 0);
    CHECK(model.type(root) == Types::Capsule);
    CHECK(model.subtype(root) == Subtypes::VendorUpdateCapsule);
    CHECK(model.rowCount(root) == 2);
    CHECK(model.type(model.index(0, 0, root)) == Types::Padding);
    CHECK(model.subtype(model.index(1, 0, root)) == Subtypes::AmiUcpCapsule);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("A PFAT update after a PE image is found and wrapped with the bytes before it")
{
    const std::string pfat =
        pfatFile("0 0 1;BIOS\n", std::vector<std::string>(1, biosGuardBlock(8, 16, false, 0)));
    const UByteArray image = toBytes(std::string("MZ") + std::string(0x3E, '\0') + pfat);

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    REQUIRE(model.rowCount() == 1);
    const UModelIndex root = model.index(0, 0);
    CHECK(model.subtype(root) == Subtypes::VendorUpdateCapsule);
    CHECK(model.rowCount(root) == 2);
    CHECK(model.subtype(model.index(1, 0, root)) == Subtypes::AmiPfatCapsule);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("An Insyde iFlash update after a PE image is found and wrapped with the bytes before it")
{
    const std::string iflash = iflashImage("BIOSIMG", std::string(64, 'b'), 0);
    const UByteArray image = toBytes(std::string("MZ") + std::string(0x3E, '\0') + iflash);

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    REQUIRE(model.rowCount() == 1);
    const UModelIndex root = model.index(0, 0);
    CHECK(model.subtype(root) == Subtypes::VendorUpdateCapsule);
    CHECK(model.rowCount(root) == 2);
    CHECK(model.subtype(model.index(1, 0, root)) == Subtypes::InsydeIflashCapsule);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("The builder moves FIT entries with the microcode they point at")
{
    std::string ucodeGuid(16, '\x44'), fillerGuid(16, '\x44'), fitGuid(16, '\x44');
    ucodeGuid[15] = 1;
    fillerGuid[15] = 2;
    fitGuid[15] = 3;
    const std::string vtfGuid("\x2E\x06\xA0\x1B\x79\xC7\x82\x45\x85\x66\x33\x6A\xE8\xF7\x8F\x09", 16);

    const std::string vol1 = ffsVolume(
        std::vector<std::string>({ ffsFileGuid(fillerGuid, EFI_FV_FILETYPE_RAW, std::string(0x200, 'f')),
                                   ffsFileGuid(ucodeGuid, EFI_FV_FILETYPE_RAW, intelMicrocodeUpdate()),
                                   ffsFileGuid(fitGuid, EFI_FV_FILETYPE_RAW, fitTableWithMicrocode(0)) }));
    const std::string vol2 =
        ffsVolume(std::vector<std::string>({ ffsFileGuid(vtfGuid, EFI_FV_FILETYPE_RAW, std::string(0xE8, 'v')) }));
    std::string raw = vol1 + vol2;

    TreeModel opened;
    FfsParser openedParser(&opened);
    REQUIRE(openedParser.parse(toBytes(raw)) == U_SUCCESS);
    const UModelIndex ucodeFile = findFileGuid(opened, ucodeGuid);
    const UModelIndex fitFile = findFileGuid(opened, fitGuid);
    const UModelIndex vtf = findFileGuid(opened, vtfGuid);
    REQUIRE(ucodeFile.isValid());
    REQUIRE(fitFile.isValid());
    REQUIRE(vtf.isValid());

    const UINT32 ucodeBody = opened.base(ucodeFile) + opened.headerSize(ucodeFile);
    const UINT32 fitBody = opened.base(fitFile) + opened.headerSize(fitFile);
    const UINT64 addressDiff = openedParser.getAddressDiff();
    raw.replace(fitBody, 0x20, fitTableWithMicrocode(addressDiff + ucodeBody));
    const UINT32 fitPointer = (UINT32)(addressDiff + fitBody);
    put(raw, opened.base(vtf) + opened.headerSize(vtf) + opened.bodySize(vtf) - 0x40, fitPointer, 4);

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(toBytes(raw)) == U_SUCCESS);
    REQUIRE(parser.getFitTable().size() == 2);
    const UModelIndex openedFiller = findFileGuid(model, fillerGuid);
    REQUIRE(openedFiller.isValid());
    const std::string oldAddress = str(parser.getFitTable()[1].first[0]);

    std::vector<UModelIndex> targets;
    for (size_t i = 0; i < parser.getFitTable().size(); i++)
        targets.push_back(parser.getFitTable()[i].second);
    FfsBuilder plainBuilder(&model);
    plainBuilder.setFitRelocation(targets, parser.getAddressDiff(), parser.getFitPointer());
    UByteArray unchanged;
    REQUIRE(plainBuilder.build(model.index(0, 0), unchanged) == U_SUCCESS);
    CHECK(unchanged == toBytes(raw));
    CHECK_FALSE(hasBuilderMessage(plainBuilder, "relocateFit: moved"));

    FfsOperations operations(&model);
    UByteArray newFiller = toBytes(std::string(0x220, 'f'));
    REQUIRE(operations.replace(openedFiller, newFiller, REPLACE_MODE_BODY) == U_SUCCESS);

    FfsBuilder builder(&model);
    builder.setFitRelocation(targets, parser.getAddressDiff(), parser.getFitPointer());
    UByteArray built;
    REQUIRE(builder.build(model.index(0, 0), built) == U_SUCCESS);
    CHECK(hasBuilderMessage(builder, "relocateFit: moved"));

    TreeModel verified;
    FfsParser verifiedParser(&verified);
    REQUIRE(verifiedParser.parse(built) == U_SUCCESS);
    REQUIRE(verifiedParser.getFitTable().size() == 2);
    const UModelIndex newUcode = findFileGuid(verified, ucodeGuid);
    REQUIRE(newUcode.isValid());
    const UINT64 newAddress =
        verifiedParser.getAddressDiff() + verified.base(newUcode) + verified.headerSize(newUcode);
    CHECK(str(verifiedParser.getFitTable()[1].first[0])
          == str(usprintf("%016llXh", (unsigned long long)newAddress)));
    CHECK(str(verifiedParser.getFitTable()[1].first[0]) != oldAddress);
    CHECK_FALSE(hasMessage(verifiedParser, "invalid FIT table checksum"));
    CHECK_FALSE(hasMessage(verifiedParser, "FIT entry"));
    CHECK(ParserInvariants(&verified).verify(built).empty());

    // Growing the microcode itself keeps its base but moves the FIT table after it, so the target has to be
    // followed through the replacement and the VTF pointer has to move
    TreeModel direct;
    FfsParser directParser(&direct);
    REQUIRE(directParser.parse(toBytes(raw)) == U_SUCCESS);
    const UModelIndex directUcode = findFileGuid(direct, ucodeGuid);
    REQUIRE(directUcode.isValid());
    FfsOperations directOps(&direct);
    UByteArray bigger = toBytes(intelMicrocodeUpdate(0x80));
    REQUIRE(directOps.replace(directUcode, bigger, REPLACE_MODE_BODY) == U_SUCCESS);
    std::vector<UModelIndex> directTargets;
    for (size_t i = 0; i < directParser.getFitTable().size(); i++)
        directTargets.push_back(directParser.getFitTable()[i].second);
    FfsBuilder directBuilder(&direct);
    directBuilder.setFitRelocation(directTargets, directParser.getAddressDiff(), directParser.getFitPointer());
    UByteArray directBuilt;
    REQUIRE(directBuilder.build(direct.index(0, 0), directBuilt) == U_SUCCESS);
    TreeModel directVerified;
    FfsParser directVerifiedParser(&directVerified);
    REQUIRE(directVerifiedParser.parse(directBuilt) == U_SUCCESS);
    REQUIRE(directVerifiedParser.getFitTable().size() == 2);
    CHECK(str(directVerifiedParser.getFitTable()[1].first[0]) == oldAddress);
    CHECK_FALSE(hasMessage(directVerifiedParser, "invalid FIT table checksum"));
    CHECK_FALSE(hasMessage(directVerifiedParser, "FIT entry"));
    CHECK(ParserInvariants(&directVerified).verify(directBuilt).empty());
}

TEST_CASE("Removing a file before a Volume Top File is refused, as its address would change")
{
    const std::string vtfGuid("\x2E\x06\xA0\x1B\x79\xC7\x82\x45\x85\x66\x33\x6A\xE8\xF7\x8F\x09", 16);
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        { ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x'))),
          ffsFile(0x33, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'y'))),
          ffsFileGuid(vtfGuid, EFI_FV_FILETYPE_RAW, ffsSection(EFI_SECTION_RAW, std::string(16, 'v'))) })));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex firstFile = findItem(model, Types::File, 0xFF);
    REQUIRE(firstFile.isValid());

    FfsOperations operations(&model);
    REQUIRE(operations.remove(firstFile) == U_SUCCESS);
    FfsBuilder builder(&model);
    UByteArray built;
    CHECK(builder.build(model.index(0, 0), built) == U_INVALID_VOLUME);
}

TEST_CASE("Inserting a file before a Volume Top File is refused")
{
    const std::string vtfGuid("\x2E\x06\xA0\x1B\x79\xC7\x82\x45\x85\x66\x33\x6A\xE8\xF7\x8F\x09", 16);
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        { ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x'))),
          ffsFileGuid(vtfGuid, EFI_FV_FILETYPE_RAW, ffsSection(EFI_SECTION_RAW, std::string(16, 'v'))) })));
    const std::string donor =
        ffsFile(0x44, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(16, 'n')));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex volume = findItem(model, Types::Volume, 0xFF);
    const UModelIndex vtf = findItem(model, Types::File, EFI_FV_FILETYPE_RAW);
    REQUIRE(volume.isValid());
    REQUIRE(vtf.isValid());

    FfsOperations operations(&model);
    REQUIRE(operations.insertFile(volume, toBytes(donor), CREATE_MODE_BEFORE, vtf) == U_SUCCESS);
    FfsBuilder builder(&model);
    UByteArray built;
    CHECK(builder.build(model.index(0, 0), built) == U_INVALID_VOLUME);
}

TEST_CASE("A renamed Volume Top File is still protected by the builder")
{
    const std::string vtfGuid("\x2E\x06\xA0\x1B\x79\xC7\x82\x45\x85\x66\x33\x6A\xE8\xF7\x8F\x09", 16);
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        { ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x'))),
          ffsFileGuid(vtfGuid, EFI_FV_FILETYPE_RAW, ffsSection(EFI_SECTION_RAW, std::string(16, 'v'))) })));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex vtf = findItem(model, Types::File, EFI_FV_FILETYPE_RAW);
    REQUIRE(vtf.isValid());
    model.setText(vtf, UString("A translated name"));
    const UModelIndex firstFile = findItem(model, Types::File, 0xFF);
    REQUIRE(firstFile.isValid());

    FfsOperations operations(&model);
    REQUIRE(operations.remove(firstFile) == U_SUCCESS);
    FfsBuilder builder(&model);
    UByteArray built;
    CHECK(builder.build(model.index(0, 0), built) == U_INVALID_VOLUME);
}

TEST_CASE("Erasing a file keeps its size and every later offset")
{
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        { ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x'))),
          ffsFile(0x33, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'y'))) })));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex firstFile = findItem(model, Types::File, 0xFF);
    REQUIRE(firstFile.isValid());
    const int originalSecondData = image.indexOf(UByteArray(32, 'y'));
    REQUIRE(originalSecondData > 0);

    FfsOperations operations(&model);
    REQUIRE(operations.erase(firstFile) == U_SUCCESS);
    CHECK(model.action(firstFile) == Actions::Erase);

    FfsBuilder builder(&model);
    UByteArray built;
    REQUIRE(builder.build(model.index(0, 0), built) == U_SUCCESS);
    CHECK(built.size() == image.size());
    CHECK(built.indexOf(UByteArray(32, 'x')) < 0);
    CHECK(built.indexOf(UByteArray(32, 'y')) >= 0);
    // The second file did not move
    CHECK(built.indexOf(UByteArray(32, 'y')) == originalSecondData);

    TreeModel builtModel;
    FfsParser builtParser(&builtModel);
    REQUIRE(builtParser.parse(built) == U_SUCCESS);
    CHECK(ParserInvariants(&builtModel).verify(built).empty());
}

TEST_CASE("A volume in the non-UEFI part of a file's section area is found")
{
    const std::string inner = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x33, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'y')))));
    std::string body("\x02\x00\x00\x26", 4); // A section size below its own header, so the rest is non-UEFI
    body += inner;
    const UByteArray image =
        toBytes(ffsVolume(std::vector<std::string>(1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, body))));
    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    CHECK(countItems(model, Types::Volume) == 2);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("A Zlib GUIDed section is recompressed after an edit")
{
    const std::string inner = ffsSection(EFI_SECTION_RAW, std::string(64, 'z'));
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, compressedSection(EFI_GUIDED_SECTION_ZLIB_AMD, inner, true)))));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    CHECK(countItems(model, Types::Section) == 2);
    const UModelIndex raw = findItem(model, Types::Section, EFI_SECTION_RAW);
    REQUIRE(raw.isValid());

    FfsOperations operations(&model);
    UByteArray replacement(64, 'q');
    REQUIRE(operations.replace(raw, replacement, REPLACE_MODE_BODY) == U_SUCCESS);

    FfsBuilder builder(&model);
    UByteArray built;
    REQUIRE(builder.build(model.index(0, 0), built) == U_SUCCESS);
    CHECK(built != image);

    TreeModel builtModel;
    FfsParser builtParser(&builtModel);
    REQUIRE(builtParser.parse(built) == U_SUCCESS);
    CHECK(!hasMessage(builtParser, "compression failed"));
    CHECK(!hasMessage(builtParser, "compressed size"));
    const UModelIndex builtRaw = findItem(builtModel, Types::Section, EFI_SECTION_RAW);
    REQUIRE(builtRaw.isValid());
    CHECK(builtModel.body(builtRaw) == replacement);
    CHECK(ParserInvariants(&builtModel).verify(built).empty());
}

TEST_CASE("A GZip GUIDed section is recompressed after an edit")
{
    const std::string inner = ffsSection(EFI_SECTION_RAW, std::string(64, 'g'));
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, compressedSection(EFI_GUIDED_SECTION_GZIP, inner, false)))));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex raw = findItem(model, Types::Section, EFI_SECTION_RAW);
    REQUIRE(raw.isValid());

    FfsOperations operations(&model);
    UByteArray replacement(64, 'r');
    REQUIRE(operations.replace(raw, replacement, REPLACE_MODE_BODY) == U_SUCCESS);

    FfsBuilder builder(&model);
    UByteArray built;
    REQUIRE(builder.build(model.index(0, 0), built) == U_SUCCESS);
    CHECK(built != image);

    TreeModel builtModel;
    FfsParser builtParser(&builtModel);
    REQUIRE(builtParser.parse(built) == U_SUCCESS);
    CHECK(!hasMessage(builtParser, "compression failed"));
    const UModelIndex builtRaw = findItem(builtModel, Types::Section, EFI_SECTION_RAW);
    REQUIRE(builtRaw.isValid());
    CHECK(builtModel.body(builtRaw) == replacement);
    CHECK(ParserInvariants(&builtModel).verify(built).empty());
}

TEST_CASE("Identity fields decode the MSDM key, SMBIOS data and GbE MAC")
{
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        { ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM,
                  ffsSection(EFI_SECTION_RAW, msdmTable("ABCDEFGHIJKLMNOPQRSTUVWXY"))),
          ffsFile(0x33, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, smbiosBlob())) })));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const std::vector<IdentityField> fields = findIdentityFields(model);

    std::string key;
    std::string vendor;
    std::string serial;
    std::string uuid;
    bool keyHasOffset = false;
    for (size_t i = 0; i < fields.size(); i++) {
        if (fields[i].category == "Windows" && fields[i].name == "Product key (MSDM)") {
            key = str(fields[i].value);
            keyHasOffset = fields[i].hasOffset && fields[i].offset > 0;
        }
        else if (fields[i].category == "BIOS" && fields[i].name == "Vendor")
            vendor = str(fields[i].value);
        else if (fields[i].category == "System" && fields[i].name == "Serial number")
            serial = str(fields[i].value);
        else if (fields[i].category == "System" && fields[i].name == "UUID")
            uuid = str(fields[i].value);
    }
    CHECK(key == "ABCDE-FGHIJ-KLMNO-PQRST-UVWXY");
    CHECK(keyHasOffset);
    CHECK(vendor == "VendorX");
    CHECK(serial == "Serial-X");
    CHECK(uuid == "13121110-1514-1716-1819-1A1B1C1D1E1F");

    const UByteArray gbeImage = toBytes(intelImageWithGbeRegion());
    TreeModel gbeModel;
    FfsParser gbeParser(&gbeModel);
    REQUIRE(gbeParser.parse(gbeImage) == U_SUCCESS);
    const std::vector<IdentityField> gbeFields = findIdentityFields(gbeModel);
    bool macFound = false;
    for (size_t i = 0; i < gbeFields.size(); i++)
        if (gbeFields[i].category == "Network" && gbeFields[i].value == "00:11:22:33:44:55")
            macFound = true;
    CHECK(macFound);

    // A control-character "string" in an SMBIOS-shaped blob is not identity data
    std::string bogus(0x60, '\0');
    bogus.replace(0, 4, "_SM_");
    bogus[5] = 0x1F;     // Entry length, so the structures start at 1Fh
    bogus[0x1F] = 0;     // Type 0, BIOS information
    bogus[0x20] = 0x12;  // Length
    bogus[0x1F + 4] = 1; // Vendor string
    bogus[0x1F + 0x12] = 0x01;
    bogus[0x1F + 0x13] = 0;
    bogus[0x1F + 0x14] = 0;
    const UByteArray bogusImage = toBytes(ffsVolume(
        std::vector<std::string>(1, ffsFile(0x44, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, bogus)))));
    TreeModel bogusModel;
    FfsParser bogusParser(&bogusModel);
    REQUIRE(bogusParser.parse(bogusImage) == U_SUCCESS);
    CHECK(findIdentityFields(bogusModel).empty());
}

TEST_CASE("A raw section holding several ACPI definition blocks parses all of them")
{
    const std::string tables = acpiTable("SSDT", std::string(24, 'a')) + acpiTable("SSDT", std::string(16, 'b'));
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, tables)))));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    CHECK(countItems(model, Types::AcpiTable) == 2);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("EC firmware is detected in a region and in BIOS padding")
{
    // The descriptor's EC region is EC firmware even without a known marker, and not an empty region
    std::string plain = intelImageWithEcRegion();
    std::string plainEcData(0x1000, '\x5A');
    plainEcData[0] = '\0';
    plain.replace(0x2000, 0x1000, plainEcData);
    const UByteArray plainImage = toBytes(plain);
    TreeModel plainModel;
    FfsParser plainParser(&plainModel);
    REQUIRE(plainParser.parse(plainImage) == U_SUCCESS);
    const UModelIndex plainEc = findItem(plainModel, Types::Region, Subtypes::EcRegion);
    REQUIRE(plainEc.isValid());
    CHECK(plainModel.name(plainEc) == "EC firmware");
    CHECK(str(plainModel.info(plainEc)).find("Size: 1000h") != std::string::npos);

    std::string iteImage = intelImageWithEcRegion();
    std::string iteData(0x1000, '\xFF');
    std::string iteSignature(16, '\0');
    for (int i = 0; i < 6; i++)
        iteSignature[i] = (char)0xA5;
    iteSignature[6] = (char)0xA4;
    iteSignature[8] = (char)0x85;
    iteSignature[9] = (char)0x12;
    iteSignature[10] = (char)0x5A;
    iteSignature[11] = (char)0x5A;
    iteSignature[12] = (char)0xAA;
    iteSignature[14] = (char)0x55;
    iteSignature[15] = (char)0x55;
    iteData.replace(0x40, 16, iteSignature);
    iteData.replace(0x80, 24, " PRJ:PROJECTX$ VER:1.23$");
    iteImage.replace(0x2000, 0x1000, iteData);
    TreeModel iteModel;
    FfsParser iteParser(&iteModel);
    REQUIRE(iteParser.parse(toBytes(iteImage)) == U_SUCCESS);
    const UModelIndex iteEc = findItem(iteModel, Types::Region, Subtypes::EcRegion);
    REQUIRE(iteEc.isValid());
    CHECK(iteModel.name(iteEc) == "ITE EC firmware");
    CHECK(str(iteModel.info(iteEc)).find("Vendor: ITE") != std::string::npos);
    CHECK(str(iteModel.info(iteEc)).find("Version: 1.23") != std::string::npos);

    // ENE KB9012 and Microchip MEC firmware in the first BIOS padding is labelled there
    const std::string volume = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x')))));
    std::string ene(0x20000, '\xFF'); // the fixed KB9012 image size, with an empty last page
    ene[0x00] = 0x02;
    ene[0x0B] = 0x02;
    ene[0x13] = (char)0xE0;
    ene[0x1B] = (char)0xEF;
    ene[0x23] = (char)0xD3;
    ene[0x2B] = 0x37;
    TreeModel eneModel;
    FfsParser eneParser(&eneModel);
    REQUIRE(eneParser.parse(toBytes(ene + volume)) == U_SUCCESS);
    const UModelIndex enePadding = findItem(eneModel, Types::Padding, 0xFF);
    REQUIRE(enePadding.isValid());
    CHECK(eneModel.name(enePadding) == "ENE EC firmware");
    CHECK(str(eneModel.info(enePadding)).find("Vendor: ENE") != std::string::npos);

    std::string mec(0x100, '\xFF');
    mec.replace(0, 5, std::string("PHCM\0", 5));
    TreeModel mecModel;
    FfsParser mecParser(&mecModel);
    REQUIRE(mecParser.parse(toBytes(mec + volume)) == U_SUCCESS);
    const UModelIndex mecPadding = findItem(mecModel, Types::Padding, 0xFF);
    REQUIRE(mecPadding.isValid());
    CHECK(mecModel.name(mecPadding) == "Microchip EC firmware");
    CHECK(str(mecModel.info(mecPadding)).find("Vendor: Microchip") != std::string::npos);
}

TEST_CASE("A PE32 image reports its resource version strings")
{
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_PE32, peImageWithVersionResource())))));
    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex pe = findItem(model, Types::Section, EFI_SECTION_PE32);
    REQUIRE(pe.isValid());
    const std::string info = str(model.info(pe));
    CHECK(info.find("File version: 1.2.3.4") != std::string::npos);
    CHECK(info.find("Product version: 5.6.7.8") != std::string::npos);
    CHECK(info.find("Product name: Board X") != std::string::npos);
}

TEST_CASE("A Compatibility16 option ROM reports its PCI identity")
{
    std::string rom(0x200, '\0');
    rom[0] = 0x55;
    rom[1] = (char)0xAA;
    rom[2] = 1; // One 512-byte block
    rom.replace(0x18, 4, "PCIR");
    put(rom, 0x1C, 0x8086, 2);
    put(rom, 0x1E, 0x1234, 2);
    rom[0x25] = 0x00;
    rom[0x26] = 0x03;
    rom[0x27] = 0x02;
    put(rom, 0x28, 1, 2);
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_COMPATIBILITY16, rom)))));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex section = findItem(model, Types::Section, EFI_SECTION_COMPATIBILITY16);
    REQUIRE(section.isValid());
    const std::string info = str(model.info(section));
    CHECK(info.find("Vendor ID: 8086h") != std::string::npos);
    CHECK(info.find("Device ID: 1234h") != std::string::npos);
    CHECK(info.find("Class code: 020300h") != std::string::npos);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("An AMD image reports the PSP bootloader version and entry flags")
{
    const UByteArray image = amdPspImage();
    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    REQUIRE(model.rowCount() == 1);
    const UModelIndex root = model.index(0, 0);
    CHECK(model.type(root) == Types::Image);
    CHECK(model.subtype(root) == Subtypes::AmdImage);
    const std::string info = str(model.info(root));
    CHECK(info.find("PSP version: 0.8.1.116") != std::string::npos);
    CHECK(info.find("PSP entries: 1 (1 writable)") != std::string::npos);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("ME file system state comes from the MFS low-level file IDs")
{
    CHECK(MeParser::mfsFileSystemState(mfsWithFile(8)) == "Initialized");
    CHECK(MeParser::mfsFileSystemState(mfsWithFile(7)) == "Configured");
    CHECK(MeParser::mfsFileSystemState(mfsWithFile(6)) == "Unconfigured");
}

TEST_CASE("Comparing two images lists changed, moved, added and removed items")
{
    const UByteArray left = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x'))))));
    const UByteArray changedRight = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'y'))))));
    TreeModel leftModel, changedModel;
    FfsParser leftParser(&leftModel), changedParser(&changedModel);
    REQUIRE(leftParser.parse(left) == U_SUCCESS);
    REQUIRE(changedParser.parse(changedRight) == U_SUCCESS);

    const std::vector<ImageDifference> changed = compareImages(leftModel, changedModel);
    int changedCount = 0;
    for (size_t i = 0; i < changed.size(); i++)
        changedCount += changed[i].kind == "changed" ? 1 : 0;
    CHECK(changedCount == 1);

    const UByteArray movedRight = toBytes(ffsVolume(std::vector<std::string>(
        { ffsFile(0x44, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(16, 'n'))),
          ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x'))) })));
    TreeModel movedModel;
    FfsParser movedParser(&movedModel);
    REQUIRE(movedParser.parse(movedRight) == U_SUCCESS);
    const std::vector<ImageDifference> moved = compareImages(leftModel, movedModel);
    int movedCount = 0, addedCount = 0;
    for (size_t i = 0; i < moved.size(); i++) {
        movedCount += moved[i].kind == "moved" ? 1 : 0;
        addedCount += moved[i].kind == "added" ? 1 : 0;
    }
    CHECK(movedCount == 1);
    CHECK(addedCount >= 1);

    const std::vector<ImageDifference> removed = compareImages(movedModel, leftModel);
    int removedCount = 0;
    for (size_t i = 0; i < removed.size(); i++)
        removedCount += removed[i].kind == "removed" ? 1 : 0;
    CHECK(removedCount >= 1);
}

TEST_CASE("A file can be replaced with a file from another parsed image")
{
    const UByteArray donorImage = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'd'))))));
    const UByteArray targetImage = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 't'))))));

    TreeModel donorModel;
    FfsParser donorParser(&donorModel);
    REQUIRE(donorParser.parse(donorImage) == U_SUCCESS);
    const UModelIndex donorFile = findItem(donorModel, Types::File, 0xFF);
    REQUIRE(donorFile.isValid());

    TreeModel targetModel;
    FfsParser targetParser(&targetModel);
    REQUIRE(targetParser.parse(targetImage) == U_SUCCESS);
    const UModelIndex targetFile = findItem(targetModel, Types::File, 0xFF);
    REQUIRE(targetFile.isValid());

    FfsOperations operations(&targetModel);
    REQUIRE(operations.replaceWithItem(targetFile, donorModel, donorFile) == U_SUCCESS);

    FfsBuilder builder(&targetModel);
    UByteArray built;
    REQUIRE(builder.build(targetModel.index(0, 0), built) == U_SUCCESS);
    CHECK(built.size() == targetImage.size());
    CHECK(built.indexOf(UByteArray(32, 'd')) >= 0);
    CHECK(built.indexOf(UByteArray(32, 't')) < 0);

    TreeModel builtModel;
    FfsParser builtParser(&builtModel);
    REQUIRE(builtParser.parse(built) == U_SUCCESS);
    CHECK(ParserInvariants(&builtModel).verify(built).empty());
}

TEST_CASE("Replacing an item with one of another kind from an image is refused")
{
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x'))))));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex file = findItem(model, Types::File, 0xFF);
    const UModelIndex section = findItem(model, Types::Section, EFI_SECTION_RAW);
    REQUIRE(file.isValid());
    REQUIRE(section.isValid());

    FfsOperations operations(&model);
    CHECK(operations.replaceWithItem(file, model, section) == U_INVALID_PARAMETER);
}

TEST_CASE("An FFS file can be inserted into a volume before its free space")
{
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x'))))));
    const std::string donor =
        ffsFile(0x44, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'n')));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex volume = findItem(model, Types::Volume, 0xFF);
    REQUIRE(volume.isValid());

    FfsOperations operations(&model);
    REQUIRE(operations.insertFile(volume, toBytes(donor), CREATE_MODE_PREPEND) == U_SUCCESS);
    const UModelIndex inserted = operations.getLastReplacement();
    REQUIRE(inserted.isValid());
    CHECK(model.action(inserted) == Actions::Insert);

    FfsBuilder builder(&model);
    UByteArray built;
    REQUIRE(builder.build(model.index(0, 0), built) == U_SUCCESS);
    CHECK(built.size() == image.size());
    CHECK(built.indexOf(UByteArray(32, 'n')) >= 0);
    CHECK(built.indexOf(UByteArray(32, 'x')) >= 0);

    TreeModel builtModel;
    FfsParser builtParser(&builtModel);
    REQUIRE(builtParser.parse(built) == U_SUCCESS);
    CHECK(countItems(builtModel, Types::File) == 2);
    CHECK(ParserInvariants(&builtModel).verify(built).empty());
}

static UINT16 gbeTestSum(const UByteArray & data, const UINT32 offset)
{
    UINT32 sum = 0;
    for (UINT32 word = 0; word < 0x40; word++)
        sum += (UINT8)data[(int)(offset + word * 2)] | ((UINT32)(UINT8)data[(int)(offset + word * 2 + 1)] << 8);
    return (UINT16)sum;
}

TEST_CASE("A GbE region transplant repairs both NVM banks")
{
    const UByteArray donorImage = toBytes(intelImageWithGbeRegion());
    const UByteArray targetImage = toBytes(intelImageWithGbeRegion());

    TreeModel donorModel;
    FfsParser donorParser(&donorModel);
    REQUIRE(donorParser.parse(donorImage) == U_SUCCESS);
    const UModelIndex donorGbe = findItem(donorModel, Types::Region, Subtypes::GbeRegion);
    REQUIRE(donorGbe.isValid());

    TreeModel targetModel;
    FfsParser targetParser(&targetModel);
    REQUIRE(targetParser.parse(targetImage) == U_SUCCESS);
    const UModelIndex targetGbe = findItem(targetModel, Types::Region, Subtypes::GbeRegion);
    REQUIRE(targetGbe.isValid());

    FfsOperations operations(&targetModel);
    REQUIRE(operations.transplantBlock(targetGbe, donorModel, donorGbe) == U_SUCCESS);
    FfsBuilder builder(&targetModel);
    UByteArray built;
    REQUIRE(builder.build(targetModel.index(0, 0), built) == U_SUCCESS);
    CHECK(built.size() == targetImage.size());

    TreeModel builtModel;
    FfsParser builtParser(&builtModel);
    REQUIRE(builtParser.parse(built) == U_SUCCESS);
    const UModelIndex gbe = findItem(builtModel, Types::Region, Subtypes::GbeRegion);
    REQUIRE(gbe.isValid());
    const UByteArray body = builtModel.body(gbe);
    REQUIRE(body.size() == 0x1000);
    CHECK(gbeTestSum(body, 0) == 0xBABA);
    CHECK(gbeTestSum(body, 0x800) == 0xBABA);
    CHECK(body.mid(0, 6) == UByteArray("\x00\x11\x22\x33\x44\x55", 6));
    CHECK(body.mid(0x800, 6) == UByteArray("\x00\x11\x22\x33\x44\x55", 6));
    CHECK(ParserInvariants(&builtModel).verify(built).empty());
}

TEST_CASE("EC and padding blocks transplant from another image")
{
    const UByteArray image = toBytes(intelImageWithEcRegion());
    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex ec = findItem(model, Types::Region, Subtypes::EcRegion);
    REQUIRE(ec.isValid());

    TreeModel donor;
    donor.addItem(0, Types::Region, Subtypes::EcRegion, UString("EC region"), UString(), UString(), UByteArray(),
                  UByteArray(0x1000, 'Z'), UByteArray(), Fixed, UModelIndex());
    REQUIRE(donor.rowCount() == 1);
    FfsOperations operations(&model);
    REQUIRE(operations.transplantBlock(ec, donor, donor.index(0, 0)) == U_SUCCESS);
    FfsBuilder builder(&model);
    UByteArray built;
    REQUIRE(builder.build(model.index(0, 0), built) == U_SUCCESS);
    CHECK(built.size() == image.size());
    CHECK(built.indexOf(UByteArray(0x1000, 'Z')) >= 0);

    // The invalid section header makes the rest of the file one Non-UEFI data padding item
    const std::string fileBody = std::string("\x02\x00\x00\x26", 4) + std::string(36, 'p');
    const UByteArray paddingImage =
        toBytes(ffsVolume(std::vector<std::string>(1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, fileBody))));
    TreeModel paddingModel;
    FfsParser paddingParser(&paddingModel);
    REQUIRE(paddingParser.parse(paddingImage) == U_SUCCESS);
    const UModelIndex padding = findItem(paddingModel, Types::Padding, 0xFF);
    REQUIRE(padding.isValid());
    const UINT32 paddingSize = paddingModel.fullSize(padding);

    TreeModel paddingDonor;
    paddingDonor.addItem(0, Types::Padding, Subtypes::DataPadding, UString("Padding"), UString(), UString(),
                         UByteArray(), UByteArray(paddingSize, 'W'), UByteArray(), Fixed, UModelIndex());
    FfsOperations paddingOps(&paddingModel);
    REQUIRE(paddingOps.transplantBlock(padding, paddingDonor, paddingDonor.index(0, 0)) == U_SUCCESS);
    FfsBuilder paddingBuilder(&paddingModel);
    UByteArray paddingBuilt;
    REQUIRE(paddingBuilder.build(paddingModel.index(0, 0), paddingBuilt) == U_SUCCESS);
    CHECK(paddingBuilt.size() == paddingImage.size());
    CHECK(paddingBuilt.indexOf(UByteArray(paddingSize, 'W')) >= 0);
    TreeModel paddingBuiltModel;
    FfsParser paddingBuiltParser(&paddingBuiltModel);
    REQUIRE(paddingBuiltParser.parse(paddingBuilt) == U_SUCCESS);
    CHECK(ParserInvariants(&paddingBuiltModel).verify(paddingBuilt).empty());
}

TEST_CASE("Replacing a section inside a compressed volume recompresses it")
{
    const std::string inner = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x')))));
    const std::string innerSections = ffsSection(EFI_SECTION_FIRMWARE_VOLUME_IMAGE, inner);
    const std::string compressed = tianoCompressData(innerSections);
    REQUIRE(!compressed.empty());
    UINT32 compSizeStored = 0;
    for (int i = 0; i < 4; i++)
        compSizeStored |= (UINT8)compressed[i] << (8 * i);
    CHECK(compSizeStored + 8 == compressed.size());
    const UByteArray image = toBytes(ffsVolume(
        std::vector<std::string>(1, ffsFile(0x33, EFI_FV_FILETYPE_FREEFORM, tianoSection(innerSections)))));
    const std::string sectionBytes = tianoSection(innerSections);
    REQUIRE(sectionBytes.size() > 9);
    CHECK((UINT8)sectionBytes[3] == EFI_SECTION_COMPRESSION);
    CHECK((UINT32)sectionBytes.size()
          == ((UINT8)sectionBytes[0] | ((UINT8)sectionBytes[1] << 8) | ((UINT8)sectionBytes[2] << 16)));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    CHECK(countItems(model, Types::Volume) == 2);
    CHECK(countItems(model, Types::File) == 2);
    const UModelIndex section = findItem(model, Types::Section, EFI_SECTION_RAW);
    REQUIRE(section.isValid());

    FfsOperations operations(&model);
    UByteArray replacement(32, 'z');
    REQUIRE(operations.replace(section, replacement, REPLACE_MODE_BODY) == U_SUCCESS);

    FfsBuilder builder(&model);
    UByteArray built;
    REQUIRE(builder.build(model.index(0, 0), built) == U_SUCCESS);
    CHECK(built.size() == image.size());

    TreeModel builtModel;
    FfsParser builtParser(&builtModel);
    REQUIRE(builtParser.parse(built) == U_SUCCESS);
    CHECK(countItems(builtModel, Types::Volume) == 2);
    CHECK(countItems(builtModel, Types::File) == 2);
    CHECK(ParserInvariants(&builtModel).verify(built).empty());
    const UModelIndex builtSection = findItem(builtModel, Types::Section, EFI_SECTION_RAW);
    REQUIRE(builtSection.isValid());
    CHECK(builtModel.body(builtSection) == UByteArray(32, 'z'));
}

static std::string guidedSection(const UByteArray & guid, const UINT16 attributes, const std::string & body)
{
    std::string header(24, '\0');
    put(header, 0, 24 + body.size(), 3);
    header[3] = EFI_SECTION_GUID_DEFINED;
    for (size_t i = 0; i < 16; i++)
        header[4 + i] = guid.constData()[i];
    put(header, 20, 24, 2);
    put(header, 22, attributes, 2);
    return header + body;
}

TEST_CASE("Replacing a section inside a Tiano GUIDed volume recompresses it")
{
    const std::string inner = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x')))));
    const std::string innerSections = ffsSection(EFI_SECTION_FIRMWARE_VOLUME_IMAGE, inner);
    const std::string compressed = tianoCompressData(innerSections);
    REQUIRE(!compressed.empty());
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        1,
        ffsFile(0x66, EFI_FV_FILETYPE_FREEFORM,
                guidedSection(EFI_GUIDED_SECTION_TIANO, EFI_GUIDED_SECTION_PROCESSING_REQUIRED, compressed)))));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    CHECK(countItems(model, Types::Volume) == 2);
    const UModelIndex section = findItem(model, Types::Section, EFI_SECTION_RAW);
    REQUIRE(section.isValid());

    FfsOperations operations(&model);
    UByteArray replacement(32, 'u');
    REQUIRE(operations.replace(section, replacement, REPLACE_MODE_BODY) == U_SUCCESS);

    FfsBuilder builder(&model);
    UByteArray built;
    REQUIRE(builder.build(model.index(0, 0), built) == U_SUCCESS);
    CHECK(built.size() == image.size());

    TreeModel builtModel;
    FfsParser builtParser(&builtModel);
    REQUIRE(builtParser.parse(built) == U_SUCCESS);
    CHECK(countItems(builtModel, Types::Volume) == 2);
    const UModelIndex builtSection = findItem(builtModel, Types::Section, EFI_SECTION_RAW);
    REQUIRE(builtSection.isValid());
    CHECK(builtModel.body(builtSection) == UByteArray(32, 'u'));
}

static std::string lzmaCompressData(const std::string & input)
{
    UINT32 size = 0;
    if (LzmaCompress(reinterpret_cast<const UINT8*>(input.data()), (UINT32)input.size(), NULL, &size, 1U << 24)
        != U_BUFFER_TOO_SMALL)
        return std::string();
    std::string output(size, '\0');
    if (LzmaCompress(reinterpret_cast<const UINT8*>(input.data()), (UINT32)input.size(),
                     reinterpret_cast<UINT8*>(&output[0]), &size, 1U << 24)
        != U_SUCCESS)
        return std::string();
    output.resize(size);
    return output;
}

static std::string tdkEntry(const std::string & name, const UINT32 offset, const UINT32 size,
                            const UINT32 compressed)
{
    std::string entry(PHOENIX_TDK_ENTRY_SIZE, '\0');
    const size_t nameLength = name.size() < 256 ? name.size() : 255;
    entry.replace(0, nameLength, name.substr(0, nameLength));
    put(entry, 0x100, offset, 4);
    put(entry, 0x104, size, 4);
    put(entry, 0x108, compressed, 4);
    return entry;
}

static std::string tdkFile(const std::vector<std::pair<std::string, std::string>> & files,
                           const std::vector<UINT32> & compression, const size_t prefixSize = 0x40)
{
    std::string file(prefixSize, 'P');
    file.replace(0, 2, "MZ");
    std::vector<std::string> entries;
    for (size_t i = 0; i < files.size(); i++) {
        const UINT32 offset = (UINT32)file.size();
        file += files[i].second;
        entries.push_back(tdkEntry(files[i].first, offset, (UINT32)files[i].second.size(),
                                   i < compression.size() ? compression[i] : 0));
    }

    const UINT32 indexSize = PHOENIX_TDK_INDEX_HEADER_SIZE
        + PHOENIX_TDK_INDEX_DUMMY_SIZE
        + (UINT32)entries.size() * PHOENIX_TDK_ENTRY_SIZE;
    std::string index(PHOENIX_TDK_INDEX_HEADER_SIZE, '\0');
    index.replace(0, PHOENIX_TDK_SIGNATURE.size(),
                  std::string(PHOENIX_TDK_SIGNATURE.constData(), (size_t)PHOENIX_TDK_SIGNATURE.size()));
    put(index, 8, indexSize, 4);
    put(index, 0x0C, (UINT32)entries.size(), 4);
    index += std::string(PHOENIX_TDK_INDEX_DUMMY_SIZE, '\0');
    for (size_t i = 0; i < entries.size(); i++)
        index += entries[i];
    return file + index;
}

TEST_CASE("A Phoenix TDK packer index names the files, and a BIOS file is parsed")
{
    const std::string bios = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x')))));
    const UByteArray image =
        toBytes(tdkFile({ { "BIOS.bin", bios }, { "EC.bin", std::string(32, 'e') } }, std::vector<UINT32>(2, 0)));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    REQUIRE(model.rowCount() == 1);
    const UModelIndex root = model.index(0, 0);
    CHECK(model.type(root) == Types::Capsule);
    CHECK(model.subtype(root) == Subtypes::VendorUpdateCapsule);
    CHECK(countSubtype(model, Types::PhoenixTdkIndex, Subtypes::TdkIndexEntry) == 1);
    CHECK(countSubtype(model, Types::PhoenixTdkEntry, Subtypes::TdkFirmwareEntry) == 1);
    CHECK(countSubtype(model, Types::PhoenixTdkEntry, Subtypes::TdkDataEntry) == 1);
    CHECK(countItems(model, Types::Volume) == 1);
    CHECK(countItems(model, Types::File) == 1);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("A Phoenix TDK entry offset counts from the MZ header of its packer")
{
    const std::string bios = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x')))));

    std::string file(0x100, 'P');
    std::string mz(0x48, '\0');
    mz.replace(0, 2, "MZ");
    put(mz, 0x3C, 0x40, 4);
    mz.replace(0x40, 4, "PE\0\0");
    file.replace(0x100, mz.size(), mz);
    file += std::string(0x200 - file.size(), 'Q');
    const UINT32 dataOffset = (UINT32)file.size();
    file += bios;

    const UINT32 indexSize = PHOENIX_TDK_INDEX_HEADER_SIZE + PHOENIX_TDK_INDEX_DUMMY_SIZE + PHOENIX_TDK_ENTRY_SIZE;
    std::string index(PHOENIX_TDK_INDEX_HEADER_SIZE, '\0');
    index.replace(0, PHOENIX_TDK_SIGNATURE.size(), "$PACK");
    put(index, 8, indexSize, 4);
    put(index, 0x0C, 1, 4);
    index += std::string(PHOENIX_TDK_INDEX_DUMMY_SIZE, '\0');
    index += tdkEntry("BIOS.bin", dataOffset - 0x100, (UINT32)bios.size(), 0);
    file += index;

    const UByteArray image = toBytes(file);
    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    CHECK(model.rowCount() == 1);
    const UModelIndex entry = findItem(model, Types::PhoenixTdkEntry, Subtypes::TdkFirmwareEntry);
    REQUIRE(entry.isValid());
    CHECK(model.base(entry) == 0x200);
    CHECK(countItems(model, Types::Volume) == 1);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("A Phoenix TDK .cap firmware entry is parsed as a capsule")
{
    const std::string bios = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x')))));
    std::string capsule(28, '\0');
    for (size_t i = 0; i < 16; i++)
        capsule[i] = EFI_CAPSULE_GUID.constData()[i];
    put(capsule, 16, 28, 4);
    put(capsule, 24, 28 + bios.size(), 4);
    capsule += bios;

    const UByteArray image = toBytes(tdkFile({ { "BIOS.cap", capsule } }, std::vector<UINT32>(1, 0)));
    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex entry = findItem(model, Types::PhoenixTdkEntry, Subtypes::TdkFirmwareEntry);
    REQUIRE(entry.isValid());
    REQUIRE(model.rowCount(entry) == 1);
    CHECK(model.subtype(model.index(0, 0, entry)) == Subtypes::UefiCapsule);
    CHECK(countItems(model, Types::Volume) == 1);
    CHECK(countItems(model, Types::File) == 1);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("An LZMA compressed Phoenix TDK BIOS entry is decompressed and parsed")
{
    const std::string bios = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x')))));
    const std::string compressed = lzmaCompressData(bios);
    REQUIRE(!compressed.empty());
    const UByteArray image = toBytes(tdkFile({ { "BIOS.bin", compressed }, { "EC.bin", std::string(32, 'e') } },
                                             std::vector<UINT32>({ 1, 0 })));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex entry = findItem(model, Types::PhoenixTdkEntry, Subtypes::TdkFirmwareEntry);
    REQUIRE(entry.isValid());
    CHECK(model.compressed(entry));
    CHECK_FALSE(model.hasEmptyUncompressedData(entry));
    CHECK(model.uncompressedData(entry) == UByteArray(bios.data(), (int)bios.size()));
    CHECK(countItems(model, Types::Volume) == 1);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

static std::string pfsGuid(const char* hex)
{
    std::string guid(16, '\0');
    for (size_t i = 0; i < 16; i++) {
        auto nibble = [](char c) -> int {
            if (c >= '0' && c <= '9')
                return c - '0';
            if (c >= 'A' && c <= 'F')
                return c - 'A' + 10;
            return 0;
        };
        guid[15 - i] = (char)((nibble(hex[2 * i]) << 4) | nibble(hex[2 * i + 1]));
    }
    return guid;
}

static UINT8 xorBytes(const std::string & data, const size_t size)
{
    UINT8 value = 0;
    for (size_t i = 0; i < size; i++)
        value ^= (UINT8)data[i];
    return value;
}

static std::string pfsNameInfo(const std::string & guid, const std::string & name)
{
    std::string info(DELL_PFS_INFO_SIZE, '\0');
    put(info, 0, 1, 4);
    info.replace(4, 16, guid);
    std::string nameHeader(DELL_PFS_NAME_SIZE, '\0');
    put(nameHeader, 0, 1, 2);
    nameHeader[8] = 'N';
    put(nameHeader, 0x0C, name.size(), 2);
    std::string utf16;
    for (size_t i = 0; i < name.size(); i++) {
        utf16 += name[i];
        utf16 += '\0';
    }
    return info + nameHeader + utf16 + std::string(2, '\0');
}

static std::string pfsEntry(const std::string & guid, const std::string & data, const std::string & metadata)
{
    std::string entry(DELL_PFS_ENTRY_R1_SIZE, '\0');
    entry.replace(0, 16, guid);
    put(entry, 0x10, 1, 4);
    entry[0x14] = 'N';
    put(entry, 0x18, 1, 2);
    put(entry, 0x28, data.size(), 4);
    put(entry, 0x30, metadata.size(), 4);
    return entry + data + metadata;
}

static std::string pfsVolume(const std::vector<std::string> & entries)
{
    std::string payload;
    for (size_t i = 0; i < entries.size(); i++)
        payload += entries[i];
    std::string header(DELL_PFS_VOLUME_HEADER_SIZE, '\0');
    header.replace(0, 8, "PFS.HDR.");
    put(header, 8, 1, 4);
    put(header, 12, payload.size(), 4);
    std::string footer(DELL_PFS_VOLUME_FOOTER_SIZE, '\0');
    put(footer, 0, payload.size(), 4);
    const UINT32 crc = (UINT32)~crc32(0, reinterpret_cast<const Bytef*>(payload.data()), (uInt)payload.size());
    put(footer, 4, crc, 4);
    footer.replace(8, 8, "PFS.FTR.");
    return header + payload + footer;
}

static std::string pfsZlibSection(const std::string & volume)
{
    uLongf compressedSize = compressBound((uLong)volume.size());
    std::string compressed(compressedSize, '\0');
    if (compress2(reinterpret_cast<Bytef*>(&compressed[0]), &compressedSize,
                  reinterpret_cast<const Bytef*>(volume.data()), (uLong)volume.size(), 9)
        != Z_OK)
        return std::string();
    compressed.resize(compressedSize);

    std::string header(DELL_PFS_ZLIB_HEADER_SIZE, '\0');
    put(header, 0, compressed.size(), 4);
    header[4] = (char)0xAA;
    header.replace(5, DELL_PFS_SECTION_SIGNATURE.size(),
                   std::string(DELL_PFS_SECTION_SIGNATURE.constData(), (size_t)DELL_PFS_SECTION_SIGNATURE.size()));
    header[15] = (char)xorBytes(header, 15);

    std::string footer(DELL_PFS_ZLIB_FOOTER_SIZE, '\0');
    put(footer, 0, compressed.size(), 4);
    footer.replace(4, DELL_PFS_FOOTER_SIGNATURE.size(),
                   std::string(DELL_PFS_FOOTER_SIGNATURE.constData(), (size_t)DELL_PFS_FOOTER_SIGNATURE.size()));
    footer[15] = (char)xorBytes(footer, 15);
    return header + compressed + footer;
}

static UModelIndex findText(const TreeModel & model, const UINT8 type, const std::string & text,
                            const UModelIndex & index = UModelIndex())
{
    if (index.isValid() && model.type(index) == type && str(model.text(index)) == text)
        return index;
    for (int i = 0; i < model.rowCount(index); i++) {
        const UModelIndex found = findText(model, type, text, model.index(i, 0, index));
        if (found.isValid())
            return found;
    }
    return UModelIndex();
}

TEST_CASE("A Dell PFS zlib section holds its volume, entries and metadata")
{
    const std::string bios = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x')))));
    const std::string firmwareGuid(16, '\x5A');
    const std::string nameInfoGuid = pfsGuid("E0717CE3A9BB25824B9F0DC8FD041960");

    std::string metadata(DELL_PFS_METADATA_SIZE, '\0');
    metadata.replace(0, 13, "1234,5678,END");
    metadata.replace(501, 8, "BIOS.bin");

    const std::string volume = pfsVolume(
        std::vector<std::string>({ pfsEntry(nameInfoGuid, pfsNameInfo(firmwareGuid, "BIOS.bin"), std::string()),
                                   pfsEntry(firmwareGuid, bios, metadata) }));
    const std::string section = pfsZlibSection(volume);
    REQUIRE(!section.empty());
    const UByteArray image = toBytes(std::string("MZ") + std::string(0x3E, '\0') + section);

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    CHECK(countSubtype(model, Types::Capsule, Subtypes::VendorUpdateCapsule) == 1);
    CHECK(countItems(model, Types::DellPfsSection) == 1);
    CHECK(countItems(model, Types::DellPfsVolume) == 1);
    CHECK(countSubtype(model, Types::DellPfsEntry, Subtypes::PfsEntryBase) == 2);
    CHECK(countSubtype(model, Types::DellPfsEntry, Subtypes::PfsEntryMetadata) == 1);

    const UModelIndex entry = findText(model, Types::DellPfsEntry, "BIOS.bin");
    REQUIRE(entry.isValid());
    CHECK(str(model.info(entry)).find("Model IDs: 1234,5678,END") != std::string::npos);
    CHECK(countItems(model, Types::Volume) == 1);
    CHECK(countItems(model, Types::File) == 1);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("A bare Dell PFS volume is parsed without the zlib section")
{
    const std::string volume = pfsVolume(
        std::vector<std::string>(1, pfsEntry(std::string(16, '\x33'), std::string(64, 'd'), std::string())));
    const UByteArray image = toBytes(volume);

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    CHECK(countItems(model, Types::DellPfsVolume) == 1);
    CHECK(countSubtype(model, Types::DellPfsEntry, Subtypes::PfsEntryBase) == 1);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

static std::string fromHex(const std::string & hex)
{
    std::string bytes(hex.size() / 2, '\0');
    for (size_t i = 0; i < bytes.size(); i++) {
        auto nibble = [](char c) -> int {
            if (c >= '0' && c <= '9')
                return c - '0';
            if (c >= 'A' && c <= 'F')
                return c - 'A' + 10;
            if (c >= 'a' && c <= 'f')
                return c - 'a' + 10;
            return 0;
        };
        bytes[i] = (char)((nibble(hex[2 * i]) << 4) | nibble(hex[2 * i + 1]));
    }
    return bytes;
}

static std::string sfxTinyArchive()
{
    return fromHex(
        "377abcaf271c00046860544458000000000000005200000000000000f09f3b46245f49464c41534842494f53494d4700"
        "40000000400000005aa5f00f000000000000000000000000000000000000000000000000000000000000000000000000"
        "0000000000000000000000000000000000000000000000000104060001095800070b01000101000c5800080a0107c5c3"
        "18000005011119006900730066006c006100730068002e00620069006e00000019020000140a0100dfdfd35e8e8add01"
        "150601002080a4810000");
}

TEST_CASE("An Insyde iFdPacker SFX is unpacked and its iFlash image parsed")
{
    const std::string archive = sfxTinyArchive();
    const std::string prefix = std::string("MZ") + std::string(0x3E, '\0');
    const UByteArray image = toBytes(prefix + ";!@InstallEnd@!\r\n" + archive);

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    CHECK(countSubtype(model, Types::Capsule, Subtypes::VendorUpdateCapsule) == 1);
    CHECK(countItems(model, Types::InsydeSfx) == 1);
    CHECK(countItems(model, Types::InsydeSfxFile) == 1);
    CHECK(countSubtype(model, Types::Capsule, Subtypes::InsydeIflashCapsule) == 1);
    const UModelIndex sfx = findItem(model, Types::InsydeSfx, 0xFF);
    REQUIRE(sfx.isValid());
    CHECK(model.compressed(sfx));
    CHECK_FALSE(model.hasEmptyUncompressedData(sfx));
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("An obfuscated Insyde iFdPacker SFX is deobfuscated before unpacking")
{
    const std::string archive = sfxTinyArchive();
    std::string obfuscated = archive;
    for (size_t i = 0; i < obfuscated.size(); i++) {
        const UINT8 byte = (UINT8)obfuscated[i];
        obfuscated[i] = (char)(byte & 0x80 ? ((byte & 0x7F) << 1) | 1 : byte << 1);
    }
    const UByteArray image =
        toBytes(std::string("MZ") + std::string(0x3E, '\0') + ";!@InstallEnd@!\r\n" + obfuscated);

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    CHECK(countItems(model, Types::InsydeSfx) == 1);
    CHECK(countItems(model, Types::InsydeSfxFile) == 1);
    CHECK(countSubtype(model, Types::Capsule, Subtypes::InsydeIflashCapsule) == 1);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("Replacing a section inside an LZMA GUIDed volume recompresses it")
{
    const std::string inner = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x')))));
    const std::string innerSections = ffsSection(EFI_SECTION_FIRMWARE_VOLUME_IMAGE, inner);
    const std::string compressed = lzmaCompressData(innerSections);
    REQUIRE(!compressed.empty());
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        1,
        ffsFile(0x77, EFI_FV_FILETYPE_FREEFORM,
                guidedSection(EFI_GUIDED_SECTION_LZMA, EFI_GUIDED_SECTION_PROCESSING_REQUIRED, compressed)))));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    CHECK(countItems(model, Types::Volume) == 2);
    const UModelIndex section = findItem(model, Types::Section, EFI_SECTION_RAW);
    REQUIRE(section.isValid());

    FfsOperations operations(&model);
    UByteArray replacement(32, 'l');
    REQUIRE(operations.replace(section, replacement, REPLACE_MODE_BODY) == U_SUCCESS);

    FfsBuilder builder(&model);
    UByteArray built;
    REQUIRE(builder.build(model.index(0, 0), built) == U_SUCCESS);
    CHECK(built.size() == image.size());

    TreeModel builtModel;
    FfsParser builtParser(&builtModel);
    REQUIRE(builtParser.parse(built) == U_SUCCESS);
    CHECK(countItems(builtModel, Types::Volume) == 2);
    const UModelIndex builtSection = findItem(builtModel, Types::Section, EFI_SECTION_RAW);
    REQUIRE(builtSection.isValid());
    CHECK(builtModel.body(builtSection) == UByteArray(32, 'l'));
}

TEST_CASE("Replacing a section inside an LZMA compressed volume recompresses it")
{
    const std::string inner = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x')))));
    const std::string innerSections = ffsSection(EFI_SECTION_FIRMWARE_VOLUME_IMAGE, inner);
    const std::string compressed = lzmaCompressData(innerSections);
    REQUIRE(!compressed.empty());

    std::string sectionHeader(9, '\0');
    put(sectionHeader, 0, 9 + compressed.size(), 3);
    sectionHeader[3] = EFI_SECTION_COMPRESSION;
    put(sectionHeader, 4, innerSections.size(), 4);
    sectionHeader[8] = EFI_CUSTOMIZED_COMPRESSION;
    const UByteArray image = toBytes(ffsVolume(
        std::vector<std::string>(1, ffsFile(0x44, EFI_FV_FILETYPE_FREEFORM, sectionHeader + compressed))));

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    CHECK(countItems(model, Types::Volume) == 2);
    const UModelIndex section = findItem(model, Types::Section, EFI_SECTION_RAW);
    REQUIRE(section.isValid());

    FfsOperations operations(&model);
    UByteArray replacement(32, 'w');
    REQUIRE(operations.replace(section, replacement, REPLACE_MODE_BODY) == U_SUCCESS);

    FfsBuilder builder(&model);
    UByteArray built;
    REQUIRE(builder.build(model.index(0, 0), built) == U_SUCCESS);
    CHECK(built.size() == image.size());

    TreeModel builtModel;
    FfsParser builtParser(&builtModel);
    REQUIRE(builtParser.parse(built) == U_SUCCESS);
    CHECK(countItems(builtModel, Types::Volume) == 2);
    const UModelIndex builtSection = findItem(builtModel, Types::Section, EFI_SECTION_RAW);
    REQUIRE(builtSection.isValid());
    CHECK(builtModel.body(builtSection) == UByteArray(32, 'w'));
}

// A Dell PKG of one 7zXZ section: a TAR with a text file, a bare PFS volume and a CAB that holds another PFS
static std::string dellPkgTestImage()
{
    return fromHex(
        "4a554e4b4a554e4b4a554e4b4a554e4b72135500000000000000000000000000ac0100000100000044454c4c00000000"
        "6d64352d69732d6e6f742d646566696efd377a585a000004e6d6b4460200210116000000742fe5a3e027ff016b5d0039"
        "1948486afea3a21dca7d6078fa0c702e6978a5ee5bace25f921c43760739fb3740abc01beb6ce712925d0770a5eab2d6"
        "d970bfe736e08a9d8d36f7fcbcb374c7de4aa3f8f8a9cd105540f063c34777999b1b28cdefea499913b177f1f7cfbc43"
        "a42ee943ba107b91b8ac08c3d1191a846618cb58f38a46f3bcc5d420ac95d221ca58f0178f65aa94ce193f4680fa702d"
        "4e3767d243ccb2c8dcadc842ab8885b75ea9ae518f289c5941052bd8cf53cd20050c3dbc2fbe3d59bf855cb8eb652b9a"
        "77597db2a901668dfd6f07c4f843a43fb87bf391e9275d87315c52f88f264b93ed8117470eca2fe77ae4b408880cbc4b"
        "7959db06f966eabb57dbcbf9a70d7027fb2b697b6e2edfbb64166eef3d4b33a7de19ecf67ea2907e9f976e6dbec0b1ca"
        "ea0692721b132b40b294dc878c30150a8090e697e53ca64301c2cc61a1f4a19115d41cfa6d52674b3ec78f52f7b1b176"
        "659aa57c3df538be5a8a7ee300611863cde16a506e970069520000005b968f5bce5899df0001870380500000e612a506"
        "b1c467fb020000000004595a545241494c545241494c545241494c54");
}

TEST_CASE("A Dell PKG section is decompressed to a TAR and its PFS images are parsed")
{
    const UByteArray image = toBytes(dellPkgTestImage());

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    CHECK(countSubtype(model, Types::Capsule, Subtypes::VendorUpdateCapsule) == 3);
    CHECK(countItems(model, Types::DellPkgSection) == 1);
    CHECK(countSubtype(model, Types::DellPkgFile, Subtypes::PkgTarHeader) == 3);
    CHECK(countSubtype(model, Types::DellPkgFile, Subtypes::PkgTarFile) == 3);
    CHECK(countSubtype(model, Types::DellPkgFile, Subtypes::PkgCabFile) == 1);
    CHECK(countItems(model, Types::DellPfsVolume) == 2);
    CHECK(countSubtype(model, Types::DellPfsEntry, Subtypes::PfsEntryBase) == 4);

    const UModelIndex section = findItem(model, Types::DellPkgSection, 0xFF);
    REQUIRE(section.isValid());
    CHECK(model.compressed(section));
    CHECK_FALSE(model.hasEmptyUncompressedData(section));

    // The CAB file item is the parent of its member, and it carries the decompressed members
    const UModelIndex member = findText(model, Types::DellPkgFile, "inner.bin");
    REQUIRE(member.isValid());
    const UModelIndex cab = member.parent();
    REQUIRE(cab.isValid());
    CHECK(model.compressed(cab));
    CHECK_FALSE(model.hasEmptyUncompressedData(cab));
    CHECK(ParserInvariants(&model).verify(image).empty());

    // The LVFS/FWUPD CAB flavour of a section differs in the first header byte only
    UByteArray lvfsImage = image;
    lvfsImage[0x10] = (char)0x73;
    TreeModel lvfsModel;
    FfsParser lvfsParser(&lvfsModel);
    REQUIRE(lvfsParser.parse(lvfsImage) == U_SUCCESS);
    CHECK(countItems(lvfsModel, Types::DellPkgSection) == 1);
    CHECK(ParserInvariants(&lvfsModel).verify(lvfsImage).empty());
}
