/* repairguide.cpp

  Copyright (c) 2026, Nikolaj Schlej. All rights reserved.
  This program and the accompanying materials
  are licensed and made available under the terms and conditions of the BSD License
  which accompanies this distribution.  The full text of the license may be found at
  http://opensource.org/licenses/bsd-license.php

  THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
  WITHWARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

  */

#include "repairguide.h"

#include <QHBoxLayout>
#include <QListWidget>
#include <QPushButton>
#include <QSplitter>
#include <QTextBrowser>
#include <QUrl>
#include <QVBoxLayout>
#include <QDesktopServices>

#include <cstring>

#include "../common/bytereader.h"
#include "../common/records.h"
#include "../common/types.h"

namespace {

const int REPAIR_GUIDE_LIST_WIDTH = 220;
const int REPAIR_GUIDE_WIDTH = 900;
const int REPAIR_GUIDE_HEIGHT = 560;

const RepairGuideTopic topics[] = {
    {
        "extracting-updates",
        "Extracting manufacturer updates",
        "The guide collects the update files that OEMs ship and the tools that unpack them. This build parses "
        "Insyde iFlash and iFdPacker SFX, AMI BIOS Guard PFAT, AMI UCP, Phoenix TDK, Dell PFS, Dell ThinOS PKG, "
        "and UEFI, Aptio and Toshiba capsules.\n"
        "Extract the firmware item, then stitch it into the dump when the update does not hold a complete image.",
        "https://github.com/ISpillMyDrink/UEFI-Repair-Guide/wiki/Extracting-Manufacturer-Updates",
        NULL,
        NULL,
    },
    {
        "partial-images",
        "Stitching partial images",
        "The guide compares an update with the dump, replaces the BIOS region or the NVRAM volume, and saves the "
        "result. This build replaces and removes regions, volumes, files and sections, rebuilds the image, "
        "recalculates checksums and refuses a volume change that would move a Volume Top File.\n"
        "Keep the NVRAM volume from the dump to retain serial data and settings.",
        "https://github.com/ISpillMyDrink/UEFI-Repair-Guide/wiki/Partial-Images",
        NULL,
        NULL,
    },
    {
        "bootguard",
        "Boot Guard and the FIT",
        "The guide explains that the ME anchors Boot Guard and that the FIT names the microcode, startup ACM, "
        "Key Manifest and Boot Policy. This build parses those entries, checks the IBB and Post-IBB hashes, and "
        "shows covered items with a coverage icon whose mark tells how much is covered and whether it is valid; "
        "items without an icon are not covered by a mechanism it knows.\n"
        "Changing a covered item changes bytes that the ACM or the vendor chain measures, so the signature or "
        "hash check will no longer match.",
        "https://github.com/ISpillMyDrink/UEFI-Repair-Guide/wiki/"
        "Intel-Converged-Security-and-Manageability-Engine#bootguard",
        "FIT and flash layout",
        "https://github.com/ISpillMyDrink/UEFI-Repair-Guide/wiki/Flash-Layout#firmware-interface-table-fit",
    },
    {
        "flash-layout",
        "Flash layout and regions",
        "The guide describes the Intel descriptor and its ME, GbE, PDR, EC and BIOS regions, the IFWI layout, and "
        "the AMD PSP layout. This build reads the Intel descriptor and the region types and shows them in the "
        "tree.\n"
        "A descriptor-mode dump is the full flash image; region-only updates have to be stitched into it.",
        "https://github.com/ISpillMyDrink/UEFI-Repair-Guide/wiki/Flash-Layout",
        NULL,
        NULL,
    },
    {
        "me",
        "ME region and cleaning",
        "The guide separates ME code partitions, which change only with an update, from data partitions, which "
        "the ME writes at run time. Its cleaning process takes a stock ME image of the same version, carries over "
        "the OEM configuration, and replaces the region.\n"
        "The wiki's ME Cleaning page is a placeholder that links to plutomaniac's Win-Raid guide. This build "
        "parses the ME region and its partitions and can replace a region; it does not clean ME firmware itself.",
        "https://github.com/ISpillMyDrink/UEFI-Repair-Guide/wiki/Management-Engine-Firmware",
        "plutomaniac's ME cleaning guide (Win-Raid)",
        "https://winraid.level1techs.com/t/guide-clean-dumped-intel-me-txe-regions-with-data-initialization/31277",
    },
    {
        "psp",
        "AMD Platform Security Processor",
        "The guide describes the PSP as AMD's on-die root of trust and places its firmware in the SPI flash. "
        "This build parses the AMD PSP directory levels, entries and files, including the L1 and L2 directory "
        "regions, and shows them in the tree.",
        "https://github.com/ISpillMyDrink/UEFI-Repair-Guide/wiki/Platform-Security-Processor",
        NULL,
        NULL,
    },
    {
        "nvram",
        "NVRAM transfer",
        "The guide notes that NVRAM holds settings and, on some implementations, supervisor-password data "
        "(AMITSESetup, HP_BIOSAdminScancode). This build parses NVAR, VSS, EVSA and related stores and shows the "
        "variables; it does not decode passwords.\n"
        "Transplant the NVRAM volume from the dump when stitching a BIOS region.",
        "https://github.com/ISpillMyDrink/UEFI-Repair-Guide/wiki/Non-Volatile-RAM",
        NULL,
        NULL,
    },
    {
        "serial",
        "Serial numbers and Windows keys",
        "The guide places serial information and Windows activation keys in padding or NVRAM, and on some ASUS "
        "boards in the SMBiosFlashData GUID FD44820B-F1AB-41C0-AE4E-0C55556EB9BD. This build lists that GUID and "
        "lets you extract or replace the section as is.",
        "https://github.com/ISpillMyDrink/UEFI-Repair-Guide/wiki/Serial-Information",
        NULL,
        NULL,
    },
    {
        "corruption",
        "Spotting corrupt sections",
        "The guide uses invalid checksums and unexpected non-empty padding as indicators of corruption, and "
        "warns that they are not proof without a known-good image. This build reports invalid checksums and shows "
        "non-empty padding; compare against an update image before replacing anything.",
        "https://github.com/ISpillMyDrink/UEFI-Repair-Guide/wiki/Identifying-Corrupt-Sections",
        NULL,
        NULL,
    },
    {
        "further-reading",
        "Further reading",
        "The guide's Further-Reading page collects the ME cleaning, Boot Guard, PSP and reverse-engineering "
        "references, including plutomaniac's ME cleaning guide, Trammell Hudson's Boot Guard write-up and the "
        "AMD PSP talk.",
        "https://github.com/ISpillMyDrink/UEFI-Repair-Guide/wiki/Further-Reading",
        NULL,
        NULL,
    },
    {
        "ec",
        "Embedded Controller firmware",
        "The guide lists symptoms of corrupt EC firmware and explains that it may live in its own flash or share "
        "the SPI ROM. This build shows an EC region when the descriptor has one; EC images inside supported "
        "containers appear as files, so they can be extracted or replaced.",
        "https://github.com/ISpillMyDrink/UEFI-Repair-Guide/wiki/Embedded-Controller-Firmware",
        NULL,
        NULL,
    },
};

const size_t topicCount = sizeof(topics) / sizeof(topics[0]);

} // namespace

const std::vector<RepairGuideTopic> & repairGuideTopics()
{
    static const std::vector<RepairGuideTopic> list(topics, topics + topicCount);
    return list;
}

const RepairGuideTopic* repairGuideTopicById(const char* id)
{
    if (!id)
        return NULL;
    for (size_t i = 0; i < topicCount; i++) {
        if (!strcmp(topics[i].id, id))
            return &topics[i];
    }
    return NULL;
}

// Whether an integrity record is one of the Boot Guard measurements
static bool isBootGuardMechanism(const UINT8 mechanism)
{
    switch (mechanism) {
        case IntegrityMechanisms::BootGuardIbb:
        case IntegrityMechanisms::BootGuardPostIbb:
        case IntegrityMechanisms::BootGuardObb:
        case IntegrityMechanisms::BootGuardBsis:    return true;
        default:                                    return false;
    }
}

// Whether any Boot Guard range in the tree covers one of the item's places in the image
static bool hasBootGuardCover(const TreeModel & model, const UModelIndex & item,
                              const std::vector<std::pair<UINT32, UINT32>> & places)
{
    const std::vector<ItemRecord> records = model.records(item, RecordKinds::Integrity);
    for (size_t i = 0; i < records.size(); i++) {
        INTEGRITY_RECORD integrity = { };
        if (!ByteReader(records[i].data).read(0, integrity)
            || !isBootGuardMechanism(integrity.mechanism)
            || integrity.size == 0)
            continue;
        const UINT64 end = (UINT64)integrity.offset + integrity.size;
        for (size_t p = 0; p < places.size(); p++) {
            const UINT64 placeEnd = (UINT64)places[p].first + places[p].second;
            if (integrity.offset < placeEnd && places[p].first < end)
                return true;
        }
    }
    for (int i = 0; i < model.rowCount(item); i++) {
        if (hasBootGuardCover(model, model.index(i, 0, item), places))
            return true;
    }
    return false;
}

static bool itemCoveredByBootGuard(const TreeModel & model, const UModelIndex & index)
{
    if (model.coverage(index) == ItemCoverage::None)
        return false;
    UModelIndex placed = index;
    while (placed.isValid() && !model.inImage(placed))
        placed = placed.parent();
    if (!placed.isValid())
        return false;
    const std::vector<std::pair<UINT32, UINT32>> places = model.imageRanges(placed);
    return !places.empty() && hasBootGuardCover(model, model.index(0, 0), places);
}

// Chooses the guide page that matches the selected item. Boot Guard covered items win, then the region and store
// types; everything else starts from the update extraction page
const RepairGuideTopic* repairGuideTopicForItem(const TreeModel & model, const UModelIndex & index)
{
    if (!index.isValid())
        return repairGuideTopicById("extracting-updates");
    if (itemCoveredByBootGuard(model, index))
        return repairGuideTopicById("bootguard");

    const UINT8 type = model.type(index);
    const UINT8 subtype = model.subtype(index);
    switch (type) {
        case Types::Region:
            if (subtype == Subtypes::MeRegion)
                return repairGuideTopicById("me");
            if (subtype == Subtypes::PspL1DirectoryRegion || subtype == Subtypes::PspL2DirectoryRegion)
                return repairGuideTopicById("psp");
            return repairGuideTopicById("flash-layout");
        case Types::DirectoryRegion:
        case Types::PspFile:         return repairGuideTopicById("psp");
        case Types::Volume:
            if (subtype == Subtypes::NvramVolume)
                return repairGuideTopicById("nvram");
            return repairGuideTopicById("partial-images");
        case Types::NvarEntry:
        case Types::VssEntry:
        case Types::EvsaEntry: return repairGuideTopicById("nvram");
        case Types::Padding:   return repairGuideTopicById("serial");
        default:               break;
    }

    const UString name = model.name(index) + UString(" ") + model.text(index);
    if (name.contains("Boot Guard")
        || name.contains("Key Manifest")
        || name.contains("Boot Policy")
        || name.contains("BootGuard"))
        return repairGuideTopicById("bootguard");
    if (type == Types::Capsule || type == Types::File || type == Types::Section)
        return repairGuideTopicById("extracting-updates");
    return repairGuideTopicById("corruption");
}

RepairGuideDialog::RepairGuideDialog(QWidget* parent)
    : QDialog(parent, Qt::WindowTitleHint | Qt::WindowSystemMenuHint | Qt::WindowCloseButtonHint),
      topicList(NULL),
      text(NULL),
      openButton(NULL)
{
    setWindowTitle(tr("UEFI Repair Guide"));

    topicList = new QListWidget(this);
    topicList->setSelectionMode(QAbstractItemView::SingleSelection);
    topicList->setMinimumWidth(REPAIR_GUIDE_LIST_WIDTH);

    text = new QTextBrowser(this);
    text->setOpenExternalLinks(true);

    openButton = new QPushButton(tr("Open the full guide page"), this);
    connect(openButton, SIGNAL(clicked()), this, SLOT(openSelectedTopic()));
    connect(topicList, SIGNAL(currentRowChanged(int)), this, SLOT(showSelectedTopic(int)));

    QSplitter* splitter = new QSplitter(Qt::Horizontal, this);
    splitter->addWidget(topicList);
    splitter->addWidget(text);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);

    QVBoxLayout* rightLayout = new QVBoxLayout;
    rightLayout->addWidget(splitter);
    rightLayout->addWidget(openButton);
    setLayout(rightLayout);

    const std::vector<RepairGuideTopic> & list = repairGuideTopics();
    for (size_t i = 0; i < list.size(); i++)
        topicList->addItem(QString::fromUtf8(list[i].title));

    resize(REPAIR_GUIDE_WIDTH, REPAIR_GUIDE_HEIGHT);
    showTopic("extracting-updates");
}

void RepairGuideDialog::showTopic(const char* id)
{
    const RepairGuideTopic* topic = repairGuideTopicById(id);
    if (!topic)
        topic = repairGuideTopicById("extracting-updates");
    if (!topic)
        return;

    const std::vector<RepairGuideTopic> & list = repairGuideTopics();
    for (size_t i = 0; i < list.size(); i++) {
        if (&list[i] == topic || !strcmp(list[i].id, topic->id)) {
            topicList->setCurrentRow((int)i);
            break;
        }
    }
    showSelectedTopic(topicList->currentRow());
}

void RepairGuideDialog::showSelectedTopic(int row)
{
    const std::vector<RepairGuideTopic> & list = repairGuideTopics();
    if (row < 0 || (size_t)row >= list.size())
        return;
    const RepairGuideTopic & topic = list[(size_t)row];

    QString html = QString::fromUtf8("<h2>") + QString::fromUtf8(topic.title) + QString::fromUtf8("</h2>");
    html += QString::fromUtf8("<p>")
        + QString::fromUtf8(topic.summary).replace(QString::fromUtf8("\n"), QString::fromUtf8("<br>"))
        + QString::fromUtf8("</p>");
    html += QString::fromUtf8("<p><a href=\"")
        + QString::fromUtf8(topic.url)
        + QString::fromUtf8("\">")
        + QString::fromUtf8(topic.url)
        + QString::fromUtf8("</a></p>");
    if (topic.extraUrl && topic.extraTitle) {
        html += QString::fromUtf8("<p><a href=\"")
            + QString::fromUtf8(topic.extraUrl)
            + QString::fromUtf8("\">")
            + QString::fromUtf8(topic.extraTitle)
            + QString::fromUtf8("</a></p>");
    }
    text->setHtml(html);
}

void RepairGuideDialog::openSelectedTopic()
{
    const int row = topicList->currentRow();
    const std::vector<RepairGuideTopic> & list = repairGuideTopics();
    if (row < 0 || (size_t)row >= list.size())
        return;
    QDesktopServices::openUrl(QUrl(QString::fromUtf8(list[(size_t)row].url)));
}
