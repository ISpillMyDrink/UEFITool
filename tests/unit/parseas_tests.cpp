/* parseas_tests.cpp

 Copyright (c) 2026, Nikolaj Schlej. All rights reserved.
 This program and the accompanying materials
 are licensed and made available under the terms and conditions of the BSD License
 which accompanies this distribution.  The full text of the license may be found at
 http://opensource.org/licenses/bsd-license.php

 THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
 WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

 Forced parsing of a buffer as one chosen structure.
 */

#include <string>

#include "image_helpers.h"
#include "unit_tests.h"
#include "../../common/ffsparser.h"
#include "../../common/parserinvariants.h"
#include "../../common/treemodel.h"
#include "../../common/types.h"

namespace {

TEST_CASE("A buffer can be parsed as a structure the automatic detection misses")
{
    std::string gbe(0x1000, '\0');
    const UINT8 mac[6] = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55 };
    gbe.replace(0, 6, std::string(mac, mac + 6));
    gbe[0x0A] = 0x21;
    gbe[0x0B] = 0x01;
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

    TreeModel badModel;
    FfsParser badParser(&badModel);
    CHECK(badParser.parseAs(bytes, 0xFF) == U_INVALID_PARAMETER);
}

}
