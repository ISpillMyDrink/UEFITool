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
#include "treemodel.h"

class FfsBuilder {
public:
    FfsBuilder(const TreeModel* treeModel) : model(treeModel), fitAddressDiff(0), fitPointer(0), builtBase(0) { }
    ~FfsBuilder() { }

    std::vector<std::pair<UString, UModelIndex>> getMessages() const { return messagesVector; }
    void clearMessages() { messagesVector.clear(); }

    // FIT rows from the parser of the opened image: skip the header row, pass each target item. The builder
    // relocates the rows and the VTF pointer after the rest of the image was rebuilt
    void setFitRelocation(const std::vector<UModelIndex> & targets, const UINT64 addressDiff,
                          const UINT32 fitPointerValue)
    {
        fitTargets = targets;
        fitAddressDiff = addressDiff;
        fitPointer = fitPointerValue;
    }

    USTATUS build(const UModelIndex & root, UByteArray & image);
    // The offset of an item in the last build, or UINT32_MAX when the item was removed or not built
    UINT32 builtOffset(const UModelIndex & index) const;

private:
    const TreeModel* model;
    std::vector<std::pair<UString, UModelIndex>> messagesVector;
    std::vector<UModelIndex> fitTargets;
    UINT64 fitAddressDiff;
    UINT32 fitPointer;
    std::map<const void*, UINT32> builtOffsets;
    UINT32 builtBase;
    void msg(const UString & message, const UModelIndex & index = UModelIndex())
    {
        messagesVector.push_back(std::pair<UString, UModelIndex>(message, index));
    }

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

#endif // FFSBUILDER_H
