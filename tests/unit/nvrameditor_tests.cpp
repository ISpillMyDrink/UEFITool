/* nvrameditor_tests.cpp

 Copyright (c) 2026, Nikolaj Schlej. All rights reserved.
 This program and the accompanying materials
 are licensed and made available under the terms and conditions of the BSD License
 which accompanies this distribution.  The full text of the license may be found at
 http://opensource.org/licenses/bsd-license.php

 THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
 WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

 A synthetic tree with a live and a default VSS variable, which pins the offset chain and the copy choice
 without depending on a real NVRAM store.
 */

#include <string>
#include <vector>

#include "unit_tests.h"
#include "../../common/nvrameditor.h"
#include "../../common/types.h"

namespace {

static const char* kGuid = "AABBCCDD-EEFF-0011-2233-445566778899";

static UModelIndex addVariable(TreeModel & model, const UModelIndex & parent, const UINT32 offset,
                               const UINT32 headerSize, const UINT32 bodySize, const char* text)
{
    UByteArray header(headerSize, '\0');
    UByteArray body(bodySize, '\0');
    UString info = UString("Variable GUID: ")
        + UString(kGuid)
        + UString("\nAttributes: 7h (NonVolatile, BootService, Runtime)\nState: 3Fh");
    return model.addItem(offset, Types::VssEntry, 0, UString("VSS entry"), UString(text), info, header, body,
                         UByteArray(), Fixed, parent);
}

TEST_CASE("NVRAM editor finds live and default copies and patches the right relative offset")
{
    TreeModel model;
    const UModelIndex volume =
        model.addItem(0, Types::Volume, Subtypes::NvramVolume, UString("Volume"), UString(), UString(),
                      UByteArray(8, '\0'), UByteArray(32, '\0'), UByteArray(), Fixed);
    REQUIRE(volume.isValid());
    const UModelIndex store =
        model.addItem(8, Types::VssStore, 0, UString("VSS store"), UString(), UString(), UByteArray(16, '\0'),
                      UByteArray(16, '\0'), UByteArray(), Fixed, volume);
    REQUIRE(store.isValid());
    const UModelIndex live = addVariable(model, store, 16, 8, 4, "Setup");
    REQUIRE(live.isValid());

    const UModelIndex defaults =
        model.addItem(0, Types::File, 0, UString("File"), UString("StdDefaults"), UString(), UByteArray(8, '\0'),
                      UByteArray(32, '\0'), UByteArray(), Fixed);
    const UModelIndex defaultStore =
        model.addItem(8, Types::VssStore, 0, UString("VSS store"), UString(), UString(), UByteArray(16, '\0'),
                      UByteArray(16, '\0'), UByteArray(), Fixed, defaults);
    const UModelIndex defaultVariable = addVariable(model, defaultStore, 16, 8, 4, "Setup");
    REQUIRE(defaultVariable.isValid());

    std::vector<UString> messages;
    const std::vector<NvramVariable> variables = NvramEditor::collect(&model, &messages);
    REQUIRE(variables.size() == 2);
    CHECK(messages.empty());
    CHECK(variables[0].guid == UString(kGuid));
    CHECK(variables[0].bodySize == 4);
    CHECK(variables[0].offsetInTarget == 16);
    CHECK(variables[0].headerSize == 8);
    CHECK(!variables[0].isDefault);
    CHECK(variables[1].isDefault);

    UByteArray body;
    NvramVariable chosen;
    REQUIRE(NvramEditor::findBody(&model, variables, UString(kGuid), UString("Setup"), 4, body, &chosen));
    CHECK(!chosen.isDefault);
    CHECK(body.size() == 4);

    std::vector<NvramPatch> patches;
    UByteArray value(1, (char)0x5A);
    REQUIRE(NvramEditor::buildPatches(&model, variables, UString(kGuid), UString("Setup"), 4, 1, value, false,
                                      patches, messages)
            == U_SUCCESS);
    REQUIRE(patches.size() == 1);
    REQUIRE(patches[0].body.size() == 32);
    CHECK(patches[0].body.at(25) == 0x5A);
    CHECK(patches[0].copies == 1);

    patches.clear();
    REQUIRE(NvramEditor::buildPatches(&model, variables, UString(kGuid), UString("Setup"), 4, 1, value, true,
                                      patches, messages)
            == U_SUCCESS);
    CHECK(patches.size() == 2);
    CHECK(patches[0].copies + patches[1].copies == 2);

    patches.clear();
    CHECK(NvramEditor::buildPatches(&model, variables, UString(kGuid), UString("Setup"), 4, 4, value, false,
                                    patches, messages)
          == U_ITEM_NOT_FOUND);
}

}
