/* hiiparser.cpp

Copyright (c) 2026, Nikolaj Schlej. All rights reserved.
This program and the accompanying materials
are licensed and made available under the terms and conditions of the BSD License
which accompanies this distribution.  The full text of the license may be found at
http://opensource.org/licenses/bsd-license.php.

THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

*/

#include "hiiparser.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

#if defined(QT_CORE_LIB)
#include <QByteArray>
#endif

#include "bytereader.h"
#include "utility.h"

namespace Hii {

static bool readU8(const UByteArray & data, const UINT32 offset, UINT8 & value)
{
    if (offset >= (UINT32)data.size())
        return false;
    value = (UINT8)data.at(offset);
    return true;
}

static bool readU16(const UByteArray & data, const UINT32 offset, UINT16 & value)
{
    if ((UINT64)offset + 2 > (UINT64)data.size())
        return false;
    const ByteReader reader(data);
    return reader.read(offset, value);
}

static bool readU24(const UByteArray & data, const UINT32 offset, UINT32 & value)
{
    UINT8 b0, b1, b2;
    if (!readU8(data, offset, b0) || !readU8(data, offset + 1, b1) || !readU8(data, offset + 2, b2))
        return false;
    value = (UINT32)b0 | ((UINT32)b1 << 8) | ((UINT32)b2 << 16);
    return true;
}

static bool readU32(const UByteArray & data, const UINT32 offset, UINT32 & value)
{
    if ((UINT64)offset + 4 > (UINT64)data.size())
        return false;
    const ByteReader reader(data);
    return reader.read(offset, value);
}

static bool readU64(const UByteArray & data, const UINT32 offset, UINT64 & value)
{
    if ((UINT64)offset + 8 > (UINT64)data.size())
        return false;
    const ByteReader reader(data);
    return reader.read(offset, value);
}

static UString latin1(const UByteArray & data, const UINT32 offset, const UINT32 length)
{
    if (!length || (UINT64)offset + length > (UINT64)data.size())
        return UString();
    return uFromLatin1(data.constData() + offset, length);
}

static std::string uStringToStd(const UString & text)
{
#if defined(QT_CORE_LIB)
    const QByteArray bytes = text.toLocal8Bit();
    return std::string(bytes.constData(), (size_t)bytes.size());
#else
    return std::string(text.toLocal8Bit(), (size_t)text.length());
#endif
}

static UString asciiZ(const UByteArray & data, const UINT32 offset, const UINT32 end)
{
    UINT32 length = 0;
    while ((UINT64)offset + length < (UINT64)end
           && (UINT64)offset + length < (UINT64)data.size()
           && data.at(offset + length) != '\0')
        length++;
    return latin1(data, offset, length);
}

// The end of a UCS-2 string, which is the first pair of zero bytes. The data comes from the image, so a
// string with no terminator is cut at the package end instead of running into the next package.
static UINT32 ucs2End(const UByteArray & data, const UINT32 offset, const UINT32 end)
{
    UINT32 current = offset;
    while ((UINT64)current + 1 < (UINT64)end && (UINT64)current + 1 < (UINT64)data.size()) {
        if (data.at(current) == '\0' && data.at(current + 1) == '\0')
            return current;
        current += 2;
    }
    return end;
}

static UString ucs2String(const UByteArray & data, const UINT32 offset, const UINT32 end)
{
    const UINT32 stringEnd = ucs2End(data, offset, end);
    if (stringEnd <= offset)
        return UString();
    return uFromUcs2(data.constData() + offset, (size_t)(stringEnd - offset));
}

static UString guidString(const UByteArray & data, const UINT32 offset)
{
    if ((UINT64)offset + sizeof(EFI_GUID) > (UINT64)data.size())
        return UString();
    EFI_GUID guid;
    const ByteReader reader(data);
    if (!reader.read(offset, guid))
        return UString();
    return guidToUString(guid, false);
}

static bool isFormsOpcode(const UINT8 opcode)
{
    switch (opcode) {
        case OneOfOp:
        case CheckBoxOp:
        case NumericOp:
        case PasswordOp:
        case ActionOp:
        case RefOp:
        case DateOp:
        case TimeOp:
        case StringOp:
        case OrderedListOp: return true;
        default:            return false;
    }
}

static bool isExpressionOpcode(const UINT8 opcode)
{
    switch (opcode) {
        case EqIdValOp:
        case EqIdIdOp:
        case EqIdValListOp:
        case AndOp:
        case OrOp:
        case NotOp:
        case RuleRefOp:
        case QuestionRef1Op:
        case Uint8Op:
        case Uint16Op:
        case Uint32Op:
        case Uint64Op:
        case TrueOp:
        case FalseOp:
        case SecurityOp:     return true;
        default:             return false;
    }
}

static UINT32 valueSizeForType(const UINT8 type)
{
    switch (type) {
        case 0x00: // EFI_IFR_TYPE_NUM_SIZE_8
        case 0x04: // EFI_IFR_TYPE_BOOLEAN
            return 1;
        case 0x01: // EFI_IFR_TYPE_NUM_SIZE_16
        case 0x07: // EFI_IFR_TYPE_STRING, a string ID in an option
            return 2;
        case 0x02: // EFI_IFR_TYPE_NUM_SIZE_32
            return 4;
        case 0x03: // EFI_IFR_TYPE_NUM_SIZE_64
            return 8;
        default: return 0;
    }
}

static UINT32 numericSize(const UINT8 flags)
{
    switch (flags & 0x03) {
        case 0:  return 1;
        case 1:  return 2;
        case 2:  return 4;
        default: return 8;
    }
}

static UINT64 readNumeric(const UByteArray & data, const UINT32 offset, const UINT32 size)
{
    UINT64 value = 0;
    for (UINT32 i = 0; i < size; i++) {
        UINT8 byte = 0;
        if (!readU8(data, offset + i, byte))
            break;
        value |= (UINT64)byte << (8 * i);
    }
    return value;
}

static UString expressionOpcodeName(const UINT8 opcode)
{
    switch (opcode) {
        case EqIdValOp:      return UString("EqIdVal");
        case EqIdIdOp:       return UString("EqIdId");
        case EqIdValListOp:  return UString("EqIdValList");
        case AndOp:          return UString("And");
        case OrOp:           return UString("Or");
        case NotOp:          return UString("Not");
        case RuleRefOp:      return UString("RuleRef");
        case QuestionRef1Op: return UString("QuestionRef");
        case Uint8Op:
        case Uint16Op:
        case Uint32Op:
        case Uint64Op:       return UString("Value");
        case TrueOp:         return UString("True");
        case FalseOp:        return UString("False");
        case SecurityOp:     return UString("Security");
        default:             return usprintf("Op%02Xh", opcode);
    }
}

static UString questionName(const UINT16 questionId, const std::map<UINT16, UString> & prompts)
{
    const std::map<UINT16, UString>::const_iterator found = prompts.find(questionId);
    if (found != prompts.end() && !found->second.isEmpty())
        return found->second;
    return usprintf("Question %04Xh", questionId);
}

UString expressionText(const Expression & expression, const std::map<UINT16, UString> & prompts)
{
    switch (expression.op) {
        case TrueOp:    return UString("True");
        case FalseOp:   return UString("False");
        case EqIdValOp: {
            const UString name = questionName(expression.questionId, prompts);
            return name + usprintf(" == %u", (unsigned)expression.constant);
        }
        case EqIdIdOp: {
            return questionName(expression.questionId, prompts)
                + UString(" == ")
                + questionName(expression.questionId2, prompts);
        }
        case EqIdValListOp: {
            UString list;
            for (size_t i = 0; i < expression.values.size(); i++) {
                if (i)
                    list += UString(", ");
                list += usprintf("%u", (unsigned)expression.values[i]);
            }
            return questionName(expression.questionId, prompts) + UString(" in {") + list + UString("}");
        }
        case NotOp:
            if (!expression.operands.empty())
                return UString("Not (") + expressionText(expression.operands[0], prompts) + UString(")");
            return UString("Not (?)");
        case AndOp:
        case OrOp:  {
            const UString separator = expression.op == AndOp ? UString(" && ") : UString(" || ");
            UString text;
            for (size_t i = 0; i < expression.operands.size(); i++) {
                if (i)
                    text += separator;
                text += expressionText(expression.operands[i], prompts);
            }
            return expression.operands.size() > 1 ? UString("(") + text + UString(")") : text;
        }
        case QuestionRef1Op: return questionName(expression.questionId, prompts);
        case Uint8Op:
        case Uint16Op:
        case Uint32Op:
        case Uint64Op:       return usprintf("%u", (unsigned)expression.constant);
        default:             return expressionOpcodeName(expression.op);
    }
}

UString questionKindName(const UINT8 opcode)
{
    switch (opcode) {
        case OneOfOp:       return UString("One Of");
        case CheckBoxOp:    return UString("Check Box");
        case NumericOp:     return UString("Numeric");
        case PasswordOp:    return UString("Password");
        case StringOp:      return UString("String");
        case DateOp:        return UString("Date");
        case TimeOp:        return UString("Time");
        case OrderedListOp: return UString("Ordered List");
        case RefOp:         return UString("Reference");
        case ActionOp:      return UString("Action");
        default:            return usprintf("Opcode %02Xh", opcode);
    }
}

UString scopeKindName(const ScopeKind kind)
{
    switch (kind) {
        case SuppressScope: return UString("SuppressIf");
        case GrayOutScope:  return UString("GrayOutIf");
        default:            return UString("DisableIf");
    }
}

UString formatValue(const Question & question, const UINT64 value)
{
    for (size_t i = 0; i < question.options.size(); i++) {
        if (question.options[i].value == value)
            return question.options[i].text;
    }
    switch (question.valueType) {
        case ValueTypeCheckBox: return value ? UString("Enabled") : UString("Disabled");
        case ValueTypeString:
        case ValueTypePassword: return usprintf("(%u bytes)", (unsigned)question.valueSize);
        default:                return usprintf("%llu", (unsigned long long)value);
    }
}

static bool evaluateExpression(const Expression & expression, const std::map<UINT16, UINT64> & values,
                               bool & known, const UINT32 depth = 0)
{
    known = true;
    if (depth > 64) {
        known = false;
        return false;
    }
    switch (expression.op) {
        case TrueOp:    return true;
        case FalseOp:   return false;
        case EqIdValOp: {
            const std::map<UINT16, UINT64>::const_iterator found = values.find(expression.questionId);
            if (found == values.end()) {
                known = false;
                return false;
            }
            return found->second == expression.constant;
        }
        case EqIdValListOp: {
            const std::map<UINT16, UINT64>::const_iterator found = values.find(expression.questionId);
            if (found == values.end()) {
                known = false;
                return false;
            }
            return std::find(expression.values.begin(), expression.values.end(), (UINT16)found->second)
                != expression.values.end();
        }
        case EqIdIdOp: {
            const std::map<UINT16, UINT64>::const_iterator first = values.find(expression.questionId);
            const std::map<UINT16, UINT64>::const_iterator second = values.find(expression.questionId2);
            if (first == values.end() || second == values.end()) {
                known = false;
                return false;
            }
            return first->second == second->second;
        }
        case NotOp: {
            if (expression.operands.empty()) {
                known = false;
                return false;
            }
            bool operandKnown = true;
            const bool value = evaluateExpression(expression.operands[0], values, operandKnown, depth + 1);
            known = operandKnown;
            return !value;
        }
        case AndOp:
        case OrOp:  {
            bool result = expression.op == AndOp;
            for (size_t i = 0; i < expression.operands.size(); i++) {
                bool operandKnown = true;
                const bool value = evaluateExpression(expression.operands[i], values, operandKnown, depth + 1);
                if (!operandKnown)
                    known = false;
                if (expression.op == AndOp)
                    result = result && value;
                else
                    result = result || value;
            }
            return result;
        }
        case QuestionRef1Op: {
            const std::map<UINT16, UINT64>::const_iterator found = values.find(expression.questionId);
            if (found == values.end()) {
                known = false;
                return false;
            }
            return found->second != 0;
        }
        case Uint8Op:
        case Uint16Op:
        case Uint32Op:
        case Uint64Op: return expression.constant != 0;
        default:       known = false; return false;
    }
}

static Expression combineExpressions(const std::vector<Expression> & expressions)
{
    if (expressions.empty()) {
        Expression unknown;
        unknown.op = 0;
        return unknown;
    }
    if (expressions.size() == 1)
        return expressions[0];
    Expression combined;
    combined.op = OrOp;
    combined.operands = expressions;
    return combined;
}

static void pushExpression(std::vector<Expression> & stack, const Expression & expression)
{
    if (expression.op == AndOp || expression.op == OrOp) {
        if (stack.size() < 2)
            return;
        Expression node;
        node.op = expression.op;
        node.operands.push_back(std::move(stack[stack.size() - 2]));
        node.operands.push_back(std::move(stack[stack.size() - 1]));
        stack.pop_back();
        stack.pop_back();
        stack.push_back(std::move(node));
        return;
    }
    if (expression.op == NotOp) {
        if (stack.empty())
            return;
        Expression node;
        node.op = NotOp;
        node.operands.push_back(std::move(stack.back()));
        stack.pop_back();
        stack.push_back(std::move(node));
        return;
    }
    stack.push_back(expression);
}

struct ScopeFrame {
    bool visibility;
    ScopeKind kind;
    bool collecting;
    std::vector<Expression> expressions;
    int questionIndex;

    ScopeFrame() : visibility(false), kind(SuppressScope), collecting(false), questionIndex(-1) { }
};

static void stopCollecting(std::vector<ScopeFrame> & frames)
{
    for (size_t i = 0; i < frames.size(); i++) {
        if (frames[i].visibility)
            frames[i].collecting = false;
    }
}

static int currentQuestion(const std::vector<ScopeFrame> & frames)
{
    for (std::vector<ScopeFrame>::const_reverse_iterator it = frames.rbegin(); it != frames.rend(); ++it) {
        if (it->questionIndex >= 0)
            return it->questionIndex;
    }
    return -1;
}

static bool parseStringPackage(const UByteArray & data, const UINT32 package, const UINT32 length,
                               std::map<UINT16, UString> & strings, UString & language)
{
    UINT32 headerSize = 0;
    UINT32 stringInfo = 0;
    if (!readU32(data, package + 4, headerSize) || !readU32(data, package + 8, stringInfo))
        return false;
    if (headerSize < 46 || stringInfo < headerSize || stringInfo >= length)
        return false;

    language = asciiZ(data, package + 46, package + length);
    UINT32 offset = package + stringInfo;
    const UINT32 end = package + length;
    UINT16 stringId = 1;

    while (offset < end) {
        UINT8 block = 0;
        if (!readU8(data, offset, block))
            break;
        offset++;
        if (block == 0x00)
            break;
        if (block == 0x10 || block == 0x11) {
            const UINT32 stringEnd = offset;
            UINT32 terminator = stringEnd;
            while (terminator < end && data.at(terminator) != '\0')
                terminator++;
            if (terminator >= end)
                break;
            strings[stringId] = latin1(data, stringEnd, terminator - stringEnd);
            stringId++;
            offset = terminator + 1;
            if (block == 0x11)
                offset++; // font byte
            continue;
        }
        if (block == 0x14 || block == 0x15) {
            const UINT32 terminator = ucs2End(data, offset, end);
            strings[stringId] = ucs2String(data, offset, end);
            stringId++;
            offset = terminator + 2;
            if (block == 0x15)
                offset++; // font byte
            continue;
        }
        if (block == 0x12 || block == 0x13) {
            UINT16 count = 0;
            if (!readU16(data, offset, count))
                break;
            offset += 2;
            for (UINT16 i = 0; i < count; i++) {
                UINT32 terminator = offset;
                while (terminator < end && data.at(terminator) != '\0')
                    terminator++;
                if (terminator >= end)
                    return true;
                strings[stringId] = latin1(data, offset, terminator - offset);
                stringId++;
                offset = terminator + 1;
                if (block == 0x13)
                    offset++;
            }
            continue;
        }
        if (block == 0x16 || block == 0x17) {
            UINT16 count = 0;
            if (!readU16(data, offset, count))
                break;
            offset += 2;
            for (UINT16 i = 0; i < count; i++) {
                const UINT32 terminator = ucs2End(data, offset, end);
                strings[stringId] = ucs2String(data, offset, end);
                stringId++;
                offset = terminator + 2;
                if (block == 0x17)
                    offset++;
            }
            continue;
        }
        if (block == 0x20) {
            UINT16 source = 0;
            if (!readU16(data, offset, source))
                break;
            offset += 2;
            const std::map<UINT16, UString>::const_iterator found = strings.find(source);
            if (found != strings.end())
                strings[stringId] = found->second;
            stringId++;
            continue;
        }
        if (block == 0x21) {
            UINT16 count = 0;
            if (!readU16(data, offset, count))
                break;
            offset += 2;
            stringId = (UINT16)(stringId + count);
            continue;
        }
        if (block == 0x22) {
            UINT8 count = 0;
            if (!readU8(data, offset, count))
                break;
            offset++;
            stringId = (UINT16)(stringId + count);
            continue;
        }
        if (block == 0x30 || block == 0x31 || block == 0x32 || block == 0x40) {
            UINT32 blockLength = 0;
            UINT32 headerBytes = 0;
            if (block == 0x30) {
                UINT8 shortLength = 0;
                if (!readU8(data, offset + 1, shortLength))
                    break;
                blockLength = shortLength;
                headerBytes = 2;
            }
            else if (block == 0x31 || block == 0x40) {
                UINT16 shortLength = 0;
                if (!readU16(data, offset + 1, shortLength))
                    break;
                blockLength = shortLength;
                headerBytes = 3;
            }
            else {
                if (!readU32(data, offset + 1, blockLength))
                    break;
                headerBytes = 5;
            }
            if ((UINT64)offset + headerBytes + blockLength > (UINT64)end)
                break;
            offset += headerBytes + blockLength;
            continue;
        }
        // A block this reader does not know: the rest of the package is not safe to interpret.
        break;
    }
    return true;
}

static void parseVarStore(const UByteArray & data, const UINT32 offset, const UINT32 length,
                          std::vector<VarStore> & stores)
{
    VarStore store;
    UINT32 nameOffset = 0;
    if (data.at(offset) == VarStoreOp) {
        store.guid = guidString(data, offset + 2);
        UINT16 size = 0;
        readU16(data, offset + 18, store.id);
        readU16(data, offset + 20, size);
        store.size = size;
        nameOffset = offset + 22;
    }
    else if (data.at(offset) == VarStoreEfiOp) {
        readU16(data, offset + 2, store.id);
        store.guid = guidString(data, offset + 4);
        UINT16 size = 0;
        readU32(data, offset + 20, store.attributes);
        readU16(data, offset + 24, size);
        store.size = size;
        nameOffset = offset + 26;
    }
    else if (data.at(offset) == VarStoreNameValueOp) {
        readU16(data, offset + 2, store.id);
        store.guid = guidString(data, offset + 4);
        store.nameValue = true;
    }
    else {
        return;
    }
    if (nameOffset && nameOffset < offset + length)
        store.name = asciiZ(data, nameOffset, offset + length);
    stores.push_back(store);
}

static void parseOption(const UByteArray & data, const UINT32 offset, const UINT32 length, Question & question)
{
    if (length < 6)
        return;
    Option option;
    UINT16 textId = 0;
    readU16(data, offset + 2, textId);
    UINT8 flags = 0;
    readU8(data, offset + 4, flags);
    readU8(data, offset + 5, option.type);
    const UINT32 valueSize = valueSizeForType(option.type);
    if (valueSize && (UINT64)offset + 6 + valueSize <= (UINT64)offset + length)
        option.value = readNumeric(data, offset + 6, valueSize);
    option.textId = textId;
    option.isDefault = (flags & 0x10) != 0;
    question.options.push_back(option);
}

static void parseDefault(const UByteArray & data, const UINT32 offset, const UINT32 length, Question & question)
{
    if (length < 5)
        return;
    UINT8 type = 0;
    readU8(data, offset + 4, type);
    const UINT32 valueSize = valueSizeForType(type);
    UINT32 valueOffset = offset + 5;
    if (type == 0x07 && length >= 7) {
        // A string default names another string, not a number; keep it out of the numeric comparison.
        return;
    }
    if (!valueSize || (UINT64)valueOffset + valueSize > (UINT64)offset + length)
        return;
    const UINT64 value = readNumeric(data, valueOffset, valueSize);
    for (size_t i = 0; i < question.options.size(); i++) {
        if (question.options[i].value == value)
            question.options[i].isDefault = true;
    }
}

static void parseQuestion(const UByteArray & data, const UINT32 offset, const UINT32 length, Database & database,
                          const UString & formSetGuid, const UString & formSetTitle, const UINT16 formId,
                          const UString & formTitle, const std::vector<ScopeFrame> & frames)
{
    if (length < 13)
        return;
    Question question;
    question.opcode = (UINT8)data.at(offset);
    question.ifrOffset = offset;
    question.formSetGuid = formSetGuid;
    question.formSetTitle = formSetTitle;
    question.formId = formId;
    question.formTitle = formTitle;
    readU16(data, offset + 2, question.promptId);
    readU16(data, offset + 4, question.helpId);
    readU16(data, offset + 6, question.questionId);
    readU16(data, offset + 8, question.varStoreId);
    readU16(data, offset + 10, question.varStoreInfo);
    readU8(data, offset + 12, question.flags);
    const std::map<UINT16, UString>::const_iterator prompt = database.strings.find(question.promptId);
    if (prompt != database.strings.end())
        question.prompt = prompt->second;
    const std::map<UINT16, UString>::const_iterator help = database.strings.find(question.helpId);
    if (help != database.strings.end())
        question.help = help->second;

    switch (question.opcode) {
        case OneOfOp:
        case NumericOp: {
            UINT8 flags = 0;
            readU8(data, offset + 13, flags);
            question.valueType = question.opcode == OneOfOp ? ValueTypeOneOf : ValueTypeNumeric;
            question.valueSize = numericSize(flags);
            const UINT32 valueOffset = offset + 14;
            if ((UINT64)valueOffset + question.valueSize * 3 <= (UINT64)offset + length) {
                question.minValue = readNumeric(data, valueOffset, question.valueSize);
                question.maxValue = readNumeric(data, valueOffset + question.valueSize, question.valueSize);
                question.step = readNumeric(data, valueOffset + question.valueSize * 2, question.valueSize);
            }
            break;
        }
        case CheckBoxOp:
            question.valueType = ValueTypeCheckBox;
            question.valueSize = 1;
            break;
        case PasswordOp:
            question.valueType = ValueTypePassword;
            if (length >= 17) {
                UINT16 minSize = 0, maxSize = 0;
                readU16(data, offset + 13, minSize);
                readU16(data, offset + 15, maxSize);
                question.minValue = minSize;
                question.maxValue = maxSize;
            }
            break;
        case StringOp:
            question.valueType = ValueTypeString;
            if (length >= 16) {
                UINT8 minSize = 0, maxSize = 0;
                readU8(data, offset + 13, minSize);
                readU8(data, offset + 14, maxSize);
                question.minValue = minSize;
                question.maxValue = maxSize;
                question.valueSize = maxSize;
            }
            break;
        case RefOp:
            question.valueType = ValueTypeOther;
            if (length >= 15)
                readU16(data, offset + 13, question.targetFormId);
            break;
        default: question.valueType = ValueTypeOther; break;
    }

    for (size_t i = 0; i < frames.size(); i++) {
        if (!frames[i].visibility)
            continue;
        Scope scope;
        scope.kind = frames[i].kind;
        scope.expression = combineExpressions(frames[i].expressions);
        question.scopes.push_back(scope);
    }

    database.questions.push_back(question);
}

static void parseFormsPackage(const UByteArray & data, const UINT32 package, const UINT32 length,
                              Database & database)
{
    const UINT32 end = package + length;
    UINT32 offset = package + 4;
    std::vector<ScopeFrame> frames;
    UString currentFormSetGuid;
    UString currentFormSetTitle;
    UINT16 currentFormId = 0;
    UString currentFormTitle;
    int currentFormSet = -1;

    while ((UINT64)offset + 2 <= (UINT64)end) {
        UINT8 opcode = 0;
        UINT8 lengthByte = 0;
        if (!readU8(data, offset, opcode) || !readU8(data, offset + 1, lengthByte))
            break;
        const UINT32 instructionLength = lengthByte & 0x7F;
        const bool scope = (lengthByte & 0x80) != 0;
        if (instructionLength < 2 || (UINT64)offset + instructionLength > (UINT64)end)
            break;

        if (opcode == FormSetOp && instructionLength >= 23) {
            FormSet formSet;
            formSet.guid = guidString(data, offset + 2);
            UINT16 titleId = 0, helpId = 0;
            readU16(data, offset + 18, titleId);
            readU16(data, offset + 20, helpId);
            const std::map<UINT16, UString>::const_iterator title = database.strings.find(titleId);
            if (title != database.strings.end())
                formSet.title = title->second;
            database.formSets.push_back(formSet);
            currentFormSet = (int)database.formSets.size() - 1;
            currentFormSetGuid = formSet.guid;
            currentFormSetTitle = formSet.title;
            currentFormId = 0;
            currentFormTitle.clear();
        }
        else if (opcode == FormOp && instructionLength >= 6 && currentFormSet >= 0) {
            Form form;
            readU16(data, offset + 2, form.id);
            UINT16 titleId = 0;
            readU16(data, offset + 4, titleId);
            const std::map<UINT16, UString>::const_iterator title = database.strings.find(titleId);
            if (title != database.strings.end())
                form.title = title->second;
            database.formSets[currentFormSet].forms.push_back(form);
            currentFormId = form.id;
            currentFormTitle = form.title;
        }
        else if (opcode == 0x5F) {
            // A vendor GUID opcode carries an opaque payload; parsing its bytes as IFR finds false varstores
            // and questions, and the instruction length is the only part that matters here.
        }
        else if (opcode == VarStoreOp || opcode == VarStoreEfiOp || opcode == VarStoreNameValueOp) {
            parseVarStore(data, offset, instructionLength, database.varStores);
        }
        else if (opcode == SuppressIfOp || opcode == GrayOutIfOp || opcode == DisableIfOp) {
            ScopeFrame frame;
            frame.visibility = true;
            if (opcode == SuppressIfOp)
                frame.kind = SuppressScope;
            else if (opcode == GrayOutIfOp)
                frame.kind = GrayOutScope;
            else
                frame.kind = DisableScope;
            frame.collecting = true;
            frames.push_back(frame);
        }
        else if (opcode == OneOfOptionOp) {
            const int question = currentQuestion(frames);
            if (question >= 0 && (size_t)question < database.questions.size())
                parseOption(data, offset, instructionLength, database.questions[(size_t)question]);
        }
        else if (opcode == 0x5B && instructionLength >= 5) { // EFI_IFR_DEFAULT
            const int question = currentQuestion(frames);
            if (question >= 0 && (size_t)question < database.questions.size())
                parseDefault(data, offset, instructionLength, database.questions[(size_t)question]);
        }
        else if (opcode == SubtitleOp || opcode == TextOp) {
            stopCollecting(frames);
            if (scope) {
                ScopeFrame frame;
                frames.push_back(frame);
            }
        }
        else if (isFormsOpcode(opcode)) {
            parseQuestion(data, offset, instructionLength, database, currentFormSetGuid, currentFormSetTitle,
                          currentFormId, currentFormTitle, frames);
            stopCollecting(frames);
            const int question = (int)database.questions.size() - 1;
            if (scope) {
                ScopeFrame frame;
                frame.questionIndex = question;
                frames.push_back(frame);
            }
        }
        else if (isExpressionOpcode(opcode)) {
            for (std::vector<ScopeFrame>::reverse_iterator it = frames.rbegin(); it != frames.rend(); ++it) {
                if (!it->visibility || !it->collecting)
                    continue;
                Expression expression;
                expression.op = opcode;
                switch (opcode) {
                    case EqIdValOp: {
                        UINT16 value = 0;
                        readU16(data, offset + 2, expression.questionId);
                        readU16(data, offset + 4, value);
                        expression.constant = value;
                        break;
                    }
                    case EqIdIdOp:
                        readU16(data, offset + 2, expression.questionId);
                        readU16(data, offset + 4, expression.questionId2);
                        break;
                    case EqIdValListOp: {
                        UINT16 count = 0;
                        readU16(data, offset + 2, expression.questionId);
                        readU16(data, offset + 4, count);
                        for (UINT16 i = 0; i < count
                             && (UINT64)offset + 6 + (UINT64)i * 2 + 2 <= (UINT64)offset + instructionLength;
                             i++) {
                            UINT16 value = 0;
                            readU16(data, offset + 6 + (UINT32)i * 2, value);
                            expression.values.push_back(value);
                        }
                        break;
                    }
                    case Uint8Op: {
                        UINT8 value = 0;
                        if (readU8(data, offset + 2, value))
                            expression.constant = value;
                        break;
                    }
                    case Uint16Op: {
                        UINT16 value = 0;
                        if (readU16(data, offset + 2, value))
                            expression.constant = value;
                        break;
                    }
                    case Uint32Op: {
                        UINT32 value = 0;
                        if (readU32(data, offset + 2, value))
                            expression.constant = value;
                        break;
                    }
                    case Uint64Op:       readU64(data, offset + 2, expression.constant); break;
                    case QuestionRef1Op: readU16(data, offset + 2, expression.questionId); break;
                    default:             break;
                }
                pushExpression(it->expressions, expression);
                break;
            }
            if (scope) {
                ScopeFrame frame;
                frames.push_back(frame);
            }
        }
        else if (opcode == EndOp) {
            if (!frames.empty())
                frames.pop_back();
        }
        else if (scope) {
            ScopeFrame frame;
            frames.push_back(frame);
        }

        offset += instructionLength;
    }
}

USTATUS findFormPackages(const UByteArray & data, std::vector<UINT32> & offsets)
{
    offsets.clear();
    const UINT32 size = (UINT32)data.size();
    for (UINT32 offset = 0; offset + 24 <= size;) {
        UINT32 packageLength = 0;
        if (!readU24(data, offset, packageLength)
            || (UINT8)data.at(offset + 3) != 0x02
            || packageLength < 24
            || (UINT64)offset + packageLength > (UINT64)size) {
            offset++;
            continue;
        }
        UINT8 opcode = 0, lengthByte = 0;
        if (!readU8(data, offset + 4, opcode) || !readU8(data, offset + 5, lengthByte)) {
            offset++;
            continue;
        }
        if (opcode != FormSetOp || !(lengthByte & 0x80) || (lengthByte & 0x7F) < 23) {
            offset++;
            continue;
        }
        offsets.push_back(offset);
        offset += packageLength;
    }
    return offsets.empty() ? U_STORES_NOT_FOUND : U_SUCCESS;
}

static bool parseStringPackages(const UByteArray & data, Database & database)
{
    const UINT32 size = (UINT32)data.size();
    UString preferredLanguage;
    for (UINT32 offset = 0; offset + 46 <= size; offset++) {
        UINT32 packageLength = 0;
        if (!readU24(data, offset, packageLength)
            || (UINT8)data.at(offset + 3) != 0x04
            || packageLength < 46
            || (UINT64)offset + packageLength > (UINT64)size)
            continue;
        std::map<UINT16, UString> strings;
        UString language;
        if (!parseStringPackage(data, offset, packageLength, strings, language))
            continue;
        if (preferredLanguage.isEmpty()) {
            preferredLanguage = language;
            database.language = language;
            database.strings = strings;
        }
        if (language.startsWith(UString("en"))) {
            database.language = language;
            database.strings = strings;
            return true;
        }
    }
    return !preferredLanguage.isEmpty();
}


USTATUS parseFormPackage(const UByteArray & data, const UINT32 offset, Database & database)
{
    UINT32 length = 0;
    if (!readU24(data, offset, length)
        || (UINT8)data.at(offset + 3) != 0x02
        || length < 24
        || (UINT64)offset + length > (UINT64)data.size())
        return U_INVALID_PARAMETER;
    UINT8 opcode = 0, lengthByte = 0;
    if (!readU8(data, offset + 4, opcode) || !readU8(data, offset + 5, lengthByte))
        return U_INVALID_PARAMETER;
    if (opcode != FormSetOp || !(lengthByte & 0x80) || (lengthByte & 0x7F) < 23)
        return U_INVALID_PARAMETER;

    database.listOffset = offset;
    database.listLength = length;
    database.listGuid.clear();
    parseStringPackages(data, database);
    parseFormsPackage(data, offset, length, database);

    for (size_t i = 0; i < database.questions.size(); i++) {
        Question & question = database.questions[i];
        for (size_t j = 0; j < database.varStores.size(); j++) {
            if (database.varStores[j].id != question.varStoreId)
                continue;
            question.varStoreGuid = database.varStores[j].guid;
            question.varStoreName = database.varStores[j].name;
            question.varStoreSize = database.varStores[j].size;
            question.varStoreAttributes = database.varStores[j].attributes;
            question.varStoreNameValue = database.varStores[j].nameValue;
            if (question.varStoreNameValue) {
                const std::map<UINT16, UString>::const_iterator name =
                    database.strings.find(question.varStoreInfo);
                if (name != database.strings.end())
                    question.varName = name->second;
            }
            break;
        }
        for (size_t j = 0; j < question.options.size(); j++) {
            const std::map<UINT16, UString>::const_iterator text =
                database.strings.find(question.options[j].textId);
            if (text != database.strings.end())
                question.options[j].text = text->second;
            if (question.options[j].text.isEmpty())
                question.options[j].text = usprintf("Option %u", (unsigned)question.options[j].value);
        }
    }
    return U_SUCCESS;
}

bool readQuestionValue(const Question & question, const std::map<UINT16, UByteArray> & storeBodies, UINT64 & value)
{
    if (question.varStoreId == 0)
        return false;
    if (question.valueType != ValueTypeCheckBox
        && question.valueType != ValueTypeOneOf
        && question.valueType != ValueTypeNumeric)
        return false;
    const std::map<UINT16, UByteArray>::const_iterator store = storeBodies.find(question.varStoreId);
    if (store == storeBodies.end())
        return false;
    const UByteArray & body = store->second;
    if (question.varStoreNameValue) {
        if (question.varName.isEmpty() || body.isEmpty())
            return false;
        const std::string prefix = uStringToStd(question.varName + UString("="));
        const std::string bytes(body.constData(), (size_t)body.size());
        size_t position = 0;
        while (position < bytes.size()) {
            size_t end = bytes.find('\0', position);
            if (end == std::string::npos)
                end = bytes.size();
            if (bytes.compare(position, prefix.size(), prefix) == 0) {
                const std::string text = bytes.substr(position + prefix.size(), end - position - prefix.size());
                if (text.empty())
                    return false;
                char* parsedEnd = NULL;
                const unsigned long long parsed = std::strtoull(text.c_str(), &parsedEnd, 0);
                if (parsedEnd == text.c_str())
                    return false;
                value = (UINT64)parsed;
                return true;
            }
            position = end + 1;
        }
        return false;
    }

    const UINT32 offset = question.varStoreInfo;
    if (question.valueSize == 0 || (UINT64)offset + question.valueSize > (UINT64)body.size())
        return false;
    value = 0;
    for (UINT32 i = 0; i < question.valueSize; i++)
        value |= (UINT64)(UINT8)body.at(offset + i) << (8 * i);
    return true;
}

Visibility evaluateVisibility(const Question & question, const std::map<UINT16, UINT64> & values,
                              const std::map<UINT16, UString> & prompts)
{
    Visibility visibility;
    visibility.state = Visible;
    visibility.unconditional = false;
    bool haveDisable = false;
    bool haveSuppress = false;
    bool suppressUnconditional = false;
    bool haveGray = false;
    bool haveUnknown = false;
    UString disableExpression;
    UString suppressExpression;
    UString grayExpression;
    UString unknownExpression;
    for (size_t i = 0; i < question.scopes.size(); i++) {
        const Scope & scope = question.scopes[i];
        bool known = true;
        const bool result = evaluateExpression(scope.expression, values, known);
        const bool unconditional = scope.expression.op == TrueOp;
        if (unconditional)
            visibility.unconditional = true;
        const UString expression = expressionText(scope.expression, prompts);
        if (scope.kind == DisableScope) {
            if (known && result && !haveDisable) {
                haveDisable = true;
                disableExpression = expression;
            }
            else if (!known && !haveUnknown) {
                haveUnknown = true;
                unknownExpression = expression;
            }
        }
        else if (scope.kind == SuppressScope) {
            if (unconditional || (known && result)) {
                if (!haveSuppress || (unconditional && !suppressUnconditional)) {
                    haveSuppress = true;
                    suppressUnconditional = unconditional;
                    suppressExpression = expression;
                }
            }
            else if (!known && !haveUnknown) {
                haveUnknown = true;
                unknownExpression = expression;
            }
        }
        else {
            if (known && result && !haveGray) {
                haveGray = true;
                grayExpression = expression;
            }
            else if (!known && !haveUnknown) {
                haveUnknown = true;
                unknownExpression = expression;
            }
        }
    }

    // EDK II gives DisableIf priority over SuppressIf, which takes priority over GrayOutIf
    if (haveDisable) {
        visibility.state = Disabled;
        visibility.expression = disableExpression;
        visibility.reason =
            UString("Disabled by ") + scopeKindName(DisableScope) + UString(" ") + disableExpression;
    }
    else if (haveSuppress) {
        visibility.state = suppressUnconditional ? UnconditionallyHidden : ConditionallyHidden;
        visibility.expression = suppressExpression;
        visibility.reason = UString("Suppressed unconditionally (SuppressIf True)");
        if (!suppressUnconditional)
            visibility.reason = scopeKindName(SuppressScope) + UString(" ") + suppressExpression;
    }
    else if (haveGray) {
        visibility.state = GrayedOut;
        visibility.expression = grayExpression;
        visibility.reason =
            UString("Grayed out by ") + scopeKindName(GrayOutScope) + UString(" ") + grayExpression;
    }
    else if (haveUnknown) {
        visibility.state = UnknownVisibility;
        visibility.expression = unknownExpression;
        visibility.reason = UString("Visibility unknown: ") + unknownExpression;
    }
    else {
        visibility.reason = UString("Visible");
    }
    return visibility;
}

static void collectQuestionIds(const Expression & expression, std::vector<UINT16> & ids, const UINT32 depth)
{
    if (depth > 64)
        return;
    if (expression.questionId != 0)
        ids.push_back(expression.questionId);
    if (expression.questionId2 != 0)
        ids.push_back(expression.questionId2);
    for (size_t i = 0; i < expression.operands.size(); i++)
        collectQuestionIds(expression.operands[i], ids, depth + 1);
}

static void collectQuestionCandidates(const Expression & expression, const UINT16 questionId,
                                      std::vector<UINT64> & candidates, const UINT32 depth)
{
    if (depth > 64)
        return;
    if (expression.questionId == questionId) {
        if (expression.op == EqIdValOp)
            candidates.push_back(expression.constant);
        else if (expression.op == EqIdValListOp) {
            for (size_t i = 0; i < expression.values.size(); i++)
                candidates.push_back(expression.values[i]);
        }
    }
    for (size_t i = 0; i < expression.operands.size(); i++)
        collectQuestionCandidates(expression.operands[i], questionId, candidates, depth + 1);
}

UString suggestVisibility(const Question & question, const std::map<UINT16, UINT64> & values,
                          const std::map<UINT16, UString> & prompts,
                          const std::map<UINT16, const Question*> & questions)
{
    const Visibility current = evaluateVisibility(question, values, prompts);
    if (current.state == Visible)
        return UString();
    if (current.unconditional)
        return UString("Unconditionally controlled by True; no variable change can reveal it.");

    std::vector<UINT16> ids;
    for (size_t i = 0; i < question.scopes.size(); i++)
        collectQuestionIds(question.scopes[i].expression, ids, 0);
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());

    for (size_t i = 0; i < ids.size(); i++) {
        const std::map<UINT16, const Question*>::const_iterator found = questions.find(ids[i]);
        if (found == questions.end() || !found->second)
            continue;
        const Question & controlling = *found->second;
        std::vector<UINT64> candidates;
        if (!controlling.options.empty()) {
            for (size_t j = 0; j < controlling.options.size(); j++)
                candidates.push_back(controlling.options[j].value);
        }
        else if (controlling.valueType == ValueTypeNumeric || controlling.valueType == ValueTypeCheckBox) {
            candidates.push_back(controlling.minValue);
            candidates.push_back(controlling.maxValue);
            if (controlling.valueType == ValueTypeCheckBox) {
                candidates.push_back(0);
                candidates.push_back(1);
            }
            for (size_t j = 0; j < question.scopes.size(); j++)
                collectQuestionCandidates(question.scopes[j].expression, ids[i], candidates, 0);
        }
        std::sort(candidates.begin(), candidates.end());
        candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
        for (size_t j = 0; j < candidates.size(); j++) {
            if (controlling.valueSize > 0 && controlling.valueSize < 8) {
                const UINT64 mask = (1ULL << (controlling.valueSize * 8)) - 1;
                if ((candidates[j] & ~mask) != 0)
                    continue;
            }
            if (controlling.valueType == ValueTypeNumeric
                && (candidates[j] < controlling.minValue || candidates[j] > controlling.maxValue))
                continue;
            if (values.find(ids[i]) != values.end() && values.find(ids[i])->second == candidates[j])
                continue;
            std::map<UINT16, UINT64> changed = values;
            changed[ids[i]] = candidates[j];
            const Visibility after = evaluateVisibility(question, changed, prompts);
            if (after.state == Visible || (current.state != GrayedOut && after.state == GrayedOut)) {
                const UString name = questionName(ids[i], prompts);
                return UString("Change ")
                    + name
                    + UString(" to ")
                    + formatValue(controlling, candidates[j])
                    + UString(" to reveal it.");
            }
        }
    }
    return UString("No single variable change makes this item visible.");
}

} // namespace Hii
