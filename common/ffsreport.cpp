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

#include "ffs.h"
#include "utility.h"

std::vector<UString> FfsReport::generate(const std::vector<UModelIndex> & bruteForceFinds)
{
    std::vector<UString> report;

    // Check model pointer
    if (!model) {
        report.push_back(usprintf("%s: invalid model pointer provided", __FUNCTION__));
        return report;
    }

    // Check root index to be valid
    UModelIndex root = model->index(0, 0);
    if (!root.isValid()) {
        report.push_back(usprintf("%s: model root index is invalid", __FUNCTION__));
        return report;
    }

    // Generate report recursive
    const UString header(
        "        Type         |        Subtype        |   Base   |   Size   |  CRC32   |   Name ");
    report.push_back(header);
    USTATUS result = generateRecursive(report, root);
    if (result) {
        report.push_back(usprintf("%s: generateRecursive returned ", __FUNCTION__) + errorCodeToUString(result));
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

// Identity blocks: MSDM Windows keys, SMBIOS structures and GbE MAC addresses. They are small records inside
// raw sections, padding or regions, so they are looked for in the leaves of the tree
static void addIdentityField(std::vector<IdentityField> & fields, const UString & category, const UString & name,
                             const UString & value, const UINT64 offset, const bool hasOffset,
                             const UModelIndex & item)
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

static UString smbiosString(const UByteArray & data, const UINT32 stringsStart, const UINT32 stringsEnd,
                            const UINT8 index)
{
    if (index == 0)
        return UString();
    UINT32 position = stringsStart;
    for (UINT8 current = 1; current < index; current++) {
        while (position < stringsEnd && data[position] != 0)
            position++;
        if (position >= stringsEnd)
            return UString();
        position++;
    }
    const UINT32 start = position;
    while (position < stringsEnd && data[position] != 0) {
        const UINT8 c = (UINT8)data[position];
        if (c < 0x20 || c == 0x7F)
            return UString();
        position++;
    }
    if (position == start)
        return UString();
    return uFromLatin1(data.constData() + start, position - start);
}

static UString smbiosUuid(const UByteArray & data, const UINT32 offset)
{
    const UINT8* b = reinterpret_cast<const UINT8*>(data.constData()) + offset;
    return usprintf("%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X",
                    (UINT32)b[0] | ((UINT32)b[1] << 8) | ((UINT32)b[2] << 16) | ((UINT32)b[3] << 24),
                    (UINT32)b[4] | ((UINT32)b[5] << 8), (UINT32)b[6] | ((UINT32)b[7] << 8), b[8], b[9], b[10],
                    b[11], b[12], b[13], b[14], b[15]);
}

// Parses the SMBIOS structures at a candidate offset, returning whether anything known was found
static bool parseSmbiosStructures(const UByteArray & data, const UINT32 start, const UINT64 baseOffset,
                                  const bool hasOffset, const UModelIndex & item,
                                  std::vector<IdentityField> & fields, bool & sawType0, bool & sawType1,
                                  int & knownCount)
{
    UINT32 position = start;
    sawType0 = false;
    sawType1 = false;
    knownCount = 0;
    while ((UINT64)position + 4 <= (UINT64)data.size()) {
        const UINT8 type = (UINT8)data[position];
        const UINT8 length = (UINT8)data[position + 1];
        if (type == 0x7F)
            break;
        if (length < 4 || (UINT64)position + length > (UINT64)data.size())
            break;

        // The formatted area is followed by NUL-terminated strings and an empty string at the end
        const UINT32 stringsStart = position + length;
        UINT32 stringsEnd = stringsStart;
        while ((UINT64)stringsEnd + 1 < (UINT64)data.size()
               && !(data[stringsEnd] == 0 && data[stringsEnd + 1] == 0))
            stringsEnd++;
        if ((UINT64)stringsEnd + 1 >= (UINT64)data.size())
            break;

        const UINT64 structureOffset = baseOffset + position;
        const size_t fieldsBefore = fields.size();
        UString category;
        if (type == 0 && length > 8) {
            category = UString("BIOS");
            addIdentityField(fields, category, UString("Vendor"),
                             smbiosString(data, stringsStart, stringsEnd, (UINT8)data[position + 4]),
                             structureOffset, hasOffset, item);
            addIdentityField(fields, category, UString("Version"),
                             smbiosString(data, stringsStart, stringsEnd, (UINT8)data[position + 5]),
                             structureOffset, hasOffset, item);
            addIdentityField(fields, category, UString("Release date"),
                             smbiosString(data, stringsStart, stringsEnd, (UINT8)data[position + 8]),
                             structureOffset, hasOffset, item);
            if (fields.size() > fieldsBefore) {
                sawType0 = true;
                knownCount++;
            }
        }
        else if (type == 1 && length > 7) {
            category = UString("System");
            addIdentityField(fields, category, UString("Manufacturer"),
                             smbiosString(data, stringsStart, stringsEnd, (UINT8)data[position + 4]),
                             structureOffset, hasOffset, item);
            addIdentityField(fields, category, UString("Product"),
                             smbiosString(data, stringsStart, stringsEnd, (UINT8)data[position + 5]),
                             structureOffset, hasOffset, item);
            addIdentityField(fields, category, UString("Version"),
                             smbiosString(data, stringsStart, stringsEnd, (UINT8)data[position + 6]),
                             structureOffset, hasOffset, item);
            addIdentityField(fields, category, UString("Serial number"),
                             smbiosString(data, stringsStart, stringsEnd, (UINT8)data[position + 7]),
                             structureOffset, hasOffset, item);
            // A board whose strings all failed is random data; the binary UUID does not make it a table
            if (fields.size() > fieldsBefore) {
                if (length >= 0x19)
                    addIdentityField(fields, category, UString("UUID"), smbiosUuid(data, position + 8),
                                     structureOffset, hasOffset, item);
                if (length > 0x19)
                    addIdentityField(fields, category, UString("SKU"),
                                     smbiosString(data, stringsStart, stringsEnd, (UINT8)data[position + 0x19]),
                                     structureOffset, hasOffset, item);
                if (length > 0x1A)
                    addIdentityField(fields, category, UString("Family"),
                                     smbiosString(data, stringsStart, stringsEnd, (UINT8)data[position + 0x1A]),
                                     structureOffset, hasOffset, item);
                sawType1 = true;
                knownCount++;
            }
        }
        else if (type == 2 && length > 8) {
            category = UString("Baseboard");
            addIdentityField(fields, category, UString("Manufacturer"),
                             smbiosString(data, stringsStart, stringsEnd, (UINT8)data[position + 4]),
                             structureOffset, hasOffset, item);
            addIdentityField(fields, category, UString("Product"),
                             smbiosString(data, stringsStart, stringsEnd, (UINT8)data[position + 5]),
                             structureOffset, hasOffset, item);
            addIdentityField(fields, category, UString("Version"),
                             smbiosString(data, stringsStart, stringsEnd, (UINT8)data[position + 6]),
                             structureOffset, hasOffset, item);
            addIdentityField(fields, category, UString("Serial number"),
                             smbiosString(data, stringsStart, stringsEnd, (UINT8)data[position + 7]),
                             structureOffset, hasOffset, item);
            addIdentityField(fields, category, UString("Asset tag"),
                             smbiosString(data, stringsStart, stringsEnd, (UINT8)data[position + 8]),
                             structureOffset, hasOffset, item);
            if (fields.size() > fieldsBefore)
                knownCount++;
        }
        else if (type == 3 && length > 7) {
            category = UString("Chassis");
            addIdentityField(fields, category, UString("Manufacturer"),
                             smbiosString(data, stringsStart, stringsEnd, (UINT8)data[position + 4]),
                             structureOffset, hasOffset, item);
            addIdentityField(fields, category, UString("Version"),
                             smbiosString(data, stringsStart, stringsEnd, (UINT8)data[position + 5]),
                             structureOffset, hasOffset, item);
            addIdentityField(fields, category, UString("Serial number"),
                             smbiosString(data, stringsStart, stringsEnd, (UINT8)data[position + 6]),
                             structureOffset, hasOffset, item);
            addIdentityField(fields, category, UString("Asset tag"),
                             smbiosString(data, stringsStart, stringsEnd, (UINT8)data[position + 7]),
                             structureOffset, hasOffset, item);
            if (fields.size() > fieldsBefore)
                knownCount++;
        }
        else if (type == 11 && length > 4) {
            const UINT8 count = (UINT8)data[position + 4];
            for (UINT8 i = 1; i <= count; i++) {
                const UString value = smbiosString(data, stringsStart, stringsEnd, i);
                addIdentityField(fields, UString("OEM"), usprintf("OEM string %u", i), value, structureOffset,
                                 hasOffset, item);
            }
            if (fields.size() > fieldsBefore)
                knownCount++;
        }
        position = stringsEnd + 2;
    }
    return knownCount > 0;
}

static bool mentionsSmbios(UString text)
{
    return text.contains("SMBIOS")
        || text.contains("SMBios")
        || text.contains("smbios")
        || text.contains("DMI")
        || text.contains("Dmi");
}

static void findSmbios(const TreeModel & model, const UModelIndex & item, const UByteArray & data,
                       const UINT64 baseOffset, const bool hasOffset, std::vector<IdentityField> & fields)
{
    const bool namedSmbios = mentionsSmbios(model.name(item)) || mentionsSmbios(model.text(item));
    bool found = false;
    const char* anchors[] = { "_SM3_", "_SM_" };
    for (size_t a = 0; a < sizeof(anchors) / sizeof(anchors[0]) && !found; a++) {
        const UByteArray anchor(anchors[a], 5);
        int position = data.indexOf(anchor);
        while (position >= 0 && !found) {
            // The structures usually follow the entry point directly, but a few blobs pad the gap
            if ((UINT64)position + 7 > (UINT64)data.size()) {
                position = data.indexOf(anchor, position + 1);
                continue;
            }
            const UINT8 entryLength = (UINT8)data[position + (a == 0 ? 6 : 5)];
            const UINT32 starts[] = { (UINT32)position + entryLength, (UINT32)position + 0x20,
                                      (UINT32)position + 0x1F, (UINT32)position + 0x18 };
            for (size_t s = 0; s < sizeof(starts) / sizeof(starts[0]) && !found; s++) {
                bool sawType0 = false;
                bool sawType1 = false;
                int known = 0;
                std::vector<IdentityField> candidate;
                if (starts[s] < (UINT32)data.size()
                    && parseSmbiosStructures(data, starts[s], baseOffset, hasOffset, item, candidate, sawType0,
                                             sawType1, known)
                    && sawType0
                    && sawType1
                    && known >= 2) {
                    fields.insert(fields.end(), candidate.begin(), candidate.end());
                    found = true;
                }
            }
            position = data.indexOf(anchor, position + 1);
        }
    }

    // A file or section the GUID database names as SMBIOS may hold the structures without the entry point
    if (!found && namedSmbios) {
        for (UINT32 start = 0; start + 4 < (UINT32)data.size() && !found; start++) {
            bool sawType0 = false;
            bool sawType1 = false;
            int known = 0;
            std::vector<IdentityField> candidate;
            if (parseSmbiosStructures(data, start, baseOffset, hasOffset, item, candidate, sawType0, sawType1,
                                      known)
                && sawType0
                && sawType1
                && known >= 2) {
                fields.insert(fields.end(), candidate.begin(), candidate.end());
                found = true;
            }
        }
    }
}

static void findMsdm(const TreeModel & model, const UModelIndex & item, const UByteArray & data,
                     const UINT64 baseOffset, const bool hasOffset, std::vector<IdentityField> & fields)
{
    (void)model;
    const UByteArray signature("MSDM", 4);
    int position = data.indexOf(signature);
    while (position >= 0) {
        // MSDM is a 55h-byte ACPI table; the product key is the 29 bytes at 38h
        if ((UINT64)position + 0x55 <= (UINT64)data.size()
            && (UINT8)data[position + 4] == 0x55
            && (UINT8)data[position + 5] == 0
            && (UINT8)data[position + 6] == 0
            && (UINT8)data[position + 7] == 0) {
            std::string key;
            for (UINT32 i = 0; i < 29 && (UINT64)position + 0x38 + i < (UINT64)data.size(); i++) {
                const UINT8 c = (UINT8)data[position + 0x38 + i];
                if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
                    key += (char)c;
            }
            if (key.size() >= 25) {
                key.resize(25);
                std::string grouped;
                for (size_t i = 0; i < key.size(); i++) {
                    if (i && i % 5 == 0)
                        grouped += '-';
                    grouped += key[i];
                }
                addIdentityField(fields, UString("Windows"), UString("Product key (MSDM)"),
                                 UString(grouped.c_str()), baseOffset + position + 0x38, hasOffset, item);
            }
        }
        position = data.indexOf(signature, position + 1);
    }
}

static void scanIdentityLeaves(const TreeModel & model, const UModelIndex & index,
                               std::vector<IdentityField> & fields)
{
    if (!index.isValid())
        return;
    if (model.rowCount(index) == 0) {
        const bool compressed = model.compressed(index);
        const bool hasOffset = !compressed && (!index.parent().isValid() || !model.compressed(index.parent()));
        const UINT64 baseOffset = hasOffset ? (UINT64)model.base(index) : 0;

        // The whole item is scanned, not just its body: an MSDM or SMBIOS table the parser turned into an
        // ACPI table keeps its signature in the header, and a raw section keeps it after the section header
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

        // A GbE region starts with the MAC address, which is the identity a board transplant carries
        if (model.type(index) == Types::Region
            && model.subtype(index) == Subtypes::GbeRegion
            && model.bodySize(index) >= 6) {
            const UByteArray body = model.body(index);
            const UINT8* mac = reinterpret_cast<const UINT8*>(body.constData());
            addIdentityField(
                fields, UString("Network"), UString("GbE MAC"),
                usprintf("%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]),
                baseOffset, hasOffset, index);
        }
    }
    for (int i = 0; i < model.rowCount(index); i++)
        scanIdentityLeaves(model, model.index(i, 0, index), fields);
}

std::vector<IdentityField> findIdentityFields(const TreeModel & model)
{
    std::vector<IdentityField> fields;
    for (int i = 0; i < model.rowCount(); i++)
        scanIdentityLeaves(model, model.index(i, 0), fields);
    return fields;
}

// One item flattened for comparison. Physical items are keyed by their base, compressed ones by their path
struct CompareItem {
    UString key;
    UString identity;
    UString path;
    UString type;
    UString name;
    UString where;
    UINT32 size;
    UINT32 crc;
    UINT32 order;
    bool leaf;
};

static void collectCompareItems(const TreeModel & model, const UModelIndex & index, const UString & path,
                                const UINT32 order, std::vector<CompareItem> & items)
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
    item.order = order;
    item.leaf = model.rowCount(index) == 0;
    item.where = hasBase ? usprintf("%08Xh", model.base(index)) : path;
    item.identity = usprintf("%u:%u:", model.type(index), model.subtype(index)) + item.name;
    item.key = hasBase
        ? usprintf("B:%08X:%u:%u:", model.base(index), model.type(index), model.subtype(index)) + item.name
        : UString("P:") + path + UString(":") + item.identity;
    items.push_back(item);

    for (int i = 0; i < model.rowCount(index); i++) {
        const UString childPath = path.isEmpty() ? usprintf("%d", i) : path + UString(".") + usprintf("%d", i);
        collectCompareItems(model, model.index(i, 0, index), childPath, order + 1 + i, items);
    }
}

std::vector<ImageDifference> compareImages(const TreeModel & before, const TreeModel & after)
{
    std::vector<CompareItem> beforeItems, afterItems;
    for (int i = 0; i < before.rowCount(); i++)
        collectCompareItems(before, before.index(i, 0), usprintf("%d", i), 0, beforeItems);
    for (int i = 0; i < after.rowCount(); i++)
        collectCompareItems(after, after.index(i, 0), usprintf("%d", i), 0, afterItems);

    std::map<UString, size_t> beforeByKey, afterByKey;
    for (size_t i = 0; i < beforeItems.size(); i++)
        beforeByKey[beforeItems[i].key] = i;
    for (size_t i = 0; i < afterItems.size(); i++)
        afterByKey[afterItems[i].key] = i;

    std::vector<bool> beforeMatched(beforeItems.size(), false), afterMatched(afterItems.size(), false);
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

    // Items at the same base (or path) with different bytes
    for (std::map<UString, size_t>::const_iterator it = beforeByKey.begin(); it != beforeByKey.end(); ++it) {
        const std::map<UString, size_t>::const_iterator found = afterByKey.find(it->first);
        if (found == afterByKey.end())
            continue;
        const CompareItem & oldItem = beforeItems[it->second];
        const CompareItem & newItem = afterItems[found->second];
        beforeMatched[it->second] = true;
        afterMatched[found->second] = true;
        // An ancestor's bytes change with any descendant, so only the leaf item that differs is reported
        if (oldItem.leaf && newItem.leaf && (oldItem.crc != newItem.crc || oldItem.size != newItem.size))
            add(UString("changed"), newItem,
                usprintf("size %Xh -> %Xh, CRC32 %08Xh -> %08Xh", oldItem.size, newItem.size, oldItem.crc,
                         newItem.crc));
    }

    // An item that kept its identity and bytes but moved to another address
    for (size_t i = 0; i < beforeItems.size(); i++) {
        if (beforeMatched[i])
            continue;
        for (size_t j = 0; j < afterItems.size(); j++) {
            if (afterMatched[j]
                || afterItems[j].identity != beforeItems[i].identity
                || afterItems[j].crc != beforeItems[i].crc
                || afterItems[j].size != beforeItems[i].size)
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
        + usprintf("| %08X | %08X | ", (UINT32)data.size(), crc);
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
