/* sevenzip.cpp

Copyright (c) 2026, Nikolaj Schlej. All rights reserved.
This program and the accompanying materials
are licensed and made available under the terms and conditions of the BSD License
which accompanies this distribution.  The full text of the license may be found at
http://opensource.org/licenses/bsd-license.php

THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
WITHOUTWARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

*/

#include "sevenzip.h"

#include <cstring>
#include <vector>

#include "third-party/7z/7z.h"
#include "third-party/7z/7zAlloc.h"
#include "third-party/7z/7zCrc.h"
#include "third-party/7z/Xz.h"
#include "third-party/7z/XzCrc64.h"
#include "utility.h"

static const UInt32 SEVENZIP_MAX_FILES = 0x100000;
static const UInt32 SEVENZIP_MAX_FOLDERS = 0x100000;

// A 7z stream over bytes in memory, so an archive a parser found can be read without a temporary file
struct MEMORY_STREAM {
    ISeekInStream vt;
    const Byte* data;
    size_t size;
    UInt64 position;
};

static SRes memoryRead(ISeekInStreamPtr stream, void* buffer, size_t* size)
{
    MEMORY_STREAM* memory = const_cast<MEMORY_STREAM*>(reinterpret_cast<const MEMORY_STREAM*>(stream));
    if (memory->position > memory->size)
        return SZ_ERROR_READ;
    const size_t available = memory->size - (size_t)memory->position;
    const size_t read = *size < available ? *size : available;
    if (read)
        memcpy(buffer, memory->data + memory->position, read);
    memory->position += read;
    *size = read;
    return SZ_OK;
}

static SRes memorySeek(ISeekInStreamPtr stream, Int64* position, ESzSeek origin)
{
    MEMORY_STREAM* memory = const_cast<MEMORY_STREAM*>(reinterpret_cast<const MEMORY_STREAM*>(stream));
    Int64 base = 0;
    if (origin == SZ_SEEK_CUR)
        base = (Int64)memory->position;
    else if (origin == SZ_SEEK_END)
        base = (Int64)memory->size;
    const Int64 next = base + *position;
    if (next < 0 || (UInt64)next > memory->size)
        return SZ_ERROR_PARAM;
    memory->position = (UInt64)next;
    *position = next;
    return SZ_OK;
}

static const ISzAlloc allocMain = { SzAlloc, SzFree };
static const ISzAlloc allocTemp = { SzAllocTemp, SzFreeTemp };

struct MEMORY_SEQ_IN {
    ISeqInStream vt;
    const Byte* data;
    size_t size;
    size_t position;
};

static SRes memorySeqRead(ISeqInStreamPtr stream, void* buffer, size_t* size)
{
    MEMORY_SEQ_IN* memory = const_cast<MEMORY_SEQ_IN*>(reinterpret_cast<const MEMORY_SEQ_IN*>(stream));
    if (memory->position > memory->size)
        return SZ_ERROR_READ;
    const size_t available = memory->size - memory->position;
    const size_t read = *size < available ? *size : available;
    if (read)
        memcpy(buffer, memory->data + memory->position, read);
    memory->position += read;
    *size = read;
    return SZ_OK;
}

struct MEMORY_SEQ_OUT {
    ISeqOutStream vt;
    UByteArray* data;
    UINT64 limit;
    bool overflow;
};

static size_t memorySeqWrite(ISeqOutStreamPtr stream, const void* buffer, size_t size)
{
    MEMORY_SEQ_OUT* memory = const_cast<MEMORY_SEQ_OUT*>(reinterpret_cast<const MEMORY_SEQ_OUT*>(stream));
    UByteArray & out = *memory->data;
    if ((UINT64)out.size() > memory->limit || (UINT64)size > memory->limit - (UINT64)out.size()) {
        memory->overflow = true;
        return 0;
    }
    out += UByteArray(reinterpret_cast<const char*>(buffer), (int)size);
    return size;
}

static UINT64 outputLimit(const UINT64 compressedSize)
{
    // UByteArray and QString lengths are 32-bit signed, just like the decompressors' output cap
    const UINT64 maxArraySize = 0x7FFFFFFFULL;
    const UINT64 limit = maxDecompressedSize(compressedSize);
    return limit < maxArraySize ? limit : maxArraySize;
}

USTATUS sevenZipXzDecompress(const UByteArray & compressed, UByteArray & decompressed)
{
    decompressed.clear();
    CrcGenerateTable();
    Crc64GenerateTable();

    MEMORY_SEQ_IN input;
    input.vt.Read = memorySeqRead;
    input.data = reinterpret_cast<const Byte*>(compressed.constData());
    input.size = (size_t)compressed.size();
    input.position = 0;

    MEMORY_SEQ_OUT output;
    output.vt.Write = memorySeqWrite;
    output.data = &decompressed;
    output.limit = outputLimit((UINT64)compressed.size());
    output.overflow = false;

    CXzDecMtHandle decoder = XzDecMt_Create(&allocMain, &allocTemp);
    if (!decoder)
        return U_OUT_OF_MEMORY;
    CXzDecMtProps props;
    XzDecMtProps_Init(&props);
    CXzStatInfo stat;
    memset(&stat, 0, sizeof(stat));
    int multiThreaded = 0;
    const SRes result =
        XzDecMt_Decode(decoder, &props, NULL, 1, &output.vt, &input.vt, &stat, &multiThreaded, NULL);
    XzDecMt_Destroy(decoder);
    if (output.overflow) {
        decompressed.clear();
        return U_XZ_DECOMPRESSION_FAILED;
    }
    if (result == SZ_OK)
        return U_SUCCESS;
    decompressed.clear();
    if (result == SZ_ERROR_MEM)
        return U_OUT_OF_MEMORY;
    if (result == SZ_ERROR_UNSUPPORTED)
        return U_NOT_IMPLEMENTED;
    return U_INVALID_IMAGE;
}

USTATUS sevenZipExtract(const UByteArray & archive, std::vector<SevenZipFile> & files)
{
    files.clear();
    CrcGenerateTable();
    if (archive.size() < k7zStartHeaderSize)
        return U_INVALID_IMAGE;

    MEMORY_STREAM memory;
    memory.vt.Read = memoryRead;
    memory.vt.Seek = memorySeek;
    memory.data = reinterpret_cast<const Byte*>(archive.constData());
    memory.size = (size_t)archive.size();
    memory.position = 0;

    CLookToRead2 look;
    LookToRead2_INIT(&look);
    look.realStream = &memory.vt;
    std::vector<Byte> lookBuffer(1 << 16);
    look.buf = lookBuffer.data();
    look.bufSize = lookBuffer.size();
    LookToRead2_CreateVTable(&look, False);

    CSzArEx database;
    SzArEx_Init(&database);
    SRes result = SzArEx_Open(&database, &look.vt, &allocMain, &allocTemp);
    if (result != SZ_OK) {
        SzArEx_Free(&database, &allocMain);
        if (result == SZ_ERROR_MEM)
            return U_OUT_OF_MEMORY;
        if (result == SZ_ERROR_UNSUPPORTED)
            return U_NOT_IMPLEMENTED;
        return U_INVALID_IMAGE;
    }

    const UInt64 outputCap = outputLimit((UINT64)archive.size());
    bool withinLimit = database.NumFiles <= SEVENZIP_MAX_FILES && database.db.NumFolders <= SEVENZIP_MAX_FOLDERS;
    UInt64 unpackedTotal = 0;
    for (UInt32 folder = 0; withinLimit && folder < database.db.NumFolders; folder++) {
        const UInt64 folderSize = SzAr_GetFolderUnpackSize(&database.db, folder);
        if (folderSize > outputCap - unpackedTotal)
            withinLimit = false;
        else
            unpackedTotal += folderSize;
    }
    if (!withinLimit) {
        SzArEx_Free(&database, &allocMain);
        return U_INVALID_IMAGE;
    }

    const UInt32 noBlockIndex = 0xFFFFFFFF;
    UInt32 blockIndex = noBlockIndex;
    Byte* outBuffer = NULL;
    size_t outBufferSize = 0;
    USTATUS status = U_SUCCESS;
    for (UInt32 i = 0; i < database.NumFiles; i++) {
        if (SzArEx_IsDir(&database, i))
            continue;
        size_t offset = 0;
        size_t outSize = 0;
        result = SzArEx_Extract(&database, &look.vt, i, &blockIndex, &outBuffer, &outBufferSize, &offset, &outSize,
                                &allocMain, &allocTemp);
        if (result != SZ_OK) {
            if (result == SZ_ERROR_MEM)
                status = U_OUT_OF_MEMORY;
            else if (result == SZ_ERROR_UNSUPPORTED)
                status = U_NOT_IMPLEMENTED;
            else
                status = U_INVALID_IMAGE;
            break;
        }

        const size_t nameLength = SzArEx_GetFileNameUtf16(&database, i, NULL);
        std::vector<UInt16> name(nameLength);
        SzArEx_GetFileNameUtf16(&database, i, name.data());

        SevenZipFile file;
        size_t nameBytes = 0;
        if (nameLength > 0)
            nameBytes = (nameLength - 1) * sizeof(UInt16);
        file.name = uFromUcs2(reinterpret_cast<const char*>(name.data()), nameBytes);
        file.data = UByteArray(reinterpret_cast<const char*>(outBuffer + offset), (int)outSize);
        files.push_back(file);
    }

    if (outBuffer)
        ISzAlloc_Free(&allocMain, outBuffer);
    SzArEx_Free(&database, &allocMain);
    return status;
}
