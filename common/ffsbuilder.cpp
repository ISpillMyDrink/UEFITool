/* fssbuilder.cpp

  Copyright (c) 2015, Nikolaj Schlej. All rights reserved.
  This program and the accompanying materials
  are licensed and made available under the terms and conditions of the BSD License
  which accompanies this distribution.  The full text of the license may be found at
  http://opensource.org/licenses/bsd-license.php

  THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
  WITHOUTWARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

 */
#include "ffsbuilder.h"

#include <cstring>
#include <vector>

#include "descriptor.h"
#include "ffs.h"
#include "intel_fit.h"
#include "nvram.h"
#include "parsingdata.h"
#include "peimage.h"
#include "utility.h"

#include "Tiano/EfiTianoCompress.h"
#include "LZMA/LzmaCompress.h"
#include "LZMA/SDK/C/Bra.h"

USTATUS FfsBuilder::erase(const UModelIndex & index, UByteArray & erased)
{
    // Sanity check
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    // Try to get emptyByte value from item's parsing data
    UINT8 emptyByte = 0xFF;
    VOLUME_PARSING_DATA volumeParsingData;
    FILE_PARSING_DATA fileParsingData;
    if (model->type(index) == Types::Volume && model->parsingData(index, volumeParsingData)) {
        emptyByte = volumeParsingData.emptyByte;
    }
    else if (model->type(index) == Types::File && model->parsingData(index, fileParsingData)) {
        emptyByte = fileParsingData.emptyByte;
    }

    erased = UByteArray(model->fullSize(index), emptyByte);

    return U_SUCCESS;
}

// A volume top file is called at a fixed address, so the builder finds it by its GUID rather than by the text
// the parser gave it, which a rename or a translation would change
static bool isVolumeTopFile(const TreeModel* model, const UModelIndex & index)
{
    if (model->type(index) != Types::File)
        return false;
    const UByteArray header = model->header(index);
    return header.size() >= (int)EFI_FFS_VOLUME_TOP_FILE_GUID.size()
        && header.left(EFI_FFS_VOLUME_TOP_FILE_GUID.size()) == EFI_FFS_VOLUME_TOP_FILE_GUID;
}

// Whether an item holds anything that an edit marked, which is what makes a rebuild above it change anything
static bool hasChangedDescendant(const TreeModel* model, const UModelIndex & index)
{
    for (int i = 0; i < model->rowCount(index); i++) {
        const UModelIndex child = model->index(i, 0, index);
        if (model->action(child) != Actions::NoAction || hasChangedDescendant(model, child))
            return true;
    }
    return false;
}

UINT32 FfsBuilder::builtOffset(const UModelIndex & index) const
{
    if (!index.isValid())
        return UINT32_MAX;
    const std::map<const void*, UINT32>::const_iterator found = builtOffsets.find(index.internalPointer());
    return found == builtOffsets.end() ? UINT32_MAX : found->second;
}

// build() uses the base its parent computed, so every item knows where it landed in the built image
USTATUS FfsBuilder::buildAt(const UModelIndex & index, UByteArray & data, const UINT32 base)
{
    const UINT32 previous = builtBase;
    builtBase = base;
    const USTATUS result = build(index, data);
    builtBase = previous;
    return result;
}

// An item the builder passes through keeps the relative offsets of everything below it, which a FIT row or the
// VTF pointer may need even when only an ancestor is rebuilt
void FfsBuilder::recordOffsets(const UModelIndex & index, const UINT32 base)
{
    for (int i = 0; i < model->rowCount(index); i++) {
        const UModelIndex child = model->index(i, 0, index);
        const UINT32 childBase = base + model->offset(child);
        builtOffsets[child.internalPointer()] = childBase;
        recordOffsets(child, childBase);
    }
}

USTATUS FfsBuilder::build(const UModelIndex & root, UByteArray & image)
{
    USTATUS result = U_SUCCESS;

    if (!root.isValid())
        return U_INVALID_PARAMETER;

    if (!root.parent().isValid())
        builtOffsets.clear();
    builtOffsets[root.internalPointer()] = builtBase;
    if (model->action(root) == Actions::NoAction)
        recordOffsets(root, builtBase);

    switch (model->type(root)) {
        case Types::Root:
            if (model->rowCount(root))
                result = build(model->index(0, 0, root), image);
            else
                image.clear();
            break;
        case Types::Capsule: result = buildCapsule(root, image); break;
        case Types::Image:
            if (model->subtype(root) == Subtypes::IntelImage || model->subtype(root) == Subtypes::UefiImage)
                result = buildRawArea(root, image);
            else
                result = buildGeneric(root, image);
            break;
        case Types::Region:  result = buildRawArea(root, image); break;
        case Types::Padding: result = buildPadding(root, image); break;
        case Types::Volume:  result = buildVolume(root, image); break;
        case Types::File:    result = buildFile(root, image); break;
        case Types::Section: result = buildSection(root, image); break;
        default:             result = buildGeneric(root, image); break;
    }

    if (result == U_SUCCESS && !root.parent().isValid() && !fitTargets.empty())
        result = relocateFit(root, image);
    return result;
}

// The counterpart of an old child below the item that replaced its parent. The row, name and kind narrow it
// down, and a removed item is never its own counterpart
static UModelIndex fitChildFor(const TreeModel* model, const UModelIndex & parent, const UModelIndex & oldChild)
{
    const UINT8 type = model->type(oldChild);
    const UINT8 subtype = model->subtype(oldChild);
    int fallback = -1;
    const int row = oldChild.row();
    if (row < model->rowCount(parent)) {
        const UModelIndex candidate = model->index(row, 0, parent);
        if (model->action(candidate) != Actions::Remove
            && model->type(candidate) == type
            && model->subtype(candidate) == subtype)
            fallback = row;
    }
    for (int i = 0; i < model->rowCount(parent); i++) {
        const UModelIndex candidate = model->index(i, 0, parent);
        if (model->action(candidate) == Actions::Remove
            || model->type(candidate) != type
            || model->subtype(candidate) != subtype)
            continue;
        if (model->name(candidate) == model->name(oldChild)
            && model->text(candidate) == model->text(oldChild)
            && model->offset(candidate) == model->offset(oldChild))
            return candidate;
        if (fallback < 0)
            fallback = i;
    }
    return fallback < 0 ? UModelIndex() : model->index(fallback, 0, parent);
}

// An item an edit removed is replaced by an item the builder keeps. A replacement of an ancestor also carries
// the old item's descendants, so follow the path down to the target
static UModelIndex fitSurvivingItem(const TreeModel* model, const UModelIndex & item)
{
    if (!item.isValid())
        return UModelIndex();
    const UModelIndex parent = item.parent();
    if (!parent.isValid())
        return item;
    const UModelIndex newParent = fitSurvivingItem(model, parent);
    if (!newParent.isValid())
        return UModelIndex();
    if (newParent == parent && model->action(item) != Actions::Remove)
        return item;
    return fitChildFor(model, newParent, item);
}

static UModelIndex lastVolumeTopFile(const TreeModel* model, const UModelIndex & index)
{
    UModelIndex found = isVolumeTopFile(model, index) ? index : UModelIndex();
    for (int i = 0; i < model->rowCount(index); i++) {
        const UModelIndex child = lastVolumeTopFile(model, model->index(i, 0, index));
        if (child.isValid())
            found = child;
    }
    return found;
}

// Serve each FIT entry that points at an item from the old position of that item to its new one, then rewrite the
// VTF pointer when the table itself moved and recalculate the table checksum
USTATUS FfsBuilder::relocateFit(const UModelIndex & root, UByteArray & image)
{
    if (fitPointer == 0 || fitAddressDiff == 0 || fitPointer < fitAddressDiff)
        return U_SUCCESS;

    // The header row of the parsed table names the item holding it, which survives an edit that overwrote its
    // old address with a replacement
    const UModelIndex oldFitItem = fitTargets.empty() ? UModelIndex() : fitTargets[0];
    const UModelIndex fitItem = fitSurvivingItem(model, oldFitItem);
    const UINT32 fitBase = builtOffset(fitItem);
    if (!oldFitItem.isValid() || !fitItem.isValid()) {
        msg(UString("relocateFit: the FIT table was removed by the edit"), oldFitItem);
        return U_INVALID_FIT;
    }
    if (fitBase == UINT32_MAX) {
        msg(UString("relocateFit: the FIT table is inside an item the edit removed"), fitItem);
        return U_INVALID_FIT;
    }
    if (fitBase > (UINT32)INT32_MAX)
        return U_INVALID_FIT;

    // Find the table inside the item the parser named, as an edit below it can move it within the file
    const UINT64 signatureValue = INTEL_FIT_SIGNATURE;
    const UByteArray signature(reinterpret_cast<const char*>(&signatureValue), sizeof(signatureValue));
    const UINT64 itemEnd = (UINT64)fitBase + model->fullSize(fitItem);
    int fitOffset = -1;
    for (int pos = image.indexOf(signature, (int)fitBase); pos >= 0 && (UINT64)pos < itemEnd;
         pos = image.indexOf(signature, pos + 1)) {
        INTEL_FIT_ENTRY header;
        if (ByteReader(image).read((UINT64)pos, header) && header.Type == INTEL_FIT_TYPE_HEADER) {
            fitOffset = pos;
            break;
        }
    }
    INTEL_FIT_ENTRY header;
    if (fitOffset < 0 || !ByteReader(image).read((UINT64)fitOffset, header) || header.Size < 1) {
        msg(UString("relocateFit: the FIT table is not where the old table was"), fitItem);
        return U_INVALID_FIT;
    }
    const UINT64 fitSize = (UINT64)header.Size * sizeof(INTEL_FIT_ENTRY);
    if ((UINT64)fitOffset + fitSize > (UINT64)image.size()) {
        msg(UString("relocateFit: the FIT table is too big for the built image"), fitItem);
        return U_INVALID_FIT;
    }
    if (header.Size != fitTargets.size()) {
        msg(UString("relocateFit: the FIT table row count changed"), fitItem);
        return U_INVALID_FIT;
    }

    std::vector<std::pair<UINT64, UINT64>> addressWrites;
    const ByteReader reader(image);
    for (UINT32 i = 1; i < header.Size && i < fitTargets.size(); i++) {
        INTEL_FIT_ENTRY entry;
        const UINT64 entryOffset = (UINT64)fitOffset + (UINT64)i * sizeof(INTEL_FIT_ENTRY);
        if (!reader.read(entryOffset, entry))
            break;
        const UModelIndex target = fitTargets[i];
        const UModelIndex newTarget = fitSurvivingItem(model, target);
        if (!target.isValid() || !newTarget.isValid())
            continue;
        const UINT32 targetBase = builtOffset(newTarget);
        if (targetBase == UINT32_MAX) {
            msg(UString("relocateFit: an item a FIT entry points at was removed"), target);
            return U_INVALID_FIT;
        }
        if (entry.Address <= fitAddressDiff)
            continue;
        const UINT64 oldEntryBase = entry.Address - fitAddressDiff;
        const UINT64 oldItemBase = model->base(target);
        if (oldEntryBase < oldItemBase)
            continue;
        const UINT64 newAddress = fitAddressDiff + (UINT64)targetBase + (oldEntryBase - oldItemBase);
        if (newAddress != entry.Address)
            addressWrites.push_back(std::make_pair(entryOffset, newAddress));
    }

    // The VTF keeps the physical address of the table, and the table moves when its file does
    const UINT64 fitAddress64 = (UINT64)fitOffset + fitAddressDiff;
    if (fitAddress64 > 0xFFFFFFFF)
        return U_INVALID_FIT;
    const UINT32 newFitAddress = (UINT32)fitAddress64;
    const UModelIndex vtf = lastVolumeTopFile(model, root);
    UINT32 pointerOffset = UINT32_MAX;
    if (vtf.isValid() && builtOffset(vtf) != UINT32_MAX && model->bodySize(vtf) >= INTEL_FIT_POINTER_OFFSET)
        pointerOffset =
            builtOffset(vtf) + model->headerSize(vtf) + model->bodySize(vtf) - INTEL_FIT_POINTER_OFFSET;
    else if (image.size() >= INTEL_FIT_POINTER_OFFSET)
        pointerOffset = (UINT32)image.size() - INTEL_FIT_POINTER_OFFSET;

    bool pointerWrite = false;
    if (pointerOffset != UINT32_MAX && (UINT64)pointerOffset + sizeof(UINT32) <= (UINT64)image.size()) {
        UINT32 storedPointer = 0;
        pointerWrite = reader.read(pointerOffset, storedPointer)
            && storedPointer == fitPointer
            && newFitAddress != fitPointer;
    }

    if (addressWrites.empty() && !pointerWrite)
        return U_SUCCESS;
    if (model->marking(fitItem) != BootGuardMarking::None) {
        msg(UString("relocateFit: the FIT table is inside a protected range"), fitItem);
        return U_INVALID_FIT;
    }
    if (pointerWrite && vtf.isValid() && model->marking(vtf) != BootGuardMarking::None) {
        msg(UString("relocateFit: the VTF pointer is inside a protected range"), vtf);
        return U_INVALID_FIT;
    }

    for (size_t i = 0; i < addressWrites.size(); i++)
        memcpy(image.data() + addressWrites[i].first, &addressWrites[i].second, sizeof(UINT64));
    if (pointerWrite)
        memcpy(image.data() + pointerOffset, &newFitAddress, sizeof(newFitAddress));

    // The FIT checksum covers the header and every entry, with its own byte zeroed
    UByteArray table = image.mid(fitOffset, (int)fitSize);
    const int checksumOffset = (int)offsetof(INTEL_FIT_ENTRY, Checksum);
    table[checksumOffset] = 0;
    table[checksumOffset] =
        (char)calculateChecksum8(reinterpret_cast<const UINT8*>(table.constData()), (UINT32)table.size());
    memcpy(image.data() + fitOffset, table.constData(), (size_t)fitSize);
    msg(UString("relocateFit: moved the FIT entries and the VTF pointer with their components"), fitItem);
    return U_SUCCESS;
}

USTATUS FfsBuilder::buildGeneric(const UModelIndex & index, UByteArray & data)
{
    // Sanity check
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    if (model->action(index) == Actions::NoAction) {
        data = model->full(index);
        return U_SUCCESS;
    }
    else if (model->action(index) == Actions::Remove) {
        data.clear();
        return U_SUCCESS;
    }
    else if (model->action(index) == Actions::Erase) {
        return erase(index, data);
    }

    // Items of a type the builder doesn't rebuild are passed through untouched
    msg(UString("buildGeneric: rebuilding of ")
            + itemTypeToUString(model->type(index))
            + UString(" items is not supported"),
        index);
    return U_NOT_IMPLEMENTED;
}

USTATUS FfsBuilder::buildChildren(const UModelIndex & index, UByteArray & data, const bool sectionAlignment,
                                  const bool fileAlignment, const UINT8 fillByte, const UINT32 base)
{
    data.clear();
    for (int i = 0; i < model->rowCount(index); i++) {
        const UModelIndex child = model->index(i, 0, index);
        const UINT8 type = model->type(child);

        // A removed item leaves no alignment bytes behind
        if (model->action(child) == Actions::Remove)
            continue;

        // Sections start on 4-byte boundaries of their file, and files on 8-byte ones of their volume
        if (sectionAlignment && type == Types::Section) {
            const UINT32 aligned = ALIGN4((UINT32)data.size());
            if (aligned > (UINT32)data.size())
                data += UByteArray(aligned - data.size(), '\x00');
        }
        if (fileAlignment && type == Types::File) {
            const UINT32 aligned = ALIGN8((UINT32)data.size());
            if (aligned > (UINT32)data.size())
                data += UByteArray(aligned - data.size(), (char)fillByte);
        }

        UByteArray childData;
        const USTATUS result = buildAt(child, childData, base + (UINT32)data.size());
        if (result)
            return result;
        data += childData;
    }
    return U_SUCCESS;
}

// Capsule headers keep the size of their body, which has to be updated when it changed. Vendor update
// containers have fields of their own, so only the layouts the parser knows are touched
void FfsBuilder::updateCapsuleSize(UByteArray & header, const UINT32 bodySize, const UINT8 subtype)
{
    if ((UINT32)header.size() < sizeof(EFI_CAPSULE_HEADER))
        return;
    if (subtype != Subtypes::UefiCapsule
        && subtype != Subtypes::AptioSignedCapsule
        && subtype != Subtypes::AptioUnsignedCapsule
        && subtype != Subtypes::ToshibaCapsule)
        return;

    const UByteArray guid = header.left(16);
    UINT32 headerSize = 0;
    if (!ByteReader(header).read(16, headerSize))
        return;
    if (headerSize > (UINT32)header.size())
        return;

    // Toshiba keeps its full size before the flags field, the other layouts at the end of the header
    if (guid == TOSHIBA_CAPSULE_GUID) {
        const UINT32 fullSize = (UINT32)header.size() + bodySize;
        memcpy(header.data() + 20, &fullSize, sizeof(fullSize));
        return;
    }

    // The UEFI layout, which the Aptio capsules reuse, ends with the capsule image size
    if ((UINT32)header.size() >= sizeof(EFI_CAPSULE_HEADER)) {
        const UINT32 imageSize = (UINT32)header.size() + bodySize;
        memcpy(header.data() + 24, &imageSize, sizeof(imageSize));
    }
}

USTATUS FfsBuilder::buildCapsule(const UModelIndex & index, UByteArray & capsule)
{
    // Sanity check
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    const UINT8 action = model->action(index);
    if (action == Actions::NoAction) {
        capsule = model->full(index);
        return U_SUCCESS;
    }
    else if (action == Actions::Remove) {
        capsule.clear();
        return U_SUCCESS;
    }
    else if (action != Actions::Rebuild && action != Actions::Replace) {
        msg(UString("buildCapsule: unexpected action ") + actionTypeToUString(action), index);
        return U_NOT_IMPLEMENTED;
    }

    // Nothing below it changed, so its own bytes are still the answer
    if (action == Actions::Rebuild && !hasChangedDescendant(model, index)) {
        capsule = model->full(index);
        return U_SUCCESS;
    }

    UByteArray body;
    // Build every child, as capsules of vendor update files can hold more than one image
    USTATUS result =
        buildChildren(index, body, false, false, 0xFF, builtBase + (UINT32)model->header(index).size());
    if (result)
        return result;

    // Bodies of capsules don't change size in this builder: a volume pads to its own size, and editing
    // anything below them that would grow it is refused
    if ((UINT32)body.size() > model->bodySize(index)) {
        msg(usprintf("buildCapsule: new capsule body size %Xh (%u) is bigger than the original %Xh (%u)",
                     (UINT32)body.size(), (UINT32)body.size(), model->bodySize(index), model->bodySize(index)),
            index);
        return U_INVALID_CAPSULE;
    }
    if ((UINT32)body.size() < model->bodySize(index))
        body += UByteArray(model->bodySize(index) - body.size(), '\xFF');

    UByteArray header = model->header(index);
    updateCapsuleSize(header, (UINT32)body.size(), model->subtype(index));
    capsule = header + body + model->tail(index);
    return U_SUCCESS;
}

USTATUS FfsBuilder::buildIntelImage(const UModelIndex & index, UByteArray & intelImage)
{
    return buildRawArea(index, intelImage);
}

USTATUS FfsBuilder::buildRawArea(const UModelIndex & index, UByteArray & rawArea)
{
    // Sanity check
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    const UINT8 action = model->action(index);
    if (action == Actions::NoAction) {
        rawArea = model->full(index);
        return U_SUCCESS;
    }
    else if (action == Actions::Remove) {
        rawArea.clear();
        return U_SUCCESS;
    }
    else if (action != Actions::Rebuild && action != Actions::Replace) {
        msg(UString("buildRawArea: unexpected action ") + actionTypeToUString(action), index);
        return U_NOT_IMPLEMENTED;
    }

    if (action == Actions::Rebuild && !hasChangedDescendant(model, index)) {
        rawArea = model->full(index);
        return U_SUCCESS;
    }

    // Rebuild the children in their order. Regions keep their size, and a volume below pads itself to its own
    UByteArray body;
    USTATUS result =
        buildChildren(index, body, false, false, 0xFF, builtBase + (UINT32)model->header(index).size());
    if (result)
        return result;

    if ((UINT32)body.size() != model->bodySize(index)) {
        msg(usprintf("buildRawArea: new area body size %Xh (%u) differs from the original %Xh (%u)",
                     (UINT32)body.size(), (UINT32)body.size(), model->bodySize(index), model->bodySize(index)),
            index);
        return U_INVALID_RAW_AREA;
    }

    rawArea = model->header(index) + body + model->tail(index);
    return U_SUCCESS;
}

USTATUS FfsBuilder::buildPadding(const UModelIndex & index, UByteArray & padding)
{
    // Sanity check
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    const UINT8 action = model->action(index);
    if (action == Actions::NoAction) {
        padding = model->full(index);
        return U_SUCCESS;
    }
    else if (action == Actions::Remove) {
        padding.clear();
        return U_SUCCESS;
    }
    else if (action == Actions::Erase) {
        return erase(index, padding);
    }
    else if (action == Actions::Replace) {
        padding = model->full(index);
        return U_SUCCESS;
    }

    msg(UString("buildPadding: unexpected action ") + actionTypeToUString(action), index);
    return U_NOT_IMPLEMENTED;
}

USTATUS FfsBuilder::buildNonUefiData(const UModelIndex & index, UByteArray & data)
{
    return buildPadding(index, data);
}

USTATUS FfsBuilder::buildFreeSpace(const UModelIndex & index, UByteArray & freeSpace)
{
    // Sanity check
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    freeSpace = model->full(index);
    return U_SUCCESS;
}

USTATUS FfsBuilder::buildPadFile(const UModelIndex & index, UByteArray & padFile)
{
    padFile = model->full(index);
    return U_SUCCESS;
}

USTATUS FfsBuilder::buildVolume(const UModelIndex & index, UByteArray & volume)
{
    // Sanity check
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    const UINT8 action = model->action(index);
    if (action == Actions::NoAction) {
        volume = model->full(index);
        return U_SUCCESS;
    }
    else if (action == Actions::Remove) {
        volume.clear();
        return U_SUCCESS;
    }
    else if (action != Actions::Rebuild && action != Actions::Replace) {
        msg(UString("buildVolume: unexpected action ") + actionTypeToUString(action), index);
        return U_NOT_IMPLEMENTED;
    }

    if (action == Actions::Rebuild && !hasChangedDescendant(model, index)) {
        volume = model->full(index);
        return U_SUCCESS;
    }

    UByteArray header = model->header(index);
    const UINT32 bodySize = model->bodySize(index);
    VOLUME_PARSING_DATA pdata = { };
    UINT8 emptyByte = 0xFF;
    if (model->parsingData(index, pdata))
        emptyByte = pdata.emptyByte;

    // Rebuild the files in order, keep the data after them in place, and let the free space absorb any change
    UByteArray body;
    bool hasVtf = false;
    bool sawVtf = false;
    bool layoutChanged = false;
    for (int i = 0; i < model->rowCount(index); i++) {
        const UModelIndex child = model->index(i, 0, index);
        const UINT8 type = model->type(child);

        // An inserted file before the Volume Top File moves it, so the volume refuses the edit below
        if (model->action(child) == Actions::Insert && !sawVtf)
            layoutChanged = true;

        // A Volume Top File is called at a fixed address, so the files before it must keep their sizes
        if (isVolumeTopFile(model, child)) {
            hasVtf = true;
            sawVtf = true;
        }

        // A removed file leaves no alignment bytes behind
        if (model->action(child) == Actions::Remove) {
            if (!sawVtf || isVolumeTopFile(model, child))
                layoutChanged = true;
            continue;
        }

        if (type == Types::FreeSpace) {
            // A free space at the end is the room the files may grow into, and it is rebuilt by the padding
            // below. One with items after it holds vendor data, so keep its bytes as they are
            bool last = true;
            for (int j = i + 1; j < model->rowCount(index); j++) {
                if (model->type(model->index(j, 0, index)) != Types::FreeSpace) {
                    last = false;
                    break;
                }
            }
            if (last)
                continue;
            body += model->full(child);
            continue;
        }

        if (type == Types::File) {
            // Files start on 8-byte boundaries of the volume
            const UINT32 aligned = ALIGN8((UINT32)body.size());
            if (aligned > (UINT32)body.size())
                body += UByteArray(aligned - body.size(), (char)emptyByte);
        }

        UByteArray childData;
        const USTATUS result = buildAt(child, childData, builtBase + (UINT32)header.size() + (UINT32)body.size());
        if (result)
            return result;
        if (!sawVtf && (UINT32)childData.size() != model->fullSize(child))
            layoutChanged = true;
        body += childData;
    }

    if (hasVtf && layoutChanged) {
        msg(UString("buildVolume: a Volume Top File is in the volume, so the size of the files before it can't "
                    "change"),
            index);
        return U_INVALID_VOLUME;
    }

    if ((UINT32)body.size() > bodySize) {
        msg(usprintf("buildVolume: new volume body size %Xh (%u) is bigger than the original %Xh (%u)",
                     (UINT32)body.size(), (UINT32)body.size(), bodySize, bodySize),
            index);
        return U_INVALID_VOLUME;
    }
    if ((UINT32)body.size() < bodySize)
        body += UByteArray(bodySize - body.size(), (char)emptyByte);

    // Recalculate the volume header checksum
    UINT16 headerLength = 0;
    if (header.size() >= 0x32)
        memcpy(&headerLength, header.constData() + 0x30, sizeof(headerLength));
    if (headerLength > (UINT32)header.size() || headerLength < sizeof(EFI_FIRMWARE_VOLUME_HEADER)) {
        msg(UString("buildVolume: invalid volume header length, reconstruction is not possible"), index);
        return U_INVALID_VOLUME;
    }
    UINT16 headerSum = 0;
    memset(header.data() + 0x32, 0, sizeof(UINT16));
    for (UINT32 i = 0; i + 1 < headerLength; i += 2)
        headerSum = (UINT16)(headerSum + ((UINT8)header[i] | ((UINT8)header[i + 1] << 8)));
    const UINT16 checksum = (UINT16)(0x10000 - headerSum);
    memcpy(header.data() + 0x32, &checksum, sizeof(checksum));

    // Apple volumes keep a CRC32 and a free space offset in the zero vector, which are still valid when the
    // files didn't move. Mark the volume as changed when they did
    if (pdata.hasAppleCrc32 && (UINT32)body.size() == bodySize) {
        UINT32 crc = (UINT32)crc32(0, reinterpret_cast<const UINT8*>(body.constData()), (uInt)body.size());
        memcpy(header.data() + 8, &crc, sizeof(crc));
        headerSum = 0;
        memset(header.data() + 0x32, 0, sizeof(UINT16));
        for (UINT32 i = 0; i + 1 < headerLength; i += 2)
            headerSum = (UINT16)(headerSum + ((UINT8)header[i] | ((UINT8)header[i + 1] << 8)));
        const UINT16 appleChecksum = (UINT16)(0x10000 - headerSum);
        memcpy(header.data() + 0x32, &appleChecksum, sizeof(appleChecksum));
    }

    volume = header + body;
    return U_SUCCESS;
}

USTATUS FfsBuilder::buildFile(const UModelIndex & index, UByteArray & file)
{
    // Sanity check
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    const UINT8 action = model->action(index);
    if (action == Actions::NoAction) {
        file = model->full(index);
        return U_SUCCESS;
    }
    else if (action == Actions::Remove) {
        file.clear();
        return U_SUCCESS;
    }
    else if (action == Actions::Erase)
        return erase(index, file);
    else if (action != Actions::Rebuild && action != Actions::Replace && action != Actions::Insert) {
        msg(UString("buildFile: unexpected action ") + actionTypeToUString(action), index);
        return U_NOT_IMPLEMENTED;
    }

    if (action == Actions::Rebuild && !hasChangedDescendant(model, index)) {
        file = model->full(index);
        return U_SUCCESS;
    }

    UByteArray header = model->header(index);
    if (header.size() != sizeof(EFI_FFS_FILE_HEADER) && header.size() != sizeof(EFI_FFS_FILE_HEADER2)) {
        msg(UString("buildFile: large files with a Lenovo header are not supported"), index);
        return U_NOT_IMPLEMENTED;
    }

    EFI_FFS_FILE_HEADER fileHeader;
    if (!ByteReader(header).read(0, fileHeader))
        return U_INVALID_FILE;

    // Rebuild the sections, or the raw contents of a data file
    UByteArray body;
    USTATUS result = U_SUCCESS;
    if (model->rowCount(index))
        result = buildChildren(index, body, true, false, 0x00, builtBase + (UINT32)header.size());
    else
        body = model->body(index);
    if (result)
        return result;

    // Data checksum and tail, which depend on the new body
    UINT8 revision = 2;
    const UModelIndex parent = index.parent();
    VOLUME_PARSING_DATA volumeParsingData;
    if (parent.isValid() && model->type(parent) == Types::Volume && model->parsingData(parent, volumeParsingData))
        revision = volumeParsingData.revision;

    UByteArray tail;
    if (revision == 1 && (fileHeader.Attributes & FFS_ATTRIB_TAIL_PRESENT) && !body.isEmpty())
        tail = UByteArray(2, '\x00');

    const UINT32 totalSize = (UINT32)header.size() + (UINT32)body.size() + (UINT32)tail.size();
    if (header.size() == sizeof(EFI_FFS_FILE_HEADER)) {
        if (totalSize >= EFI_SECTION2_IS_USED) {
            msg(UString("buildFile: resulting file is too big for a normal FFS header"), index);
            return U_INVALID_FILE;
        }
        uint32ToUint24(totalSize, reinterpret_cast<UINT8*>(header.data() + 20));
    }
    else {
        const UINT64 extendedSize = totalSize;
        memcpy(header.data() + 24, &extendedSize, sizeof(extendedSize));
    }

    // Header checksum covers the header with the state byte and both checksum bytes zero
    const UINT8 state = (UINT8)header[23];
    header[16] = 0;
    header[17] = 0;
    UINT8 sum = calculateSum8(reinterpret_cast<const UINT8*>(header.constData()), (UINT32)header.size());
    header[16] = (UINT8)(0x100 - (sum - state));

    UINT8 dataChecksum = revision == 1 ? FFS_FIXED_CHECKSUM : FFS_FIXED_CHECKSUM2;
    if (fileHeader.Attributes & FFS_ATTRIB_CHECKSUM) {
        dataChecksum = body.isEmpty()
            ? 0
            : calculateChecksum8(reinterpret_cast<const UINT8*>(body.constData()), (UINT32)body.size());
    }
    header[17] = (char)dataChecksum;

    if (!tail.isEmpty()) {
        tail[0] = (char)(UINT8)~header[16];
        tail[1] = (char)(UINT8)~header[17];
    }

    file = header + body + tail;
    return U_SUCCESS;
}

// Compresses data the way the section that held it did. Returns U_NOT_IMPLEMENTED for algorithms the
// decompressors know but nothing here can write
USTATUS FfsBuilder::compress(const UByteArray & data, const UINT8 algorithm, UByteArray & compressed)
{
    if (algorithm == COMPRESSION_ALGORITHM_NONE) {
        compressed = data;
        return U_SUCCESS;
    }

    std::vector<UINT8> output;
    const UINT8* source = reinterpret_cast<const UINT8*>(data.constData());
    const UINT32 sourceSize = (UINT32)data.size();

    if (algorithm == COMPRESSION_ALGORITHM_EFI11
        || algorithm == COMPRESSION_ALGORITHM_TIANO
        || algorithm == COMPRESSION_ALGORITHM_UNDECIDED) {
        // The two algorithms share a format, and only a decompression can tell which one an image used
        const bool tiano = algorithm != COMPRESSION_ALGORITHM_EFI11;
        UINT32 size = 0;
        USTATUS status = tiano ? TianoCompressLegacy(source, sourceSize, NULL, &size)
                               : EfiCompressLegacy(source, sourceSize, NULL, &size);
        if (status != U_BUFFER_TOO_SMALL) {
            status = tiano ? TianoCompress(source, sourceSize, NULL, &size)
                           : EfiCompress(source, sourceSize, NULL, &size);
            if (status != U_BUFFER_TOO_SMALL)
                return U_STANDARD_COMPRESSION_FAILED;
        }
        output.resize(size);
        status = tiano ? TianoCompressLegacy(source, sourceSize, output.data(), &size)
                       : EfiCompressLegacy(source, sourceSize, output.data(), &size);
        if (status != U_SUCCESS) {
            status = tiano ? TianoCompress(source, sourceSize, output.data(), &size)
                           : EfiCompress(source, sourceSize, output.data(), &size);
            if (status != U_SUCCESS)
                return U_STANDARD_COMPRESSION_FAILED;
        }
        compressed = UByteArray(reinterpret_cast<const char*>(output.data()), (int)size);
        return U_SUCCESS;
    }

    if (algorithm == COMPRESSION_ALGORITHM_ZLIB) {
        uLongf destinationSize = compressBound((uLong)sourceSize);
        output.resize(destinationSize);
        const int status = compress2(output.data(), &destinationSize, source, sourceSize, Z_DEFAULT_COMPRESSION);
        if (status != Z_OK)
            return U_ZLIB_COMPRESSION_FAILED;
        compressed = UByteArray(reinterpret_cast<const char*>(output.data()), (int)destinationSize);
        return U_SUCCESS;
    }

    if (algorithm == COMPRESSION_ALGORITHM_GZIP) {
        z_stream stream = { };
        if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK)
            return U_GZIP_COMPRESSION_FAILED;
        output.resize(deflateBound(&stream, sourceSize));
        stream.next_in = const_cast<Bytef*>(source);
        stream.avail_in = sourceSize;
        stream.next_out = output.data();
        stream.avail_out = (uInt)output.size();
        const int status = deflate(&stream, Z_FINISH);
        const uLong produced = stream.total_out;
        (void)deflateEnd(&stream);
        if (status != Z_STREAM_END)
            return U_GZIP_COMPRESSION_FAILED;
        compressed = UByteArray(reinterpret_cast<const char*>(output.data()), (int)produced);
        return U_SUCCESS;
    }

    if (algorithm == COMPRESSION_ALGORITHM_LZMA
        || algorithm == COMPRESSION_ALGORITHM_LZMAF86
        || algorithm == COMPRESSION_ALGORITHM_LZMA_INTEL_LEGACY) {
        UByteArray sourceCopy;
        if (algorithm == COMPRESSION_ALGORITHM_LZMAF86) {
            // The GUID names a section whose x86 branch conversion is undone after decompression
            sourceCopy = data;
            UINT32 state = 0;
            z7_BranchConvSt_X86_Enc(reinterpret_cast<Byte*>(sourceCopy.data()), (SizeT)sourceCopy.size(), 0,
                                    &state);
            source = reinterpret_cast<const UINT8*>(sourceCopy.constData());
        }
        UINT32 size = 0;
        USTATUS status = LzmaCompress(source, sourceSize, NULL, &size, 1U << 24);
        if (status != U_BUFFER_TOO_SMALL)
            return U_CUSTOMIZED_COMPRESSION_FAILED;
        output.resize(size);
        status = LzmaCompress(source, sourceSize, output.data(), &size, 1U << 24);
        if (status != U_SUCCESS)
            return U_CUSTOMIZED_COMPRESSION_FAILED;
        compressed = UByteArray(reinterpret_cast<const char*>(output.data()), (int)size);
        // The Intel legacy layout prefixes the LZMA stream with four bytes the decompressor skips
        if (algorithm == COMPRESSION_ALGORITHM_LZMA_INTEL_LEGACY)
            compressed = UByteArray(4, '\x00') + compressed;
        return U_SUCCESS;
    }

    return U_NOT_IMPLEMENTED;
}

USTATUS FfsBuilder::buildSection(const UModelIndex & index, UByteArray & section)
{
    // Sanity check
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    const UINT8 action = model->action(index);
    if (action == Actions::NoAction) {
        section = model->full(index);
        return U_SUCCESS;
    }
    else if (action == Actions::Remove) {
        section.clear();
        return U_SUCCESS;
    }
    else if (action == Actions::Erase)
        return erase(index, section);
    else if (action != Actions::Rebuild && action != Actions::Replace) {
        msg(UString("buildSection: unexpected action ") + actionTypeToUString(action), index);
        return U_NOT_IMPLEMENTED;
    }

    if (action == Actions::Rebuild && !hasChangedDescendant(model, index)) {
        section = model->full(index);
        return U_SUCCESS;
    }

    UByteArray header = model->header(index);
    const UINT8 type = model->subtype(index);

    // The common header is 4 bytes, or 8 with an extended size
    if ((UINT32)header.size() < sizeof(EFI_COMMON_SECTION_HEADER)) {
        msg(UString("buildSection: section header is too short"), index);
        return U_INVALID_SECTION;
    }

    UByteArray body;
    if (model->rowCount(index)) {
        USTATUS result = buildChildren(index, body, true, false, 0x00, builtBase + (UINT32)header.size());
        if (result)
            return result;
    }
    else
        body = model->body(index);

    if (type == EFI_SECTION_COMPRESSION) {
        COMPRESSED_SECTION_PARSING_DATA pdata = { };
        if (!model->parsingData(index, pdata)) {
            msg(UString("buildSection: compression section has no parsing data"), index);
            return U_INVALID_SECTION;
        }

        const UINT32 uncompressedSize = (UINT32)body.size();
        UByteArray compressed;
        USTATUS result = compress(body, pdata.algorithm, compressed);
        if (result) {
            msg(UString("buildSection: compression failed with error ") + errorCodeToUString(result), index);
            return result;
        }
        body = compressed;

        // Compression type and uncompressed size follow the common header
        const UINT32 commonHeaderSize = (UINT32)header.size() >= sizeof(EFI_COMMON_SECTION_HEADER2)
                && uint24ToUint32(reinterpret_cast<const UINT8*>(header.constData())) == EFI_SECTION2_IS_USED
            ? sizeof(EFI_COMMON_SECTION_HEADER2)
            : sizeof(EFI_COMMON_SECTION_HEADER);
        if ((UINT32)header.size() < commonHeaderSize + sizeof(EFI_COMPRESSION_SECTION)) {
            msg(UString("buildSection: compression section header is too short"), index);
            return U_INVALID_SECTION;
        }
        memcpy(header.data() + commonHeaderSize, &uncompressedSize, sizeof(uncompressedSize));
        UINT8 compressionType = EFI_NOT_COMPRESSED;
        if (pdata.algorithm == COMPRESSION_ALGORITHM_EFI11
            || pdata.algorithm == COMPRESSION_ALGORITHM_TIANO
            || pdata.algorithm == COMPRESSION_ALGORITHM_UNDECIDED)
            compressionType = EFI_STANDARD_COMPRESSION;
        else if (pdata.algorithm != COMPRESSION_ALGORITHM_NONE)
            compressionType = EFI_CUSTOMIZED_COMPRESSION;
        header[commonHeaderSize + 4] = (char)compressionType;
    }
    else if (type == EFI_SECTION_GUID_DEFINED) {
        const UINT32 commonHeaderSize = (UINT32)header.size() >= sizeof(EFI_COMMON_SECTION_HEADER2)
                && uint24ToUint32(reinterpret_cast<const UINT8*>(header.constData())) == EFI_SECTION2_IS_USED
            ? sizeof(EFI_COMMON_SECTION_HEADER2)
            : sizeof(EFI_COMMON_SECTION_HEADER);
        EFI_GUID_DEFINED_SECTION guidedHeader;
        if (!ByteReader(header).read(commonHeaderSize, guidedHeader)) {
            msg(UString("buildSection: GUIDed section header is too short"), index);
            return U_INVALID_SECTION;
        }
        const UByteArray guid(reinterpret_cast<const char*>(&guidedHeader.SectionDefinitionGuid),
                              sizeof(EFI_GUID));
        const bool isCompression = guid == EFI_GUIDED_SECTION_TIANO
            || guid == EFI_GUIDED_SECTION_LZMA
            || guid == EFI_GUIDED_SECTION_LZMA_HP
            || guid == EFI_GUIDED_SECTION_LZMA_MS
            || guid == EFI_GUIDED_SECTION_LZMAF86
            || guid == EFI_GUIDED_SECTION_GZIP
            || guid == EFI_GUIDED_SECTION_ZLIB_AMD;

        if (model->compressed(index)) {
            UINT8 algorithm = COMPRESSION_ALGORITHM_NONE;
            if (guid == EFI_GUIDED_SECTION_TIANO)
                algorithm = COMPRESSION_ALGORITHM_TIANO;
            else if (guid == EFI_GUIDED_SECTION_LZMA
                     || guid == EFI_GUIDED_SECTION_LZMA_HP
                     || guid == EFI_GUIDED_SECTION_LZMA_MS)
                algorithm = COMPRESSION_ALGORITHM_LZMA;
            else if (guid == EFI_GUIDED_SECTION_LZMAF86)
                algorithm = COMPRESSION_ALGORITHM_LZMAF86;
            else if (guid == EFI_GUIDED_SECTION_GZIP)
                algorithm = COMPRESSION_ALGORITHM_GZIP;
            else if (guid == EFI_GUIDED_SECTION_ZLIB_AMD)
                algorithm = COMPRESSION_ALGORITHM_ZLIB;
            else {
                msg(UString(
                        "buildSection: rebuilding a section compressed by an unsupported GUID is not supported"),
                    index);
                return U_NOT_IMPLEMENTED;
            }

            UByteArray compressed;
            USTATUS result = compress(body, algorithm, compressed);
            if (result) {
                msg(UString("buildSection: compression failed with error ") + errorCodeToUString(result), index);
                return result;
            }
            body = compressed;

            // The AMD Zlib header follows the GUID header and carries the size of the stream after it
            if (guid == EFI_GUIDED_SECTION_ZLIB_AMD) {
                const UINT32 amdHeaderOffset = commonHeaderSize + (UINT32)sizeof(EFI_GUID_DEFINED_SECTION);
                if ((UINT32)header.size() < amdHeaderOffset + (UINT32)sizeof(EFI_AMD_ZLIB_SECTION_HEADER)) {
                    msg(UString("buildSection: AMD Zlib section header is too short"), index);
                    return U_INVALID_SECTION;
                }
                const UINT32 compressedSize = (UINT32)body.size();
                memcpy(header.data() + amdHeaderOffset + 0x14, &compressedSize, sizeof(compressedSize));
            }
        }

        // A CRC32 section keeps the checksum of its data in the header
        if (guid == EFI_GUIDED_SECTION_CRC32 && header.size() >= 4) {
            UINT32 crc = (UINT32)crc32(0, reinterpret_cast<const UINT8*>(body.constData()), (uInt)body.size());
            memcpy(header.data() + header.size() - 4, &crc, sizeof(crc));
        }
        else if (!isCompression && (guidedHeader.Attributes & EFI_GUIDED_SECTION_PROCESSING_REQUIRED)) {
            msg(UString("buildSection: the signature of a processed GUIDed section becomes invalid after changes"),
                index);
        }
    }

    // Correct the section size, extended or normal
    const UINT32 totalSize = (UINT32)header.size() + (UINT32)body.size();
    const bool extended = (UINT32)header.size() >= sizeof(EFI_COMMON_SECTION_HEADER2)
        && uint24ToUint32(reinterpret_cast<const UINT8*>(header.constData())) == EFI_SECTION2_IS_USED;
    if (extended)
        memcpy(header.data() + 4, &totalSize, sizeof(totalSize));
    else {
        if (totalSize >= EFI_SECTION2_IS_USED) {
            msg(UString("buildSection: resulting section is too big for a normal section header"), index);
            return U_INVALID_SECTION;
        }
        uint32ToUint24(totalSize, reinterpret_cast<UINT8*>(header.data()));
    }

    section = header + body;
    return U_SUCCESS;
}
