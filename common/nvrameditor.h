/* nvrameditor.h

Copyright (c) 2026, Nikolaj Schlej. All rights reserved.
This program and the accompanying materials
are licensed and made available under the terms and conditions of the BSD License
which accompanies this distribution.  The full text of the license may be found at
http://opensource.org/licenses/bsd-license.php.

THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

*/

#ifndef NVRAMEDITOR_H
#define NVRAMEDITOR_H

#include <vector>

#include "basetypes.h"
#include "ffsbuilder.h"
#include "treemodel.h"
#include "ubytearray.h"
#include "ustring.h"

// One variable as the tree holds it, plus where its bytes are inside the item the builder can replace. The
// editor writes same-size values only, so it never has to rebuild an NVAR or VSS store.
struct NvramPatch {
    UModelIndex target;
    UByteArray body;
    UINT32 copies;

    NvramPatch() : copies(0) { }
};

struct NvramVariable {
    UModelIndex item;
    UString guid;
    UString name;
    UINT32 bodySize;
    UINT32 attributes;
    UINT8 state;
    bool isDefault;
    UINT32 offsetInTarget;
    UINT32 headerSize;
    UModelIndex replaceTarget;
    UINT32 targetBodySize;

    NvramVariable()
        : bodySize(0),
          attributes(0),
          state(0),
          isDefault(false),
          offsetInTarget(0),
          headerSize(0),
          targetBodySize(0)
    { }
};

class NvramEditor {
public:
    // Every NVAR and VSS entry in the image, grouped only by its own fields. The caller groups copies.
    static std::vector<NvramVariable> collect(TreeModel* model, std::vector<UString>* messages = NULL);

    // The live body of a varstore: a non-default copy whose size matches first, then any non-default copy
    // large enough, then a default one. A name/value store may have no declared size, so a zero wantedSize
    // accepts any body for the GUID.
    static bool findBody(TreeModel* model, const std::vector<NvramVariable> & variables, const UString & guid,
                         const UString & name, const UINT32 wantedSize, UByteArray & body,
                         NvramVariable* chosen = NULL);

    // Builds the patched body of every target that holds a copy of the GUID, without touching the tree.
    static USTATUS buildPatches(TreeModel* model, const std::vector<NvramVariable> & variables,
                                const UString & guid, const UString & variableName, const UINT32 variableSize,
                                const UINT32 offset, const UByteArray & value, const bool includeDefaults,
                                std::vector<NvramPatch> & patches, std::vector<UString> & messages);

    // Patches offset in every live copy of the variable GUID. Default copies are included when asked for.
    // Targets that contain one another are refused, because applying the outer one would hide the inner edit.
    static USTATUS applyValue(TreeModel* model, FfsOperations* operations,
                              const std::vector<NvramVariable> & variables, const UString & guid,
                              const UString & variableName, const UINT32 variableSize, const UINT32 offset,
                              const UByteArray & value, const bool includeDefaults,
                              std::vector<UString> & messages, UINT32 & patchedCopies);
};

#endif // NVRAMEDITOR_H
