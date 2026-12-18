/* fssbuilder.h

Copyright (c) 2016, Nikolaj Schlej. All rights reserved.
This program and the accompanying materials
are licensed and made available under the terms and conditions of the BSD License
which accompanies this distribution.  The full text of the license may be found at
http://opensource.org/licenses/bsd-license.php

THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

*/

#ifndef FFSBUILDER_H
#define FFSBUILDER_H

#include <map>
#include <vector>

#include "basetypes.h"
#include "ubytearray.h"
#include "ustring.h"
#include "ffsparser.h"
#include "messages.h"
#include "treemodel.h"

class FfsBuilder : public MessageSource {
public:
    FfsBuilder(const TreeModel* treeModel) : model(treeModel), builtBase(0) { }
    ~FfsBuilder() { }

    USTATUS build(const UModelIndex & root, UByteArray & image);
    // The offset of an item in the last build, or UINT32_MAX when the item was removed or not built
    UINT32 builtOffset(const UModelIndex & index) const;

private:
    const TreeModel* model;
    std::map<const void*, UINT32> builtOffsets;
    UINT32 builtBase;

    USTATUS buildCapsule(const UModelIndex & index, UByteArray & capsule);
    USTATUS buildIntelImage(const UModelIndex & index, UByteArray & intelImage);
    USTATUS buildRawArea(const UModelIndex & index, UByteArray & rawArea);
    USTATUS buildPadding(const UModelIndex & index, UByteArray & padding);
    USTATUS buildVolume(const UModelIndex & index, UByteArray & volume);
    USTATUS buildNonUefiData(const UModelIndex & index, UByteArray & data);
    USTATUS buildFreeSpace(const UModelIndex & index, UByteArray & freeSpace);
    USTATUS buildPadFile(const UModelIndex & index, UByteArray & padFile);
    USTATUS buildFile(const UModelIndex & index, UByteArray & file);
    USTATUS buildSection(const UModelIndex & index, UByteArray & section);
    // Rebuilds the children in order, aligning a section to 4 bytes and a file to 8, as its container needs
    USTATUS buildChildren(const UModelIndex & index, UByteArray & data, const bool sectionAlignment,
                          const bool fileAlignment, const UINT8 fillByte, const UINT32 base);
    USTATUS buildGeneric(const UModelIndex & index, UByteArray & data);
    USTATUS buildAt(const UModelIndex & index, UByteArray & data, const UINT32 base);
    void recordOffsets(const UModelIndex & index, const UINT32 base);
    USTATUS relocateFit(const UModelIndex & root, UByteArray & image);

    // Utility functions
    USTATUS erase(const UModelIndex & index, UByteArray & erased);
    USTATUS compress(const UByteArray & data, const UINT8 algorithm, UByteArray & compressed);
    static void updateCapsuleSize(UByteArray & header, const UINT32 bodySize, const UINT8 subtype);
};

class FfsOperations {
public:
    FfsOperations(TreeModel* treeModel) : model(treeModel) { }
    ~FfsOperations() { };

    std::vector<std::pair<UString, UModelIndex>> getMessages() const { return messagesVector; }
    void clearMessages() { messagesVector.clear(); }
    // The item a replacement or an insertion added, which takes the place of the one it replaced
    UModelIndex getLastReplacement() const { return lastReplacement; }

    USTATUS extract(const UModelIndex & index, UString & name, UByteArray & extracted, const UINT8 mode);
    USTATUS replace(const UModelIndex & index, UByteArray & data, const UINT8 mode);
    // Replace an item with the matching item of another parsed image, as it is
    USTATUS replaceWithItem(const UModelIndex & target, const TreeModel & donor, const UModelIndex & source);
    // Insert an FFS file into a volume, before a reference item or before its trailing free space
    USTATUS insertFile(const UModelIndex & volume, const UByteArray & data, const UINT8 mode,
                       const UModelIndex & reference = UModelIndex());
    // Copy a GbE region, EC region or padding block from another image, repairing a GbE NVM
    USTATUS transplantBlock(const UModelIndex & target, const TreeModel & donor, const UModelIndex & source);

    USTATUS remove(const UModelIndex & index);
    // Fill a file or section with the volume's empty byte, keeping its size and every offset
    USTATUS erase(const UModelIndex & index);
    USTATUS rebuild(const UModelIndex & index);

private:
    TreeModel* model;
    UModelIndex lastReplacement;

    std::vector<std::pair<UString, UModelIndex>> messagesVector;

    void msg(const UString & message, const UModelIndex & index = UModelIndex())
    {
        messagesVector.push_back(std::pair<UString, UModelIndex>(message, index));
    }
};

#endif // FFSBUILDER_H
