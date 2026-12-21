/* ffsreport_tests.cpp

 Copyright (c) 2026, Nikolaj Schlej. All rights reserved.
 This program and the accompanying materials
 are licensed and made available under the terms and conditions of the BSD License
 which accompanies this distribution.  The full text of the license may be found at
 http://opensource.org/licenses/bsd-license.php

 THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
 WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

 Identity fields and item comparison from the report helpers.
 */

#include <string>
#include <vector>

#include "image_helpers.h"
#include "unit_tests.h"
#include "../../common/ffsreport.h"
#include "../../common/ffsparser.h"
#include "../../common/formats/uefi/uefi_file.h"
#include "../../common/formats/uefi/uefi_section.h"
#include "../../common/treemodel.h"
#include "../../common/types.h"

namespace {

std::string smbiosStrings(const std::vector<std::string> & strings)
{
    std::string result;
    for (size_t i = 0; i < strings.size(); i++)
        result += strings[i] + std::string(1, '\0');
    result += std::string(1, '\0');
    return result;
}

std::string smbiosBlob()
{
    std::string zero(0x1A, '\0');
    zero[1] = 0x1A;
    zero[4] = 1;
    zero[5] = 2;
    zero[8] = 3;
    const std::string zeroStrings = smbiosStrings({ "VendorX", "VersionY", "DateZ" });

    std::string one(0x1B, '\0');
    one[0] = 1;
    one[1] = 0x1B;
    one[4] = 1;
    one[5] = 2;
    one[6] = 3;
    one[7] = 4;
    for (int i = 0; i < 16; i++)
        one[8 + i] = (char)(0x10 + i);
    one[0x19] = 5;
    one[0x1A] = 6;
    const std::string oneStrings =
        smbiosStrings({ "MfgX", "ProductX", "VersionZ", "Serial-X", "SKU-X", "Family-X" });

    const std::string structures = zero + zeroStrings + one + oneStrings;
    std::string entry(0x1F, '\0');
    entry.replace(0, 4, "_SM_");
    entry[5] = 0x1F;
    entry.replace(0x10, 5, "_DMI_");
    put(entry, 0x16, structures.size(), 2);
    return entry + structures;
}

std::string msdmTable(const std::string & key)
{
    std::string table(0x55, '\0');
    table.replace(0, 4, "MSDM");
    put(table, 4, 0x55, 4);
    table.replace(0x38, key.size(), key);
    return table;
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

    TreeModel gbeModel;
    const UByteArray mac("\x00\x11\x22\x33\x44\x55", 6);
    gbeModel.addItem(0, Types::Region, Subtypes::GbeRegion, UString("GbE region"), UString(), UString(),
                     UByteArray(), mac, UByteArray(), Fixed);
    const std::vector<IdentityField> gbeFields = findIdentityFields(gbeModel);
    bool macFound = false;
    for (size_t i = 0; i < gbeFields.size(); i++) {
        if (gbeFields[i].category == "Network" && gbeFields[i].value == "00:11:22:33:44:55")
            macFound = true;
    }
    CHECK(macFound);

    std::string bogus(0x60, '\0');
    bogus.replace(0, 4, "_SM_");
    bogus[5] = 0x1F;
    bogus[0x1F] = 0;
    bogus[0x20] = 0x12;
    bogus[0x1F + 4] = 1;
    bogus[0x1F + 0x12] = 0x01;
    TreeModel bogusModel;
    bogusModel.addItem(0, Types::Padding, Subtypes::DataPadding, UString("Padding"), UString(), UString(),
                       UByteArray(), toBytes(bogus), UByteArray(), Fixed);
    CHECK(findIdentityFields(bogusModel).empty());
}

TEST_CASE("Identity fields in bytes of a compressed leaf are found without an image offset")
{
    TreeModel model;
    const UModelIndex root =
        model.addItem(0, Types::Section, EFI_SECTION_COMPRESSION, UString("Compressed"), UString(), UString(),
                      UByteArray(), toBytes("compressed bytes"), UByteArray(), Fixed);
    REQUIRE(root.isValid());
    model.setUncompressedData(root, toBytes("decompressed bytes"));
    model.setCompressed(root, true);
    const UModelIndex leaf =
        model.addItem(0, Types::Section, EFI_SECTION_RAW, UString("Raw section"), UString(), UString(),
                      UByteArray(), toBytes(msdmTable("ABCDEFGHIJKLMNOPQRSTUVWXY")), UByteArray(), Fixed, root);
    REQUIRE(leaf.isValid());
    REQUIRE(model.compressed(leaf));

    const std::vector<IdentityField> fields = findIdentityFields(model);
    bool found = false;
    for (size_t i = 0; i < fields.size(); i++) {
        if (fields[i].category == "Windows" && str(fields[i].value) == "ABCDE-FGHIJ-KLMNO-PQRST-UVWXY")
            found = !fields[i].hasOffset;
    }
    CHECK(found);
}

TEST_CASE("Comparing two images lists changed, moved, added and removed items")
{
    const UByteArray left = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x'))))));
    const UByteArray changedRight = toBytes(ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'y'))))));
    TreeModel leftModel;
    TreeModel changedModel;
    FfsParser leftParser(&leftModel);
    FfsParser changedParser(&changedModel);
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
    int movedCount = 0;
    int addedCount = 0;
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

}
