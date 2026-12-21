/* fssbuilder.cpp

 Copyright (c) 2015, Nikolaj Schlej. All rights reserved.
 This program and the accompanying materials
 are licensed and made available under the terms and conditions of the BSD License
 which accompanies this distribution.  The full text of the license may be found at
 http://opensource.org/licenses/bsd-license.php

 THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
 WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

 */
#include "ffsbuilder.h"

#include <cstddef>
#include <cstring>
#include <vector>

#include "bytereader.h"
#include "compression/tiano.h"
#include "formats/intel/intel_fit.h"
#include "formats/uefi/uefi_capsule.h"
#include "formats/uefi/uefi_file.h"
#include "formats/uefi/uefi_section.h"
#include "formats/uefi/uefi_volume.h"
#include "messages.h"
#include "parsercontext.h"
#include "records.h"
#include "resolver.h"
#include "third-party/LZMA/LzmaCompress.h"
#include "third-party/LZMA/SDK/C/Bra.h"
#include "third-party/zlib/zlib.h"
#include "utility.h"

namespace {

struct FitWrite {
    UINT32 offset;
    UINT64 value;
    UINT8 width;
    UModelIndex source;
};

void writeLittleEndian(const UINT64 value, char* bytes, const UINT8 width)
{
    for (UINT8 i = 0; i < width; i++)
        bytes[i] = (char)(UINT8)(value >> (8 * i));
}

bool fitsWidth(const UINT64 value, const UINT8 width)
{
    if (width >= sizeof(UINT64))
        return true;
    const UINT64 mask = (1ULL << (8 * width)) - 1;
    return value <= mask;
}

bool isCompressionGuid(const UByteArray & guid)
{
    const UByteArray* const guids[] = {
        &EFI_GUIDED_SECTION_TIANO,    &EFI_GUIDED_SECTION_LZMA,    &EFI_GUIDED_SECTION_LZMA_HP,
        &EFI_GUIDED_SECTION_LZMA_MS,  &EFI_GUIDED_SECTION_LZMAF86, &EFI_GUIDED_SECTION_GZIP,
        &EFI_GUIDED_SECTION_ZLIB_AMD,
    };
    for (size_t i = 0; i < sizeof(guids) / sizeof(guids[0]); i++)
        if (guid == *guids[i])
            return true;
    return false;
}

UINT32 sectionCommonHeaderSize(const UByteArray & header)
{
    if (header.size() < (int)sizeof(EFI_COMMON_SECTION_HEADER2))
        return sizeof(EFI_COMMON_SECTION_HEADER);
    const UINT8* bytes = reinterpret_cast<const UINT8*>(header.constData());
    if (uint24ToUint32(bytes) != EFI_SECTION2_IS_USED)
        return sizeof(EFI_COMMON_SECTION_HEADER);
    return sizeof(EFI_COMMON_SECTION_HEADER2);
}

// A volume top file is called at a fixed address, so the builder finds it by its GUID rather than by the text
// the parser gave it, which a rename or a translation would change
bool isVolumeTopFile(const TreeModel* model, const UModelIndex & index)
{
    if (model->type(index) != Types::File)
        return false;
    const UByteArray header = model->header(index);
    if ((int)header.size() < (int)EFI_FFS_VOLUME_TOP_FILE_GUID.size())
        return false;
    return header.left(EFI_FFS_VOLUME_TOP_FILE_GUID.size()) == EFI_FFS_VOLUME_TOP_FILE_GUID;
}

// Whether an item holds anything that an edit marked, which is what makes a rebuild above it change anything
bool hasChangedDescendant(const TreeModel* model, const UModelIndex & index)
{
    for (int i = 0; i < model->rowCount(index); i++) {
        const UModelIndex child = model->index(i, 0, index);
        if (model->action(child) != Actions::NoAction || hasChangedDescendant(model, child))
            return true;
    }
    return false;
}

// The counterpart of an old child below the item that replaced its parent. The row, name and kind narrow it
// down, and a removed item is never its own counterpart
UModelIndex fitChildFor(const TreeModel* model, const UModelIndex & parent, const UModelIndex & oldChild)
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
    if (fallback < 0)
        return UModelIndex();
    return model->index(fallback, 0, parent);
}

// An item an edit removed is replaced by an item the builder keeps. A replacement of an ancestor also carries
// the old item's descendants, so follow the path down to the target
UModelIndex fitSurvivingItem(const TreeModel* model, const UModelIndex & item)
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

// The FIT table holding an item, or none when it isn't inside one
UModelIndex containingFitTable(const TreeModel* model, const UModelIndex & item)
{
    for (UModelIndex current = item; current.isValid(); current = current.parent())
        if (model->type(current) == Types::IntelFit)
            return current;
    return UModelIndex();
}

bool addressMappingOf(const TreeModel* model, const UModelIndex & item, UINT64 & addressDiff)
{
    for (UModelIndex current = item; current.isValid(); current = current.parent()) {
        ADDRESS_MAPPING_RECORD mappingRecord;
        if (model->record(current, mappingRecord)) {
            addressDiff = mappingRecord.addressDiff;
            return true;
        }
    }
    return false;
}

// Finds the item of the image before the edit at an offset, skipping the items an edit added
UModelIndex findOriginalItem(const TreeModel* model, const UModelIndex & item, const UINT32 base,
                             const UINT32 position, UINT32 & offset)
{
    if (model->action(item) == Actions::Replace || model->action(item) == Actions::Insert)
        return UModelIndex();
    const UINT32 size = model->fullSize(item);
    if (position < base || (UINT64)position >= (UINT64)base + size)
        return UModelIndex();
    if (!model->holdsUnpackedData(item)) {
        for (int i = 0; i < model->rowCount(item); i++) {
            const UModelIndex child = model->index(i, 0, item);
            const UModelIndex found =
                findOriginalItem(model, child, base + model->offset(child), position, offset);
            if (found.isValid())
                return found;
        }
    }
    offset = position - base;
    return item;
}

UModelIndex findOriginalItemAt(const TreeModel* model, const UModelIndex & root, const UINT32 position,
                               UINT32 & offset)
{
    UINT32 base = 0;
    if (root.parent().isValid())
        base = model->base(root);
    return findOriginalItem(model, root, base, position, offset);
}

void addUniqueIndex(std::vector<UModelIndex> & items, const UModelIndex & index)
{
    if (!index.isValid())
        return;
    for (size_t i = 0; i < items.size(); i++)
        if (items[i].internalPointer() == index.internalPointer())
            return;
    items.push_back(index);
}

bool isLastFreeSpace(const TreeModel* model, const UModelIndex & volume, const int row)
{
    for (int j = row + 1; j < model->rowCount(volume); j++)
        if (model->type(model->index(j, 0, volume)) != Types::FreeSpace)
            return false;
    return true;
}

} // namespace

USTATUS FfsBuilder::erase(const UModelIndex & index, UByteArray & erased)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    // A section keeps the erase polarity of the file or volume that holds it
    UINT8 emptyByte = ERASED_BYTE;
    for (UModelIndex current = index; current.isValid(); current = current.parent()) {
        VOLUME_RECORD volumeRecord;
        if (model->record(current, volumeRecord)) {
            emptyByte = volumeRecord.emptyByte;
            break;
        }
        FILE_RECORD fileRecord;
        if (model->record(current, fileRecord)) {
            emptyByte = fileRecord.emptyByte;
            break;
        }
    }

    erased = UByteArray(model->fullSize(index), (char)emptyByte);
    return U_SUCCESS;
}

UINT32 FfsBuilder::builtOffset(const UModelIndex & index) const
{
    if (!index.isValid())
        return UINT32_MAX;
    const std::map<const void*, UINT32>::const_iterator found = builtOffsets.find(index.internalPointer());
    if (found == builtOffsets.end())
        return UINT32_MAX;
    return found->second;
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

// An item the builder passes through keeps the relative offsets of everything below it, which a reference
// may need even when only an ancestor is rebuilt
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

    if (result == U_SUCCESS && !root.parent().isValid())
        result = relocateFit(root, image);
    return result;
}

// Rewrites FIT entry and pointer references whose targets moved, then keeps the FIT table checksum right
USTATUS FfsBuilder::relocateFit(const UModelIndex & root, UByteArray & image)
{
    std::vector<FitWrite> writes;
    std::vector<UModelIndex> dirtyTables;
    UModelIndex messageItem;
    std::vector<UModelIndex> pending;
    std::vector<UModelIndex> items;
    pending.push_back(root);
    while (!pending.empty()) {
        const UModelIndex item = pending.back();
        pending.pop_back();
        items.push_back(item);
        for (int i = 0; i < model->rowCount(item); i++)
            pending.push_back(model->index(i, 0, item));
    }

    for (size_t itemIndex = 0; itemIndex < items.size(); itemIndex++) {
        const UModelIndex item = items[itemIndex];
        const UINT32 sourceBase = builtOffset(item);
        if (sourceBase == UINT32_MAX)
            continue;
        const UINT8 type = model->type(item);
        const bool isTable = type == Types::IntelFit;
        const bool isEntry = type == Types::IntelFitEntry;
        const std::vector<ItemRecord> references = model->records(item, RecordKinds::Reference);
        for (size_t r = 0; r < references.size(); r++) {
            REFERENCE_RECORD reference;
            if (!ByteReader(references[r].data).read(0, reference))
                continue;
            const bool isPointer = reference.purpose == ReferencePurposes::FitPointer;
            const bool isEntryReference =
                !isPointer && (isTable || isEntry) && reference.encoding == ReferenceEncodings::PhysicalAddress;
            if (!isPointer && !isEntryReference)
                continue;
            if (reference.notFound)
                continue;

            UINT64 addressDiff = 0;
            if (!addressMappingOf(model, item, addressDiff) || reference.value < addressDiff)
                continue;
            const UINT64 oldOffset = reference.value - addressDiff;
            if (oldOffset > UINT32_MAX)
                continue;
            UINT32 targetOffset = 0;
            const UModelIndex oldTarget = findOriginalItemAt(model, root, (UINT32)oldOffset, targetOffset);
            if (!oldTarget.isValid())
                continue;
            const UModelIndex newTarget = fitSurvivingItem(model, oldTarget);
            const bool missingTable = isPointer && (!newTarget.isValid() || builtOffset(newTarget) == UINT32_MAX);
            if (missingTable) {
                msgError(BuilderMessages::FitTableRemoved, UString("The FIT table was removed by the edit"), item);
                return U_INVALID_FIT;
            }
            if (!isPointer && !newTarget.isValid())
                continue;

            const UINT32 targetBase = builtOffset(newTarget);
            if (targetBase == UINT32_MAX) {
                msgError(BuilderMessages::FitTargetRemoved, UString("An item a FIT entry points at was removed"),
                         item);
                return U_INVALID_FIT;
            }
            (void)targetOffset;
            const UINT64 oldBase = model->base(oldTarget);
            if (reference.value < oldBase)
                continue;
            const UINT64 newValue = reference.value - oldBase + targetBase;
            if (newValue == reference.value)
                continue;

            const UINT64 fieldOffset = (UINT64)sourceBase + reference.field;
            const bool fitsField = fitsWidth(newValue, reference.width);
            const bool fitsImage =
                fieldOffset <= (UINT64)image.size() && reference.width <= (UINT64)image.size() - fieldOffset;
            if (!fitsField || !fitsImage) {
                msgError(BuilderMessages::FitAddressOutOfRange,
                         UString("A relocated FIT reference does not fit its field or the image"), item);
                return U_INVALID_FIT;
            }

            const UModelIndex table = isTable ? item : containingFitTable(model, item);
            if (isPointer && model->coverage(item) != ItemCoverage::None) {
                msgError(BuilderMessages::FitPointerInProtectedRange,
                         UString("The FIT pointer is inside a protected range"), item);
                return U_INVALID_FIT;
            }
            const bool coveredItem = !isPointer && model->coverage(item) != ItemCoverage::None;
            const bool coveredTable =
                !isPointer && table.isValid() && model->coverage(table) != ItemCoverage::None;
            if (coveredItem || coveredTable) {
                msgError(BuilderMessages::FitTableInProtectedRange,
                         UString("The FIT table is inside a protected range"), item);
                return U_INVALID_FIT;
            }
            if (!isPointer)
                addUniqueIndex(dirtyTables, table);
            if (!messageItem.isValid() && !isPointer)
                messageItem = table;
            if (!messageItem.isValid())
                messageItem = newTarget;
            FitWrite write;
            write.offset = (UINT32)fieldOffset;
            write.value = newValue;
            write.width = reference.width;
            write.source = item;
            writes.push_back(write);
        }
    }

    if (writes.empty())
        return U_SUCCESS;
    for (size_t i = 0; i < writes.size(); i++) {
        char* bytes = image.data() + writes[i].offset;
        writeLittleEndian(writes[i].value, bytes, writes[i].width);
    }
    for (size_t i = 0; i < dirtyTables.size(); i++) {
        const UINT32 tableBase = builtOffset(dirtyTables[i]);
        const UINT32 tableSize = model->fullSize(dirtyTables[i]);
        if (tableBase == UINT32_MAX || (UINT64)tableBase + tableSize > (UINT64)image.size())
            return U_INVALID_FIT;
        char* tableBytes = image.data() + tableBase;
        const UINT32 checksumOffset = offsetof(INTEL_FIT_ENTRY, Checksum);
        tableBytes[checksumOffset] = 0;
        tableBytes[checksumOffset] =
            (char)calculateChecksum8(reinterpret_cast<const UINT8*>(tableBytes), tableSize);
    }
    if (!messageItem.isValid())
        messageItem = root;
    msgInfo(BuilderMessages::FitRelocated,
            UString("Moved the FIT entries and the VTF pointer with their components"), messageItem);
    return U_SUCCESS;
}

USTATUS FfsBuilder::buildGeneric(const UModelIndex & index, UByteArray & data)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    if (model->action(index) == Actions::NoAction) {
        data = model->full(index);
        return U_SUCCESS;
    }
    if (model->action(index) == Actions::Remove) {
        data.clear();
        return U_SUCCESS;
    }
    if (model->action(index) == Actions::Erase)
        return erase(index, data);

    msgError(
        BuilderMessages::GenericUnsupported,
        UString("Rebuilding of ") + itemTypeToUString(model->type(index)) + UString(" items is not supported"),
        index);
    return U_NOT_IMPLEMENTED;
}

USTATUS FfsBuilder::buildChildren(const UModelIndex & index, UByteArray & data, const bool sectionAlignment,
                                  const bool fileAlignment, const UINT8 fillByte, const UINT32 base)
{
    data.clear();
    bool alignAfterSection = false;
    for (int i = 0; i < model->rowCount(index); i++) {
        const UModelIndex child = model->index(i, 0, index);
        const UINT8 type = model->type(child);

        // A removed item leaves no alignment bytes behind
        if (model->action(child) == Actions::Remove)
            continue;

        if (sectionAlignment && (alignAfterSection || type == Types::Section)) {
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
        alignAfterSection = sectionAlignment && type == Types::Section;
    }
    // A file or encapsulation section that padded its last section keeps that padding
    LAST_SECTION_PADDING_RECORD paddingRecord;
    if (alignAfterSection && model->record(index, paddingRecord)) {
        const UINT32 alignment = paddingRecord.alignment != 0 ? paddingRecord.alignment : 4;
        const UINT64 aligned = ((UINT64)data.size() + alignment - 1) / alignment * alignment;
        if (aligned > (UINT64)data.size() && aligned <= (UINT64)INT32_MAX)
            data += UByteArray((int)(aligned - (UINT64)data.size()), '\x00');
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
        writeLittleEndian(fullSize, header.data() + offsetof(TOSHIBA_CAPSULE_HEADER, FullSize), sizeof(UINT32));
        return;
    }

    // The UEFI layout, which the Aptio capsules reuse, ends with the capsule image size
    if ((UINT32)header.size() >= sizeof(EFI_CAPSULE_HEADER)) {
        const UINT32 imageSize = (UINT32)header.size() + bodySize;
        writeLittleEndian(imageSize, header.data() + offsetof(EFI_CAPSULE_HEADER, CapsuleImageSize),
                          sizeof(UINT32));
    }
}

USTATUS FfsBuilder::buildCapsule(const UModelIndex & index, UByteArray & capsule)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    const UINT8 action = model->action(index);
    if (action == Actions::NoAction) {
        capsule = model->full(index);
        return U_SUCCESS;
    }
    if (action == Actions::Remove) {
        capsule.clear();
        return U_SUCCESS;
    }
    if (action != Actions::Rebuild && action != Actions::Replace) {
        msgError(BuilderMessages::CapsuleActionUnexpected,
                 UString("Unexpected action ") + actionTypeToUString(action), index);
        return U_NOT_IMPLEMENTED;
    }

    if (action == Actions::Rebuild && !hasChangedDescendant(model, index)) {
        capsule = model->full(index);
        return U_SUCCESS;
    }

    UByteArray body;
    USTATUS result = U_SUCCESS;
    if (model->rowCount(index))
        result =
            buildChildren(index, body, false, false, ERASED_BYTE, builtBase + (UINT32)model->header(index).size());
    else
        body = model->body(index);
    if (result)
        return result;

    if ((UINT32)body.size() > model->bodySize(index)) {
        msgError(BuilderMessages::CapsuleTooBig,
                 usprintf("New capsule body size %Xh (%u) is bigger than the original %Xh (%u)",
                          (UINT32)body.size(), (UINT32)body.size(), model->bodySize(index),
                          model->bodySize(index)),
                 index);
        return U_INVALID_CAPSULE;
    }
    if ((UINT32)body.size() < model->bodySize(index))
        body += UByteArray(model->bodySize(index) - body.size(), (char)ERASED_BYTE);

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
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    const UINT8 action = model->action(index);
    if (action == Actions::NoAction) {
        rawArea = model->full(index);
        return U_SUCCESS;
    }
    if (action == Actions::Remove) {
        rawArea.clear();
        return U_SUCCESS;
    }
    if (action != Actions::Rebuild && action != Actions::Replace) {
        msgError(BuilderMessages::RawAreaActionUnexpected,
                 UString("Unexpected action ") + actionTypeToUString(action), index);
        return U_NOT_IMPLEMENTED;
    }

    if (action == Actions::Rebuild && !hasChangedDescendant(model, index)) {
        rawArea = model->full(index);
        return U_SUCCESS;
    }

    UByteArray body;
    USTATUS result = U_SUCCESS;
    if (model->rowCount(index))
        result =
            buildChildren(index, body, false, false, ERASED_BYTE, builtBase + (UINT32)model->header(index).size());
    else
        body = model->body(index);
    if (result)
        return result;

    if ((UINT32)body.size() > model->bodySize(index)) {
        msgError(BuilderMessages::RawAreaTooBig,
                 usprintf("New area body size %Xh (%u) is bigger than the original %Xh (%u)", (UINT32)body.size(),
                          (UINT32)body.size(), model->bodySize(index), model->bodySize(index)),
                 index);
        return U_INVALID_RAW_AREA;
    }
    if ((UINT32)body.size() < model->bodySize(index)) {
        msgError(BuilderMessages::RawAreaTooSmall,
                 usprintf("New area body size %Xh (%u) is smaller than the original %Xh (%u)", (UINT32)body.size(),
                          (UINT32)body.size(), model->bodySize(index), model->bodySize(index)),
                 index);
        return U_INVALID_RAW_AREA;
    }
    rawArea = model->header(index) + body + model->tail(index);
    return U_SUCCESS;
}

USTATUS FfsBuilder::buildPadding(const UModelIndex & index, UByteArray & padding)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    const UINT8 action = model->action(index);
    if (action == Actions::NoAction) {
        padding = model->full(index);
        return U_SUCCESS;
    }
    if (action == Actions::Remove) {
        padding.clear();
        return U_SUCCESS;
    }
    if (action == Actions::Erase)
        return erase(index, padding);
    if (action == Actions::Replace) {
        padding = model->full(index);
        return U_SUCCESS;
    }
    msgError(BuilderMessages::PaddingActionUnexpected, UString("Unexpected action ") + actionTypeToUString(action),
             index);
    return U_NOT_IMPLEMENTED;
}

USTATUS FfsBuilder::buildNonUefiData(const UModelIndex & index, UByteArray & data)
{
    return buildPadding(index, data);
}

USTATUS FfsBuilder::buildFreeSpace(const UModelIndex & index, UByteArray & freeSpace)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;
    freeSpace = model->full(index);
    return U_SUCCESS;
}

USTATUS FfsBuilder::buildPadFile(const UModelIndex & index, UByteArray & padFile)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;
    padFile = model->full(index);
    return U_SUCCESS;
}

USTATUS FfsBuilder::buildVolume(const UModelIndex & index, UByteArray & volume)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    const UINT8 action = model->action(index);
    if (action == Actions::NoAction) {
        volume = model->full(index);
        return U_SUCCESS;
    }
    if (action == Actions::Remove) {
        volume.clear();
        return U_SUCCESS;
    }
    if (action != Actions::Rebuild && action != Actions::Replace) {
        msgError(BuilderMessages::VolumeActionUnexpected,
                 UString("Unexpected action ") + actionTypeToUString(action), index);
        return U_NOT_IMPLEMENTED;
    }

    if (action == Actions::Rebuild && !hasChangedDescendant(model, index)) {
        volume = model->full(index);
        return U_SUCCESS;
    }

    UByteArray header = model->header(index);
    const UINT32 bodySize = model->bodySize(index);
    VOLUME_RECORD volumeRecord = { };
    UINT8 emptyByte = ERASED_BYTE;
    bool hasAppleCrc32 = false;
    if (model->record(index, volumeRecord)) {
        emptyByte = volumeRecord.emptyByte;
        hasAppleCrc32 = volumeRecord.hasAppleCrc32 != 0;
    }

    // Rebuild the files in order, keep the data after them in place, and let the free space absorb any change
    UByteArray body;
    bool hasVtf = false;
    bool sawVtf = false;
    bool layoutChanged = false;
    for (int i = 0; i < model->rowCount(index); i++) {
        const UModelIndex child = model->index(i, 0, index);
        const UINT8 type = model->type(child);

        if (model->action(child) == Actions::Insert && !sawVtf)
            layoutChanged = true;
        if (isVolumeTopFile(model, child)) {
            hasVtf = true;
            sawVtf = true;
        }
        if (model->action(child) == Actions::Remove) {
            if (!sawVtf || isVolumeTopFile(model, child))
                layoutChanged = true;
            continue;
        }

        if (type == Types::FreeSpace) {
            if (isLastFreeSpace(model, index, i))
                continue;
            body += model->full(child);
            continue;
        }

        if (type == Types::File) {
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
        msgError(BuilderMessages::VolumeTopFileMoved,
                 UString("A Volume Top File is in the volume, so the size of the files before it can't change"),
                 index);
        return U_INVALID_VOLUME;
    }
    if ((UINT32)body.size() > bodySize) {
        msgError(BuilderMessages::VolumeBodyTooBig,
                 usprintf("New volume body size %Xh (%u) is bigger than the original %Xh (%u)",
                          (UINT32)body.size(), (UINT32)body.size(), bodySize, bodySize),
                 index);
        return U_INVALID_VOLUME;
    }
    if ((UINT32)body.size() < bodySize)
        body += UByteArray(bodySize - body.size(), (char)emptyByte);

    UINT16 headerLength = 0;
    const UINT32 headerLengthOffset = offsetof(EFI_FIRMWARE_VOLUME_HEADER, HeaderLength);
    if ((UINT32)header.size() >= headerLengthOffset + sizeof(UINT16))
        (void)ByteReader(header).read(headerLengthOffset, headerLength);
    if (headerLength > (UINT32)header.size() || headerLength < sizeof(EFI_FIRMWARE_VOLUME_HEADER)) {
        msgError(BuilderMessages::VolumeHeaderInvalid,
                 UString("Invalid volume header length, reconstruction is not possible"), index);
        return U_INVALID_VOLUME;
    }
    const UINT32 checksumOffset = offsetof(EFI_FIRMWARE_VOLUME_HEADER, Checksum);
    UINT16 headerSum = 0;
    memset(header.data() + checksumOffset, 0, sizeof(UINT16));
    for (UINT32 i = 0; i + 1 < headerLength; i += 2)
        headerSum = (UINT16)(headerSum + ((UINT8)header[i] | ((UINT8)header[i + 1] << 8)));
    const UINT16 checksum = (UINT16)(0x10000 - headerSum);
    writeLittleEndian(checksum, header.data() + checksumOffset, sizeof(UINT16));

    if (hasAppleCrc32 && (UINT32)body.size() == bodySize) {
        const UINT32 crc = (UINT32)crc32(0, reinterpret_cast<const UINT8*>(body.constData()), (uInt)body.size());
        const UINT32 appleCrcOffset =
            offsetof(EFI_FIRMWARE_VOLUME_HEADER, ZeroVector) + VOLUME_ZERO_VECTOR_APPLE_CRC32_OFFSET;
        writeLittleEndian(crc, header.data() + appleCrcOffset, sizeof(UINT32));
        headerSum = 0;
        memset(header.data() + checksumOffset, 0, sizeof(UINT16));
        for (UINT32 i = 0; i + 1 < headerLength; i += 2)
            headerSum = (UINT16)(headerSum + ((UINT8)header[i] | ((UINT8)header[i + 1] << 8)));
        const UINT16 appleChecksum = (UINT16)(0x10000 - headerSum);
        writeLittleEndian(appleChecksum, header.data() + checksumOffset, sizeof(UINT16));
    }

    volume = header + body;
    return U_SUCCESS;
}

USTATUS FfsBuilder::buildFile(const UModelIndex & index, UByteArray & file)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    const UINT8 action = model->action(index);
    if (action == Actions::NoAction) {
        file = model->full(index);
        return U_SUCCESS;
    }
    if (action == Actions::Remove) {
        file.clear();
        return U_SUCCESS;
    }
    if (action == Actions::Erase)
        return erase(index, file);
    if (action != Actions::Rebuild && action != Actions::Replace && action != Actions::Insert) {
        msgError(BuilderMessages::FileActionUnexpected,
                 UString("Unexpected action ") + actionTypeToUString(action), index);
        return U_NOT_IMPLEMENTED;
    }

    if (action == Actions::Rebuild && !hasChangedDescendant(model, index)) {
        file = model->full(index);
        return U_SUCCESS;
    }

    UByteArray header = model->header(index);
    if (header.size() != sizeof(EFI_FFS_FILE_HEADER) && header.size() != sizeof(EFI_FFS_FILE_HEADER2)) {
        msgError(BuilderMessages::FileHeaderUnsupported,
                 UString("Large files with a Lenovo header are not supported"), index);
        return U_NOT_IMPLEMENTED;
    }
    EFI_FFS_FILE_HEADER fileHeader;
    if (!ByteReader(header).read(0, fileHeader))
        return U_INVALID_FILE;

    UByteArray body;
    USTATUS result = U_SUCCESS;
    if (model->rowCount(index))
        result = buildChildren(index, body, true, false, 0x00, builtBase + (UINT32)header.size());
    else
        body = model->body(index);
    if (result)
        return result;

    UINT8 revision = FFS_VERSION_2;
    const UModelIndex parent = index.parent();
    VOLUME_RECORD volumeRecord;
    if (parent.isValid() && model->type(parent) == Types::Volume && model->record(parent, volumeRecord))
        revision = volumeRecord.revision;

    UByteArray tail;
    const bool hasTail = revision == 1 && (fileHeader.Attributes & FFS_ATTRIB_TAIL_PRESENT) != 0;
    if (hasTail && !body.isEmpty())
        tail = UByteArray(2, '\x00');

    const UINT64 totalSize = (UINT64)header.size() + (UINT64)body.size() + (UINT64)tail.size();
    const UINT32 sizeOffset = offsetof(EFI_FFS_FILE_HEADER, Size);
    if (header.size() == sizeof(EFI_FFS_FILE_HEADER)) {
        if (totalSize >= EFI_SECTION2_IS_USED) {
            msgError(BuilderMessages::FileTooBig, UString("Resulting file is too big for a normal FFS header"),
                     index);
            return U_INVALID_FILE;
        }
        uint32ToUint24((UINT32)totalSize, reinterpret_cast<UINT8*>(header.data() + sizeOffset));
    }
    else {
        const UINT32 extendedSizeOffset = offsetof(EFI_FFS_FILE_HEADER2, ExtendedSize);
        writeLittleEndian(totalSize, header.data() + extendedSizeOffset, sizeof(UINT64));
    }

    const UINT32 checkOffset = offsetof(EFI_FFS_FILE_HEADER, IntegrityCheck);
    const UINT32 stateOffset = offsetof(EFI_FFS_FILE_HEADER, State);
    const UINT8 state = (UINT8)header[stateOffset];
    header[checkOffset] = 0;
    header[checkOffset + 1] = 0;
    const UINT8 sum = calculateSum8(reinterpret_cast<const UINT8*>(header.constData()), (UINT32)header.size());
    header[checkOffset] = (UINT8)(0x100 - (sum - state));

    UINT8 dataChecksum = FFS_FIXED_CHECKSUM;
    if (revision != 1)
        dataChecksum = FFS_FIXED_CHECKSUM2;
    if (fileHeader.Attributes & FFS_ATTRIB_CHECKSUM) {
        dataChecksum = 0;
        if (!body.isEmpty())
            dataChecksum =
                calculateChecksum8(reinterpret_cast<const UINT8*>(body.constData()), (UINT32)body.size());
    }
    header[checkOffset + 1] = (char)dataChecksum;

    if (!tail.isEmpty()) {
        tail[0] = (char)(UINT8)~header[checkOffset];
        tail[1] = (char)(UINT8)~header[checkOffset + 1];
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

    if (algorithm == COMPRESSION_ALGORITHM_EFI11
        || algorithm == COMPRESSION_ALGORITHM_TIANO
        || algorithm == COMPRESSION_ALGORITHM_UNKNOWN) {
        UINT8 format = COMPRESSION_ALGORITHM_TIANO;
        if (algorithm == COMPRESSION_ALGORITHM_EFI11)
            format = COMPRESSION_ALGORITHM_EFI11;
        compressed = tianoCompress(data, format);
        return U_SUCCESS;
    }

    std::vector<UINT8> output;
    const UINT8* source = reinterpret_cast<const UINT8*>(data.constData());
    const UINT32 sourceSize = (UINT32)data.size();

    if (algorithm == COMPRESSION_ALGORITHM_ZLIB) {
        uLongf destinationSize = compressBound((uLong)sourceSize);
        output.resize(destinationSize);
        const int status = compress2(output.data(), &destinationSize, source, sourceSize, Z_DEFAULT_COMPRESSION);
        if (status != Z_OK)
            return U_ZLIB_DECOMPRESSION_FAILED;
        compressed = UByteArray(reinterpret_cast<const char*>(output.data()), (int)destinationSize);
        return U_SUCCESS;
    }

    if (algorithm == COMPRESSION_ALGORITHM_GZIP) {
        z_stream stream = { };
        if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK)
            return U_GZIP_DECOMPRESSION_FAILED;
        output.resize(deflateBound(&stream, sourceSize));
        stream.next_in = const_cast<Bytef*>(source);
        stream.avail_in = sourceSize;
        stream.next_out = output.data();
        stream.avail_out = (uInt)output.size();
        const int status = deflate(&stream, Z_FINISH);
        const uLong produced = stream.total_out;
        (void)deflateEnd(&stream);
        if (status != Z_STREAM_END)
            return U_GZIP_DECOMPRESSION_FAILED;
        compressed = UByteArray(reinterpret_cast<const char*>(output.data()), (int)produced);
        return U_SUCCESS;
    }

    if (algorithm == COMPRESSION_ALGORITHM_LZMA
        || algorithm == COMPRESSION_ALGORITHM_LZMAF86
        || algorithm == COMPRESSION_ALGORITHM_LZMA_INTEL_LEGACY) {
        UByteArray sourceCopy;
        if (algorithm == COMPRESSION_ALGORITHM_LZMAF86) {
            sourceCopy = data;
            UINT32 state = 0;
            z7_BranchConvSt_X86_Enc(reinterpret_cast<Byte*>(sourceCopy.data()), (SizeT)sourceCopy.size(), 0,
                                    &state);
            source = reinterpret_cast<const UINT8*>(sourceCopy.constData());
        }
        UINT32 size = 0;
        const UINT32 dictionarySize = 1U << 24;
        USTATUS status = LzmaCompress(source, sourceSize, NULL, &size, dictionarySize);
        if (status != U_BUFFER_TOO_SMALL)
            return U_CUSTOMIZED_DECOMPRESSION_FAILED;
        output.resize(size);
        status = LzmaCompress(source, sourceSize, output.data(), &size, dictionarySize);
        if (status != U_SUCCESS)
            return U_CUSTOMIZED_DECOMPRESSION_FAILED;
        compressed = UByteArray(reinterpret_cast<const char*>(output.data()), (int)size);
        if (algorithm == COMPRESSION_ALGORITHM_LZMA_INTEL_LEGACY)
            compressed = UByteArray(4, '\x00') + compressed;
        return U_SUCCESS;
    }

    return U_NOT_IMPLEMENTED;
}

USTATUS FfsBuilder::buildSection(const UModelIndex & index, UByteArray & section)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    const UINT8 action = model->action(index);
    if (action == Actions::NoAction) {
        section = model->full(index);
        return U_SUCCESS;
    }
    if (action == Actions::Remove) {
        section.clear();
        return U_SUCCESS;
    }
    if (action == Actions::Erase)
        return erase(index, section);
    if (action != Actions::Rebuild && action != Actions::Replace) {
        msgError(BuilderMessages::SectionActionUnexpected,
                 UString("Unexpected action ") + actionTypeToUString(action), index);
        return U_NOT_IMPLEMENTED;
    }
    if (action == Actions::Rebuild && !hasChangedDescendant(model, index)) {
        section = model->full(index);
        return U_SUCCESS;
    }

    UByteArray header = model->header(index);
    const UINT8 type = model->subtype(index);
    if ((UINT32)header.size() < sizeof(EFI_COMMON_SECTION_HEADER)) {
        msgError(BuilderMessages::SectionHeaderTooShort, UString("Section header is too short"), index);
        return U_INVALID_SECTION;
    }

    UByteArray body;
    if (model->rowCount(index)) {
        const USTATUS result = buildChildren(index, body, true, false, 0x00, builtBase + (UINT32)header.size());
        if (result)
            return result;
    }
    else {
        body = model->body(index);
    }

    const UINT32 commonHeaderSize = sectionCommonHeaderSize(header);
    if (type == EFI_SECTION_COMPRESSION) {
        COMPRESSED_SECTION_BODY_RECORD bodyRecord = { };
        if (!model->record(index, bodyRecord)) {
            msgError(BuilderMessages::SectionCompressionMissing,
                     UString("Compression section has no compression record"), index);
            return U_INVALID_SECTION;
        }
        const UINT32 uncompressedSize = (UINT32)body.size();
        UByteArray compressed;
        const USTATUS result = compress(body, bodyRecord.algorithm, compressed);
        if (result) {
            msgError(BuilderMessages::SectionCompressionFailed,
                     UString("Compression failed with error ") + errorCodeToUString(result), index);
            return result;
        }
        body = compressed;

        if ((UINT32)header.size() < commonHeaderSize + sizeof(EFI_COMPRESSION_SECTION)) {
            msgError(BuilderMessages::SectionCompressionHeaderTooShort,
                     UString("Compression section header is too short"), index);
            return U_INVALID_SECTION;
        }
        writeLittleEndian(uncompressedSize, header.data() + commonHeaderSize, sizeof(UINT32));
        UINT8 compressionType = EFI_NOT_COMPRESSED;
        const UINT8 algorithm = bodyRecord.algorithm;
        const bool standard = algorithm == COMPRESSION_ALGORITHM_EFI11
            || algorithm == COMPRESSION_ALGORITHM_TIANO
            || algorithm == COMPRESSION_ALGORITHM_UNKNOWN;
        if (standard)
            compressionType = EFI_STANDARD_COMPRESSION;
        else if (algorithm != COMPRESSION_ALGORITHM_NONE)
            compressionType = EFI_CUSTOMIZED_COMPRESSION;
        header[(int)commonHeaderSize + (int)sizeof(UINT32)] = (char)compressionType;
    }
    else if (type == EFI_SECTION_GUID_DEFINED) {
        EFI_GUID_DEFINED_SECTION guidedHeader;
        if (!ByteReader(header).read(commonHeaderSize, guidedHeader)) {
            msgError(BuilderMessages::SectionGuidedHeaderTooShort, UString("GUIDed section header is too short"),
                     index);
            return U_INVALID_SECTION;
        }
        const UByteArray guid(reinterpret_cast<const char*>(&guidedHeader.SectionDefinitionGuid),
                              sizeof(EFI_GUID));
        const bool isCompression = isCompressionGuid(guid);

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
                msgError(BuilderMessages::SectionGuidedCompressionUnsupported,
                         UString("Rebuilding a section compressed by an unsupported GUID is not supported"),
                         index);
                return U_NOT_IMPLEMENTED;
            }

            UByteArray compressed;
            const USTATUS result = compress(body, algorithm, compressed);
            if (result) {
                msgError(BuilderMessages::SectionGuidedCompressionFailed,
                         UString("Compression failed with error ") + errorCodeToUString(result), index);
                return result;
            }
            body = compressed;

            const UINT32 amdHeaderOffset = commonHeaderSize + sizeof(EFI_GUID_DEFINED_SECTION);
            const bool shortAmdHeader = guid == EFI_GUIDED_SECTION_ZLIB_AMD
                && (UINT32)header.size() < amdHeaderOffset + sizeof(EFI_AMD_ZLIB_SECTION_HEADER);
            if (shortAmdHeader) {
                msgError(BuilderMessages::SectionAmdZlibHeaderTooShort,
                         UString("AMD Zlib section header is too short"), index);
                return U_INVALID_SECTION;
            }
            if (guid == EFI_GUIDED_SECTION_ZLIB_AMD) {
                const UINT32 compressedSize = (UINT32)body.size();
                const UINT32 compressedSizeOffset =
                    amdHeaderOffset + offsetof(EFI_AMD_ZLIB_SECTION_HEADER, CompressedSize);
                writeLittleEndian(compressedSize, header.data() + compressedSizeOffset, sizeof(UINT32));
            }
        }

        if (guid == EFI_GUIDED_SECTION_CRC32 && header.size() >= (int)sizeof(UINT32)) {
            const UINT32 crc =
                (UINT32)crc32(0, reinterpret_cast<const UINT8*>(body.constData()), (uInt)body.size());
            writeLittleEndian(crc, header.data() + header.size() - sizeof(UINT32), sizeof(UINT32));
        }
        else if (!isCompression && (guidedHeader.Attributes & EFI_GUIDED_SECTION_PROCESSING_REQUIRED) != 0) {
            msgWarning(BuilderMessages::SectionSignatureInvalidated,
                       UString("The signature of a processed GUIDed section becomes invalid after changes"),
                       index);
        }
    }

    const UINT64 totalSize64 = (UINT64)header.size() + (UINT64)body.size();
    const bool extended = commonHeaderSize == sizeof(EFI_COMMON_SECTION_HEADER2);
    const bool tooBigNormal = !extended && totalSize64 >= EFI_SECTION2_IS_USED;
    const bool tooBigExtended = extended && totalSize64 > UINT32_MAX;
    if (tooBigNormal || tooBigExtended) {
        msgError(BuilderMessages::SectionTooBig, UString("Resulting section is too big for its section header"),
                 index);
        return U_INVALID_SECTION;
    }
    const UINT32 totalSize = (UINT32)totalSize64;
    if (extended) {
        const UINT32 extendedSizeOffset = offsetof(EFI_COMMON_SECTION_HEADER2, ExtendedSize);
        writeLittleEndian(totalSize, header.data() + extendedSizeOffset, sizeof(UINT32));
    }
    else {
        uint32ToUint24(totalSize, reinterpret_cast<UINT8*>(header.data()));
    }

    section = header + body;
    return U_SUCCESS;
}
