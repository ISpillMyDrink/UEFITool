/* sevenzip.h

Copyright (c) 2026, Nikolaj Schlej. All rights reserved.
This program and the accompanying materials
are licensed and made available under the terms and conditions of the BSD License
which accompanies this distribution.  The full text of the license may be found at
http://opensource.org/licenses/bsd-license.php

THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
WITHOUTWARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

*/

#ifndef SEVENZIP_H
#define SEVENZIP_H

#include <vector>

#include "basetypes.h"
#include "ubytearray.h"
#include "ustring.h"

struct SevenZipFile {
    UString name;
    UByteArray data;
};

// Extracts every file of an unencrypted 7z archive into memory. Encrypted archives and methods the decoder does
// not know return U_NOT_IMPLEMENTED; corrupt archives return U_INVALID_IMAGE.
USTATUS sevenZipExtract(const UByteArray & archive, std::vector<SevenZipFile> & files);

// Decompresses an .xz stream. Methods the decoder does not know return U_NOT_IMPLEMENTED.
USTATUS sevenZipXzDecompress(const UByteArray & compressed, UByteArray & decompressed);

#endif // SEVENZIP_H
