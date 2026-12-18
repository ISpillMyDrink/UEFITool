/* controller_firmware_tests.cpp

 Copyright (c) 2026, Nikolaj Schlej. All rights reserved.
 This program and the accompanying materials
 are licensed and made available under the terms and conditions of the BSD License
 which accompanies this distribution.  The full text of the license may be found at
 http://opensource.org/licenses/bsd-license.php

 THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
 WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

 Tests of what the parsers of controller firmware share.
 */

#include <string>
#include <vector>

#include "../../../tests/unit/image_helpers.h"
#include "../../../tests/unit/unit_tests.h"
#include "../../ffsparser.h"
#include "../../parserinvariants.h"
#include "../../treemodel.h"
#include "../../types.h"
#include "../uefi/uefi_file.h"
#include "../uefi/uefi_section.h"
#include "controller_firmware.h"

namespace {

TEST_SUITE_BEGIN("controller_firmware");

TEST_CASE("The texts in SMSC controller firmware tell its kind, chip and compile date")
{
    std::string firmware = smscControllerFirmware();
    const std::string code =
        std::string("**EC ") + '\0' + "Jul 14 2026" + '\0' + "\nCompile time: %s" + '\0' + "MEC1322";
    firmware.replace(0x250, code.size(), code);
    const UByteArray image = toBytes(ffsVolume(std::vector<std::string>(), 0x1000) + firmware);
    TreeModel model;
    FfsParser parser(&model);
    REQUIRE(parser.parse(image) == U_SUCCESS);
    const UModelIndex item = firstItem(model, Types::EmbeddedControllerFirmware);
    REQUIRE(item.isValid());
    CHECK(model.subtype(item) == Subtypes::SmscControllerFirmware);
    CHECK(model.text(item) == UString("MEC1322"));
    CHECK(str(model.info(item))
              .find("Flags: 020300h\nKind: Embedded controller\n"
                    "Chip: Microchip MEC1322\nCompile date: Jul 14 2026\nLoad address")
          != std::string::npos);
}

TEST_CASE("A BIOS padding block with an ENE or Microchip EC marker is labelled as EC firmware")
{
    const std::string volume = ffsVolume(std::vector<std::string>(
        1, ffsFile(0x22, EFI_FV_FILETYPE_FREEFORM, ffsSection(EFI_SECTION_RAW, std::string(32, 'x')))));
    for (int variant = 0; variant < 2; variant++) {
        CAPTURE(variant);
        std::string padding(0x100, '\xFF');
        const std::string marker = variant == 0 ? "ENE Technology Inc V2.07" : "MCHP EC V3.10";
        const UString expectedName = variant == 0 ? UString("ENE EC firmware") : UString("Microchip EC firmware");
        const std::string expectedVersion = variant == 0 ? "Version: 2.07" : "Version: 3.10";
        padding.replace(0, marker.size(), marker);
        TreeModel model;
        FfsParser parser(&model);
        REQUIRE(parser.parse(toBytes(padding + volume)) == U_SUCCESS);
        const UModelIndex ecPadding = firstItem(model, Types::Padding);
        REQUIRE(ecPadding.isValid());
        CHECK(model.name(ecPadding) == expectedName);
        CHECK(str(model.info(ecPadding)).find(expectedVersion) != std::string::npos);
    }
}

TEST_SUITE_END();

TEST_CASE("Every kind of controller has an item type of its own, and its maker is the subtype")
{
    const struct {
        UINT8 type;
        const char* name;
    } kinds[] = {
        { Types::ControllerFirmware, "Controller firmware" },
        { Types::EmbeddedControllerFirmware, "Embedded controller firmware" },
        { Types::SuperIoFirmware, "Super I/O firmware" },
        { Types::KeyboardControllerFirmware, "Keyboard controller firmware" },
        { Types::UsbControllerFirmware, "USB controller firmware" },
        { Types::UsbcControllerFirmware, "USB-C controller firmware" },
        { Types::ChipsetFirmware, "Chipset firmware" },
    };
    for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
        CAPTURE(i);
        CHECK(isControllerFirmware(kinds[i].type));
        CHECK(str(itemTypeToUString(kinds[i].type)) == kinds[i].name);
        CHECK(str(itemSubtypeToUString(kinds[i].type, Subtypes::IteControllerFirmware)) == "ITE");
        CHECK(str(itemSubtypeToUString(kinds[i].type, Subtypes::ControllerFirmwareLoader)) == "Loader");
    }
    CHECK(!isControllerFirmware(Types::ControllerDirectory));
    CHECK(!isControllerFirmware(Types::Padding));
}

}
