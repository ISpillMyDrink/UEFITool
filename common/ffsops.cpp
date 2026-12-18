/* ffsops.cpp

 Copyright (c) 2015, Nikolaj Schlej. All rights reserved.
 This program and the accompanying materials
 are licensed and made available under the terms and conditions of the BSD License
 which accompanies this distribution.  The full text of the license may be found at
 http://opensource.org/licenses/bsd-license.php

 THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
 WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

 */
#include "ffsbuilder.h"

#include <cstring>

#include "formats/intel/intel_image.h"
#include "formats/uefi/uefi_file.h"
#include "formats/uefi/uefi_section.h"
#include "formats/uefi/uefi_volume.h"
#include "messages.h"
#include "parsercontext.h"
#include "utility.h"

namespace {

UINT16 gbeBankSum(const UByteArray & data, const UINT32 bankOffset)
{
    UINT32 sum = 0;
    for (UINT32 word = 0; word < GBE_NVM_BANK_SIZE / 2; word++) {
        const UINT32 offset = bankOffset + word * 2;
        sum += (UINT8)data[offset] | ((UINT32)(UINT8)data[offset + 1] << 8);
    }
    return (UINT16)sum;
}

// A transplanted GbE region has to carry one MAC in both banks and a checksum of 0xBABA, or Linux refuses
// the NIC. The bank with the valid donor checksum is the one whose identity is kept
void repairGbeNvm(UByteArray & data)
{
    if (data.size() < GBE_NVM_BANK_SIZE)
        return;
    const UINT32 bankSize = (UINT32)data.size() / 2;
    const UINT32 bankCount = bankSize >= GBE_NVM_BANK_SIZE ? 2 : 1;
    UINT32 active = 0;
    for (UINT32 bank = 0; bank < bankCount; bank++) {
        if (gbeBankSum(data, bank * bankSize) == GBE_NVM_CHECKSUM) {
            active = bank;
            break;
        }
    }

    if (bankCount == 2) {
        const UByteArray bank = data.mid(active * bankSize, bankSize);
        for (UINT32 other = 0; other < bankCount; other++) {
            if (other == active)
                continue;
            for (UINT32 i = 0; i < bankSize; i++)
                data[other * bankSize + i] = bank[i];
        }
    }

    for (UINT32 bank = 0; bank < bankCount; bank++) {
        const UINT32 offset = bank * bankSize;
        const UINT32 useWordOffset = offset + GBE_NVM_USE_WORD_OFFSET;
        UINT16 useWord = (UINT8)data[useWordOffset] | ((UINT16)(UINT8)data[useWordOffset + 1] << 8);
        useWord = (UINT16)((useWord & ~GBE_NVM_USE_WORD_MASK) | GBE_NVM_USE_WORD_VALUE);
        data[useWordOffset] = (char)(UINT8)useWord;
        data[useWordOffset + 1] = (char)(useWord >> 8);

        data[offset + GBE_NVM_CHECKSUM_OFFSET] = 0;
        data[offset + GBE_NVM_CHECKSUM_OFFSET + 1] = 0;
        const UINT16 checksum = (UINT16)(GBE_NVM_CHECKSUM - gbeBankSum(data, offset));
        data[offset + GBE_NVM_CHECKSUM_OFFSET] = (char)(UINT8)checksum;
        data[offset + GBE_NVM_CHECKSUM_OFFSET + 1] = (char)(checksum >> 8);
    }
}

} // namespace

USTATUS FfsOperations::extract(const UModelIndex & index, UString & name, UByteArray & extracted, const UINT8 mode)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    name = uniqueItemName(index);
    if (mode == EXTRACT_MODE_AS_IS) {
        extracted.clear();
        extracted += model->full(index);
    }
    else if (mode == EXTRACT_MODE_BODY) {
        name += UString("_body");
        extracted.clear();
        extracted += model->body(index);
    }
    else if (mode == EXTRACT_MODE_UNCOMPRESSED) {
        name += UString("_uncompressed");
        extracted.clear();
        extracted += model->uncompressedData(index);
    }
    else {
        return U_UNKNOWN_EXTRACT_MODE;
    }
    return U_SUCCESS;
}

USTATUS FfsOperations::replace(const UModelIndex & index, UByteArray & data, const UINT8 mode)
{
    if (!index.isValid() || !index.parent().isValid())
        return U_INVALID_PARAMETER;

    lastReplacement = UModelIndex();
    UByteArray replacement;
    if (mode == REPLACE_MODE_AS_IS)
        replacement = data;
    else if (mode == REPLACE_MODE_BODY)
        replacement = model->header(index) + data + model->tail(index);
    else
        return U_UNKNOWN_REPLACE_MODE;
    if (replacement.isEmpty())
        return U_INVALID_PARAMETER;

    // Parse the replacement after the item it replaces, so the order of the items in their parent stays
    const UModelIndex parent = index.parent();
    UModelIndex next;
    if (index.row() + 1 < model->rowCount(parent))
        next = model->index(index.row() + 1, 0, parent);
    model->setInsertionPoint(next);

    ParserContext context(model);
    UModelIndex newIndex;
    USTATUS result = U_NOT_IMPLEMENTED;
    const UINT32 offset = model->offset(index);
    switch (model->type(index)) {
        case Types::File:
            result = parseFileHeader(context, replacement, offset, parent, newIndex);
            if (result == U_SUCCESS)
                result = parseFileBody(context, newIndex);
            break;
        case Types::Section:
            result = parseSectionHeader(context, replacement, offset, parent, newIndex);
            if (result == U_SUCCESS)
                result = parseSectionBody(context, newIndex);
            break;
        case Types::Volume:
            result = parseVolumeHeader(context, replacement, offset, parent, newIndex);
            if (result == U_SUCCESS)
                result = parseVolumeBody(context, newIndex);
            break;
        case Types::Padding:
            newIndex = model->addItem(offset, Types::Padding, model->subtype(index), model->name(index), UString(),
                                      UString(), UByteArray(), replacement, UByteArray(), Fixed, parent);
            if (newIndex.isValid())
                result = U_SUCCESS;
            else
                result = U_OUT_OF_RESOURCES;
            break;
        case Types::Region:
            result = parseIntelRegion(context, model->subtype(index), replacement, offset, parent, newIndex);
            break;
        default: break;
    }
    model->setInsertionPoint(UModelIndex());

    if (result == U_STORES_NOT_FOUND || result == U_VOLUMES_NOT_FOUND || result == U_INVALID_VOLUME) {
        if (newIndex.isValid())
            result = U_SUCCESS;
    }
    if (result != U_SUCCESS || !newIndex.isValid()) {
        if (newIndex.isValid())
            model->setAction(newIndex, Actions::Remove);
        if (result == U_SUCCESS)
            return U_ITEM_NOT_FOUND;
        return result;
    }

    model->setAction(index, Actions::Remove);
    model->setAction(newIndex, Actions::Replace);
    lastReplacement = newIndex;
    return rebuild(parent);
}

USTATUS FfsOperations::replaceWithItem(const UModelIndex & target, const TreeModel & donor,
                                       const UModelIndex & source)
{
    if (!target.isValid() || !source.isValid() || model->type(target) != donor.type(source))
        return U_INVALID_PARAMETER;
    UByteArray data = donor.full(source);
    if (data.isEmpty())
        return U_INVALID_PARAMETER;
    return replace(target, data, REPLACE_MODE_AS_IS);
}

USTATUS FfsOperations::transplantBlock(const UModelIndex & target, const TreeModel & donor,
                                       const UModelIndex & source)
{
    if (!target.isValid() || !source.isValid() || model->type(target) != donor.type(source))
        return U_INVALID_PARAMETER;

    UByteArray data = donor.full(source);
    if (data.isEmpty())
        return U_INVALID_PARAMETER;

    UINT32 size = 0;
    UINT8 fill = ERASED_BYTE;
    const UINT8 targetType = model->type(target);
    if (targetType == Types::Region) {
        const UINT8 subtype = model->subtype(target);
        const bool knownSubtype = subtype == Subtypes::GbeRegion || subtype == Subtypes::EcRegion;
        if (!knownSubtype || donor.subtype(source) != subtype)
            return U_INVALID_PARAMETER;
        size = model->bodySize(target);
    }
    else if (targetType == Types::Padding) {
        size = model->fullSize(target);
        if (model->subtype(target) == Subtypes::ZeroPadding)
            fill = 0x00;
    }
    else {
        return U_INVALID_PARAMETER;
    }

    if (data.size() > (int)size)
        data = data.left(size);
    else if (data.size() < (int)size)
        data += UByteArray(size - data.size(), (char)fill);
    if (targetType == Types::Region && model->subtype(target) == Subtypes::GbeRegion)
        repairGbeNvm(data);

    return replace(target, data, REPLACE_MODE_AS_IS);
}

USTATUS FfsOperations::insertFile(const UModelIndex & volume, const UByteArray & data, const UINT8 mode,
                                  const UModelIndex & reference)
{
    if (!volume.isValid() || model->type(volume) != Types::Volume || data.isEmpty())
        return U_INVALID_PARAMETER;
    if (mode != CREATE_MODE_PREPEND && mode != CREATE_MODE_BEFORE && mode != CREATE_MODE_AFTER)
        return U_INVALID_PARAMETER;

    UModelIndex before;
    if (mode == CREATE_MODE_PREPEND) {
        if (model->rowCount(volume) > 0) {
            const UModelIndex last = model->index(model->rowCount(volume) - 1, 0, volume);
            if (model->type(last) == Types::FreeSpace)
                before = last;
        }
    }
    if (mode == CREATE_MODE_BEFORE) {
        if (!reference.isValid() || reference.parent() != volume)
            return U_INVALID_PARAMETER;
        before = reference;
    }
    if (mode == CREATE_MODE_AFTER) {
        if (!reference.isValid() || reference.parent() != volume)
            return U_INVALID_PARAMETER;
        if (reference.row() + 1 < model->rowCount(volume))
            before = model->index(reference.row() + 1, 0, volume);
    }

    UINT32 offset = (UINT32)model->bodySize(volume);
    if (before.isValid())
        offset = model->offset(before);
    model->setInsertionPoint(before);
    ParserContext context(model);
    UModelIndex newIndex;
    USTATUS result = parseFileHeader(context, data, offset, volume, newIndex);
    if (result == U_SUCCESS)
        result = parseFileBody(context, newIndex);
    model->setInsertionPoint(UModelIndex());

    if (result || !newIndex.isValid()) {
        if (newIndex.isValid())
            model->setAction(newIndex, Actions::Remove);
        if (result)
            return result;
        return U_ITEM_NOT_FOUND;
    }

    model->setAction(newIndex, Actions::Insert);
    lastReplacement = newIndex;
    return rebuild(volume);
}

USTATUS FfsOperations::remove(const UModelIndex & index)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    model->setAction(index, Actions::Remove);
    const UModelIndex parent = index.parent();
    if (parent.isValid() && model->type(parent) != Types::Root && model->action(parent) == Actions::NoAction)
        return rebuild(parent);
    return U_SUCCESS;
}

USTATUS FfsOperations::erase(const UModelIndex & index)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;
    if (model->type(index) != Types::File && model->type(index) != Types::Section)
        return U_INVALID_PARAMETER;

    model->setAction(index, Actions::Erase);
    const UModelIndex parent = index.parent();
    if (parent.isValid() && model->type(parent) != Types::Root && model->action(parent) == Actions::NoAction)
        return rebuild(parent);
    return U_SUCCESS;
}

USTATUS FfsOperations::rebuild(const UModelIndex & index)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    model->setAction(index, Actions::Rebuild);
    const UModelIndex parent = index.parent();
    if (parent.isValid() && model->type(parent) != Types::Root && model->action(parent) == Actions::NoAction)
        rebuild(parent);
    return U_SUCCESS;
}
