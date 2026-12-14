/* fssops.cpp

 Copyright (c) 2015, Nikolaj Schlej. All rights reserved.
 This program and the accompanying materials
 are licensed and made available under the terms and conditions of the BSD License
 which accompanies this distribution.  The full text of the license may be found at
 http://opensource.org/licenses/bsd-license.php

 THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
 WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

 */

#include "ffsops.h"
#include "ffs.h"
#include "gbe.h"
#include "utility.h"

USTATUS FfsOperations::extract(const UModelIndex & index, UString & name, UByteArray & extracted, const UINT8 mode)
{
    // Sanity check
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    // Default name
    name = uniqueItemName(index);

    // Get extracted data
    if (mode == EXTRACT_MODE_AS_IS) {
        // Extract as is, with header body and tail
        extracted.clear();
        extracted += model->full(index);
    }
    else if (mode == EXTRACT_MODE_BODY) {
        name += UString("_body");
        // Extract without header and tail
        extracted.clear();
        extracted += model->body(index);
    }
    else if (mode == EXTRACT_MODE_UNCOMPRESSED) {
        name += UString("_uncompressed");
        extracted.clear();
        extracted += model->uncompressedData(index);
    }
    else
        return U_UNKNOWN_EXTRACT_MODE;

    return U_SUCCESS;
}

USTATUS FfsOperations::replace(const UModelIndex & index, UByteArray & data, const UINT8 mode)
{
    // Sanity check
    if (!index.isValid() || !index.parent().isValid())
        return U_INVALID_PARAMETER;

    lastReplacement = UModelIndex();

    // The replacement is a whole item, or its body with the header and tail of the item it replaces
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

    FfsParser parser(model);
    UModelIndex newIndex;
    USTATUS result = U_NOT_IMPLEMENTED;
    const UINT32 offset = model->offset(index);
    switch (model->type(index)) {
        case Types::File:
            result = parser.parseFileHeader(replacement, offset, parent, newIndex);
            if (result == U_SUCCESS)
                result = parser.parseFileBody(newIndex);
            break;
        case Types::Section:
            result = parser.parseSectionHeader(replacement, offset, parent, newIndex);
            if (result == U_SUCCESS)
                result = parser.parseSectionBody(newIndex);
            break;
        case Types::Volume:
            result = parser.parseVolumeHeader(replacement, offset, parent, newIndex);
            if (result == U_SUCCESS)
                result = parser.parseVolumeBody(newIndex);
            break;
        case Types::Padding:
            // A transplant keeps the padding size and kind, and the builder passes the new bytes through
            newIndex = model->addItem(offset, Types::Padding, model->subtype(index), model->name(index), UString(),
                                      UString(), UByteArray(), replacement, UByteArray(), Fixed, parent);
            result = newIndex.isValid() ? U_SUCCESS : U_OUT_OF_RESOURCES;
            break;
        case Types::Region: {
            // Every region subtype is replaceable: the ones with a parser of their own go through it, and the
            // rest keep their bytes as a region, with the contents tried as a raw area first
            const UINT8 subtype = model->subtype(index);
            if (subtype == Subtypes::BiosRegion)
                result = parser.parseBiosRegion(replacement, offset, parent, newIndex);
            else if (subtype == Subtypes::MeRegion)
                result = parser.parseMeRegion(replacement, offset, parent, newIndex);
            else if (subtype == Subtypes::GbeRegion)
                result = parser.parseGbeRegion(replacement, offset, parent, newIndex);
            else if (subtype == Subtypes::PdrRegion)
                result = parser.parsePdrRegion(replacement, offset, parent, newIndex);
            else if (subtype == Subtypes::OsseRegion)
                result = parser.parseOsseRegion(replacement, offset, parent, newIndex);
            else if (subtype == Subtypes::DevExp1Region)
                result = parser.parseDevExp1Region(replacement, offset, parent, newIndex);
            else {
                result = parser.parseGenericRegion(subtype, replacement, offset, parent, newIndex);
                if (result == U_SUCCESS && newIndex.isValid()) {
                    // Microcode and EC regions hold recognisable items; anything else is kept as one padding
                    if (subtype == Subtypes::MicrocodeRegion || subtype == Subtypes::EcRegion)
                        result = parser.parseRawArea(newIndex);
                    if (result || model->rowCount(newIndex) == 0) {
                        addPadding(model, 0, replacement, newIndex);
                        result = U_SUCCESS;
                    }
                }
            }
            // A region parser that keeps the bytes without breaking them into items still needs its body
            // tiled, or the builder sees an empty region body and refuses the rebuild
            if (result == U_SUCCESS && newIndex.isValid() && model->rowCount(newIndex) == 0)
                addPadding(model, 0, replacement, newIndex);
        } break;
        default: break;
    }
    model->setInsertionPoint(UModelIndex());

    // A body that holds no items of its own is no failure: a raw section or an unknown section keeps its bytes
    if (result == U_STORES_NOT_FOUND || result == U_VOLUMES_NOT_FOUND || result == U_INVALID_VOLUME) {
        if (newIndex.isValid())
            result = U_SUCCESS;
    }
    if (result != U_SUCCESS || !newIndex.isValid()) {
        if (newIndex.isValid())
            model->setAction(newIndex, Actions::Remove);
        return result == U_SUCCESS ? U_ITEM_NOT_FOUND : result;
    }

    // The item it replaces is removed from the built image, and the new one takes its place
    model->setAction(index, Actions::Remove);
    model->setAction(newIndex, Actions::Replace);
    lastReplacement = newIndex;
    return rebuild(parent);
}

USTATUS FfsOperations::replaceWithItem(const UModelIndex & target, const TreeModel & donor,
                                       const UModelIndex & source)
{
    // Both items have to exist and be of the same kind; a section is not a replacement for a file
    if (!target.isValid() || !source.isValid() || model->type(target) != donor.type(source))
        return U_INVALID_PARAMETER;
    UByteArray data = donor.full(source);
    if (data.isEmpty())
        return U_INVALID_PARAMETER;
    return replace(target, data, REPLACE_MODE_AS_IS);
}

// The sum of the 64 little-endian words of an NVM bank, with its checksum word at 7Eh
static UINT16 gbeBankSum(const UByteArray & data, const UINT32 bankOffset)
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
static void repairGbeNvm(UByteArray & data)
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

    // Both halves then carry the same MAC and bank identity, as a replacement GbE should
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
        const UINT32 useWordOffset = offset + 0x26; // Word 13h
        UINT16 useWord = (UINT8)data[useWordOffset] | ((UINT16)(UINT8)data[useWordOffset + 1] << 8);
        useWord = (UINT16)((useWord & ~0xC000) | 0x8000);
        data[useWordOffset] = (char)(useWord & 0xFF);
        data[useWordOffset + 1] = (char)(useWord >> 8);

        data[offset + GBE_NVM_CHECKSUM_OFFSET] = 0;
        data[offset + GBE_NVM_CHECKSUM_OFFSET + 1] = 0;
        const UINT16 checksum = (UINT16)(GBE_NVM_CHECKSUM - gbeBankSum(data, offset));
        data[offset + GBE_NVM_CHECKSUM_OFFSET] = (char)(checksum & 0xFF);
        data[offset + GBE_NVM_CHECKSUM_OFFSET + 1] = (char)(checksum >> 8);
    }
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
    UINT8 fill = 0xFF;
    const UINT8 targetType = model->type(target);
    if (targetType == Types::Region) {
        const UINT8 subtype = model->subtype(target);
        if ((subtype != Subtypes::GbeRegion && subtype != Subtypes::EcRegion) || donor.subtype(source) != subtype)
            return U_INVALID_PARAMETER;
        size = (UINT32)model->bodySize(target);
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
    // The file goes into a volume, before a file already in it or before the free space at its end
    if (!volume.isValid() || model->type(volume) != Types::Volume || data.isEmpty())
        return U_INVALID_PARAMETER;

    UModelIndex before;
    if (mode == CREATE_MODE_PREPEND) {
        if (model->rowCount(volume) > 0) {
            const UModelIndex last = model->index(model->rowCount(volume) - 1, 0, volume);
            if (model->type(last) == Types::FreeSpace)
                before = last;
        }
    }
    else if (mode == CREATE_MODE_BEFORE || mode == CREATE_MODE_AFTER) {
        if (!reference.isValid() || reference.parent() != volume)
            return U_INVALID_PARAMETER;
        if (mode == CREATE_MODE_BEFORE)
            before = reference;
        else if (reference.row() + 1 < model->rowCount(volume))
            before = model->index(reference.row() + 1, 0, volume);
    }
    else {
        return U_INVALID_PARAMETER;
    }

    const UINT32 offset = before.isValid() ? model->offset(before) : (UINT32)model->bodySize(volume);
    model->setInsertionPoint(before);
    FfsParser parser(model);
    UModelIndex newIndex;
    USTATUS result = parser.parseFileHeader(data, offset, volume, newIndex);
    if (result == U_SUCCESS)
        result = parser.parseFileBody(newIndex);
    model->setInsertionPoint(UModelIndex());

    if (result || !newIndex.isValid()) {
        if (newIndex.isValid())
            model->setAction(newIndex, Actions::Remove);
        return result ? result : U_ITEM_NOT_FOUND;
    }

    // The builder includes inserted items in place, and the volume absorbs them in its free space
    model->setAction(newIndex, Actions::Insert);
    lastReplacement = newIndex;
    return rebuild(volume);
}

USTATUS FfsOperations::remove(const UModelIndex & index)
{
    // Sanity check
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    // Set remove action
    model->setAction(index, Actions::Remove);

    // Rebuild parent, if it has no action now
    UModelIndex parent = index.parent();
    if (parent.isValid() && model->type(parent) != Types::Root && model->action(parent) == Actions::NoAction)
        return rebuild(parent);

    return U_SUCCESS;
}

USTATUS FfsOperations::erase(const UModelIndex & index)
{
    // Sanity check
    if (!index.isValid())
        return U_INVALID_PARAMETER;
    if (model->type(index) != Types::File && model->type(index) != Types::Section)
        return U_INVALID_PARAMETER;

    // An erased item keeps its bytes in the image: no other item moves, so a VTF or FIT target survives
    model->setAction(index, Actions::Erase);
    const UModelIndex parent = index.parent();
    if (parent.isValid() && model->type(parent) != Types::Root && model->action(parent) == Actions::NoAction)
        return rebuild(parent);
    return U_SUCCESS;
}

USTATUS FfsOperations::rebuild(const UModelIndex & index)
{
    // Sanity check
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    // On insert action, set insert action for children
    //if (action == Actions::Insert)
    //    for (int i = 0; i < item->childCount(); i++)
    //        setAction(index.child(i, 0), Actions::Insert);

    // Set rebuild action
    model->setAction(index, Actions::Rebuild);

    // Rebuild parent, if it has no action now
    UModelIndex parent = index.parent();
    if (parent.isValid() && model->type(parent) != Types::Root && model->action(parent) == Actions::NoAction)
        rebuild(parent);

    return U_SUCCESS;
}
