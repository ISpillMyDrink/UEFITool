/* hiiparser_tests.cpp

 Copyright (c) 2026, Nikolaj Schlej. All rights reserved.
 This program and the accompanying materials
 are licensed and made available under the terms and conditions of the BSD License
 which accompanies this distribution.  The full text of the license may be found at
 http://opensource.org/licenses/bsd-license.php

 THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
 WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

 A minimal HII forms package with a string package, two questions and both an unconditional and a conditional
 SuppressIf, which pins the IFR scope handling and the visibility evaluation.
 */

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "unit_tests.h"
#include "../../common/hiiparser.h"

namespace {

struct Bytes {
    std::vector<char> data;

    void u8(const UINT8 value) { data.push_back((char)value); }
    void u16(const UINT16 value)
    {
        u8((UINT8)value);
        u8((UINT8)(value >> 8));
    }
    void u24(const UINT32 value)
    {
        u8((UINT8)value);
        u8((UINT8)(value >> 8));
        u8((UINT8)(value >> 16));
    }
    void u32(const UINT32 value)
    {
        u16((UINT16)value);
        u16((UINT16)(value >> 16));
    }
    void bytes(const char* hex)
    {
        for (size_t i = 0; hex[i] && hex[i + 1]; i += 2) {
            unsigned value = 0;
            std::sscanf(std::string(hex + i, 2).c_str(), "%x", &value);
            u8((UINT8)value);
        }
    }
    void ascii(const char* text)
    {
        while (*text) {
            const UINT8 c = (UINT8)*text;
            text++;
            u8(c);
        }
    }
    void ucs2(const char* text)
    {
        while (*text) {
            const UINT16 c = (UINT16)(UINT8)*text;
            text++;
            u16(c);
        }
    }
    UByteArray array() const { return data.empty() ? UByteArray() : UByteArray(&data[0], (int)data.size()); }
};

static void patchU24(Bytes & bytes, const size_t offset, const UINT32 value)
{
    bytes.data[offset] = (char)value;
    bytes.data[offset + 1] = (char)(value >> 8);
    bytes.data[offset + 2] = (char)(value >> 16);
}

static void addString(Bytes & strings, const char* text)
{
    strings.u8(0x14); // EFI_HII_SIBT_STRING_UCS2
    strings.ucs2(text);
    strings.u16(0);
}

static UByteArray makeBody()
{
    Bytes body;

    // String package: the header is 0x34 bytes, then six UCS2 strings, then SIBT_END
    const size_t stringPackage = body.data.size();
    body.u24(0);
    body.u8(0x04);
    body.u32(0x34);
    body.u32(0x34);
    for (int i = 0; i < 32; i++)
        body.u8(0);
    body.u16(0);
    body.ascii("en-US");
    body.u8(0);
    addString(body, "Test Setup");
    addString(body, "Test Help");
    addString(body, "Test Form");
    addString(body, "Unconditional");
    addString(body, "Unconditional Help");
    addString(body, "Enabled");
    addString(body, "Disabled");
    addString(body, "Conditional");
    addString(body, "Conditional Help");
    body.u8(0);
    patchU24(body, stringPackage, (UINT32)(body.data.size() - stringPackage));

    // Forms package
    const size_t formsPackage = body.data.size();
    body.u24(0);
    body.u8(0x02);

    // FormSet with the minimum 23-byte body
    body.u8(Hii::FormSetOp);
    body.u8(0x17 | 0x80);
    body.bytes("112233445566778899AABBCCDDEEFF00");
    body.u16(1); // title
    body.u16(2); // help
    body.u8(0);

    // VarStore "Setup", id 1, 2 bytes
    body.u8(Hii::VarStoreOp);
    body.u8(28);
    body.bytes("AABBCCDDEEFF00112233445566778899");
    body.u16(1);
    body.u16(2);
    body.ascii("Setup");
    body.u8(0);

    // Form id 2, title string 3
    body.u8(Hii::FormOp);
    body.u8(6 | 0x80);
    body.u16(2);
    body.u16(3);

    // Unconditional question: OneOf qid 0x100 at varstore 1 offset 0
    body.u8(Hii::SuppressIfOp);
    body.u8(2 | 0x80);
    body.u8(Hii::TrueOp);
    body.u8(2);
    body.u8(Hii::OneOfOp);
    body.u8(17 | 0x80);
    body.u16(4); // prompt
    body.u16(5); // help
    body.u16(0x100);
    body.u16(1);
    body.u16(0);
    body.u8(0);
    body.u8(0x10); // numeric size 1
    body.u8(0);
    body.u8(1);
    body.u8(0);
    body.u8(Hii::OneOfOptionOp);
    body.u8(7);
    body.u16(6);
    body.u8(0x10); // default
    body.u8(0x00); // numeric 8
    body.u8(1);
    body.u8(Hii::OneOfOptionOp);
    body.u8(7);
    body.u16(7);
    body.u8(0);
    body.u8(0x00);
    body.u8(0);
    body.u8(Hii::EndOp);
    body.u8(2);
    body.u8(Hii::EndOp);
    body.u8(2);

    // Conditional question: CheckBox qid 0x101 at varstore 1 offset 1
    body.u8(Hii::SuppressIfOp);
    body.u8(2 | 0x80);
    body.u8(Hii::EqIdValOp);
    body.u8(6);
    body.u16(0x100);
    body.u16(1);
    body.u8(Hii::CheckBoxOp);
    body.u8(14 | 0x80);
    body.u16(8);
    body.u16(9);
    body.u16(0x101);
    body.u16(1);
    body.u16(1);
    body.u8(0);
    body.u8(0);
    body.u8(Hii::EndOp);
    body.u8(2);
    body.u8(Hii::EndOp);
    body.u8(2);

    body.u8(Hii::EndOp);
    body.u8(2);
    body.u8(Hii::EndOp);
    body.u8(2);
    body.u8(Hii::EndOp);
    body.u8(2);
    patchU24(body, formsPackage, (UINT32)(body.data.size() - formsPackage));

    return body.array();
}

TEST_CASE("HII forms package parsing resolves strings, varstores and scopes")
{
    const UByteArray body = makeBody();
    std::vector<UINT32> offsets;
    REQUIRE(Hii::findFormPackages(body, offsets) == U_SUCCESS);
    REQUIRE(offsets.size() == 1);

    Hii::Database database;
    REQUIRE(Hii::parseFormPackage(body, offsets[0], database) == U_SUCCESS);
    CHECK(str(database.language) == "en-US");
    REQUIRE(database.varStores.size() == 1);
    CHECK(str(database.varStores[0].name) == "Setup");
    CHECK(database.varStores[0].id == 1);
    CHECK(database.varStores[0].size == 2);
    REQUIRE(database.formSets.size() == 1);
    CHECK(str(database.formSets[0].title) == "Test Setup");
    REQUIRE(database.questions.size() == 2);

    const Hii::Question & first = database.questions[0];
    CHECK(str(first.prompt) == "Unconditional");
    CHECK(first.questionId == 0x100);
    CHECK(first.varStoreId == 1);
    CHECK(first.varStoreInfo == 0);
    CHECK(first.valueSize == 1);
    REQUIRE(first.options.size() == 2);
    CHECK(str(first.options[0].text) == "Enabled");
    CHECK(first.options[0].value == 1);
    CHECK(first.options[0].isDefault);
    CHECK(str(first.options[1].text) == "Disabled");

    const Hii::Question & second = database.questions[1];
    CHECK(str(second.prompt) == "Conditional");
    CHECK(second.questionId == 0x101);
    CHECK(second.varStoreInfo == 1);
    REQUIRE(second.scopes.size() == 1);
    CHECK(second.scopes[0].kind == Hii::SuppressScope);
}

TEST_CASE("visibility is unconditional for True and follows the varstore value otherwise")
{
    const UByteArray body = makeBody();
    std::vector<UINT32> offsets;
    REQUIRE(Hii::findFormPackages(body, offsets) == U_SUCCESS);
    Hii::Database database;
    REQUIRE(Hii::parseFormPackage(body, offsets[0], database) == U_SUCCESS);

    UByteArray store(2, '\0');
    store[0] = 0;
    store[1] = 0;
    std::map<UINT16, UByteArray> bodies;
    bodies[1] = store;
    std::map<UINT16, UINT64> values;
    std::map<UINT16, UString> prompts;
    for (size_t i = 0; i < database.questions.size(); i++) {
        prompts[database.questions[i].questionId] = database.questions[i].prompt;
        UINT64 value = 0;
        if (Hii::readQuestionValue(database.questions[i], bodies, value))
            values[database.questions[i].questionId] = value;
    }
    CHECK(values[0x100] == 0);
    CHECK(values[0x101] == 0);

    std::map<UINT16, const Hii::Question*> questionById;
    for (size_t i = 0; i < database.questions.size(); i++)
        questionById[database.questions[i].questionId] = &database.questions[i];

    const Hii::Visibility first = Hii::evaluateVisibility(database.questions[0], values, prompts);
    CHECK(first.state == Hii::UnconditionallyHidden);
    CHECK(first.unconditional);

    const Hii::Visibility second = Hii::evaluateVisibility(database.questions[1], values, prompts);
    CHECK(second.state == Hii::Visible);

    values[0x100] = 1;
    const Hii::Visibility changed = Hii::evaluateVisibility(database.questions[1], values, prompts);
    CHECK(changed.state == Hii::ConditionallyHidden);
    CHECK(str(changed.reason).find("SuppressIf") != std::string::npos);

    const UString hint = Hii::suggestVisibility(database.questions[1], values, prompts, questionById);
    CHECK(str(hint).find("Unconditional") != std::string::npos);
    CHECK(str(hint).find("Disabled") != std::string::npos);
    const UString unconditional = Hii::suggestVisibility(database.questions[0], values, prompts, questionById);
    CHECK(str(unconditional).find("Unconditionally") != std::string::npos);
}

TEST_CASE("DisableIf wins over SuppressIf, and a negated condition suggests its value")
{
    Hii::Question question;
    question.valueType = Hii::ValueTypeNumeric;
    question.valueSize = 1;
    question.minValue = 0;
    question.maxValue = 255;
    Hii::Scope suppress;
    suppress.kind = Hii::SuppressScope;
    suppress.expression.op = Hii::EqIdValOp;
    suppress.expression.questionId = 0x200;
    suppress.expression.constant = 1;
    Hii::Scope disable;
    disable.kind = Hii::DisableScope;
    disable.expression.op = Hii::EqIdValOp;
    disable.expression.questionId = 0x201;
    disable.expression.constant = 2;
    question.scopes.push_back(suppress);
    question.scopes.push_back(disable);

    std::map<UINT16, UINT64> values;
    values[0x200] = 1;
    values[0x201] = 2;
    std::map<UINT16, UString> prompts;
    prompts[0x200] = UString("First");
    prompts[0x201] = UString("Second");
    const Hii::Visibility disabled = Hii::evaluateVisibility(question, values, prompts);
    CHECK(disabled.state == Hii::Disabled);
    CHECK(str(disabled.reason).find("DisableIf") != std::string::npos);

    Hii::Question hidden;
    hidden.valueType = Hii::ValueTypeNumeric;
    hidden.valueSize = 1;
    hidden.minValue = 0;
    hidden.maxValue = 255;
    Hii::Scope notFive;
    notFive.kind = Hii::SuppressScope;
    notFive.expression.op = Hii::NotOp;
    Hii::Expression equalsFive;
    equalsFive.op = Hii::EqIdValOp;
    equalsFive.questionId = 0x202;
    equalsFive.constant = 5;
    notFive.expression.operands.push_back(equalsFive);
    hidden.scopes.push_back(notFive);
    Hii::Question controlling;
    controlling.valueType = Hii::ValueTypeNumeric;
    controlling.valueSize = 1;
    controlling.minValue = 0;
    controlling.maxValue = 255;
    controlling.prompt = UString("Mode");
    std::map<UINT16, const Hii::Question*> questions;
    questions[0x202] = &controlling;
    values[0x202] = 0;
    prompts[0x202] = UString("Mode");
    const Hii::Visibility conditional = Hii::evaluateVisibility(hidden, values, prompts);
    CHECK(conditional.state == Hii::ConditionallyHidden);
    const UString hint = Hii::suggestVisibility(hidden, values, prompts, questions);
    CHECK(str(hint).find("Change Mode to 5 to reveal it.") != std::string::npos);
}
}
