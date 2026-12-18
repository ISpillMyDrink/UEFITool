/* intel_image.h

 Copyright (c) 2026, Nikolaj Schlej. All rights reserved.
 This program and the accompanying materials
 are licensed and made available under the terms and conditions of the BSD License
 which accompanies this distribution.  The full text of the license may be found at
 http://opensource.org/licenses/bsd-license.php

 THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
 WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

 The Intel image: the regions its flash descriptor places, the paddings between them, and the parsers
 of the regions.
 */

#ifndef INTEL_IMAGE_H
#define INTEL_IMAGE_H

#include "../../basetypes.h"
#include "../../treemodel.h"
#include "../../ubytearray.h"

struct ParserContext;

// Make sure we use right packing rules
#pragma pack(push, 1)

typedef struct GBE_MAC_ADDRESS_ {
    UINT8 vendor[3];
    UINT8 device[3];
} GBE_MAC_ADDRESS;

#define GBE_VERSION_OFFSET 10

// Each NVM bank starts with a 128-byte area whose 64 little-endian words sum to GBE_NVM_CHECKSUM
#define GBE_NVM_BANK_SIZE        0x80
#define GBE_NVM_CHECKSUM         0xBABA
#define GBE_NVM_DEVICE_ID_OFFSET 0x1A
#define GBE_NVM_CHECKSUM_OFFSET  0x7E
#define GBE_NVM_USE_WORD_OFFSET 0x26 // Word 13h of the bank
#define GBE_NVM_USE_WORD_MASK   0xC000
#define GBE_NVM_USE_WORD_VALUE  0x8000

typedef struct GBE_VERSION_ {
    union {
        LittleEndianBits<UINT8, 0, 4> id;
        LittleEndianBits<UINT8, 4, 4> minor;
    };
    UINT8 major;
} GBE_VERSION;

// Restore previous packing rules
#pragma pack(pop)

// Parses an Intel image, which starts with a flash descriptor, and adds it below parent with its regions
USTATUS parseIntelImage(ParserContext & context, const UByteArray & intelImage, const UINT32 localOffset,
                        const UModelIndex & parent, UModelIndex & index);
// Adds an ME region, of an Intel image or a file of its own, and parses its layout
USTATUS parseMeRegion(ParserContext & context, const UByteArray & me, const UINT32 localOffset,
                      const UModelIndex & parent, UModelIndex & index);
// Adds a region of the subtype given, with the parser that format has, if any
USTATUS parseIntelRegion(ParserContext & context, const UINT8 subtype, const UByteArray & region,
                         const UINT32 localOffset, const UModelIndex & parent, UModelIndex & index);

#endif // INTEL_IMAGE_H
