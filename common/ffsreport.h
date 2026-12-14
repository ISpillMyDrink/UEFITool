/* fssreport.h

Copyright (c) 2016, Nikolaj Schlej. All rights reserved.
This program and the accompanying materials
are licensed and made available under the terms and conditions of the BSD License
which accompanies this distribution.  The full text of the license may be found at
http://opensource.org/licenses/bsd-license.php

THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

*/

#ifndef FFSREPORT_H
#define FFSREPORT_H

#include <vector>

#include "basetypes.h"
#include "ubytearray.h"
#include "ustring.h"
#include "treemodel.h"


// One identity fact found in a parsed image: the Windows key in an MSDM table, an SMBIOS field, or a GbE MAC
struct IdentityField {
    UString category;
    UString name;
    UString value;
    UINT64 offset;
    bool hasOffset;
    UModelIndex item;
};

// Scans the leaves of a parsed image for the identity blocks a repair shop moves between boards
std::vector<IdentityField> findIdentityFields(const TreeModel & model);

// One item-level difference between two parsed images
struct ImageDifference {
    UString kind; // "added", "removed", "changed" or "moved"
    UString itemType;
    UString name;
    UString where;
    UString detail;
};

// Compares the physical items of two parsed images by base address, by path for compressed items and by
// identity for items that changed address
std::vector<ImageDifference> compareImages(const TreeModel & before, const TreeModel & after);

class FfsReport {
public:
    FfsReport(TreeModel* treeModel) : model(treeModel) { }
    ~FfsReport() { };

    // The tree, then the items a brute-force search found, if any are given, with the item each was found in
    std::vector<UString> generate(const std::vector<UModelIndex> & bruteForceFinds = std::vector<UModelIndex>());

private:
    TreeModel* model;

    UString itemColumns(const UModelIndex & index);

    USTATUS generateRecursive(std::vector<UString> & report, const UModelIndex & index, const UINT32 level = 0);
};

#endif // FFSREPORT_H
