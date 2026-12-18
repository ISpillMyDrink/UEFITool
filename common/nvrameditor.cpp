/* nvrameditor.cpp

Copyright (c) 2026, Nikolaj Schlej. All rights reserved.
This program and the accompanying materials
are licensed and made available under the terms and conditions of the BSD License
which accompanies this distribution.  The full text of the license may be found at
http://opensource.org/licenses/bsd-license.php.

THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

*/

#include "nvrameditor.h"

#include "utility.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <vector>

#if defined(QT_CORE_LIB)
#include <QByteArray>
#endif

namespace {

std::string uStringToStd(const UString & text)
{
#if defined(QT_CORE_LIB)
    const QByteArray bytes = text.toLocal8Bit();
    return std::string(bytes.constData(), (size_t)bytes.size());
#else
    return std::string(text.toLocal8Bit(), (size_t)text.length());
#endif
}

std::string lowerString(const std::string & text)
{
    std::string result = text;
    for (size_t i = 0; i < result.size(); i++)
        result[i] = (char)std::tolower((unsigned char)result[i]);
    return result;
}

bool infoValue(const UString & info, const char* key, std::string & value)
{
    const std::string text = uStringToStd(info);
    const size_t position = text.find(key);
    if (position == std::string::npos)
        return false;
    const size_t start = position + std::strlen(key);
    size_t end = text.find('\n', start);
    if (end == std::string::npos)
        end = text.size();
    value = text.substr(start, end - start);
    return true;
}

bool parseHexValue(const std::string & text, UINT32 & value)
{
    size_t position = 0;
    while (position < text.size() && std::isspace((unsigned char)text[position]))
        position++;
    if (position + 2 <= text.size()
        && text[position] == '0'
        && (text[position + 1] == 'x' || text[position + 1] == 'X'))
        position += 2;
    UINT32 parsed = 0;
    bool any = false;
    while (position < text.size()) {
        const char c = text[position];
        UINT32 digit = 0;
        if (c >= '0' && c <= '9')
            digit = (UINT32)(c - '0');
        else if (c >= 'a' && c <= 'f')
            digit = (UINT32)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            digit = (UINT32)(c - 'A' + 10);
        else
            break;
        parsed = (parsed << 4) | digit;
        any = true;
        position++;
    }
    if (!any)
        return false;
    value = parsed;
    return true;
}

bool isReplaceable(const UINT8 type)
{
    return type == Types::Section || type == Types::File || type == Types::Volume || type == Types::Region;
}

bool isRemoved(TreeModel* model, const UModelIndex & index)
{
    for (UModelIndex current = index; current.isValid(); current = model->parent(current)) {
        if (model->action(current) == Actions::Remove)
            return true;
    }
    return false;
}

bool isDefaultVariable(TreeModel* model, const UModelIndex & index)
{
    for (UModelIndex current = index; current.isValid(); current = model->parent(current)) {
        const std::string text = lowerString(uStringToStd(model->text(current)));
        const std::string name = lowerString(uStringToStd(model->name(current)));
        if (text.find("default") != std::string::npos || name.find("default") != std::string::npos)
            return true;
    }
    return false;
}

UINT32 offsetWithinTarget(TreeModel* model, const UModelIndex & item, const UModelIndex & target)
{
    UINT32 offset = 0;
    UModelIndex current = item;
    while (current.isValid() && current != target) {
        offset += model->offset(current);
        current = model->parent(current);
    }
    return current == target ? offset : UINT32_MAX;
}

void collectItems(TreeModel* model, const UModelIndex & parent, std::vector<NvramVariable> & variables,
                  std::vector<UString>* messages)
{
    for (int i = 0; i < model->rowCount(parent); i++) {
        const UModelIndex item = model->index(i, 0, parent);
        const UINT8 type = model->type(item);
        if ((type == Types::NvarEntry || type == Types::VssEntry) && !isRemoved(model, item)) {
            const UINT8 subtype = model->subtype(item);
            const bool invalidNvar = type == Types::NvarEntry
                && (subtype == Subtypes::InvalidNvarEntry || subtype == Subtypes::LinkNvarEntry);
            const bool invalidVss = type == Types::VssEntry && subtype == Subtypes::InvalidVssEntry;
            const bool skip = invalidNvar || invalidVss;
            if (!skip) {
                NvramVariable variable;
                variable.item = item;
                variable.bodySize = model->bodySize(item);
                variable.name = model->text(item);
                if (variable.name.isEmpty())
                    variable.name = model->name(item);
                std::string value;
                if (infoValue(model->info(item), "Variable GUID: ", value))
                    variable.guid = uFromLatin1(value.c_str(), value.size());
                const std::string attributes =
                    infoValue(model->info(item), "Attributes: ", value) ? value : std::string();
                parseHexValue(attributes, variable.attributes);
                const std::string state = infoValue(model->info(item), "State: ", value) ? value : std::string();
                UINT32 stateValue = 0;
                if (parseHexValue(state, stateValue))
                    variable.state = (UINT8)stateValue;
                variable.isDefault = isDefaultVariable(model, item);

                UModelIndex target = model->parent(item);
                while (target.isValid() && !isReplaceable(model->type(target)))
                    target = model->parent(target);
                if (target.isValid() && variable.bodySize > 0 && !variable.guid.isEmpty()) {
                    variable.replaceTarget = target;
                    variable.headerSize = model->headerSize(item);
                    variable.targetBodySize = model->bodySize(target);
                    const UINT32 relative = offsetWithinTarget(model, item, target);
                    const UINT32 header = model->headerSize(target);
                    if (relative != UINT32_MAX && relative >= header) {
                        variable.offsetInTarget = relative - header;
                        if ((UINT64)variable.offsetInTarget + variable.headerSize + variable.bodySize
                            <= (UINT64)variable.targetBodySize)
                            variables.push_back(variable);
                        else if (messages) {
                            const UString label = variable.name.isEmpty() ? UString("Variable") : variable.name;
                            messages->push_back(label + UString(": variable body does not fit into its target"));
                        }
                    }
                }
            }
        }
        collectItems(model, item, variables, messages);
    }
}

bool isAncestor(TreeModel* model, const UModelIndex & ancestor, const UModelIndex & item)
{
    for (UModelIndex current = item; current.isValid(); current = model->parent(current)) {
        if (current == ancestor)
            return true;
    }
    return false;
}

} // namespace

std::vector<NvramVariable> NvramEditor::collect(TreeModel* model, std::vector<UString>* messages)
{
    std::vector<NvramVariable> variables;
    if (model)
        collectItems(model, UModelIndex(), variables, messages);
    return variables;
}

bool NvramEditor::findBody(TreeModel* model, const std::vector<NvramVariable> & variables, const UString & guid,
                           const UString & name, const UINT32 wantedSize, UByteArray & body, NvramVariable* chosen)
{
    if (!model)
        return false;
    for (int pass = 0; pass < 8; pass++) {
        for (size_t i = 0; i < variables.size(); i++) {
            const NvramVariable & variable = variables[i];
            if (variable.guid != guid)
                continue;
            const bool exact = wantedSize == 0 || variable.bodySize == wantedSize;
            const bool largeEnough = wantedSize == 0 || variable.bodySize >= wantedSize;
            const bool nameMatch = !name.isEmpty() && variable.name == name;
            if (pass == 0 && (!nameMatch || !exact || variable.isDefault))
                continue;
            if (pass == 1 && (!nameMatch || !largeEnough || variable.isDefault))
                continue;
            if (pass == 2 && (!exact || variable.isDefault))
                continue;
            if (pass == 3 && (!largeEnough || variable.isDefault))
                continue;
            if (pass == 4 && (!nameMatch || !exact))
                continue;
            if (pass == 5 && (!nameMatch || !largeEnough))
                continue;
            if (pass == 6 && !exact)
                continue;
            if (pass == 7 && !largeEnough)
                continue;
            body = model->body(variable.item);
            if (chosen)
                *chosen = variable;
            return true;
        }
    }
    return false;
}

USTATUS NvramEditor::buildPatches(TreeModel* model, const std::vector<NvramVariable> & variables,
                                  const UString & guid, const UString & variableName, const UINT32 variableSize,
                                  const UINT32 offset, const UByteArray & value, const bool includeDefaults,
                                  std::vector<NvramPatch> & patches, std::vector<UString> & messages)
{
    patches.clear();
    if (!model || value.isEmpty())
        return U_INVALID_PARAMETER;

    // Several AMI varstores share a GUID and a size, so the name chooses between them when it exists. Insyde
    // names its SystemConfig variable Setup, so a missing name falls back to the GUID and size.
    bool nameExists = false;
    if (!variableName.isEmpty()) {
        for (size_t i = 0; i < variables.size(); i++) {
            if (variables[i].guid == guid
                && variables[i].name == variableName
                && (variableSize == 0 || variables[i].bodySize == variableSize)) {
                nameExists = true;
                break;
            }
        }
    }

    for (size_t i = 0; i < variables.size(); i++) {
        const NvramVariable & variable = variables[i];
        if (variable.guid != guid || (variable.isDefault && !includeDefaults))
            continue;
        if (variableSize != 0 && variable.bodySize != variableSize)
            continue;
        if (nameExists && variable.name != variableName)
            continue;
        if (model->type(variable.item) == Types::VssEntry
            && ((variable.attributes & 0x10) || (variable.attributes & 0x20) || (variable.attributes & 0x40))) {
            const UString label = variable.name.isEmpty() ? UString("Variable") : variable.name;
            messages.push_back(label + UString(": authenticated variable, not edited here"));
            continue;
        }
        if ((UINT64)offset + value.size() > (UINT64)variable.bodySize) {
            const UString label = variable.name.isEmpty() ? UString("Variable") : variable.name;
            messages.push_back(label + UString(": value does not fit into the variable"));
            continue;
        }
        if ((UINT64)variable.offsetInTarget + variable.headerSize + offset + value.size()
            > (UINT64)variable.targetBodySize)
            continue;

        size_t patch = patches.size();
        for (size_t j = 0; j < patches.size(); j++) {
            if (patches[j].target == variable.replaceTarget) {
                patch = j;
                break;
            }
        }
        if (patch == patches.size()) {
            NvramPatch created;
            created.target = variable.replaceTarget;
            created.body = model->body(variable.replaceTarget);
            patches.push_back(created);
        }
        NvramPatch & target = patches[patch];
        const UINT32 position = variable.offsetInTarget + variable.headerSize + offset;
        if ((UINT64)position + value.size() > (UINT64)target.body.size())
            continue;
        for (UINT32 j = 0; j < (UINT32)value.size(); j++)
            target.body[(int)(position + j)] = value[(int)j];
        target.copies++;
    }
    return patches.empty() ? U_ITEM_NOT_FOUND : U_SUCCESS;
}

USTATUS NvramEditor::applyValue(TreeModel* model, FfsOperations* operations,
                                const std::vector<NvramVariable> & variables, const UString & guid,
                                const UString & variableName, const UINT32 variableSize, const UINT32 offset,
                                const UByteArray & value, const bool includeDefaults,
                                std::vector<UString> & messages, UINT32 & patchedCopies)
{
    patchedCopies = 0;
    if (!operations)
        return U_INVALID_PARAMETER;
    std::vector<NvramPatch> patches;
    const USTATUS built = buildPatches(model, variables, guid, variableName, variableSize, offset, value,
                                       includeDefaults, patches, messages);
    if (built)
        return built;

    for (size_t i = 0; i < patches.size(); i++) {
        for (size_t j = 0; j < patches.size(); j++) {
            if (i == j)
                continue;
            if (isAncestor(model, patches[i].target, patches[j].target)
                || isAncestor(model, patches[j].target, patches[i].target)) {
                messages.push_back(UString("Two NVRAM copies are in items that contain one another, which this "
                                           "editor cannot patch in one step"));
                return U_INVALID_PARAMETER;
            }
        }
    }

    for (size_t i = 0; i < patches.size(); i++) {
        operations->clearMessages();
        const USTATUS result = operations->replace(patches[i].target, patches[i].body, REPLACE_MODE_BODY);
        if (result) {
            messages.push_back(UString("Writing an NVRAM copy failed: ") + errorCodeToUString(result));
            const std::vector<std::pair<UString, UModelIndex>> operationMessages = operations->getMessages();
            for (size_t j = 0; j < operationMessages.size(); j++)
                messages.push_back(operationMessages[j].first);
            return result;
        }
        patchedCopies += patches[i].copies;
    }

    if (patchedCopies == 0)
        messages.push_back(UString("No live variable copy was found for this value"));
    return patchedCopies ? U_SUCCESS : U_ITEM_NOT_FOUND;
}
