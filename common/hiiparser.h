/* hiiparser.h

Copyright (c) 2026, Nikolaj Schlej. All rights reserved.
This program and the accompanying materials
are licensed and made available under the terms and conditions of the BSD License
which accompanies this distribution.  The full text of the license may be found at
http://opensource.org/licenses/bsd-license.php.

THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

*/

#ifndef HIIPARSER_H
#define HIIPARSER_H

#include <map>
#include <vector>

#include "basetypes.h"
#include "ubytearray.h"
#include "ustring.h"

// A small HII/IFR reader for the setup forms and the questions they ask. It deliberately stops at the
// information a variable editor needs: varstores, questions, options, defaults and visibility scopes.
namespace Hii {

// IFR opcodes used here
enum Opcode : UINT8 {
    FormOp = 0x01,
    SubtitleOp = 0x02,
    TextOp = 0x03,
    OneOfOp = 0x05,
    CheckBoxOp = 0x06,
    NumericOp = 0x07,
    PasswordOp = 0x08,
    OneOfOptionOp = 0x09,
    SuppressIfOp = 0x0A,
    ActionOp = 0x0C,
    ResetButtonOp = 0x0D,
    FormSetOp = 0x0E,
    RefOp = 0x0F,
    EqIdValOp = 0x12,
    EqIdIdOp = 0x13,
    EqIdValListOp = 0x14,
    AndOp = 0x15,
    OrOp = 0x16,
    NotOp = 0x17,
    RuleOp = 0x18,
    GrayOutIfOp = 0x19,
    DateOp = 0x1A,
    TimeOp = 0x1B,
    StringOp = 0x1C,
    DisableIfOp = 0x1E,
    OrderedListOp = 0x23,
    VarStoreOp = 0x24,
    VarStoreNameValueOp = 0x25,
    VarStoreEfiOp = 0x26,
    EndOp = 0x29,
    RuleRefOp = 0x3F,
    QuestionRef1Op = 0x40,
    Uint8Op = 0x42,
    Uint16Op = 0x43,
    Uint32Op = 0x44,
    Uint64Op = 0x45,
    TrueOp = 0x46,
    FalseOp = 0x47,
    SecurityOp = 0x60,
};

enum ScopeKind : UINT8 {
    SuppressScope = 1,
    GrayOutScope,
    DisableScope,
};

enum VisibilityState : UINT8 {
    Visible = 0,
    GrayedOut,
    UnconditionallyHidden,
    ConditionallyHidden,
    Disabled,
    UnknownVisibility,
};

enum ValueType : UINT8 {
    ValueTypeNumeric = 0,
    ValueTypeCheckBox,
    ValueTypeOneOf,
    ValueTypeString,
    ValueTypePassword,
    ValueTypeOther,
};

struct Option {
    UString text;
    UINT16 textId;
    UINT64 value;
    UINT8 type;
    bool isDefault;

    Option() : textId(0), value(0), type(0), isDefault(false) { }
};

// The postfix expression tree of one SuppressIf/GrayOutIf/DisableIf scope. Unknown ops stay in the tree and
// evaluate to "unknown", so an incomplete parser never turns a hidden entry into a visible one.
struct Expression {
    UINT8 op;
    UINT16 questionId;
    UINT16 questionId2;
    std::vector<UINT16> values;
    UINT64 constant;
    std::vector<Expression> operands;

    Expression() : op(0), questionId(0), questionId2(0), constant(0) { }
};

struct Scope {
    ScopeKind kind;
    Expression expression;

    Scope() : kind(SuppressScope) { }
};

struct Question {
    UINT8 opcode;
    UINT8 valueType;
    UINT16 questionId;
    UINT16 varStoreId;
    UINT16 varStoreInfo;
    UINT8 flags;
    UINT32 valueSize;
    UINT64 minValue;
    UINT64 maxValue;
    UINT64 step;
    UINT16 promptId;
    UINT16 helpId;
    UINT16 targetFormId;
    UINT32 ifrOffset;
    UString prompt;
    UString help;
    UString varName;
    std::vector<Option> options;
    std::vector<Scope> scopes;
    UString formSetGuid;
    UString formSetTitle;
    UString formTitle;
    UINT16 formId;
    UString varStoreGuid;
    UString varStoreName;
    UINT32 varStoreSize;
    UINT32 varStoreAttributes;
    bool varStoreNameValue;

    Question()
        : opcode(0),
          valueType(ValueTypeOther),
          questionId(0),
          varStoreId(0),
          varStoreInfo(0),
          flags(0),
          valueSize(0),
          minValue(0),
          maxValue(0),
          step(0),
          promptId(0),
          helpId(0),
          targetFormId(0),
          ifrOffset(0),
          formId(0),
          varStoreSize(0),
          varStoreAttributes(0),
          varStoreNameValue(false)
    { }
};

struct VarStore {
    UINT16 id;
    UINT32 size;
    UINT32 attributes;
    UString guid;
    UString name;
    bool nameValue;

    VarStore() : id(0), size(0), attributes(0), nameValue(false) { }
};

struct Form {
    UINT16 id;
    UString title;

    Form() : id(0) { }
};

struct FormSet {
    UString guid;
    UString title;
    std::vector<Form> forms;
};

struct Database {
    UString listGuid;
    UINT32 listOffset;
    UINT32 listLength;
    UString language;
    UString error;
    std::vector<VarStore> varStores;
    std::vector<FormSet> formSets;
    std::vector<Question> questions;
    std::map<UINT16, UString> strings;

    Database() : listOffset(0), listLength(0) { }
};

struct Visibility {
    VisibilityState state;
    bool unconditional;
    UString expression;
    UString reason;

    Visibility() : state(Visible), unconditional(false) { }
};

// Finds HII forms packages in a PE32 body or a raw section body. The scan validates the package header and the
// FormSet opcode, so a random FormSet inside code does not become a setup module.
USTATUS findFormPackages(const UByteArray & data, std::vector<UINT32> & offsets);

// Parses one forms package found by findFormPackages, using the best string package of the same body.
USTATUS parseFormPackage(const UByteArray & data, const UINT32 offset, Database & database);

// Reads the current value of a question from the body of its varstore. Name/value stores are resolved through
// the question's resolved variable name; a value that cannot be read returns false and stays unknown.
bool readQuestionValue(const Question & question, const std::map<UINT16, UByteArray> & storeBodies,
                       UINT64 & value);

// Evaluates every scope that encloses a question. A true DisableIf wins over SuppressIf, which wins over
// GrayOutIf, matching EDK II's EXPRESS_RESULT order. An expression with an unknown operand keeps the result
// unknown, never visible.
Visibility evaluateVisibility(const Question & question, const std::map<UINT16, UINT64> & values,
                              const std::map<UINT16, UString> & prompts);

// Tries a single change of each question that occurs in the scopes, and returns the first one that makes the
// item visible (or at least less restricted). An unconditionally suppressed item says no variable can help.
UString suggestVisibility(const Question & question, const std::map<UINT16, UINT64> & values,
                          const std::map<UINT16, UString> & prompts,
                          const std::map<UINT16, const Question*> & questions);

UString questionKindName(const UINT8 opcode);
UString scopeKindName(const ScopeKind kind);
UString formatValue(const Question & question, const UINT64 value);
UString expressionText(const Expression & expression, const std::map<UINT16, UString> & prompts);

} // namespace Hii

#endif // HIIPARSER_H
