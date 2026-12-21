/* ffsbuilder_tests.cpp

 Copyright (c) 2026, Nikolaj Schlej. All rights reserved.
 This program and the accompanying materials
 are licensed and made available under the terms and conditions of the BSD License
 which accompanies this distribution.  The full text of the license may be found at
 http://opensource.org/licenses/bsd-license.php

 THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
 WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

 Editing and rebuilding FFS images, with the operations the GUI uses.
 */

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "image_helpers.h"
#include "unit_tests.h"
#include "../../common/compression/tiano.h"
#include "../../common/ffsbuilder.h"
#include "../../common/ffsparser.h"
#include "../../common/formats/intel/intel_fit.h"
#include "../../common/formats/intel/intel_image.h"
#include "../../common/formats/uefi/uefi_capsule.h"
#include "../../common/formats/uefi/uefi_file.h"
#include "../../common/formats/uefi/uefi_section.h"
#include "../../common/parserinvariants.h"
#include "../../common/resolver.h"
#include "../../common/third-party/LZMA/LzmaCompress.h"
#include "../../common/third-party/zlib/zlib.h"
#include "../../common/treemodel.h"
#include "../../common/types.h"
#include "../../common/utility.h"

namespace {

std::string ffsFileGuid(const std::string & guid, const UINT8 type, const std::string & body)
{
    return ffsFileWithGuid(guid, type, body);
}

UModelIndex findItem(const TreeModel & model, const UINT8 type, const UINT8 subtype,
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

UModelIndex findFileGuid(const TreeModel & model, const std::string & guid,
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

bool hasBuilderMessage(const FfsBuilder & builder, const std::string & text)
{
    const std::vector<Message> messages = builder.getMessages();
    for (size_t i = 0; i < messages.size(); i++)
        if (str(messages[i].text).find(text) != std::string::npos)
            return true;
    return false;
}

std::string intelMicrocodeUpdate(const size_t totalSize = 0x60)
{
    std::string update(totalSize, '\0');
    put(update, 0, 1, 4);
    put(update, 4, 1, 4);
    put(update, 8, 0x2024, 2);
    update[10] = 0x01;
    update[11] = 0x01;
    put(update, 12, 0x306A0, 4);
    put(update, 20, 1, 4);
    put(update, 24, 0x22, 4);
    put(update, 28, totalSize - 0x30, 4);
    put(update, 32, totalSize, 4);
    UINT32 sum = 0;
    for (size_t i = 0; i < update.size(); i += 4)
        sum += (UINT32)(UINT8)update[i]
            | ((UINT32)(UINT8)update[i + 1] << 8)
            | ((UINT32)(UINT8)update[i + 2] << 16)
            | ((UINT32)(UINT8)update[i + 3] << 24);
    put(update, 16, (UINT32)(0 - sum), 4);
    return update;
}

std::string fitTableWithMicrocode(const UINT64 address)
{
    std::string fit(0x20, '\0');
    fit.replace(0, 8, "_FIT_   ");
    put(fit, 8, 2, 4);
    put(fit, 12, 0x0100, 2);
    fit[14] = (char)0x80;
    put(fit, 0x10, address, 8);
    put(fit, 0x18, 0, 4);
    put(fit, 0x1C, 0x0100, 2);
    fit[0x1E] = 0x01;
    fit[0x1F] = 0;
    fit[15] = 0;
    fit[15] = (char)calculateChecksum8(reinterpret_cast<const UINT8*>(fit.data()), (UINT32)fit.size());
    return fit;
}

std::string gbeBank(const UINT8 macLast)
{
    std::string bank(0x800, '\0');
    const UINT8 mac[6] = { 0x00, 0x11, 0x22, 0x33, 0x44, macLast };
    bank.replace(0, sizeof(mac), std::string(mac, mac + sizeof(mac)));
    bank[0x0A] = 0x21;
    bank[0x0B] = 0x01;
    put(bank, 0x1A, 0x15B8, 2);
    UINT16 sum = 0;
    for (size_t i = 0; i < 0x7E; i += 2)
        sum = (UINT16)(sum + ((UINT8)bank[i] | ((UINT8)bank[i + 1] << 8)));
    put(bank, 0x7E, (UINT16)(0xBABA - sum), 2);
    return bank;
}

std::string intelImageWithGbeRegion()
{
    std::string image(0x3000, '\xFF');
    image.replace(0x10, 4, "\x5A\xA5\xF0\x0F", 4);
    put(image, 0x14, 3 | (0x54 << 16) | (2 << 24), 4);
    put(image, 0x18, 4, 4);
    put(image, 0x540, 0, 2);
    put(image, 0x544, 2, 2);
    put(image, 0x546, 2, 2);
    put(image, 0x54C, 1, 2);
    put(image, 0x54E, 1, 2);
    std::string invalidBank = gbeBank(0x66);
    put(invalidBank, 0x7E, 0, 2);
    image.replace(0x1000, 0x1000, gbeBank(0x55) + invalidBank);
    const std::string bios = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x')))));
    image.replace(0x2000, bios.size(), bios);
    return image;
}

std::string intelImageWithEcRegion()
{
    std::string image(0x4000, '\xFF');
    image.replace(0x10, 4, "\x5A\xA5\xF0\x0F", 4);
    put(image, 0x14, 3 | (0x54 << 16) | (3 << 24), 4);
    put(image, 0x18, 4, 4);
    image[0x32] = 2;
    put(image, 0x540, 0, 2);
    put(image, 0x544, 1, 2);
    put(image, 0x546, 1, 2);
    put(image, 0x55C, 3, 2);
    put(image, 0x55E, 3, 2);
    put(image, 0x560, 2, 2);
    put(image, 0x562, 2, 2);
    const std::string bios = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x')))));
    image.replace(0x1000, bios.size(), bios);
    image.replace(0x2000, 0x1000, std::string(0x1000, 'E'));
    image.replace(0x3000, 0x1000, intelMicrocodeUpdate() + std::string(0x1000 - 0x60, '\xFF'));
    return image;
}

std::string tianoCompressData(const std::string & input)
{
    const UByteArray stream = tianoCompress(toBytes(input), COMPRESSION_ALGORITHM_TIANO);
    return std::string(stream.constData(), (size_t)stream.size());
}

std::string tianoSection(const std::string & data)
{
    const std::string compressed = tianoCompressData(data);
    std::string header(9, '\0');
    put(header, 0, 9 + compressed.size(), 3);
    header[3] = (char)EFI_SECTION_COMPRESSION;
    put(header, 4, data.size(), 4);
    header[8] = (char)EFI_STANDARD_COMPRESSION;
    return header + compressed;
}

std::string lzmaCompressData(const std::string & input)
{
    UINT32 size = 0;
    const UINT8* data = reinterpret_cast<const UINT8*>(input.data());
    if (LzmaCompress(data, (UINT32)input.size(), NULL, &size, 1U << 24) != U_BUFFER_TOO_SMALL)
        return std::string();
    std::string output(size, '\0');
    if (LzmaCompress(data, (UINT32)input.size(), reinterpret_cast<UINT8*>(&output[0]), &size, 1U << 24)
        != U_SUCCESS)
        return std::string();
    output.resize(size);
    return output;
}

std::string guidedSection(const UByteArray & guid, const UINT16 attributes, const std::string & body)
{
    std::string header(24, '\0');
    put(header, 0, 24 + body.size(), 3);
    header[3] = (char)EFI_SECTION_GUID_DEFINED;
    header.replace(4, 16, std::string(guid.constData(), (size_t)guid.size()));
    put(header, 20, 24, 2);
    put(header, 22, attributes, 2);
    return header + body;
}

std::string gzipData(const std::string & body)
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
    if (status == Z_STREAM_END)
        return compressed;
    return std::string();
}

std::string zlibData(const std::string & body)
{
    uLongf size = compressBound((uLong)body.size());
    std::string compressed(size, '\0');
    if (compress2(reinterpret_cast<Bytef*>(&compressed[0]), &size, reinterpret_cast<const Bytef*>(body.data()),
                  (uLong)body.size(), 9)
        != Z_OK)
        return std::string();
    compressed.resize(size);
    return compressed;
}

std::string compressedGuidedSection(const UByteArray & guid, const std::string & body, const bool amdHeader)
{
    std::string compressed = gzipData(body);
    if (amdHeader)
        compressed = zlibData(body);
    UINT32 amdHeaderSize = 0;
    if (amdHeader)
        amdHeaderSize = (UINT32)sizeof(EFI_AMD_ZLIB_SECTION_HEADER);
    const UINT32 dataOffset = 4 + (UINT32)sizeof(EFI_GUID_DEFINED_SECTION) + amdHeaderSize;
    std::string section(dataOffset, '\0');
    put(section, 0, dataOffset + compressed.size(), 3);
    section[3] = (char)EFI_SECTION_GUID_DEFINED;
    section.replace(4, 16, std::string(guid.constData(), (size_t)guid.size()));
    put(section, 20, 4 + sizeof(EFI_GUID_DEFINED_SECTION), 2);
    put(section, 22, EFI_GUIDED_SECTION_PROCESSING_REQUIRED, 2);
    if (amdHeader)
        put(section, 4 + sizeof(EFI_GUID_DEFINED_SECTION) + 0x14, compressed.size(), 4);
    return section + compressed;
}

UINT16 gbeTestSum(const UByteArray & data, const UINT32 offset)
{
    UINT32 sum = 0;
    for (UINT32 word = 0; word < 0x40; word++)
        sum += (UINT8)data[(int)(offset + word * 2)] | ((UINT32)(UINT8)data[(int)(offset + word * 2 + 1)] << 8);
    return (UINT16)sum;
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

TEST_CASE("The builder moves FIT entries with the microcode they point at")
{
    std::string ucodeGuid(16, '\x44');
    std::string fillerGuid(16, '\x44');
    std::string fitGuid(16, '\x44');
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
    const UModelIndex openedFiller = findFileGuid(model, fillerGuid);
    REQUIRE(openedFiller.isValid());
    const UINT64 oldAddress = referencesOf(model, fitEntry(model, 1))[0].value;

    FfsBuilder plainBuilder(&model);
    UByteArray unchanged;
    REQUIRE(plainBuilder.build(model.index(0, 0), unchanged) == U_SUCCESS);
    CHECK(unchanged == toBytes(raw));
    CHECK_FALSE(hasBuilderMessage(plainBuilder, "Moved the FIT entries"));

    FfsOperations operations(&model);
    UByteArray newFiller = toBytes(std::string(0x220, 'f'));
    REQUIRE(operations.replace(openedFiller, newFiller, REPLACE_MODE_BODY) == U_SUCCESS);

    FfsBuilder builder(&model);
    UByteArray built;
    REQUIRE(builder.build(model.index(0, 0), built) == U_SUCCESS);
    CHECK(hasBuilderMessage(builder, "Moved the FIT entries"));

    TreeModel verified;
    FfsParser verifiedParser(&verified);
    REQUIRE(verifiedParser.parse(built) == U_SUCCESS);
    CHECK_FALSE(hasMessage(verifiedParser, "invalid FIT table checksum"));
    const UModelIndex newUcode = findFileGuid(verified, ucodeGuid);
    REQUIRE(newUcode.isValid());
    const UINT64 expectedAddress =
        verifiedParser.getAddressDiff() + verified.base(newUcode) + verified.headerSize(newUcode);
    const std::vector<REFERENCE_RECORD> fitReferences = referencesOf(verified, fitEntry(verified, 1));
    REQUIRE(fitReferences.size() == 1);
    CHECK(fitReferences[0].value == expectedAddress);
    CHECK(fitReferences[0].value != oldAddress);
    const UModelIndex newVtf = findFileGuid(verified, vtfGuid);
    REQUIRE(newVtf.isValid());
    ReferenceTarget pointerTarget;
    const std::vector<REFERENCE_RECORD> pointers = referencesOf(verified, newVtf);
    REQUIRE(pointers.size() == 1);
    REQUIRE(resolveReference(&verified, newVtf, pointers[0], pointerTarget));
    CHECK(pointerTarget.item == firstItem(verified, Types::IntelFit));
    CHECK(ParserInvariants(&verified).verify(built).empty());

    TreeModel direct;
    FfsParser directParser(&direct);
    REQUIRE(directParser.parse(toBytes(raw)) == U_SUCCESS);
    const UModelIndex directUcode = findFileGuid(direct, ucodeGuid);
    REQUIRE(directUcode.isValid());
    FfsOperations directOps(&direct);
    UByteArray bigger = toBytes(intelMicrocodeUpdate(0x80));
    REQUIRE(directOps.replace(directUcode, bigger, REPLACE_MODE_BODY) == U_SUCCESS);
    FfsBuilder directBuilder(&direct);
    UByteArray directBuilt;
    REQUIRE(directBuilder.build(direct.index(0, 0), directBuilt) == U_SUCCESS);
    TreeModel directVerified;
    FfsParser directVerifiedParser(&directVerified);
    REQUIRE(directVerifiedParser.parse(directBuilt) == U_SUCCESS);
    CHECK_FALSE(hasMessage(directVerifiedParser, "invalid FIT table checksum"));
    CHECK(referencesOf(directVerified, fitEntry(directVerified, 1))[0].value == oldAddress);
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
    CHECK(built.indexOf(UByteArray(32, 'y')) == originalSecondData);

    TreeModel builtModel;
    FfsParser builtParser(&builtModel);
    REQUIRE(builtParser.parse(built) == U_SUCCESS);
    CHECK(ParserInvariants(&builtModel).verify(built).empty());
}

TEST_CASE("A Zlib GUIDed section is recompressed after an edit")
{
    const std::string inner = ffsSection(EFI_SECTION_RAW, std::string(64, 'z'));
    const UByteArray image = toBytes(ffsVolume(
        std::vector<std::string>(1,
                                 ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM,
                                         compressedGuidedSection(EFI_GUIDED_SECTION_ZLIB_AMD, inner, true)))));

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
    CHECK_FALSE(hasMessage(builtParser, "compression failed"));
    CHECK_FALSE(hasMessage(builtParser, "compressed size"));
    const UModelIndex builtRaw = findItem(builtModel, Types::Section, EFI_SECTION_RAW);
    REQUIRE(builtRaw.isValid());
    CHECK(builtModel.body(builtRaw) == replacement);
    CHECK(ParserInvariants(&builtModel).verify(built).empty());
}

TEST_CASE("A GZip GUIDed section is recompressed after an edit")
{
    const std::string inner = ffsSection(EFI_SECTION_RAW, std::string(64, 'g'));
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(
        1,
        ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, compressedGuidedSection(EFI_GUIDED_SECTION_GZIP, inner, false)))));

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
    CHECK_FALSE(hasMessage(builtParser, "compression failed"));
    const UModelIndex builtRaw = findItem(builtModel, Types::Section, EFI_SECTION_RAW);
    REQUIRE(builtRaw.isValid());
    CHECK(builtModel.body(builtRaw) == replacement);
    CHECK(ParserInvariants(&builtModel).verify(built).empty());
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

TEST_CASE("A region without a parser of its own can be replaced")
{
    const UByteArray image = toBytes(intelImageWithEcRegion());

    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex ec = findItem(model, Types::Region, Subtypes::EcRegion);
    REQUIRE(ec.isValid());

    FfsOperations operations(&model);
    UByteArray replacement(0x1000, 'Z');
    REQUIRE(operations.replace(ec, replacement, REPLACE_MODE_AS_IS) == U_SUCCESS);
    const UModelIndex replaced = operations.getLastReplacement();
    REQUIRE(replaced.isValid());
    CHECK(model.subtype(replaced) == Subtypes::EcRegion);
    REQUIRE(model.rowCount(replaced) == 1);
    CHECK(model.offset(model.index(0, 0, replaced)) == 0);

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

TEST_CASE("Erasing a section keeps the zero erase polarity of its volume")
{
    const std::string raw(32, 'x');
    std::string file = ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, raw));
    file[23] = 0x04; // DATA_VALID with erase polarity 0
    std::string volume = ffsVolume(std::vector<std::string>(1, file));
    stateErasePolarity0(volume);
    const size_t fileEnd = 0x48 + file.size();
    for (size_t i = fileEnd; i < volume.size(); i++)
        volume[i] = '\0';

    const UByteArray image = toBytes(volume);
    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex section = findItem(model, Types::Section, EFI_SECTION_RAW);
    REQUIRE(section.isValid());
    const UINT32 sectionOffset = model.base(section);
    const UINT32 sectionSize = model.fullSize(section);

    FfsOperations operations(&model);
    REQUIRE(operations.erase(section) == U_SUCCESS);
    FfsBuilder builder(&model);
    UByteArray built;
    REQUIRE(builder.build(model.index(0, 0), built) == U_SUCCESS);
    CHECK(built.size() == image.size());
    bool allZero = true;
    for (UINT32 i = 0; i < sectionSize; i++)
        allZero = allZero && built.at((int)(sectionOffset + i)) == '\0';
    CHECK(allZero);
    TreeModel builtModel;
    FfsParser builtParser(&builtModel);
    REQUIRE(builtParser.parse(built) == U_SUCCESS);
    CHECK(ParserInvariants(&builtModel).verify(built).empty());
}

TEST_CASE("A file that padded its last section keeps that padding when rebuilt")
{
    const std::string body = ffsSection(EFI_SECTION_RAW, std::string(5, 'x')) + std::string(3, '\0');
    const UByteArray image =
        toBytes(ffsVolume(std::vector<std::string>(1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, body))));
    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex section = findItem(model, Types::Section, EFI_SECTION_RAW);
    const UModelIndex file = findItem(model, Types::File, 0xFF);
    REQUIRE(section.isValid());
    REQUIRE(file.isValid());
    const UINT32 originalFileSize = model.fullSize(file);

    FfsOperations operations(&model);
    UByteArray replacement = toBytes(std::string(5, 'y'));
    REQUIRE(operations.replace(section, replacement, REPLACE_MODE_BODY) == U_SUCCESS);
    FfsBuilder builder(&model);
    UByteArray built;
    REQUIRE(builder.build(model.index(0, 0), built) == U_SUCCESS);

    TreeModel builtModel;
    FfsParser builtParser(&builtModel);
    REQUIRE(builtParser.parse(built) == U_SUCCESS);
    const UModelIndex builtFile = findItem(builtModel, Types::File, 0xFF);
    const UModelIndex builtSection = findItem(builtModel, Types::Section, EFI_SECTION_RAW);
    REQUIRE(builtFile.isValid());
    REQUIRE(builtSection.isValid());
    CHECK(builtModel.fullSize(builtFile) == originalFileSize);
    CHECK(builtModel.body(builtSection) == toBytes(std::string(5, 'y')));
    CHECK(ParserInvariants(&builtModel).verify(built).empty());
}

TEST_CASE("Replacing a section inside a compressed volume recompresses it")
{
    const std::string inner = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x')))));
    const std::string innerSections = ffsSection(EFI_SECTION_FIRMWARE_VOLUME_IMAGE, inner);
    const UByteArray image = toBytes(ffsVolume(
        std::vector<std::string>(1, ffsFile(0x33, EFI_FV_FILETYPE_FREEFORM, tianoSection(innerSections)))));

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
    const UModelIndex builtSection = findItem(builtModel, Types::Section, EFI_SECTION_RAW);
    REQUIRE(builtSection.isValid());
    CHECK(builtModel.body(builtSection) == replacement);
    CHECK(ParserInvariants(&builtModel).verify(built).empty());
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
    CHECK(builtModel.body(builtSection) == replacement);
    CHECK(ParserInvariants(&builtModel).verify(built).empty());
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
    CHECK(builtModel.body(builtSection) == replacement);
    CHECK(ParserInvariants(&builtModel).verify(built).empty());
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
    sectionHeader[3] = (char)EFI_SECTION_COMPRESSION;
    put(sectionHeader, 4, innerSections.size(), 4);
    sectionHeader[8] = (char)EFI_CUSTOMIZED_COMPRESSION;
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
    CHECK(builtModel.body(builtSection) == replacement);
    CHECK(ParserInvariants(&builtModel).verify(built).empty());
}

}
