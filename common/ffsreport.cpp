/* fssreport.cpp

 Copyright (c) 2016, Nikolaj Schlej. All rights reserved.
 This program and the accompanying materials
 are licensed and made available under the terms and conditions of the BSD License
 which accompanies this distribution.  The full text of the license may be found at
 http://opensource.org/licenses/bsd-license.php

 THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
 WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

 */

#include "ffsreport.h"

#include <map>

#include "bytereader.h"
#include "records.h"
#include "utility.h"

namespace {

const UINT8 SMBIOS_END_OF_TABLE = 0x7F;
const UINT32 SMBIOS_HEADER_SIZE = 4;
const UINT32 SMBIOS_TYPE0_MIN_LENGTH = 9;
const UINT32 SMBIOS_TYPE1_MIN_LENGTH = 8;
const UINT32 SMBIOS_TYPE2_MIN_LENGTH = 9;
const UINT32 SMBIOS_TYPE3_MIN_LENGTH = 8;
const UINT32 SMBIOS_TYPE11_MIN_LENGTH = 5;
const UINT32 SMBIOS_TYPE1_UUID_OFFSET = 8;
const UINT32 SMBIOS_TYPE1_SKU_OFFSET = 0x19;
const UINT32 SMBIOS_TYPE1_FAMILY_OFFSET = 0x1A;
const UINT32 SMBIOS_ANCHOR_SIZE = 5;
const UINT32 SMBIOS3_LENGTH_OFFSET = 6;
const UINT32 SMBIOS2_LENGTH_OFFSET = 5;
const UINT32 SMBIOS_ALT_START_1 = 0x20;
const UINT32 SMBIOS_ALT_START_2 = 0x1F;
const UINT32 SMBIOS_ALT_START_3 = 0x18;
const UINT32 MSDM_TABLE_SIZE = 0x55;
const UINT32 MSDM_KEY_OFFSET = 0x38;
const UINT32 MSDM_KEY_SIZE = 29;
const UINT32 MSDM_KEY_LETTERS = 25;
const UINT32 MSDM_KEY_GROUP = 5;
const UINT32 MAC_ADDRESS_SIZE = 6;
const UINT8 SMBIOS_TYPE_BIOS = 0;
const UINT8 SMBIOS_TYPE_SYSTEM = 1;
const UINT8 SMBIOS_TYPE_BASEBOARD = 2;
const UINT8 SMBIOS_TYPE_CHASSIS = 3;
const UINT8 SMBIOS_TYPE_OEM_STRINGS = 11;
const UINT32 SMBIOS_FIELD_MANUFACTURER = 4;
const UINT32 SMBIOS_FIELD_PRODUCT = 5;
const UINT32 SMBIOS_FIELD_VERSION = 6;
const UINT32 SMBIOS_FIELD_SERIAL = 7;
const UINT32 SMBIOS_FIELD_RELEASE_DATE = 8;
const UINT32 SMBIOS_FIELD_ASSET_TAG = 8;
const UINT32 SMBIOS_FIELD_VENDOR = 4;
const UINT32 SMBIOS_OEM_COUNT_OFFSET = 4;
const UINT32 SMBIOS_STRUCTURE_TERMINATOR_SIZE = 2;
const UINT32 UUID_FIELD_SIZE = 16;
const UINT32 UUID_TEXT_TAIL_DASH = 2;

struct SmbiosScan {
    SmbiosScan() : sawType0(false), sawType1(false), knownCount(0) { }
    bool sawType0;
    bool sawType1;
    int knownCount;
};

void addIdentityField(std::vector<IdentityField> & fields, const UString & category, const UString & name,
                      const UString & value, const UINT64 offset, const bool hasOffset, const UModelIndex & item)
{
    if (value.isEmpty())
        return;
    for (size_t i = 0; i < fields.size(); i++) {
        if (fields[i].category == category
            && fields[i].name == name
            && fields[i].value == value
            && fields[i].offset == offset)
            return;
    }
    IdentityField field;
    field.category = category;
    field.name = name;
    field.value = value;
    field.offset = offset;
    field.hasOffset = hasOffset;
    field.item = item;
    fields.push_back(field);
}

UString smbiosString(const UByteArray & data, const UINT32 stringsStart, const UINT32 stringsEnd,
                     const UINT8 index)
{
    if (index == 0)
        return UString();
    UINT32 position = stringsStart;
    for (UINT8 current = 1; current < index; current++) {
        while (position < stringsEnd && data[(int)position] != 0)
            position++;
        if (position >= stringsEnd)
            return UString();
        position++;
    }
    const UINT32 start = position;
    while (position < stringsEnd && data[(int)position] != 0) {
        const UINT8 c = (UINT8)data[(int)position];
        if (c < 0x20 || c == SMBIOS_END_OF_TABLE)
            return UString();
        position++;
    }
    if (position == start)
        return UString();
    return uFromLatin1(data.constData() + start, position - start);
}

UString smbiosUuid(const UByteArray & data, const UINT32 offset)
{
    const ByteReader reader(data);
    UINT32 first = 0;
    UINT16 second = 0;
    UINT16 third = 0;
    const UINT32 thirdOffset = sizeof(UINT32) + sizeof(UINT16);
    const UINT32 tailOffset = sizeof(UINT32) + sizeof(UINT16) * 2;
    const UINT32 tailSize = UUID_FIELD_SIZE - tailOffset;
    if (!reader.read(offset, first)
        || !reader.read((UINT64)offset + sizeof(UINT32), second)
        || !reader.read((UINT64)offset + thirdOffset, third))
        return UString();
    const UByteArray tail = data.mid((int)(offset + tailOffset), (int)tailSize);
    if ((UINT32)tail.size() != tailSize)
        return UString();
    UString result = usprintf("%08X-%04X-%04X-", first, second, third);
    UString tailText;
    for (UINT32 i = 0; i < tailSize; i++) {
        if (i == UUID_TEXT_TAIL_DASH)
            tailText += UString("-");
        tailText += usprintf("%02X", (UINT8)tail[(int)i]);
    }
    return result + tailText;
}

// Parses the SMBIOS structures at a candidate offset, returning whether anything known was found
bool parseSmbiosStructures(const UByteArray & data, const UINT32 start, const UINT64 baseOffset,
                           const bool hasOffset, const UModelIndex & item, std::vector<IdentityField> & fields,
                           SmbiosScan & scan)
{
    UINT32 position = start;
    scan = SmbiosScan();
    while ((UINT64)position + SMBIOS_HEADER_SIZE <= (UINT64)data.size()) {
        const UINT8 type = (UINT8)data[(int)position];
        const UINT8 length = (UINT8)data[(int)position + 1];
        if (type == SMBIOS_END_OF_TABLE)
            break;
        if (length < SMBIOS_HEADER_SIZE || (UINT64)position + length > (UINT64)data.size())
            break;

        const UINT32 stringsStart = position + length;
        UINT32 stringsEnd = stringsStart;
        while ((UINT64)stringsEnd + 1 < (UINT64)data.size()
               && !(data[(int)stringsEnd] == 0 && data[(int)stringsEnd + 1] == 0))
            stringsEnd++;
        if ((UINT64)stringsEnd + 1 >= (UINT64)data.size())
            break;

        const UINT64 structureOffset = baseOffset + position;
        const size_t fieldsBefore = fields.size();
        if (type == SMBIOS_TYPE_BIOS && length >= SMBIOS_TYPE0_MIN_LENGTH) {
            const UString category("BIOS");
            addIdentityField(
                fields, category, UString("Vendor"),
                smbiosString(data, stringsStart, stringsEnd, (UINT8)data[(int)position + SMBIOS_FIELD_VENDOR]),
                structureOffset, hasOffset, item);
            addIdentityField(
                fields, category, UString("Version"),
                smbiosString(data, stringsStart, stringsEnd, (UINT8)data[(int)position + SMBIOS_FIELD_VERSION]),
                structureOffset, hasOffset, item);
            addIdentityField(fields, category, UString("Release date"),
                             smbiosString(data, stringsStart, stringsEnd,
                                          (UINT8)data[(int)position + SMBIOS_FIELD_RELEASE_DATE]),
                             structureOffset, hasOffset, item);
            if (fields.size() > fieldsBefore) {
                scan.sawType0 = true;
                scan.knownCount++;
            }
        }
        else if (type == SMBIOS_TYPE_SYSTEM && length >= SMBIOS_TYPE1_MIN_LENGTH) {
            const UString category("System");
            addIdentityField(fields, category, UString("Manufacturer"),
                             smbiosString(data, stringsStart, stringsEnd,
                                          (UINT8)data[(int)position + SMBIOS_FIELD_MANUFACTURER]),
                             structureOffset, hasOffset, item);
            addIdentityField(
                fields, category, UString("Product"),
                smbiosString(data, stringsStart, stringsEnd, (UINT8)data[(int)position + SMBIOS_FIELD_PRODUCT]),
                structureOffset, hasOffset, item);
            addIdentityField(
                fields, category, UString("Version"),
                smbiosString(data, stringsStart, stringsEnd, (UINT8)data[(int)position + SMBIOS_FIELD_VERSION]),
                structureOffset, hasOffset, item);
            addIdentityField(
                fields, category, UString("Serial number"),
                smbiosString(data, stringsStart, stringsEnd, (UINT8)data[(int)position + SMBIOS_FIELD_SERIAL]),
                structureOffset, hasOffset, item);
            if (fields.size() > fieldsBefore) {
                if (length >= SMBIOS_TYPE1_UUID_OFFSET + UUID_FIELD_SIZE)
                    addIdentityField(fields, category, UString("UUID"),
                                     smbiosUuid(data, position + SMBIOS_TYPE1_UUID_OFFSET), structureOffset,
                                     hasOffset, item);
                if (length > SMBIOS_TYPE1_SKU_OFFSET)
                    addIdentityField(fields, category, UString("SKU"),
                                     smbiosString(data, stringsStart, stringsEnd,
                                                  (UINT8)data[(int)position + SMBIOS_TYPE1_SKU_OFFSET]),
                                     structureOffset, hasOffset, item);
                if (length > SMBIOS_TYPE1_FAMILY_OFFSET)
                    addIdentityField(fields, category, UString("Family"),
                                     smbiosString(data, stringsStart, stringsEnd,
                                                  (UINT8)data[(int)position + SMBIOS_TYPE1_FAMILY_OFFSET]),
                                     structureOffset, hasOffset, item);
                scan.sawType1 = true;
                scan.knownCount++;
            }
        }
        else if (type == SMBIOS_TYPE_BASEBOARD && length >= SMBIOS_TYPE2_MIN_LENGTH) {
            const UString category("Baseboard");
            addIdentityField(fields, category, UString("Manufacturer"),
                             smbiosString(data, stringsStart, stringsEnd,
                                          (UINT8)data[(int)position + SMBIOS_FIELD_MANUFACTURER]),
                             structureOffset, hasOffset, item);
            addIdentityField(
                fields, category, UString("Product"),
                smbiosString(data, stringsStart, stringsEnd, (UINT8)data[(int)position + SMBIOS_FIELD_PRODUCT]),
                structureOffset, hasOffset, item);
            addIdentityField(
                fields, category, UString("Version"),
                smbiosString(data, stringsStart, stringsEnd, (UINT8)data[(int)position + SMBIOS_FIELD_VERSION]),
                structureOffset, hasOffset, item);
            addIdentityField(
                fields, category, UString("Serial number"),
                smbiosString(data, stringsStart, stringsEnd, (UINT8)data[(int)position + SMBIOS_FIELD_SERIAL]),
                structureOffset, hasOffset, item);
            addIdentityField(
                fields, category, UString("Asset tag"),
                smbiosString(data, stringsStart, stringsEnd, (UINT8)data[(int)position + SMBIOS_FIELD_ASSET_TAG]),
                structureOffset, hasOffset, item);
            if (fields.size() > fieldsBefore)
                scan.knownCount++;
        }
        else if (type == SMBIOS_TYPE_CHASSIS && length >= SMBIOS_TYPE3_MIN_LENGTH) {
            const UString category("Chassis");
            addIdentityField(fields, category, UString("Manufacturer"),
                             smbiosString(data, stringsStart, stringsEnd,
                                          (UINT8)data[(int)position + SMBIOS_FIELD_MANUFACTURER]),
                             structureOffset, hasOffset, item);
            addIdentityField(
                fields, category, UString("Version"),
                smbiosString(data, stringsStart, stringsEnd, (UINT8)data[(int)position + SMBIOS_FIELD_PRODUCT]),
                structureOffset, hasOffset, item);
            addIdentityField(
                fields, category, UString("Serial number"),
                smbiosString(data, stringsStart, stringsEnd, (UINT8)data[(int)position + SMBIOS_FIELD_VERSION]),
                structureOffset, hasOffset, item);
            addIdentityField(
                fields, category, UString("Asset tag"),
                smbiosString(data, stringsStart, stringsEnd, (UINT8)data[(int)position + SMBIOS_FIELD_SERIAL]),
                structureOffset, hasOffset, item);
            if (fields.size() > fieldsBefore)
                scan.knownCount++;
        }
        else if (type == SMBIOS_TYPE_OEM_STRINGS && length >= SMBIOS_TYPE11_MIN_LENGTH) {
            const UINT8 count = (UINT8)data[(int)position + SMBIOS_OEM_COUNT_OFFSET];
            for (UINT8 i = 1; i <= count; i++) {
                const UString value = smbiosString(data, stringsStart, stringsEnd, i);
                addIdentityField(fields, UString("OEM"), usprintf("OEM string %u", i), value, structureOffset,
                                 hasOffset, item);
            }
            if (fields.size() > fieldsBefore)
                scan.knownCount++;
        }
        position = stringsEnd + SMBIOS_STRUCTURE_TERMINATOR_SIZE;
    }
    return scan.knownCount > 0;
}

bool mentionsSmbios(const UString & text)
{
    const bool upper = text.contains("SMBIOS") || text.contains("DMI");
    const bool mixed = text.contains("SMBios") || text.contains("Dmi");
    const bool lower = text.contains("smbios") || text.contains("dmi");
    return upper || mixed || lower;
}

bool acceptSmbiosCandidate(const UByteArray & data, const UINT32 start, const UINT64 baseOffset,
                           const bool hasOffset, const UModelIndex & item, std::vector<IdentityField> & fields)
{
    SmbiosScan scan;
    std::vector<IdentityField> candidate;
    if (start >= (UINT32)data.size())
        return false;
    if (!parseSmbiosStructures(data, start, baseOffset, hasOffset, item, candidate, scan))
        return false;
    if (!scan.sawType0 || !scan.sawType1 || scan.knownCount < 2)
        return false;
    fields.insert(fields.end(), candidate.begin(), candidate.end());
    return true;
}

void findSmbios(const TreeModel & model, const UModelIndex & item, const UByteArray & data,
                const UINT64 baseOffset, const bool hasOffset, std::vector<IdentityField> & fields)
{
    const bool namedSmbios = mentionsSmbios(model.name(item)) || mentionsSmbios(model.text(item));
    bool found = false;
    const char* const anchors[] = { "_SM3_", "_SM_" };
    for (size_t a = 0; a < 2 && !found; a++) {
        const UByteArray anchor(anchors[a], (int)SMBIOS_ANCHOR_SIZE);
        int position = data.indexOf(anchor);
        while (position >= 0 && !found) {
            const UINT32 lengthOffset = a == 0 ? SMBIOS3_LENGTH_OFFSET : SMBIOS2_LENGTH_OFFSET;
            if ((UINT64)position + lengthOffset + 1 > (UINT64)data.size()) {
                position = data.indexOf(anchor, position + 1);
                continue;
            }
            const UINT8 entryLength = (UINT8)data[position + (int)lengthOffset];
            const UINT32 starts[] = { (UINT32)position + entryLength, (UINT32)position + SMBIOS_ALT_START_1,
                                      (UINT32)position + SMBIOS_ALT_START_2,
                                      (UINT32)position + SMBIOS_ALT_START_3 };
            for (size_t s = 0; s < sizeof(starts) / sizeof(starts[0]) && !found; s++) {
                if (acceptSmbiosCandidate(data, starts[s], baseOffset, hasOffset, item, fields))
                    found = true;
            }
            position = data.indexOf(anchor, position + 1);
        }
    }

    if (found || !namedSmbios)
        return;
    for (UINT32 start = 0; start + SMBIOS_HEADER_SIZE < (UINT32)data.size() && !found; start++) {
        if (acceptSmbiosCandidate(data, start, baseOffset, hasOffset, item, fields))
            found = true;
    }
}

void addMsdmKey(const UByteArray & data, const UINT32 position, const UINT64 baseOffset, const bool hasOffset,
                const UModelIndex & item, std::vector<IdentityField> & fields)
{
    UINT32 tableLength = 0;
    if (!ByteReader(data).read((UINT64)position + sizeof(UINT32), tableLength) || tableLength != MSDM_TABLE_SIZE)
        return;
    const UINT64 keyStart = (UINT64)position + MSDM_KEY_OFFSET;
    if (keyStart + MSDM_KEY_SIZE > (UINT64)data.size())
        return;
    std::string key;
    for (UINT32 i = 0; i < MSDM_KEY_SIZE; i++) {
        const UINT8 c = (UINT8)data[(int)(keyStart + i)];
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
            key += (char)c;
    }
    if (key.size() < MSDM_KEY_LETTERS)
        return;
    key.resize(MSDM_KEY_LETTERS);
    std::string grouped;
    for (size_t i = 0; i < key.size(); i++) {
        if (i && i % MSDM_KEY_GROUP == 0)
            grouped += '-';
        grouped += key[i];
    }
    addIdentityField(fields, UString("Windows"), UString("Product key (MSDM)"), UString(grouped.c_str()),
                     baseOffset + keyStart, hasOffset, item);
}

void findMsdm(const TreeModel & model, const UModelIndex & item, const UByteArray & data, const UINT64 baseOffset,
              const bool hasOffset, std::vector<IdentityField> & fields)
{
    (void)model;
    const UByteArray signature("MSDM", 4);
    int position = data.indexOf(signature);
    while (position >= 0) {
        addMsdmKey(data, (UINT32)position, baseOffset, hasOffset, item, fields);
        position = data.indexOf(signature, position + 1);
    }
}

void scanIdentityLeaves(const TreeModel & model, const UModelIndex & index, std::vector<IdentityField> & fields)
{
    if (!index.isValid())
        return;
    if (model.rowCount(index) == 0) {
        const bool compressed = model.compressed(index);
        const bool hasOffset = !compressed && (!index.parent().isValid() || !model.compressed(index.parent()));
        const UINT64 baseOffset = hasOffset ? (UINT64)model.base(index) : 0;
        const UByteArray data = compressed ? model.uncompressedData(index) : model.full(index);
        if (!data.isEmpty()) {
            findMsdm(model, index, data, baseOffset, hasOffset, fields);
            findSmbios(model, index, data, baseOffset, hasOffset, fields);
        }
        if (compressed) {
            const UByteArray uncompressed = model.uncompressedData(index);
            if (!uncompressed.isEmpty() && uncompressed != data) {
                findMsdm(model, index, uncompressed, 0, false, fields);
                findSmbios(model, index, uncompressed, 0, false, fields);
            }
        }

        const bool gbeRegion = model.type(index) == Types::Region && model.subtype(index) == Subtypes::GbeRegion;
        if (gbeRegion && model.bodySize(index) >= MAC_ADDRESS_SIZE) {
            const UByteArray body = model.body(index);
            const UINT8* mac = reinterpret_cast<const UINT8*>(body.constData());
            UString macText;
            for (UINT32 i = 0; i < MAC_ADDRESS_SIZE; i++) {
                if (i > 0)
                    macText += UString(":");
                macText += usprintf("%02X", mac[i]);
            }
            addIdentityField(fields, UString("Network"), UString("GbE MAC"), macText, baseOffset, hasOffset,
                             index);
        }
    }
    for (int i = 0; i < model.rowCount(index); i++)
        scanIdentityLeaves(model, model.index(i, 0, index), fields);
}

struct CompareItem {
    UString key;
    UString identity;
    UString path;
    UString type;
    UString name;
    UString where;
    UINT32 size;
    UINT32 crc;
    bool leaf;
};

void collectCompareItems(const TreeModel & model, const UModelIndex & index, const UString & path,
                         std::vector<CompareItem> & items)
{
    if (!index.isValid())
        return;
    const UModelIndex parent = index.parent();
    const bool hasBase = !model.compressed(index) && (!parent.isValid() || !model.compressed(parent));
    UByteArray data = model.full(index);
    if (data.isEmpty() && model.compressed(index))
        data = model.uncompressedData(index);
    const UINT32 crc = (UINT32)crc32(0, reinterpret_cast<const UINT8*>(data.constData()), (uInt)data.size());

    CompareItem item;
    item.type = itemTypeToUString(model.type(index))
        + UString(" / ")
        + itemSubtypeToUString(model.type(index), model.subtype(index));
    item.name = model.name(index);
    if (!model.text(index).isEmpty())
        item.name += UString(" ") + model.text(index);
    item.path = path;
    item.size = (UINT32)data.size();
    item.crc = crc;
    item.leaf = model.rowCount(index) == 0;
    if (hasBase)
        item.where = usprintf("%08Xh", model.base(index));
    else
        item.where = path;
    item.identity = usprintf("%u:%u:", model.type(index), model.subtype(index)) + item.name;
    if (hasBase)
        item.key =
            usprintf("B:%08X:%u:%u:", model.base(index), model.type(index), model.subtype(index)) + item.name;
    else
        item.key = UString("P:") + path + UString(":") + item.identity;
    items.push_back(item);

    for (int i = 0; i < model.rowCount(index); i++) {
        UString childPath;
        if (path.isEmpty())
            childPath = usprintf("%d", i);
        else
            childPath = path + UString(".") + usprintf("%d", i);
        collectCompareItems(model, model.index(i, 0, index), childPath, items);
    }
}

} // namespace

std::vector<IdentityField> findIdentityFields(const TreeModel & model)
{
    std::vector<IdentityField> fields;
    for (int i = 0; i < model.rowCount(); i++)
        scanIdentityLeaves(model, model.index(i, 0), fields);
    return fields;
}

std::vector<ImageDifference> compareImages(const TreeModel & before, const TreeModel & after)
{
    std::vector<CompareItem> beforeItems;
    std::vector<CompareItem> afterItems;
    for (int i = 0; i < before.rowCount(); i++)
        collectCompareItems(before, before.index(i, 0), usprintf("%d", i), beforeItems);
    for (int i = 0; i < after.rowCount(); i++)
        collectCompareItems(after, after.index(i, 0), usprintf("%d", i), afterItems);

    std::map<UString, size_t> beforeByKey;
    std::map<UString, size_t> afterByKey;
    for (size_t i = 0; i < beforeItems.size(); i++)
        beforeByKey[beforeItems[i].key] = i;
    for (size_t i = 0; i < afterItems.size(); i++)
        afterByKey[afterItems[i].key] = i;

    std::vector<bool> beforeMatched(beforeItems.size(), false);
    std::vector<bool> afterMatched(afterItems.size(), false);
    std::vector<ImageDifference> differences;
    const auto add = [&differences](const UString & kind, const CompareItem & item, const UString & detail) {
        ImageDifference difference;
        difference.kind = kind;
        difference.itemType = item.type;
        difference.name = item.name;
        difference.where = item.where;
        difference.detail = detail;
        differences.push_back(difference);
    };

    for (std::map<UString, size_t>::const_iterator it = beforeByKey.begin(); it != beforeByKey.end(); ++it) {
        const std::map<UString, size_t>::const_iterator found = afterByKey.find(it->first);
        if (found == afterByKey.end())
            continue;
        const CompareItem & oldItem = beforeItems[it->second];
        const CompareItem & newItem = afterItems[found->second];
        beforeMatched[it->second] = true;
        afterMatched[found->second] = true;
        if (oldItem.leaf && newItem.leaf && (oldItem.crc != newItem.crc || oldItem.size != newItem.size))
            add(UString("changed"), newItem,
                usprintf("size %Xh -> %Xh, CRC32 %08Xh -> %08Xh", oldItem.size, newItem.size, oldItem.crc,
                         newItem.crc));
    }

    for (size_t i = 0; i < beforeItems.size(); i++) {
        if (beforeMatched[i])
            continue;
        for (size_t j = 0; j < afterItems.size(); j++) {
            const bool sameBytes =
                afterItems[j].crc == beforeItems[i].crc && afterItems[j].size == beforeItems[i].size;
            if (afterMatched[j] || afterItems[j].identity != beforeItems[i].identity || !sameBytes)
                continue;
            beforeMatched[i] = true;
            afterMatched[j] = true;
            add(UString("moved"), afterItems[j],
                UString("from ") + beforeItems[i].where + UString(" to ") + afterItems[j].where);
            break;
        }
    }

    for (size_t i = 0; i < beforeItems.size(); i++) {
        if (!beforeMatched[i])
            add(UString("removed"), beforeItems[i],
                usprintf("size %Xh, CRC32 %08Xh", beforeItems[i].size, beforeItems[i].crc));
    }
    for (size_t i = 0; i < afterItems.size(); i++) {
        if (!afterMatched[i])
            add(UString("added"), afterItems[i],
                usprintf("size %Xh, CRC32 %08Xh", afterItems[i].size, afterItems[i].crc));
    }
    return differences;
}

std::vector<UString> FfsReport::generate(const std::vector<UModelIndex> & bruteForceFinds)
{
    std::vector<UString> report;

    // Check model pointer
    if (!model) {
        report.push_back(UString("Invalid model pointer provided"));
        return report;
    }

    // Check root index to be valid
    UModelIndex root = model->index(0, 0);
    if (!root.isValid()) {
        report.push_back(UString("Model root index is invalid"));
        return report;
    }

    // Generate report recursive
    const UString header("        Type         |        Subtype        |   Base   |   Size   |  CRC32   |"
                         "           Coverage            |   Name ");
    report.push_back(header);
    USTATUS result = generateRecursive(report, root);
    if (result) {
        report.push_back(UString("The report is incomplete: ") + errorCodeToUString(result));
    }

    // Finds are listed apart with the item each was found in, as a find can be a copy of an item the tree has
    // elsewhere
    if (!bruteForceFinds.empty()) {
        report.push_back(UString());
        report.push_back(UString("Items found by brute-force search:"));
        report.push_back(header);
        for (size_t i = 0; i < bruteForceFinds.size(); i++) {
            const UModelIndex index = bruteForceFinds[i];
            const UModelIndex parent = index.parent();
            UString line = itemColumns(index) + model->name(index);
            if (!model->text(index).isEmpty())
                line += UString(" | ") + model->text(index);
            line += UString(" | found in ") + model->name(parent);
            if (!model->text(parent).isEmpty())
                line += UString(" ") + model->text(parent);
            report.push_back(line);
        }
    }

    return report;
}

static const int coverageWidth = 30; // The longest text and a space

// How much of the item hashes and signatures cover and the worst of their results, short enough for a column
static UString coverageText(const UINT8 coverage, const UINT8 result, const UINT8 kind)
{
    if (coverage == ItemCoverage::None)
        return UString();
    UString text = coverage == ItemCoverage::Full ? "Full, " : "Partial, ";
    text += kind == CoverageKinds::Signature ? "signed, " : "hashed, ";
    if (result == IntegrityResults::Valid)
        return text + UString("valid");
    if (result == IntegrityResults::Invalid)
        return text + UString("invalid");
    return text + UString("not verified");
}

// The columns before an item's name, which the tree and the list of finds share
UString FfsReport::itemColumns(const UModelIndex & index)
{
    // Calculate item CRC32
    UByteArray data = model->full(index);
    UINT32 crc = (UINT32)crc32(0, reinterpret_cast<const UINT8*>(data.constData()), (uInt)data.size());

    UString offset = "|   N/A    ";
    if ((!model->compressed(index)) || (index.parent().isValid() && !model->compressed(index.parent()))) {
        offset = usprintf("| %08X ", model->base(index));
    }

    return UString(" ")
        + itemTypeToUString(model->type(index)).leftJustified(20)
        + UString("| ")
        + itemSubtypeToUString(model->type(index), model->subtype(index)).leftJustified(22)
        + offset
        + usprintf("| %08X | %08X | ", (UINT32)data.size(), crc)
        + coverageText(model->coverage(index), model->coverageResult(index), model->coverageKind(index))
              .leftJustified(coverageWidth)
        + UString("| ");
}

USTATUS FfsReport::generateRecursive(std::vector<UString> & report, const UModelIndex & index, const UINT32 level)
{
    if (!index.isValid())
        return U_SUCCESS; // Nothing to report for invalid index

    // Information on current item
    UString text = model->text(index);
    report.push_back(itemColumns(index)
                     + urepeated('-', level)
                     + UString(" ")
                     + model->name(index)
                     + (text.isEmpty() ? UString() : UString(" | ") + text));

    // Information on child items
    for (int i = 0; i < model->rowCount(index); i++) {
        generateRecursive(report, index.model()->index(i, 0, index), level + 1);
    }

    return U_SUCCESS;
}
