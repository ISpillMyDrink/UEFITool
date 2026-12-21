/* vendor_update_tests.cpp

 Copyright (c) 2026, Nikolaj Schlej. All rights reserved.
 This program and the accompanying materials
 are licensed and made available under the terms and conditions of the BSD License
 which accompanies this distribution.  The full text of the license may be found at
 http://opensource.org/licenses/bsd-license.php

 THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
 WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

 The tests of the vendor update containers.
 */

#include <cstddef>
#include <string>
#include <vector>

#include "../../../tests/unit/image_helpers.h"
#include "../../../tests/unit/unit_tests.h"
#include "../../ffsparser.h"
#include "../../parserinvariants.h"
#include "../../treemodel.h"
#include "../../third-party/zlib/zlib.h"
#include "../../types.h"
#include "../uefi/uefi_file.h"
#include "../uefi/uefi_section.h"
#include "vendor_update.h"

namespace {

TEST_SUITE_BEGIN("vendor_update");

static void putUcpChecksum(std::string & data, const size_t offset, const size_t size)
{
    UINT32 sum = 0;
    for (size_t i = 0; i + 1 < size; i += 2)
        sum += (UINT8)data[offset + i] | ((UINT8)data[offset + i + 1] << 8);
    if (size & 1)
        sum += (UINT8)data[offset + size - 1];
    put(data, offset + 8, (UINT16)(0 - sum), 2);
}

TEST_CASE("An Insyde iFlash file wraps its BIOS image and keeps its tag")
{
    const std::string volume = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(16, 'x')))));
    std::string file(INSYDE_IFLASH_HEADER_SIZE + volume.size(), '\0');
    file.replace(0, 8, "$_IFLASH");
    file.replace(8, 8, "BIOSIMG_");
    put(file, 0x10, volume.size(), 4);
    put(file, 0x14, volume.size(), 4);
    file.replace(INSYDE_IFLASH_HEADER_SIZE, volume.size(), volume);

    const UByteArray image = toBytes(file);
    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex capsule = firstItem(model, Types::Capsule);
    REQUIRE(capsule.isValid());
    CHECK(model.subtype(capsule) == Subtypes::InsydeIflashCapsule);
    CHECK(model.text(capsule) == UString("BIOSIMG"));
    const std::string info = str(model.info(capsule));
    CHECK(info.find("Image tag: BIOSIMG") != std::string::npos);
    CHECK(info.find("Image size: ") != std::string::npos);
    CHECK(countItems(model, Types::Volume) == 1);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("An AMI BIOS Guard PFAT update holds its block, script and data")
{
    const size_t headerSize = sizeof(AMI_PFAT_HEADER) + AMI_PFAT_HEADER_TEXT.size();
    const size_t scriptSize = 8;
    const size_t dataSize = 16;
    std::string file(headerSize + INTEL_BIOS_GUARD_HEADER_SIZE + scriptSize + dataSize, '\0');
    put(file, 0, headerSize, 4);
    file.replace(8, 8, "_AMIPFAT");
    file.replace(sizeof(AMI_PFAT_HEADER), AMI_PFAT_HEADER_TEXT.size(), AMI_PFAT_HEADER_TEXT.constData());

    const size_t block = headerSize;
    put(file, block + 0, 1, 2); // Version major
    put(file, block + 0x1C, scriptSize, 4);
    put(file, block + 0x20, dataSize, 4);
    file.replace(block + INTEL_BIOS_GUARD_HEADER_SIZE, scriptSize, std::string(scriptSize, 's'));
    file.replace(block + INTEL_BIOS_GUARD_HEADER_SIZE + scriptSize, dataSize, std::string(dataSize, 'd'));

    const UByteArray image = toBytes(file);
    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex capsule = firstItem(model, Types::Capsule);
    REQUIRE(capsule.isValid());
    CHECK(model.subtype(capsule) == Subtypes::AmiPfatCapsule);
    CHECK(countItems(model, Types::PfatBlock) == 3);
    CHECK(ParserInvariants(&model).verify(image).empty());
}

static std::string biosGuardBlockData(const std::string & data)
{
    const std::string script(8, 's');
    std::string header(INTEL_BIOS_GUARD_HEADER_SIZE, '\0');
    put(header, 0, 1, 2);
    put(header, 0x18, 1, 2);
    put(header, 0x1C, script.size(), 4);
    put(header, 0x20, data.size(), 4);
    return header + script + data;
}

TEST_CASE("A PFAT update assembles its primary files into the full SPI image as a derived view")
{
    const std::string title(AMI_PFAT_HEADER_TEXT.constData(), AMI_PFAT_HEADER_TEXT.size());
    const std::string text = title + "\n0 0 1;DESC\n0 0 1;BIOS\n";
    const size_t headerSize = sizeof(AMI_PFAT_HEADER) + text.size();
    std::string descriptor(0x80000, '\0');
    descriptor.replace(0x10, 4, "\x5A\xA5\xF0\x0F", 4);
    const std::string bios(0x80000, 'B');
    std::string file(headerSize, '\0');
    put(file, 0, headerSize, 4);
    file.replace(8, 8, "_AMIPFAT");
    file.replace(sizeof(AMI_PFAT_HEADER), text.size(), text);
    file += biosGuardBlockData(descriptor) + biosGuardBlockData(bios);

    const UByteArray image = toBytes(file);
    TreeModel model;
    FfsParser parser(&model);
    parser.setVirtualViews(true);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex full = firstItem(model, Types::Image);
    REQUIRE(full.isValid());
    CHECK(model.subtype(full) == Subtypes::VirtualImage);
    CHECK(model.name(full) == UString("Full SPI image"));
    CHECK(model.compressed(full));
    CHECK(model.hasEmptyBody(full));
    const std::string expected = descriptor + bios;
    CHECK(model.uncompressedData(full) == UByteArray(expected.data(), (int)expected.size()));
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("An invalid Dell PFS entry leaves the rest as one padding item")
{
    const std::string payload("\xFF\xFF\xFF\xFF", 4);
    std::string file(DELL_PFS_VOLUME_HEADER_SIZE, '\0');
    file.replace(0, 8, "PFS.HDR.");
    put(file, 8, 1, 4);
    put(file, 0x0C, payload.size(), 4);
    file += payload;
    std::string footer(DELL_PFS_VOLUME_FOOTER_SIZE, '\0');
    put(footer, 0, payload.size(), 4);
    const UINT32 crc = (UINT32)~crc32(0, reinterpret_cast<const Bytef*>(payload.data()), (uInt)payload.size());
    put(footer, 4, crc, 4);
    footer.replace(8, 8, "PFS.FTR.");
    file += footer;

    const UByteArray image = toBytes(file);
    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    REQUIRE(countItems(model, Types::DellPfsVolume) == 1);
    CHECK(hasMessage(parser, "Dell PFS entry at offset 0h is invalid"));
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("A UCP module with an oversized compressed size is refused without allocation")
{
    const size_t payloadSize = 8;
    const size_t moduleSize = UCP_MODULE_FILE_HEADER_SIZE + payloadSize;
    const size_t totalSize = UCP_MODULE_HEADER_SIZE + moduleSize;
    std::string file(totalSize, '\0');
    file.replace(0, 4, "@UAF");
    put(file, 4, totalSize, 4);
    file.replace(UCP_MODULE_HEADER_SIZE, 4, "@UII");
    put(file, UCP_MODULE_HEADER_SIZE + 4, moduleSize, 4);
    put(file, UCP_MODULE_HEADER_SIZE + 0x10, 0x7FFFFFF0U, 4);
    put(file, UCP_MODULE_HEADER_SIZE + 0x14, 0x100, 4);
    file.replace(UCP_MODULE_HEADER_SIZE + UCP_MODULE_FILE_HEADER_SIZE, payloadSize, std::string(payloadSize, 'z'));
    putUcpChecksum(file, UCP_MODULE_HEADER_SIZE, moduleSize);
    putUcpChecksum(file, 0, totalSize);

    const UByteArray image = toBytes(file);
    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    CHECK(firstItem(model, Types::UcpModule).isValid());
    CHECK(hasMessage(parser, "Decompression of @UII module failed"));
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_CASE("An AMI UCP update holds its module, and a module with equal sizes is raw")
{
    const size_t containerHeader = UCP_MODULE_HEADER_SIZE;
    const std::string payload(8, 'p');
    const size_t moduleSize = UCP_MODULE_FILE_HEADER_SIZE + payload.size();
    const size_t totalSize = containerHeader + moduleSize;
    std::string file(totalSize, '\0');
    file.replace(0, 4, "@UAF");
    put(file, 4, totalSize, 4);
    file.replace(containerHeader, 4, "@UII");
    put(file, containerHeader + 4, moduleSize, 4);
    put(file, containerHeader + 0x10, payload.size(), 4);
    put(file, containerHeader + 0x14, payload.size(), 4);
    file.replace(containerHeader + UCP_MODULE_FILE_HEADER_SIZE, payload.size(), payload);
    putUcpChecksum(file, containerHeader, moduleSize);
    putUcpChecksum(file, 0, totalSize);

    const UByteArray image = toBytes(file);
    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex capsule = firstItem(model, Types::Capsule);
    REQUIRE(capsule.isValid());
    CHECK(model.subtype(capsule) == Subtypes::AmiUcpCapsule);
    const UModelIndex module = firstItem(model, Types::UcpModule);
    REQUIRE(module.isValid());
    CHECK(model.subtype(module) == Subtypes::UcpInfoModule);
    CHECK(model.text(module) == UString("@UII"));
    CHECK(ParserInvariants(&model).verify(image).empty());
}

TEST_SUITE_END();

}
