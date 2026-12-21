/* uefi_acpi.cpp

 Copyright (c) 2026, Nikolaj Schlej. All rights reserved.
 This program and the accompanying materials
 are licensed and made available under the terms and conditions of the BSD License
 which accompanies this distribution.  The full text of the license may be found at
 http://opensource.org/licenses/bsd-license.php

 THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
 WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

 The parser of ACPI tables, which raw sections and raw files hold.
 */

#include "uefi_acpi.h"

#include "../../bytereader.h"
#include "../../iteminfo.h"
#include "../../parsercontext.h"
#include "../../treemodel.h"
#include "../../types.h"
#include "../../utility.h"

// Adds the ACPI tables that fill a raw section or raw file as its children. One section can hold several
// tables, which is how vendors pack the many SSDTs of a board without one section each
USTATUS parseAcpiTableBody(ParserContext & context, const UModelIndex & index)
{
    TreeModel* model = context.model;
    const UByteArray body = model->body(index);
    const UINT32 headerSize = (UINT32)model->header(index).size();
    const ByteReader reader(body);
    std::vector<std::pair<UINT32, UINT32>> tables; // offset and length
    UINT32 offset = 0;

    while ((UINT64)offset + sizeof(EFI_ACPI_DESCRIPTION_HEADER) <= (UINT64)body.size()) {
        EFI_ACPI_DESCRIPTION_HEADER header;
        if (!reader.read(offset, header))
            break;
        UINT32 secondLength = 0;
        const bool repeatsLength =
            reader.read((UINT64)offset + offsetof(EFI_ACPI_DESCRIPTION_HEADER, Revision), secondLength)
            && secondLength == header.Length;
        if (header.Length < sizeof(EFI_ACPI_DESCRIPTION_HEADER)
            || !acpiSignatureValid(header.Signature)
            || (UINT64)offset + header.Length > (UINT64)body.size()
            || repeatsLength)
            break;
        tables.push_back(std::make_pair(offset, (UINT32)header.Length));
        offset += header.Length;
    }

    // One table has to fill the section, as before: other structures with a 4CC and a length, such as an FSP
    // header followed by its data, must stay raw instead of becoming an ACPI table plus padding
    if (tables.empty() || (tables.size() == 1 && offset != (UINT32)body.size()))
        return U_ITEM_NOT_FOUND;

    // Several tables in one section are the definition blocks a vendor packed together, not any run of 4CC
    // structures; FSP headers and the like never get here as ACPI tables
    if (tables.size() > 1) {
        for (size_t i = 0; i < tables.size(); i++) {
            EFI_ACPI_DESCRIPTION_HEADER header;
            if (!reader.read(tables[i].first, header))
                return U_ITEM_NOT_FOUND;
            const UString signature = paddedString(header.Signature, sizeof(header.Signature));
            if (signature != UString("DSDT") && signature != UString("SSDT") && signature != UString("PSDT"))
                return U_ITEM_NOT_FOUND;
        }
    }

    for (size_t i = 0; i < tables.size(); i++) {
        UModelIndex tableIndex;
        if (parseAcpiTable(context, body.mid(tables[i].first, (int)tables[i].second), headerSize + tables[i].first,
                           index, tableIndex)
            != U_SUCCESS)
            return U_ITEM_NOT_FOUND;
    }

    // Bytes after the last table are not another table, so they stay as one padding child
    if (offset < (UINT32)body.size())
        addPadding(model, headerSize + offset, body.mid(offset), index);
    return U_SUCCESS;
}

// Adds the ACPI table that fills the given bytes as a child of parent, at localOffset in its data
USTATUS parseAcpiTable(ParserContext & context, const UByteArray & table, const UINT32 localOffset,
                       const UModelIndex & parent, UModelIndex & index)
{
    TreeModel* model = context.model;
    EFI_ACPI_DESCRIPTION_HEADER header;
    if (!ByteReader(table).read(0, header)
        || header.Length != (UINT64)table.size()
        || !acpiSignatureValid(header.Signature))
        return U_INVALID_IMAGE;

    // A store that begins with a signature and its length twice, such as NSDB, is no table, which has its
    // revision, checksum and OEM ID there. Empty IDs say nothing, as many tables leave them to the installer
    UINT32 secondLength = 0;
    if (ByteReader(table).read(offsetof(EFI_ACPI_DESCRIPTION_HEADER, Revision), secondLength)
        && secondLength == header.Length)
        return U_INVALID_IMAGE;

    // FACS shares only the signature and length with the common header, so all of it is body
    const UString signature = paddedString(header.Signature, sizeof(header.Signature));
    const bool facs = (signature == UString("FACS"));
    const UINT32 headerSize = facs ? 0 : sizeof(EFI_ACPI_DESCRIPTION_HEADER);
    UINT8 subtype = Subtypes::DataAcpiTable;
    if (facs)
        subtype = Subtypes::FacsAcpiTable;
    else if (signature == UString("DSDT") || signature == UString("SSDT") || signature == UString("PSDT"))
        subtype = Subtypes::AmlAcpiTable;

    UString text = signature;
    ItemInfo info;
    info.text("Signature", signature);
    if (!facs) {
        // The OEM table ID tells apart the many SSDTs of an image, so the text shows it too
        const UString oemTableId = paddedString(header.OemTableId, sizeof(header.OemTableId));
        if (!oemTableId.isEmpty())
            text += UString(" ") + oemTableId;

        // Most tables built from C leave the checksum zero for the installer to fill in, so only a wrong
        // checksum that isn't zero is invalid
        const UINT8 sum = calculateSum8(reinterpret_cast<const UINT8*>(table.constData()), header.Length);
        const UINT8 validChecksum = (UINT8)(header.Checksum - sum);
        info.hex("Revision", header.Revision, 2);
        if (sum != 0 && header.Checksum == 0)
            info.phrases("Checksum", usprintf("%02Xh, not set, should be %02Xh", header.Checksum, validChecksum));
        else
            info.checksum("Checksum", header.Checksum, validChecksum, 2);
        info.text("OEM ID", paddedString(header.OemId, sizeof(header.OemId)));
        info.text("OEM table ID", oemTableId);
        info.hex("OEM revision", header.OemRevision, 8);
        info.text("Creator ID", paddedString(header.CreatorId, sizeof(header.CreatorId)));
        info.hex("Creator revision", header.CreatorRevision, 8);
    }

    index = model->addItem(localOffset, Types::AcpiTable, subtype, UString("ACPI table"), text, info.toString(),
                           table.left(headerSize), table.mid(headerSize), UByteArray(), Movable, parent);
    return U_SUCCESS;
}
