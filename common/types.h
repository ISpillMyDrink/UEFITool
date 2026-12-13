/* types.h

Copyright (c) 2016, Nikolaj Schlej. All rights reserved.
This program and the accompanying materials
are licensed and made available under the terms and conditions of the BSD License
which accompanies this distribution.  The full text of the license may be found at
http://opensource.org/licenses/bsd-license.php

THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

*/

#ifndef TYPES_H
#define TYPES_H

#include "basetypes.h"

// Actions
namespace Actions {
enum ActionTypes {
    NoAction = 50,
    Erase,
    Create,
    Insert,
    Replace,
    Remove,
    Rebuild,
    Rebase,
};
}

// Types
namespace Types {
enum ItemTypes {
    Root = 60,
    Capsule,
    Image,
    Region,
    Padding,
    Volume,
    File,
    Section,
    FreeSpace,
    VssStore,
    Vss2Store,
    FtwStore,
    FdcStore,
    SysFStore,
    EvsaStore,
    PhoenixFlashMapStore,
    InsydeFlashDeviceMapStore,
    DellDvarStore,
    CmdbStore,
    NvarGuidStore,
    NvarEntry,
    VssEntry,
    SysFEntry,
    EvsaEntry,
    PhoenixFlashMapEntry,
    InsydeFlashDeviceMapEntry,
    DellDvarEntry,
    IntelMicrocode,
    SlicData,
    IfwiHeader,
    IfwiPartition,
    FptStore,
    FptEntry,
    FptPartition,
    BpdtStore,
    BpdtEntry,
    BpdtPartition,
    CpdStore,
    CpdEntry,
    CpdPartition,
    CpdExtension,
    CpdExtensionEntry,
    StartupApDataEntry,
    DirectoryTable,
    DirectoryTableEntry,
    AmdMicrocode,
    DirectoryRegion,
    PspFile,
    AcpiTable,
    // The 4 KB parts of the 16 KB descriptor region of Meteor Lake and later
    FlashDescriptor,
    // A PE or TE image outside an image section, found by a brute-force search
    ExecutableImage,
    // A block of an AMI BIOS Guard PFAT update, and the parts of it
    PfatBlock,
    // A module of an AMI UCP update file
    UcpModule,
    // The Phoenix TDK packer index and the files it names
    PhoenixTdkIndex,
    PhoenixTdkEntry,
    // A Dell PFS zlib section, its PFS volume, and the entries of that volume
    DellPfsSection,
    DellPfsVolume,
    DellPfsEntry,
    // An Insyde iFdPacker 7-Zip SFX archive and the files it holds
    InsydeSfx,
    InsydeSfxFile,
    // A Dell ThinOS PKG section and the TAR or CAB files it holds
    DellPkgSection,
    DellPkgFile,
};
}

namespace Subtypes {
enum ImageSubtypes {
    IntelImage = 90,
    UefiImage,
    AmdImage,
    // A flashable image assembled from a container, with no bytes of its own in the image
    VirtualImage,
};

enum CapsuleSubtypes {
    AptioSignedCapsule = 100,
    AptioUnsignedCapsule,
    UefiCapsule,
    ToshibaCapsule,
    InsydeIflashCapsule,
    AmiPfatCapsule,
    AmiUcpCapsule,
    VendorUpdateCapsule,
};

// An AMI UCP module, by what its tag says it holds
enum UcpModuleSubtypes {
    UcpGenericModule = 20,
    UcpInfoModule,
    UcpNameListModule,
    UcpBiosModule,
    UcpMeModule,
    UcpEcModule,
    UcpInsydeModule,
    UcpNestedUcpModule,
};

// A Phoenix TDK packer index and the kind of file its entries hold
enum PhoenixTdkEntrySubtypes {
    TdkFirmwareEntry = 20,
    TdkUtilityEntry,
    TdkDataEntry,
    TdkIndexEntry,
};

// A Dell PFS entry and its parts
enum DellPfsEntrySubtypes {
    PfsEntryBase = 20,
    PfsEntryData,
    PfsEntryDataSignature,
    PfsEntryMetadata,
    PfsEntryMetadataSignature,
};

// A file of a Dell PKG TAR or CAB and the TAR header in front of it
enum DellPkgFileSubtypes {
    PkgTarHeader = 20,
    PkgTarFile,
    PkgCabFile,
};

// An AMI BIOS Guard PFAT block and its parts, which are of the same type so the tree stays simple
enum PfatBlockSubtypes {
    PfatUpdateBlock = 20,
    PfatScript,
    PfatData,
    PfatSignature,
};

enum VolumeSubtypes {
    UnknownVolume = 110,
    Ffs2Volume,
    Ffs3Volume,
    NvramVolume,
    AppleMicrocodeVolume,
};

enum RegionSubtypes {
    // Intel
    DescriptorRegion = 0,
    BiosRegion,
    MeRegion,
    GbeRegion,
    PdrRegion,
    DevExp1Region,
    Bios2Region,
    MicrocodeRegion,
    EcRegion,
    DevExp2Region,
    IeRegion,
    Tgbe1Region,
    Tgbe2Region,
    Reserved1Region,
    Reserved2Region,
    PttRegion,
    // Region 10 when it holds the OSSE, also known as IPSE, instead of the Innovation Engine, so it has no
    // region number of its own
    OsseRegion,
    // Regions 9 and 10 in the 16 KB descriptor layout of Meteor Lake and later are padding and ESE recovery
    // boot instead of DevExp2 and IE
    PaddingRegion,
    EseRegion,
};

// AMD directory regions, after room for more Intel descriptor regions
enum DirectoryRegionSubtypes {
    PspL1DirectoryRegion = 80,
    PspL2DirectoryRegion,
    BiosL1DirectoryRegion,
    BiosL2DirectoryRegion,
};

enum DirectoryTableSubtypes {
    FirmwareEntryTable = 85,
};

enum PaddingSubtypes {
    ZeroPadding = 120,
    OnePadding,
    DataPadding,
};

enum NvarEntrySubtypes {
    InvalidNvarEntry = 130,
    InvalidLinkNvarEntry,
    LinkNvarEntry,
    DataNvarEntry,
    FullNvarEntry,
};

enum VssEntrySubtypes {
    InvalidVssEntry = 140,
    StandardVssEntry,
    AppleVssEntry,
    AuthVssEntry,
    IntelVssEntry,
};

enum SysFEntrySubtypes {
    InvalidSysFEntry = 150,
    NormalSysFEntry,
};

enum DirectorySubtypes {
    PSPDirectory = 155,
    ComboDirectory,
    BIOSDirectory,
    ISHDirectory,
    AnyDirectory,
};

enum EvsaEntrySubtypes {
    InvalidEvsaEntry = 160,
    UnknownEvsaEntry,
    GuidEvsaEntry,
    NameEvsaEntry,
    DataEvsaEntry,
};

enum FlashMapEntrySubtypes {
    VolumeFlashMapEntry = 170,
    DataFlashMapEntry,
    UnknownFlashMapEntry,
};

enum DvarEntrySubtypes { InvalidDvarEntry = 180, NamespaceGuidDvarEntry, NameIdDvarEntry, UnknownDvarEntry };

enum MicrocodeSubtypes {
    IntelMicrocode = 190,
    AmdMicrocode,
};

enum SlicDataSubtypes {
    PubkeySlicData = 200,
    MarkerSlicData,
};

enum AcpiTableSubtypes {
    AmlAcpiTable = 70,
    DataAcpiTable,
    FacsAcpiTable,
};

// Intel ME-specific
enum IfwiPartitionSubtypes {
    DataIfwiPartition = 210,
    BootIfwiPartition,
};

enum FptEntrySubtypes {
    ValidFptEntry = 220,
    InvalidFptEntry,
};

enum FptPartitionSubtypes {
    CodeFptPartition = 230,
    DataFptPartition,
    GlutFptPartition,
};

enum CpdPartitionSubtypes {
    ManifestCpdPartition = 240,
    MetadataCpdPartition,
    KeyCpdPartition,
    CodeCpdPartition,
};

enum StartupApDataEntrySubtypes {
    x86128kStartupApDataEntry = 250,
};

enum FlashDescriptorSubtypes {
    MainFlashDescriptor = 30,
    BackupFlashDescriptor,
    SpareFlashDescriptor,
};

enum ExecutableImageSubtypes {
    Pe32ExecutableImage = 40,
    TeExecutableImage,
};
}

// *ToUString conversion routines
extern UString actionTypeToUString(const UINT8 action);
extern UString itemTypeToUString(const UINT8 type);
extern UString itemSubtypeToUString(const UINT8 type, const UINT8 subtype);
extern UString compressionTypeToUString(const UINT8 algorithm);
extern UString regionTypeToUString(const UINT8 type);
extern UString fitEntryTypeToUString(const UINT8 type);
extern UString hashTypeToUString(const UINT16 digest_agorithm_id);
extern UString tcgAlgorithmToUString(const UINT16 algorithm_id);
extern UString insydeFlashDeviceMapEntryTypeGuidToUString(const EFI_GUID guid);

#endif // TYPES_H
