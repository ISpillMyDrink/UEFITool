/* uefitool.cpp

 Copyright (c) 2022, Nikolaj Schlej. All rights reserved.
 This program and the accompanying materials
 are licensed and made available under the terms and conditions of the BSD License
 which accompanies this distribution.  The full text of the license may be found at
 http://opensource.org/licenses/bsd-license.php

 THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
 WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

 */

#include "../version.h"
#include "uefitool.h"
#include "ui_uefitool.h"
#include "repairguide.h"
#include "variableeditordialog.h"

#include "../common/zlib/zlib.h"
#include "../common/digest/sha1.h"
#include "../common/digest/sha2.h"
#include "../common/digest/sm3.h"
#include "../common/parserinvariants.h"

#if QT_VERSION_MAJOR >= 6
#include <QStyleHints>
#endif
#include <QProxyStyle>
#include <QHeaderView>
#include <QStyledItemDelegate>
#include <QCheckBox>
#include <QCloseEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QPushButton>
#include <QHash>
#include <QItemSelection>
#include <QSignalBlocker>
#include <QLabel>
#include <QSortFilterProxyModel>
#include <QVBoxLayout>

#include <map>

class DockProxyStyle : public QProxyStyle {
public:
    using QProxyStyle::QProxyStyle;
    void drawPrimitive(PrimitiveElement element, const QStyleOption* option, QPainter* painter,
                       const QWidget* widget) const override
    {
        if (widget
            && (element == QStyle::PE_IndicatorDockWidgetResizeHandle || element == QStyle::PE_FrameDockWidget)) {
            // "drawing" invisible elements
            return;
        }
        QProxyStyle::drawPrimitive(element, option, painter, widget);
    }
};

// Shows the items a brute-force search found, and the items inside them, in italics, so they stand apart in the
// tree from the items of the normal parse
class BruteForceFindsDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QSet<const void*> finds;

protected:
    void initStyleOption(QStyleOptionViewItem* option, const QModelIndex & index) const override
    {
        QStyledItemDelegate::initStyleOption(option, index);
        for (QModelIndex current = index.sibling(index.row(), 0); current.isValid(); current = current.parent()) {
            if (finds.contains(current.internalPointer())) {
                option->font.setItalic(true);
                return;
            }
        }
    }
};

// The Virtual tree can hide items that a rebuild did not change. An item is kept when it or a descendant is
// derived or changed, so the paths to changes stay visible
class VirtualFilterProxyModel : public QSortFilterProxyModel {
public:
    explicit VirtualFilterProxyModel(QObject* parent = 0) : QSortFilterProxyModel(parent), onlyChanges(false) { }

    void setOnlyChanges(const bool enabled)
    {
        onlyChanges = enabled;
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
        beginFilterChange();
        endFilterChange(QSortFilterProxyModel::Direction::Rows);
#else
        invalidateFilter();
#endif
    }

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex & sourceParent) const override
    {
        if (!onlyChanges)
            return true;
        const QModelIndex index = sourceModel()->index(sourceRow, 0, sourceParent);
        const TreeModel* tree = static_cast<const TreeModel*>(sourceModel());
        if (tree && tree->viewState(index) != ViewStatePhysical)
            return true;
        for (int i = 0; i < sourceModel()->rowCount(index); i++) {
            if (filterAcceptsRow(i, index))
                return true;
        }
        return false;
    }

private:
    bool onlyChanges;
};

// The items of the edited tree that the builder will keep, and those of a fresh parse of the built bytes: a
// removed item takes its whole subtree with it
static int countKeptItems(const TreeModel* tree, const QModelIndex & index)
{
    if (!index.isValid() || tree->action(index) == Actions::Remove)
        return 0;
    int count = 1;
    for (int i = 0; i < tree->rowCount(index); i++)
        count += countKeptItems(tree, tree->index(i, 0, index));
    return count;
}

static bool hasItemType(const TreeModel & tree, const UModelIndex & index, const UINT8 type)
{
    if (index.isValid() && tree.type(index) == type)
        return true;
    for (int i = 0; i < tree.rowCount(index); i++) {
        if (hasItemType(tree, tree.index(i, 0, index), type))
            return true;
    }
    return false;
}

static void countImageItems(const TreeModel* tree, const QModelIndex & index, int & regions, int & volumes,
                            int & files, int & edits)
{
    if (!index.isValid())
        return;
    switch (tree->type(index)) {
        case Types::Region: regions++; break;
        case Types::Volume: volumes++; break;
        case Types::File:   files++; break;
        default:            break;
    }
    const UINT8 action = tree->action(index);
    if (action == Actions::Replace || action == Actions::Remove || action == Actions::Erase)
        edits++;
    for (int i = 0; i < tree->rowCount(index); i++)
        countImageItems(tree, tree->index(i, 0, index), regions, volumes, files, edits);
}

static int countAllItems(const TreeModel* tree, const QModelIndex & index)
{
    if (!index.isValid())
        return 0;
    int count = 1;
    for (int i = 0; i < tree->rowCount(index); i++)
        count += countAllItems(tree, tree->index(i, 0, index));
    return count;
}

// The names of the changed items whose bytes or ancestors lie in a range Boot Guard or the vendor hashes
static void collectProtectedEdits(const TreeModel* tree, const QModelIndex & index, QStringList & names)
{
    if (!index.isValid())
        return;
    const UINT8 action = tree->action(index);
    if (action == Actions::Replace || action == Actions::Remove || action == Actions::Erase) {
        for (QModelIndex current = index; current.isValid(); current = current.parent()) {
            if (tree->marking(current) != BootGuardMarking::None) {
                if (names.size() < 20) {
                    QString name = tree->name(index);
                    if (!tree->text(index).isEmpty())
                        name += QStringLiteral(" ") + tree->text(index);
                    names << name;
                }
                break;
            }
        }
    }
    for (int i = 0; i < tree->rowCount(index); i++)
        collectProtectedEdits(tree, tree->index(i, 0, index), names);
}

// Table rows sort by the text of the column clicked, except a row marked to stay first, such as the FIT's own
// header entry. Qt sorts the other way by swapping the items it compares, so the order decides the answer
class SortedTableItem : public QTableWidgetItem {
public:
    using QTableWidgetItem::QTableWidgetItem;
    static const int StaysFirstRole = Qt::UserRole + 1;

    bool operator<(const QTableWidgetItem & other) const override
    {
        const bool first = data(StaysFirstRole).toBool();
        if (first != other.data(StaysFirstRole).toBool()) {
            const QTableWidget* table = tableWidget();
            return first == (!table || table->horizontalHeader()->sortIndicatorOrder() == Qt::AscendingOrder);
        }
        return QTableWidgetItem::operator<(other);
    }
};

// Columns take the width of their contents, but the last one fills the rest of the table. The header stretches it
// again only when the table is resized, which a table filled while shown isn't, so the stretch is set anew
static void fitTableColumns(QTableWidget* table)
{
    table->resizeColumnsToContents();
    table->resizeRowsToContents();
    table->horizontalHeader()->setStretchLastSection(false);
    table->horizontalHeader()->setStretchLastSection(true);
}

// A click on a column's header sorts the rows by it, and a second click the other way. The view's own sorting
// isn't used, as it sorts the rows when it is turned on, so a table filled anew keeps the order of its source
static void sortOnHeaderClick(QTableWidget* table)
{
    QHeaderView* header = table->horizontalHeader();
    header->setSectionsClickable(true);
    header->setSortIndicatorShown(true);
    header->setSortIndicator(-1, Qt::AscendingOrder);
    QObject::connect(header, &QHeaderView::sortIndicatorChanged, table, [table](int column, Qt::SortOrder order) {
        if (column >= 0)
            table->sortItems(column, order);
    });
}

struct FlashableImage {
    UByteArray data;
    UModelIndex index;
    bool derived;
    UString details;
};

// A flashable image is a parsed Image item. A Virtual image has its bytes in uncompressed data; the images
// parsed inside it are its contents, not separate flashable images
static void collectFlashableImages(const TreeModel & model, const UModelIndex & index,
                                   std::vector<FlashableImage> & images)
{
    if (index.isValid() && model.type(index) == Types::Image) {
        FlashableImage image;
        image.index = index;
        image.derived = model.subtype(index) == Subtypes::VirtualImage;
        image.data = image.derived ? model.uncompressedData(index) : model.body(index);
        image.details = model.info(index);
        if (!image.data.isEmpty()) {
            images.push_back(image);
            return;
        }
    }

    // An Insyde iFlash image is a Capsule item without parsed children; its body is the flashable image
    if (index.isValid()
        && model.type(index) == Types::Capsule
        && model.subtype(index) == Subtypes::InsydeIflashCapsule
        && model.rowCount(index) == 0) {
        FlashableImage image;
        image.index = index;
        image.derived = false;
        image.data = model.body(index);
        if (!image.data.isEmpty()) {
            images.push_back(image);
            return;
        }
    }
    for (int i = 0; i < model.rowCount(index); i++)
        collectFlashableImages(model, model.index(i, 0, index), images);
}

static bool modelHasActions(const TreeModel & model, const UModelIndex & index)
{
    if (index.isValid() && model.action(index) != Actions::NoAction)
        return true;
    for (int i = 0; i < model.rowCount(index); i++) {
        if (modelHasActions(model, model.index(i, 0, index)))
            return true;
    }
    return false;
}

static UString itemPathKey(const TreeModel & model, const UModelIndex & index, const UString & parentPath)
{
    UString key = parentPath;
    key += usprintf("%u/%u/", model.type(index), model.subtype(index));
    // The text can hold an address that changes with the rebuild, so identity is the type, subtype, name and
    // the order among identical siblings
    key += model.name(index);
    return key;
}

static bool itemHasBase(const TreeModel & model, const UModelIndex & index)
{
    return !model.compressed(index) || (index.parent().isValid() && !model.compressed(index.parent()));
}

static UString itemBaseKey(const TreeModel & model, const UModelIndex & index)
{
    return usprintf("%08X/%u/%u/", model.base(index), model.type(index), model.subtype(index)) + model.name(index);
}

static void indexItemsByBase(const TreeModel & model, const UModelIndex & index,
                             std::map<UString, UByteArray> & items)
{
    if (index.isValid() && itemHasBase(model, index)) {
        UString key = itemBaseKey(model, index);
        UString unique = key;
        for (int n = 1; items.find(unique) != items.end(); n++)
            unique = key + usprintf("#%d", n);
        items[unique] = model.full(index);
    }
    for (int i = 0; i < model.rowCount(index); i++)
        indexItemsByBase(model, model.index(i, 0, index), items);
}

static void indexItems(const TreeModel & model, const UModelIndex & index, const UString & path,
                       std::map<UString, UByteArray> & items)
{
    UString key = itemPathKey(model, index, path);
    UString unique = key;
    for (int n = 1; items.find(unique) != items.end(); n++)
        unique = key + usprintf("#%d", n);
    items[unique] = model.full(index);
    for (int i = 0; i < model.rowCount(index); i++)
        indexItems(model, model.index(i, 0, index), unique, items);
}

static void setViewStateRecursive(TreeModel & model, const UModelIndex & index, const UINT8 state)
{
    model.setViewState(index, state);
    for (int i = 0; i < model.rowCount(index); i++)
        setViewStateRecursive(model, model.index(i, 0, index), state);
}

static void markVirtualState(const TreeModel & physical, const UModelIndex & physicalRoot,
                             TreeModel & virtualModel, const UModelIndex & virtualRoot, const bool derived)
{
    if (derived || !physicalRoot.isValid()) {
        setViewStateRecursive(virtualModel, virtualRoot, ViewStateDerived);
        return;
    }

    // Items with a physical base are matched by it, so rebuilt offsets do not turn every item into a change;
    // compressed descendants, which have no base, use the path
    std::map<UString, UByteArray> physicalByBase;
    indexItemsByBase(physical, physicalRoot, physicalByBase);
    std::map<UString, UByteArray> physicalByPath;
    indexItems(physical, physicalRoot, UString(), physicalByPath);

    std::vector<std::pair<UString, UModelIndex>> pending;
    pending.push_back(std::make_pair(UString(), virtualRoot));
    while (!pending.empty()) {
        const std::pair<UString, UModelIndex> current = pending.back();
        pending.pop_back();
        const UModelIndex virtualIndex = current.second;
        bool found = false;
        bool equal = false;
        if (itemHasBase(virtualModel, virtualIndex)) {
            const UString key = itemBaseKey(virtualModel, virtualIndex);
            const std::map<UString, UByteArray>::const_iterator byBase = physicalByBase.find(key);
            if (byBase != physicalByBase.end()) {
                found = true;
                equal = byBase->second == virtualModel.full(virtualIndex);
            }
        }
        if (!found) {
            const UString key = itemPathKey(virtualModel, virtualIndex, current.first);
            const std::map<UString, UByteArray>::const_iterator byPath = physicalByPath.find(key);
            found = byPath != physicalByPath.end();
            equal = found && byPath->second == virtualModel.full(virtualIndex);
        }
        if (!found || !equal)
            virtualModel.setViewState(virtualIndex, ViewStateChanged);
        const UString path = itemPathKey(virtualModel, virtualIndex, current.first);
        for (int i = 0; i < virtualModel.rowCount(virtualIndex); i++)
            pending.push_back(std::make_pair(path, virtualModel.index(i, 0, virtualIndex)));
    }
}

static UModelIndex findFirstItem(const TreeModel & model, const UModelIndex & index, const UINT8 type,
                                 const UINT8 subtype)
{
    if (index.isValid() && model.type(index) == type && model.subtype(index) == subtype)
        return index;
    for (int i = 0; i < model.rowCount(index); i++) {
        const UModelIndex found = findFirstItem(model, model.index(i, 0, index), type, subtype);
        if (found.isValid())
            return found;
    }
    return UModelIndex();
}

UEFITool::UEFITool(QWidget* parent)
    : QMainWindow(parent),
      ui(new Ui::UEFITool),
      version(tr(PROGRAM_VERSION)),
      markingEnabled(true),
      bruteForceRequested(false),
      parsing(false),
      imageEdited(false),
      virtualViewActive(false),
      repairGuideAction(NULL),
      repairGuideItemAction(NULL),
      virtualModel(NULL),
      virtualParser(NULL),
      virtualTreeView(NULL),
      virtualOnlyChanges(NULL),
      virtualSplitter(NULL),
      virtualProxy(NULL)
{
    clipboard = QApplication::clipboard();

    // Create UI
    ui->setupUi(this);
    setMinimumSize(1000, 640);
    setStyle(new DockProxyStyle(style()));
    setTabPosition(Qt::AllDockWidgetAreas, QTabWidget::North);
    ui->hexViewWidgetContents->layout()->addWidget(&selectedHexView);

    // The status bar keeps a summary of what is open and what a save would write
    statusSummaryLabel = new QLabel(tr("No image opened"), this);
    ui->statusBar->addPermanentWidget(statusSummaryLabel);

    // The inspector shows short values, so it must not take the room the trees need
    ui->infoDock->setMinimumWidth(240);
    ui->infoDock->setMaximumWidth(420);

    // A dock closed by the user comes back through the View menu, not only through Reset docks layout
    QMenu* docksMenu = ui->menuView->addMenu(tr("Docks"));
    QDockWidget* toggleableDocks[] = { ui->structureTreeDock,  ui->infoDock,       ui->hexViewDock,
                                       ui->parserMessagesDock, ui->fitDock,        ui->securityDock,
                                       ui->finderMessagesDock, ui->bruteForceDock, ui->builderMessagesDock };
    for (size_t i = 0; i < sizeof(toggleableDocks) / sizeof(toggleableDocks[0]); i++)
        docksMenu->addAction(toggleableDocks[i]->toggleViewAction());

    // The Structure dock is split into the physical image and a read-only view of the rebuilt image and its
    // derived flashable views. The split is made here, so the existing dock layout and its saved state stay
    QVBoxLayout* structureLayout = qobject_cast<QVBoxLayout*>(ui->structureTreeWidgetContents->layout());
    if (structureLayout) {
        structureLayout->removeWidget(ui->structureTreeView);
        virtualSplitter = new QSplitter(Qt::Horizontal, ui->structureTreeWidgetContents);

        QWidget* physicalPane = new QWidget(virtualSplitter);
        QVBoxLayout* physicalLayout = new QVBoxLayout(physicalPane);
        physicalLayout->setContentsMargins(0, 0, 0, 0);
        physicalLayout->addWidget(new QLabel(tr("Physical image"), physicalPane));
        physicalLayout->addWidget(ui->structureTreeView);

        QWidget* virtualPane = new QWidget(virtualSplitter);
        QVBoxLayout* virtualLayout = new QVBoxLayout(virtualPane);
        virtualLayout->setContentsMargins(0, 0, 0, 0);
        virtualLayout->addWidget(new QLabel(tr("Virtual result (read-only)"), virtualPane));

        QHBoxLayout* virtualControls = new QHBoxLayout;
        virtualOnlyChanges = new QCheckBox(tr("Only changes"), virtualPane);
        virtualOnlyChanges->setObjectName("virtualOnlyChanges");
        virtualControls->addWidget(virtualOnlyChanges);
        virtualControls->addStretch();
        virtualLayout->addLayout(virtualControls);

        virtualTreeView = new QTreeView(virtualPane);
        virtualTreeView->setObjectName("virtualTreeView");
        virtualTreeView->setSelectionBehavior(QAbstractItemView::SelectRows);
        virtualTreeView->setSelectionMode(QAbstractItemView::SingleSelection);
        virtualTreeView->setEditTriggers(QAbstractItemView::NoEditTriggers);
        virtualTreeView->setUniformRowHeights(true);
        virtualTreeView->setAlternatingRowColors(true);
        virtualProxy = new VirtualFilterProxyModel(this);
        virtualTreeView->setModel(virtualProxy);
        virtualLayout->addWidget(virtualTreeView);

        virtualSplitter->addWidget(physicalPane);
        virtualSplitter->addWidget(virtualPane);
        // The physical tree is the one being edited, so it gets the larger half and the handle stays visible
        virtualSplitter->setStretchFactor(0, 3);
        virtualSplitter->setStretchFactor(1, 2);
        virtualSplitter->setSizes(QList<int>() << 600 << 400);
        virtualSplitter->setHandleWidth(6);
        virtualSplitter->setChildrenCollapsible(true);
        structureLayout->addWidget(virtualSplitter);

        connect(virtualOnlyChanges, SIGNAL(toggled(bool)), this, SLOT(toggleVirtualOnlyChanges(bool)));
        virtualTreeView->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(virtualTreeView, SIGNAL(customContextMenuRequested(const QPoint &)), this,
                SLOT(virtualContextMenu(const QPoint &)));
        connect(virtualTreeView->selectionModel(),
                SIGNAL(currentChanged(const QModelIndex &, const QModelIndex &)), this,
                SLOT(populateVirtualUi(const QModelIndex &)));
    }
    else {
        virtualSplitter = NULL;
        virtualTreeView = NULL;
        virtualOnlyChanges = NULL;
        virtualProxy = NULL;
    }

    virtualRefreshTimer.setSingleShot(true);
    virtualRefreshTimer.setInterval(300);
    connect(&virtualRefreshTimer, SIGNAL(timeout()), this, SLOT(refreshVirtualView()));

    dockTimer.setSingleShot(true);
    searchDialog = new SearchDialog(this);
    hexViewDialog = new HexViewDialog(this);
    goToAddressDialog = new GoToAddressDialog(this);
    goToBaseDialog = new GoToBaseDialog(this);
    findsDelegate = new BruteForceFindsDelegate(this);
    ui->structureTreeView->setItemDelegate(findsDelegate);
    sortOnHeaderClick(ui->fitTableWidget);
    sortOnHeaderClick(ui->bruteForceTableWidget);

    // The repair guide is linked from the Help menu and from the tree context menu
    repairGuideAction = new QAction(tr("UEFI Repair Guide"), this);
    ui->menuHelp->insertAction(ui->actionAbout, repairGuideAction);
    repairGuideItemAction = new QAction(tr("Repair Guide for Selected Item"), this);
    connect(repairGuideAction, SIGNAL(triggered()), this, SLOT(showRepairGuide()));
    connect(repairGuideItemAction, SIGNAL(triggered()), this, SLOT(showRepairGuideForItem()));

    model = NULL;
    ffsParser = NULL;
    ffsFinder = NULL;
    ffsOps = NULL;
    ffsBuilder = NULL;
    ffsReport = NULL;

    // Connect signals to slots
    connect(ui->actionOpenImageFile, SIGNAL(triggered()), this, SLOT(openImageFile()));
    connect(ui->actionOpenImageFileInNewWindow, SIGNAL(triggered()), this, SLOT(openImageFileInNewWindow()));
    connect(ui->actionSaveImageFile, SIGNAL(triggered()), this, SLOT(saveImageFile()));
    connect(ui->actionVerifyImage, SIGNAL(triggered()), this, SLOT(verifyImage()));
    connect(ui->actionSearch, SIGNAL(triggered()), this, SLOT(search()));
    connect(ui->actionVariableEditor, SIGNAL(triggered()), this, SLOT(variableEditor()));
    connect(ui->actionHexView, SIGNAL(triggered()), this, SLOT(hexView()));
    connect(ui->actionBodyHexView, SIGNAL(triggered()), this, SLOT(bodyHexView()));
    connect(ui->actionUncompressedHexView, SIGNAL(triggered()), this, SLOT(uncompressedHexView()));
    connect(ui->actionExtract, SIGNAL(triggered()), this, SLOT(extractAsIs()));
    connect(ui->actionExtractBody, SIGNAL(triggered()), this, SLOT(extractBody()));
    connect(ui->actionExtractUncompressed, SIGNAL(triggered()), this, SLOT(extractUncompressed()));
    connect(ui->actionInsertInto, SIGNAL(triggered()), this, SLOT(insertInto()));
    connect(ui->actionInsertBefore, SIGNAL(triggered()), this, SLOT(insertBefore()));
    connect(ui->actionInsertAfter, SIGNAL(triggered()), this, SLOT(insertAfter()));
    connect(ui->actionReplace, SIGNAL(triggered()), this, SLOT(replaceAsIs()));
    connect(ui->actionReplaceBody, SIGNAL(triggered()), this, SLOT(replaceBody()));
    connect(ui->actionReplaceWithImage, SIGNAL(triggered()), this, SLOT(replaceWithImage()));
    connect(ui->actionTransplantBlock, SIGNAL(triggered()), this, SLOT(transplantBlock()));
    connect(ui->actionRemove, SIGNAL(triggered()), this, SLOT(remove()));
    connect(ui->actionErase, SIGNAL(triggered()), this, SLOT(eraseItem()));
    connect(ui->actionRebuild, SIGNAL(triggered()), this, SLOT(rebuild()));
    connect(ui->actionMessagesCopy, SIGNAL(triggered()), this, SLOT(copyMessage()));
    connect(ui->actionMessagesCopyAll, SIGNAL(triggered()), this, SLOT(copyAllMessages()));
    connect(ui->actionMessagesClear, SIGNAL(triggered()), this, SLOT(clearMessages()));
    connect(ui->actionAbout, SIGNAL(triggered()), this, SLOT(about()));
    connect(ui->actionAboutQt, SIGNAL(triggered()), this, SLOT(aboutQt()));
    connect(ui->actionQuit, SIGNAL(triggered()), this, SLOT(exit()));
    connect(ui->actionGoToData, SIGNAL(triggered()), this, SLOT(goToData()));
    connect(ui->actionGoToBase, SIGNAL(triggered()), this, SLOT(goToBase()));
    connect(ui->actionGoToAddress, SIGNAL(triggered()), this, SLOT(goToAddress()));
    connect(ui->actionLoadGuidDatabase, SIGNAL(triggered()), this, SLOT(loadGuidDatabase()));
    connect(ui->actionUnloadGuidDatabase, SIGNAL(triggered()), this, SLOT(unloadGuidDatabase()));
    connect(ui->actionLoadDefaultGuidDatabase, SIGNAL(triggered()), this, SLOT(loadDefaultGuidDatabase()));
    connect(ui->actionExportDiscoveredGuids, SIGNAL(triggered()), this, SLOT(exportDiscoveredGuids()));
    connect(ui->actionLoadKeyDatabase, SIGNAL(triggered()), this, SLOT(loadKeyDatabase()));
    connect(ui->actionUnloadKeyDatabase, SIGNAL(triggered()), this, SLOT(unloadKeyDatabase()));
    connect(ui->actionLoadDefaultKeyDatabase, SIGNAL(triggered()), this, SLOT(loadDefaultKeyDatabase()));
    connect(ui->actionExportDiscoveredKeys, SIGNAL(triggered()), this, SLOT(exportDiscoveredKeys()));
    connect(ui->actionGenerateReport, SIGNAL(triggered()), this, SLOT(generateReport()));
    connect(ui->actionIdentityInfo, SIGNAL(triggered()), this, SLOT(showIdentityInfo()));
    connect(ui->actionCompareImages, SIGNAL(triggered()), this, SLOT(compareWithImage()));
    connect(ui->actionToggleBootGuardMarking, SIGNAL(toggled(bool)), this, SLOT(toggleBootGuardMarking(bool)));
    connect(ui->actionBruteForce, SIGNAL(triggered()), this, SLOT(bruteForceSearch()));
    connect(ui->actionCopyItemName, SIGNAL(triggered()), this, SLOT(copyItemName()));
    connect(ui->actionExpandItemRecursively, SIGNAL(triggered()), this, SLOT(expandItemRecursively()));
    connect(ui->actionCollapseItemRecursively, SIGNAL(triggered()), this, SLOT(collapseItemRecursively()));
    connect(ui->actionClearRecentlyOpenedFilesList, SIGNAL(triggered()), this,
            SLOT(clearRecentlyOpenedFilesList()));
    connect(ui->actionHashCrc32, SIGNAL(triggered()), this, SLOT(hashCrc32()));
    connect(ui->actionHashSha1, SIGNAL(triggered()), this, SLOT(hashSha1()));
    connect(ui->actionHashSha256, SIGNAL(triggered()), this, SLOT(hashSha256()));
    connect(ui->actionHashSha384, SIGNAL(triggered()), this, SLOT(hashSha384()));
    connect(ui->actionHashSha512, SIGNAL(triggered()), this, SLOT(hashSha512()));
    connect(ui->actionHashSm3, SIGNAL(triggered()), this, SLOT(hashSm3()));
    connect(ui->actionBodyHashCrc32, SIGNAL(triggered()), this, SLOT(hashBodyCrc32()));
    connect(ui->actionBodyHashSha1, SIGNAL(triggered()), this, SLOT(hashBodySha1()));
    connect(ui->actionBodyHashSha256, SIGNAL(triggered()), this, SLOT(hashBodySha256()));
    connect(ui->actionBodyHashSha384, SIGNAL(triggered()), this, SLOT(hashBodySha384()));
    connect(ui->actionBodyHashSha512, SIGNAL(triggered()), this, SLOT(hashBodySha512()));
    connect(ui->actionBodyHashSm3, SIGNAL(triggered()), this, SLOT(hashBodySm3()));
    connect(ui->actionUncompressedHashCrc32, SIGNAL(triggered()), this, SLOT(hashUncompressedCrc32()));
    connect(ui->actionUncompressedHashSha1, SIGNAL(triggered()), this, SLOT(hashUncompressedSha1()));
    connect(ui->actionUncompressedHashSha256, SIGNAL(triggered()), this, SLOT(hashUncompressedSha256()));
    connect(ui->actionUncompressedHashSha384, SIGNAL(triggered()), this, SLOT(hashUncompressedSha384()));
    connect(ui->actionUncompressedHashSha512, SIGNAL(triggered()), this, SLOT(hashUncompressedSha512()));
    connect(ui->actionUncompressedHashSm3, SIGNAL(triggered()), this, SLOT(hashUncompressedSm3()));
    connect(ui->actionResetDocks, SIGNAL(triggered()), this, SLOT(resetDocks()));
    connect(ui->actionLockDocks, SIGNAL(toggled(bool)), this, SLOT(lockDocks(bool)));
    for (auto dock : findChildren<QDockWidget*>()) {
        connect(dock, SIGNAL(topLevelChanged(bool)), this, SLOT(onDockStateChange()));
        connect(dock, SIGNAL(visibilityChanged(bool)), this, SLOT(onDockStateChange()));
    }
    connect(&dockTimer, SIGNAL(timeout()), this, SLOT(checkAndUpdateDocks()));
    // The message lists and tables stay for the life of the window, so they are connected here once; init()
    // runs for every image opened and connects only the selection model of the new tree model
    connect(ui->parserMessagesListWidget, SIGNAL(itemDoubleClicked(QListWidgetItem*)), this,
            SLOT(scrollTreeView(QListWidgetItem*)));
    connect(ui->parserMessagesListWidget, SIGNAL(itemEntered(QListWidgetItem*)), this,
            SLOT(enableMessagesCopyActions(QListWidgetItem*)));
    connect(ui->finderMessagesListWidget, SIGNAL(itemDoubleClicked(QListWidgetItem*)), this,
            SLOT(scrollTreeView(QListWidgetItem*)));
    connect(ui->finderMessagesListWidget, SIGNAL(itemEntered(QListWidgetItem*)), this,
            SLOT(enableMessagesCopyActions(QListWidgetItem*)));
    connect(ui->builderMessagesListWidget, SIGNAL(itemDoubleClicked(QListWidgetItem*)), this,
            SLOT(scrollTreeView(QListWidgetItem*)));
    connect(ui->builderMessagesListWidget, SIGNAL(itemEntered(QListWidgetItem*)), this,
            SLOT(enableMessagesCopyActions(QListWidgetItem*)));
    connect(ui->fitTableWidget, SIGNAL(itemDoubleClicked(QTableWidgetItem*)), this,
            SLOT(scrollTreeView(QTableWidgetItem*)));
    // The brute-force table is there to find items, so a click or a move to another row selects the item
    connect(ui->bruteForceTableWidget, SIGNAL(itemClicked(QTableWidgetItem*)), this,
            SLOT(scrollTreeView(QTableWidgetItem*)));
    connect(ui->bruteForceTableWidget, SIGNAL(currentItemChanged(QTableWidgetItem*, QTableWidgetItem*)), this,
            SLOT(scrollTreeView(QTableWidgetItem*)));
#if QT_VERSION_MAJOR >= 6 && QT_VERSION_MINOR >= 5
    connect(QGuiApplication::styleHints(), SIGNAL(colorSchemeChanged(Qt::ColorScheme)), this,
            SLOT(updateUiForNewColorScheme(Qt::ColorScheme)));
#endif
    connect(QCoreApplication::instance(), SIGNAL(aboutToQuit()), this, SLOT(writeSettings()));

    // Enable Drag-and-Drop actions
    setAcceptDrops(true);

    // Disable Builder tab, doesn't work right now
    enableDock(ui->builderMessagesDock, false);

    // Set current directory
    currentDir = ".";

    // Load built-in GUID and leaked key databases
    initGuidDatabase(":/guids.csv");
    initKeyDatabase(":/leakedkeys.pem");

    // Initialize non-persistent data
    init();

    // Read stored settings
    readSettings();
}

UEFITool::~UEFITool()
{
    delete ffsBuilder;
    delete ffsOps;
    delete ffsFinder;
    delete ffsParser;
    delete ffsReport;
    delete model;
    delete virtualParser;
    delete virtualModel;
    delete hexViewDialog;
    delete searchDialog;
    delete goToAddressDialog;
    delete goToBaseDialog;
    setStatusBar(
        nullptr); // workaround for a bug related to the use of addDockWidget() in GUI application (or in Qt internally)
    ui->statusBar
        ->deleteLater(); // with QDockWidget on macOS, causing exception EXC_BAD_ACCESS right after (or somewhere in) QMainWindow destructor
    delete ui;
}

void UEFITool::init()
{
    // Clear components
    ui->parserMessagesListWidget->clear();
    ui->finderMessagesListWidget->clear();
    ui->bruteForceTableWidget->clear();
    ui->bruteForceTableWidget->setRowCount(0);
    ui->bruteForceTableWidget->setColumnCount(0);
    ui->bruteForceDock->setWindowTitle(tr("Brute-force"));
    findsDelegate->finds.clear();
    ui->fitTableWidget->clear();
    ui->fitTableWidget->setRowCount(0);
    ui->fitTableWidget->setColumnCount(0);
    ui->fitTableWidget->horizontalHeader()->setSortIndicator(-1, Qt::AscendingOrder);
    ui->bruteForceTableWidget->horizontalHeader()->setSortIndicator(-1, Qt::AscendingOrder);
    ui->infoEdit->clear();
    ui->securityEdit->clear();
    contextEventWidget = nullptr;
    bool wayland = QGuiApplication::platformName().contains("wayland", Qt::CaseInsensitive);
    for (auto dock : findChildren<QDockWidget*>()) {
        enableDock(dock, false);
        // floating QDockWidgets are defective in Wayland
        if (wayland)
            dock->setFeatures(dock->features() & ~QDockWidget::DockWidgetFloatable);
    }

    // A new parse starts without edits
    imageEdited = false;

    // Set window title
    setWindowTitle(tr("%1 %2").arg(tr(PROGRAM_NAME)).arg(version));

    // Disable menus
    ui->actionSearch->setEnabled(false);
    ui->actionVariableEditor->setEnabled(false);
    ui->actionBruteForce->setEnabled(false);
    ui->actionSaveImageFile->setEnabled(false);
    ui->actionVerifyImage->setEnabled(false);
    ui->actionErase->setEnabled(false);
    ui->actionReplaceWithImage->setEnabled(false);
    ui->actionTransplantBlock->setEnabled(false);
    ui->actionInsertInto->setEnabled(false);
    ui->actionInsertBefore->setEnabled(false);
    ui->actionInsertAfter->setEnabled(false);
    ui->actionIdentityInfo->setEnabled(false);
    ui->actionCompareImages->setEnabled(false);
    ui->actionGoToBase->setEnabled(false);
    ui->actionGoToAddress->setEnabled(false);
    ui->actionExportDiscoveredKeys->setEnabled(false);
    ui->menuCapsuleActions->setEnabled(false);
    ui->menuImageActions->setEnabled(false);
    ui->menuRegionActions->setEnabled(false);
    ui->menuPaddingActions->setEnabled(false);
    ui->menuVolumeActions->setEnabled(false);
    ui->menuFileActions->setEnabled(false);
    ui->menuSectionActions->setEnabled(false);
    ui->menuStoreActions->setEnabled(false);
    ui->menuEntryActions->setEnabled(false);
    ui->menuMessageActions->setEnabled(false);
    ui->menuHashActions->setEnabled(false);
    ui->menuHashBodyActions->setEnabled(false);
    ui->menuHashUncompressedActions->setEnabled(false);

    // Create new model ...
    delete model;
    model = new TreeModel();
    ui->structureTreeView->setModel(model);
    // ... and ffsParser
    delete ffsParser;
    ffsParser = new FfsParser(model);
    ffsParser->setBruteForce(bruteForceRequested);
    ffsParser->setVirtualViews(false);
    ffsParser->setProgressCallback(parseProgress, this);

    // The Virtual view starts empty and is filled from the rebuilt image after the physical parse
    virtualRefreshTimer.stop();
    delete virtualParser;
    virtualParser = NULL;
    delete virtualModel;
    virtualModel = new TreeModel();
    virtualParser = new FfsParser(virtualModel);
    virtualParser->setVirtualViews(true);
    virtualModel->setMarkingEnabled(true);
    virtualSources.clear();
    if (virtualProxy)
        virtualProxy->setSourceModel(virtualModel);
    if (virtualTreeView)
        virtualTreeView->expandToDepth(0);
    // ... and what works on its items, as the tree of an image whose parse failed is shown too
    delete ffsFinder;
    ffsFinder = new FfsFinder(model);
    delete ffsOps;
    ffsOps = new FfsOperations(model);
    delete ffsBuilder;
    ffsBuilder = new FfsBuilder(model);
    delete ffsReport;
    ffsReport = new FfsReport(model);

    // Set proper marking state
    model->setMarkingEnabled(markingEnabled);
    ui->actionToggleBootGuardMarking->setChecked(markingEnabled);

    // Connect signals to slots
    connect(ui->structureTreeView->selectionModel(),
            SIGNAL(currentChanged(const QModelIndex &, const QModelIndex &)), this,
            SLOT(populateUi(const QModelIndex &)));
    connect(ui->structureTreeView->selectionModel(),
            SIGNAL(selectionChanged(const QItemSelection &, const QItemSelection &)), this,
            SLOT(populateUi(const QItemSelection &)));

    // Allow enter/return pressing to scroll tree view
    ui->parserMessagesListWidget->installEventFilter(this);
    ui->finderMessagesListWidget->installEventFilter(this);
    ui->builderMessagesListWidget->installEventFilter(this);

    // Detect and set UI light or dark mode
#if QT_VERSION_MAJOR >= 6
#if QT_VERSION_MINOR < 5
#if defined Q_OS_WIN
    QSettings settings("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                       QSettings::NativeFormat);
    if (settings.value("AppsUseLightTheme", 1).toInt() == 0) {
        model->setMarkingDarkMode(true);
        QApplication::setStyle(QStyleFactory::create("Fusion"));
        QApplication::setPalette(QApplication::style()->standardPalette());
    }
#else
    const QPalette palette = QApplication::palette();
    const QColor & color = palette.color(QPalette::Active, QPalette::Base);
    if (color.lightness() < 127) { // TreeView has dark background
        model->setMarkingDarkMode(true);
    }
#endif // defined Q_OS_WIN
#else  // QT_VERSION_MINOR >= 5
    // Qt 6.5.0 added proper support for dark UI mode, including detection and notification on mode change
    // It also supposed to work in all OSes, but still requires changing the default style on Windows from Vista to Fusion
    auto styleHints = QGuiApplication::styleHints();
    model->setMarkingDarkMode(styleHints->colorScheme() == Qt::ColorScheme::Dark);

#if defined Q_OS_WIN
    QApplication::setStyle(QStyleFactory::create("Fusion"));
    QApplication::setPalette(QApplication::style()->standardPalette());
#endif
#endif // QT_VERSION_MINOR
#endif // QT_VERSION_MAJOR
}

#if QT_VERSION_MAJOR >= 6 && QT_VERSION_MINOR >= 5
void UEFITool::updateUiForNewColorScheme(Qt::ColorScheme scheme)
{
    model->setMarkingDarkMode(scheme == Qt::ColorScheme::Dark);
    QApplication::setPalette(QApplication::style()->standardPalette());

    QModelIndex current = ui->structureTreeView->selectionModel()->currentIndex();
    selectedHexView.setBackground(0, model->headerSize(current),
                                  model->markingDarkMode() ? Qt::darkGreen : Qt::green);
}
#endif

void UEFITool::updateRecentFilesMenu(const QString & fileName)
{
    // Update list
    if (!fileName.isEmpty()) {
        recentFiles.removeAll(fileName);
        recentFiles.removeAll(QDir::toNativeSeparators(fileName));
        recentFiles.prepend(fileName);
        while (recentFiles.size() > 21) {
            recentFiles.removeLast();
        }
    }

    // Delete old actions
    for (QAction* action : recentFileActions) {
        ui->menuFile->removeAction(action);
        delete action;
    }
    recentFileActions.clear();

    if (!recentFiles.isEmpty()) {
        int key = 0;

        // Enable "Clear recently opened files list" action
        ui->actionClearRecentlyOpenedFilesList->setEnabled(true);

        // Insert new actions before "Clear recently opened files list"
        for (const QString & path : recentFiles) {
            // A menu shows a single & as the underlined access key that follows it, so a path shows its & doubled
            QString text = QDir::toNativeSeparators(path);
            QAction* action = new QAction(text.replace(QChar('&'), QString("&&")), this);
            if (++key < 10)
                action->setShortcut(QKeySequence(Qt::ALT | (Qt::Key_0 + key)));
            else if (key == 10)
                action->setShortcut(QKeySequence(Qt::ALT | Qt::Key_0));

            connect(action, SIGNAL(triggered()), this, SLOT(openRecentImageFile()));
            action->setData(path);
            ui->menuFile->insertAction(ui->actionClearRecentlyOpenedFilesList, action);
            recentFileActions.append(action);
        }
        // Finally, insert a separator after the list and before "Clear recently opened files list" action
        recentFileActions.append(ui->menuFile->insertSeparator(ui->actionClearRecentlyOpenedFilesList));
    }
    else {
        // Disable "Clear recently opened files list" action
        ui->actionClearRecentlyOpenedFilesList->setEnabled(false);
    }
}

void UEFITool::populateUi(const QItemSelection & selected)
{
    if (selected.isEmpty()) {
        return;
    }

    populateUi(selected.indexes().at(0));
}

void UEFITool::populateUi(const QModelIndex & current)
{
    // Check sanity
    if (!current.isValid()) {
        return;
    }

    virtualViewActive = false;
    UINT8 type = model->type(current);
    UINT8 subtype = model->subtype(current);

    // Set info text
    ui->infoEdit->setPlainText(model->info(current));
    enableDock(ui->infoDock, true);

    // Set Hex view
    selectedHexView.clearMetadata();
    selectedHexView.setBackground(0, model->headerSize(current),
                                  model->markingDarkMode() ? Qt::darkGreen : Qt::green);
    selectedHexView.setData(model->full(current));
    enableDock(ui->hexViewDock, true);

    // Enable menus
    ui->menuCapsuleActions->setEnabled(type == Types::Capsule);
    ui->menuImageActions->setEnabled(type == Types::Image);
    ui->menuRegionActions->setEnabled(
        type == Types::Region || type == Types::DirectoryRegion || type == Types::PspFile);
    ui->menuPaddingActions->setEnabled(type == Types::Padding);
    ui->menuVolumeActions->setEnabled(type == Types::Volume);
    ui->menuFileActions->setEnabled(type == Types::File);
    ui->menuSectionActions->setEnabled(type == Types::Section);
    ui->menuEntryActions->setEnabled(type == Types::IntelMicrocode
                                     || type == Types::SlicData
                                     || type == Types::NvarEntry
                                     || type == Types::VssEntry
                                     || type == Types::SysFEntry
                                     || type == Types::EvsaEntry
                                     || type == Types::PhoenixFlashMapEntry
                                     || type == Types::InsydeFlashDeviceMapEntry
                                     || type == Types::DellDvarEntry
                                     || type == Types::IfwiHeader
                                     || type == Types::IfwiPartition
                                     || type == Types::FptPartition
                                     || type == Types::FptEntry
                                     || type == Types::BpdtPartition
                                     || type == Types::BpdtEntry
                                     || type == Types::CpdPartition
                                     || type == Types::CpdEntry
                                     || type == Types::CpdExtension
                                     || type == Types::CpdExtensionEntry
                                     || type == Types::StartupApDataEntry
                                     || type == Types::AmdMicrocode
                                     || type == Types::AcpiTable
                                     || type == Types::FlashDescriptor
                                     || type == Types::ExecutableImage
                                     || type == Types::PfatBlock
                                     || type == Types::UcpModule
                                     || type == Types::PhoenixTdkIndex
                                     || type == Types::PhoenixTdkEntry
                                     || type == Types::DellPfsEntry
                                     || type == Types::InsydeSfxFile
                                     || type == Types::DellPkgFile);
    ui->menuStoreActions->setEnabled(type == Types::VssStore
                                     || type == Types::Vss2Store
                                     || type == Types::FdcStore
                                     || type == Types::SysFStore
                                     || type == Types::EvsaStore
                                     || type == Types::FtwStore
                                     || type == Types::PhoenixFlashMapStore
                                     || type == Types::InsydeFlashDeviceMapStore
                                     || type == Types::DellDvarStore
                                     || type == Types::NvarGuidStore
                                     || type == Types::CmdbStore
                                     || type == Types::FptStore
                                     || type == Types::BpdtStore
                                     || type == Types::CpdStore);

    bool empty = model->hasEmptyHeader(current) && model->hasEmptyBody(current) && model->hasEmptyTail(current);
    ui->menuHashActions->setDisabled(empty);
    ui->menuHashBodyActions->setDisabled(model->hasEmptyBody(current));
    ui->menuHashUncompressedActions->setDisabled(model->hasEmptyUncompressedData(current));

    // Enable actions
    ui->actionHexView->setDisabled(empty);
    ui->actionBodyHexView->setDisabled(model->hasEmptyBody(current));
    ui->actionUncompressedHexView->setDisabled(model->hasEmptyUncompressedData(current));
    ui->actionExtract->setDisabled(empty);
    ui->actionGoToData->setEnabled(type == Types::NvarEntry && subtype == Subtypes::LinkNvarEntry);
    ui->actionCopyItemName->setDisabled(model->name(current).isEmpty());
    ui->actionExpandItemRecursively->setEnabled(model->rowCount(current) > 0);
    ui->actionCollapseItemRecursively->setEnabled(model->rowCount(current) > 0);
    ui->actionHashCrc32->setDisabled(empty);
    ui->actionHashSha1->setDisabled(empty);
    ui->actionHashSha256->setDisabled(empty);
    ui->actionHashSha384->setDisabled(empty);
    ui->actionHashSha512->setDisabled(empty);
    ui->actionHashSm3->setDisabled(empty);
    ui->actionBodyHashCrc32->setDisabled(model->hasEmptyBody(current));
    ui->actionBodyHashSha1->setDisabled(model->hasEmptyBody(current));
    ui->actionBodyHashSha256->setDisabled(model->hasEmptyBody(current));
    ui->actionBodyHashSha384->setDisabled(model->hasEmptyBody(current));
    ui->actionBodyHashSha512->setDisabled(model->hasEmptyBody(current));
    ui->actionBodyHashSm3->setDisabled(model->hasEmptyBody(current));
    ui->actionUncompressedHashCrc32->setDisabled(model->hasEmptyUncompressedData(current));
    ui->actionUncompressedHashSha1->setDisabled(model->hasEmptyUncompressedData(current));
    ui->actionUncompressedHashSha256->setDisabled(model->hasEmptyUncompressedData(current));
    ui->actionUncompressedHashSha384->setDisabled(model->hasEmptyUncompressedData(current));
    ui->actionUncompressedHashSha512->setDisabled(model->hasEmptyUncompressedData(current));
    ui->actionUncompressedHashSm3->setDisabled(model->hasEmptyUncompressedData(current));

    // Editing works on the items the builder can rebuild, which are the ones made of other items
    const bool canRebuild = type == Types::Volume
        || type == Types::File
        || type == Types::Section
        || type == Types::Region
        || type == Types::Image
        || type == Types::Capsule;
    const bool canReplace =
        type == Types::Volume || type == Types::File || type == Types::Section || type == Types::Region;
    const bool canInsertSibling =
        type == Types::File && current.parent().isValid() && model->type(current.parent()) == Types::Volume;
    ui->actionInsertInto->setEnabled(type == Types::Volume);
    ui->actionInsertBefore->setEnabled(canInsertSibling);
    ui->actionInsertAfter->setEnabled(canInsertSibling);
    ui->actionRebuild->setEnabled(canRebuild);
    ui->actionReplace->setEnabled(canReplace);
    ui->actionReplaceWithImage->setEnabled(canReplace);
    const bool canTransplant = type == Types::Padding
        || (type == Types::Region && (subtype == Subtypes::GbeRegion || subtype == Subtypes::EcRegion));
    ui->actionTransplantBlock->setEnabled(canTransplant);
    ui->actionReplaceBody->setEnabled(type == Types::File || type == Types::Section);
    ui->actionRemove->setEnabled(type == Types::File || type == Types::Section);
    ui->actionErase->setEnabled(type == Types::File || type == Types::Section);
    ui->actionSaveImageFile->setEnabled(model->rowCount() > 0);
    ui->actionExtractBody->setDisabled(model->hasEmptyBody(current));
    ui->actionExtractUncompressed->setDisabled(model->hasEmptyUncompressedData(current));

    ui->menuMessageActions->setEnabled(false);
}

void UEFITool::scheduleVirtualRefresh()
{
    if (virtualTreeView && model && model->rowCount() > 0)
        virtualRefreshTimer.start();
}

void UEFITool::toggleVirtualOnlyChanges(bool enabled)
{
    VirtualFilterProxyModel* proxy = static_cast<VirtualFilterProxyModel*>(virtualProxy);
    if (proxy)
        proxy->setOnlyChanges(enabled);
}

void UEFITool::refreshVirtualView()
{
    if (!virtualModel || !virtualParser || !virtualProxy || !model)
        return;

    virtualSources.clear();

    // Rebuild the physical image when there are edits, otherwise use the bytes that were opened
    UByteArray rebuilt;
    if (modelHasActions(*model, model->index(0, 0))) {
        configureFitRelocation();
        UByteArray built;
        if (ffsBuilder && ffsBuilder->build(model->index(0, 0), built) == U_SUCCESS)
            rebuilt = built;
    }
    if (rebuilt.isEmpty())
        rebuilt = UByteArray(parsedImage.constData(), parsedImage.size());

    // Parse a scratch model with derived views on, then keep only the flashable images it found
    TreeModel scratchModel;
    FfsParser scratchParser(&scratchModel);
    scratchParser.setVirtualViews(true);
    (void)scratchParser.parse(rebuilt);

    std::vector<FlashableImage> derivedImages;
    for (int i = 0; i < scratchModel.rowCount(); i++)
        collectFlashableImages(scratchModel, scratchModel.index(i, 0), derivedImages);
    std::vector<FlashableImage> physicalImages;
    for (int i = 0; i < model->rowCount(); i++)
        collectFlashableImages(*model, model->index(i, 0), physicalImages);

    TreeModel* newModel = new TreeModel();
    FfsParser* newParser = new FfsParser(newModel);
    newParser->setVirtualViews(true);
    newModel->setMarkingEnabled(true);

    delete virtualParser;
    virtualParser = newParser;
    delete virtualModel;
    virtualModel = newModel;
    virtualProxy->setSourceModel(virtualModel);
    virtualSources.clear();

    for (size_t i = 0; i < derivedImages.size(); i++) {
        // Only keep candidates that parse as an image root. A vendor capsule or utility that happens to be
        // collected from a container is not a flashable image
        TreeModel candidateModel;
        FfsParser candidateParser(&candidateModel);
        candidateParser.setVirtualViews(true);
        (void)candidateParser.parse(derivedImages[i].data);
        if (candidateModel.rowCount() == 0)
            continue;
        const UModelIndex candidateRoot = candidateModel.index(0, 0);
        if (candidateModel.type(candidateRoot) != Types::Image)
            continue;
        // A generic image with no volume is not firmware, it is a utility or a data file a container held
        if (candidateModel.subtype(candidateRoot) == Subtypes::UefiImage
            && !hasItemType(candidateModel, candidateRoot, Types::Volume))
            continue;

        const int before = virtualModel->rowCount();
        if (virtualParser->parse(derivedImages[i].data) != U_SUCCESS)
            continue;
        if (virtualModel->rowCount() <= before)
            continue;
        const UModelIndex root = virtualModel->index(before, 0);

        // A virtual image has no physical counterpart. An ordinary image is matched by bytes, or by its order
        // when the rebuild changed it
        UModelIndex physicalRoot;
        bool changed = false;
        bool derived = derivedImages[i].derived;
        if (!derived) {
            for (size_t j = 0; j < physicalImages.size(); j++) {
                if (physicalImages[j].data == derivedImages[i].data) {
                    physicalRoot = physicalImages[j].index;
                    break;
                }
            }
            if (!physicalRoot.isValid() && i < physicalImages.size()) {
                physicalRoot = physicalImages[i].index;
                changed = true;
            }
            if (!physicalRoot.isValid())
                derived = true;
        }

        if (derived) {
            setViewStateRecursive(*virtualModel, root, ViewStateDerived);
        }
        else if (changed) {
            markVirtualState(*model, physicalRoot, *virtualModel, root, false);
            virtualModel->setViewState(root, ViewStateChanged);
        }
        else {
            // The rebuilt image is byte-identical, so differences in how a standalone reparse numbers or
            // decomposes items are not changes
            setViewStateRecursive(*virtualModel, root, ViewStatePhysical);
        }

        UModelIndex source = physicalRoot;
        UString details;
        if (derived) {
            const UModelIndex pfat =
                findFirstItem(*model, UModelIndex(), Types::Capsule, Subtypes::AmiPfatCapsule);
            source = pfat.isValid() ? pfat : model->index(0, 0);
            details = derivedImages[i].details;
            if (details.isEmpty())
                details = pfat.isValid() ? UString("Source: PFAT blocks and scripts")
                                         : UString("Source: opened container");
        }
        else {
            details = UString("Source: physical image");
        }

        const UString stateText = derived ? UString("derived root")
            : changed                     ? UString("rebuilt root, changed")
                                          : UString("rebuilt root, unchanged");
        virtualModel->setText(root, stateText);

        VirtualSource entry;
        entry.virtualRoot = QPersistentModelIndex(root);
        entry.physicalSource = QPersistentModelIndex(source);
        entry.details = details;
        virtualSources.push_back(entry);
    }

    virtualTreeView->expandToDepth(1);
    toggleVirtualOnlyChanges(virtualOnlyChanges && virtualOnlyChanges->isChecked());

    if (derivedImages.empty())
        ui->infoEdit->setPlainText(tr("No flashable image was found in the physical image."));
}

void UEFITool::populateVirtualUi(const QModelIndex & current)
{
    if (!virtualTreeView || !virtualModel || !virtualProxy) {
        return;
    }
    const QModelIndex source = virtualProxy->mapToSource(current);
    if (!source.isValid()) {
        return;
    }
    virtualViewActive = true;

    UModelIndex root = source;
    while (root.parent().isValid())
        root = root.parent();

    const VirtualSource* entry = NULL;
    for (size_t i = 0; i < virtualSources.size(); i++) {
        if (virtualSources[i].virtualRoot == QPersistentModelIndex(root)) {
            entry = &virtualSources[i];
            break;
        }
    }

    UString info = virtualModel->info(source);
    if (entry) {
        if (!info.isEmpty())
            info += UString("\n\n");
        info += entry->details;
        info += UString("\nRead-only virtual view. Extract saves the selected item. Exact source highlighting"
                        " is available for the virtual root, and items inside it show the root source.");
    }
    ui->infoEdit->setPlainText(info);

    // A derived root has no bytes of its own, only the assembled image in its uncompressed data
    UByteArray hexData = virtualModel->full(source);
    if (hexData.isEmpty())
        hexData = virtualModel->uncompressedData(source);
    selectedHexView.clearMetadata();
    selectedHexView.setBackground(0, virtualModel->headerSize(source),
                                  virtualModel->markingDarkMode() ? Qt::darkGreen : Qt::green);
    selectedHexView.setData(hexData);
    enableDock(ui->hexViewDock, true);

    // The Virtual view is read-only: no editing action applies while an item in it is selected
    ui->menuCapsuleActions->setEnabled(false);
    ui->menuImageActions->setEnabled(false);
    ui->menuRegionActions->setEnabled(false);
    ui->menuPaddingActions->setEnabled(false);
    ui->menuVolumeActions->setEnabled(false);
    ui->menuFileActions->setEnabled(false);
    ui->menuSectionActions->setEnabled(false);
    ui->menuStoreActions->setEnabled(false);
    ui->menuEntryActions->setEnabled(false);
    ui->actionInsertInto->setEnabled(false);
    ui->actionInsertBefore->setEnabled(false);
    ui->actionInsertAfter->setEnabled(false);
    ui->actionReplace->setEnabled(false);
    ui->actionReplaceBody->setEnabled(false);
    ui->actionReplaceWithImage->setEnabled(false);
    ui->actionTransplantBlock->setEnabled(false);
    ui->actionRemove->setEnabled(false);
    ui->actionErase->setEnabled(false);
    ui->actionRebuild->setEnabled(false);
    ui->actionExtract->setEnabled(false);
    ui->actionExtractBody->setEnabled(false);
    ui->actionExtractUncompressed->setEnabled(false);
    ui->actionHexView->setEnabled(!hexData.isEmpty());
    ui->actionBodyHexView->setEnabled(!virtualModel->hasEmptyBody(source));
    ui->actionUncompressedHexView->setEnabled(!virtualModel->hasEmptyUncompressedData(source));
    ui->actionGoToData->setEnabled(false);
    ui->actionCopyItemName->setEnabled(!virtualModel->name(source).isEmpty());
    ui->actionExpandItemRecursively->setEnabled(virtualModel->rowCount(source) > 0);
    ui->actionCollapseItemRecursively->setEnabled(virtualModel->rowCount(source) > 0);


    if (entry && entry->physicalSource.isValid()) {
        QSignalBlocker blocker(ui->structureTreeView->selectionModel());
        QItemSelection selection;
        const QModelIndex physical = entry->physicalSource;
        selection.select(physical, physical);
        if (physical.isValid()
            && model->type(physical) == Types::Capsule
            && model->subtype(physical) == Subtypes::AmiPfatCapsule) {
            for (int i = 0; i < model->rowCount(physical); i++) {
                const QModelIndex block = model->index(i, 0, physical);
                if (model->type(block) == Types::PfatBlock
                    && model->subtype(block) == Subtypes::PfatUpdateBlock
                    && !model->info(block).contains(UString("Backup: yes")))
                    selection.select(block, block);
            }
        }
        ui->structureTreeView->selectionModel()->select(
            selection, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        ui->structureTreeView->scrollTo(physical);
    }
}

// Expanding or collapsing a proxy row and every row below it, for the virtual tree's context menu
static void setExpandedRecursively(QTreeView* view, const QModelIndex & index, const bool expanded)
{
    if (!view || !index.isValid())
        return;
    view->setExpanded(index, expanded);
    for (int i = 0; i < view->model()->rowCount(index); i++)
        setExpandedRecursively(view, view->model()->index(i, 0, index), expanded);
}

void UEFITool::virtualContextMenu(const QPoint & position)
{
    if (!virtualTreeView || !virtualModel || !virtualProxy)
        return;
    const QModelIndex clicked = virtualTreeView->indexAt(position);
    if (!clicked.isValid())
        return;

    virtualTreeView->setCurrentIndex(clicked);
    const UModelIndex source = virtualProxy->mapToSource(clicked);

    // The same menu the physical item of this type has, with the actions that need the physical bytes disabled.
    // Extraction works on the virtual item, so the assembled image can still leave the tool
    QMenu menu(this);
    QMenu* physicalMenu = nullptr;
    switch (virtualModel->type(source)) {
        case Types::Capsule:                   physicalMenu = ui->menuCapsuleActions; break;
        case Types::Image:                     physicalMenu = ui->menuImageActions; break;
        case Types::Region:
        case Types::DirectoryRegion:
        case Types::PspFile:                   physicalMenu = ui->menuRegionActions; break;
        case Types::Padding:                   physicalMenu = ui->menuPaddingActions; break;
        case Types::Volume:                    physicalMenu = ui->menuVolumeActions; break;
        case Types::File:                      physicalMenu = ui->menuFileActions; break;
        case Types::Section:                   physicalMenu = ui->menuSectionActions; break;
        case Types::VssStore:
        case Types::Vss2Store:
        case Types::FdcStore:
        case Types::SysFStore:
        case Types::EvsaStore:
        case Types::FtwStore:
        case Types::PhoenixFlashMapStore:
        case Types::InsydeFlashDeviceMapStore:
        case Types::DellDvarStore:
        case Types::NvarGuidStore:
        case Types::CmdbStore:
        case Types::FptStore:
        case Types::CpdStore:
        case Types::BpdtStore:                 physicalMenu = ui->menuStoreActions; break;
        case Types::FreeSpace:                 break;
        default:                               physicalMenu = ui->menuEntryActions; break;
    }

    const bool hasFullData = !(virtualModel->hasEmptyHeader(source)
                               && virtualModel->hasEmptyBody(source)
                               && virtualModel->hasEmptyTail(source))
        || !virtualModel->hasEmptyUncompressedData(source);
    const bool hasBodyData = !virtualModel->hasEmptyBody(source);
    const bool hasUncompressedData = !virtualModel->hasEmptyUncompressedData(source);

    QHash<QAction*, QAction*> originals;
    if (physicalMenu) {
        const QList<QAction*> actions = physicalMenu->actions();
        for (QAction* action : actions) {
            if (!action || action->isSeparator()) {
                menu.addSeparator();
                continue;
            }
            QAction* clone = menu.addAction(action->text());
            bool enabled = action == ui->actionExtract
                || action == ui->actionExtractBody
                || action == ui->actionExtractUncompressed;
            if (action == ui->actionHexView)
                enabled = hasFullData;
            else if (action == ui->actionBodyHexView)
                enabled = hasBodyData;
            else if (action == ui->actionUncompressedHexView)
                enabled = hasUncompressedData;
            clone->setEnabled(enabled);
            originals.insert(clone, action);
        }
    }

    menu.addSeparator();
    QAction* copyName = menu.addAction(tr("Copy item name"));
    copyName->setEnabled(!virtualModel->name(source).isEmpty());
    QAction* expand = menu.addAction(tr("Expand item recursively"));
    expand->setEnabled(virtualModel->rowCount(source) > 0);
    QAction* collapse = menu.addAction(tr("Collapse item recursively"));
    collapse->setEnabled(virtualModel->rowCount(source) > 0);
    QAction* guide = menu.addAction(tr("UEFI Repair Guide for this item"));

    QAction* chosen = menu.exec(virtualTreeView->viewport()->mapToGlobal(position));
    if (!chosen)
        return;
    if (chosen == copyName) {
        QApplication::clipboard()->setText(virtualModel->name(source));
        return;
    }
    if (chosen == expand || chosen == collapse) {
        setExpandedRecursively(virtualTreeView, clicked, chosen == expand);
        return;
    }
    if (chosen == guide) {
        showRepairGuideForVirtualItem();
        return;
    }

    const QAction* original = originals.value(chosen);
    if (original == ui->actionExtract)
        extractVirtualItem(EXTRACT_MODE_AS_IS);
    else if (original == ui->actionExtractBody)
        extractVirtualItem(EXTRACT_MODE_BODY);
    else if (original == ui->actionExtractUncompressed)
        extractVirtualItem(EXTRACT_MODE_UNCOMPRESSED);
    else if (original == ui->actionHexView)
        hexView();
    else if (original == ui->actionBodyHexView)
        bodyHexView();
    else if (original == ui->actionUncompressedHexView)
        uncompressedHexView();
}

void UEFITool::extractVirtualItem(const UINT8 mode)
{
    if (!virtualTreeView || !virtualModel || !virtualProxy)
        return;
    const UModelIndex index = virtualProxy->mapToSource(virtualTreeView->currentIndex());
    if (!index.isValid())
        return;

    UByteArray data;
    if (mode == EXTRACT_MODE_AS_IS)
        data = virtualModel->full(index);
    else if (mode == EXTRACT_MODE_BODY)
        data = virtualModel->body(index);
    else if (mode == EXTRACT_MODE_UNCOMPRESSED)
        data = virtualModel->uncompressedData(index);
    // A derived image has no bytes of its own, only the assembled ones
    if (data.isEmpty())
        data = virtualModel->uncompressedData(index);
    if (data.isEmpty())
        return;

    UString name = virtualModel->name(index);
    if (!virtualModel->text(index).isEmpty())
        name += UString("_") + virtualModel->text(index);

    QString fileName = QFileDialog::getSaveFileName(this, tr("Extract virtual item"),
                                                    QDir(currentDir).filePath(name + UString(".bin")),
                                                    tr("Firmware images (*.bin *.rom *.fd *.cap);;All files (*)"));
    if (fileName.isEmpty())
        return;

    QFile file(fileName);
    if (!file.open(QIODevice::WriteOnly)) {
        QMessageBox::critical(this, tr("Extraction failed"), file.errorString());
        return;
    }
    file.write(reinterpret_cast<const char*>(data.constData()), data.size());
    file.close();
}

void UEFITool::showRepairGuideForVirtualItem()
{
    if (!virtualTreeView || !virtualModel || !virtualProxy)
        return;
    const UModelIndex index = virtualProxy->mapToSource(virtualTreeView->currentIndex());
    RepairGuideDialog dialog(this);
    if (index.isValid()) {
        const RepairGuideTopic* topic = repairGuideTopicForItem(*virtualModel, index);
        if (topic)
            dialog.showTopic(topic->id);
    }
    dialog.exec();
}

void UEFITool::search()
{
    QSettings settings(this);
    searchDialog->restoreGeometry(settings.value("searchDialog/geometry").toByteArray());
    searchDialog->ui->tabWidget->setCurrentIndex(settings.value("searchDialog/currentScopeMode").toInt());
    UINT8 mode = settings.value("searchDialog/hexScopeMode", SEARCH_MODE_ALL).toUInt();
    searchDialog->ui->hexScopeHeaderRadioButton->setChecked(mode <= SEARCH_MODE_HEADER);
    searchDialog->ui->hexScopeBodyRadioButton->setChecked(mode == SEARCH_MODE_BODY);
    searchDialog->ui->hexScopeFullRadioButton->setChecked(mode >= SEARCH_MODE_ALL);
    mode = settings.value("searchDialog/guidScopeMode", SEARCH_MODE_HEADER).toUInt();
    searchDialog->ui->guidScopeHeaderRadioButton->setChecked(mode <= SEARCH_MODE_HEADER);
    searchDialog->ui->guidScopeBodyRadioButton->setChecked(mode == SEARCH_MODE_BODY);
    searchDialog->ui->guidScopeFullRadioButton->setChecked(mode >= SEARCH_MODE_ALL);
    mode = settings.value("searchDialog/textScopeMode", SEARCH_MODE_ALL).toUInt();
    searchDialog->ui->textScopeHeaderRadioButton->setChecked(mode == SEARCH_MODE_HEADER);
    searchDialog->ui->textScopeBodyRadioButton->setChecked(mode == SEARCH_MODE_BODY);
    searchDialog->ui->textScopeFullRadioButton->setChecked(mode == SEARCH_MODE_ALL);
    searchDialog->ui->textScopeInfoRadioButton->setChecked(mode == SEARCH_MODE_INFO);
    searchDialog->ui->textUnicodeCheckBox->setChecked(settings.value("searchDialog/textUnicode", true).toBool());
    searchDialog->ui->textCaseSensitiveCheckBox->setChecked(
        settings.value("searchDialog/textCaseSensitive", false).toBool());

    if (searchDialog->exec() != QDialog::Accepted)
        return;

    settings.setValue("searchDialog/geometry", searchDialog->saveGeometry());
    settings.setValue("searchDialog/currentScopeMode", searchDialog->ui->tabWidget->currentIndex());
    if (searchDialog->ui->hexScopeHeaderRadioButton->isChecked())
        mode = SEARCH_MODE_HEADER;
    else if (searchDialog->ui->hexScopeBodyRadioButton->isChecked())
        mode = SEARCH_MODE_BODY;
    else
        mode = SEARCH_MODE_ALL;
    settings.setValue("searchDialog/hexScopeMode", mode);
    if (searchDialog->ui->guidScopeHeaderRadioButton->isChecked())
        mode = SEARCH_MODE_HEADER;
    else if (searchDialog->ui->guidScopeBodyRadioButton->isChecked())
        mode = SEARCH_MODE_BODY;
    else
        mode = SEARCH_MODE_ALL;
    settings.setValue("searchDialog/guidScopeMode", mode);
    if (searchDialog->ui->textScopeHeaderRadioButton->isChecked())
        mode = SEARCH_MODE_HEADER;
    else if (searchDialog->ui->textScopeBodyRadioButton->isChecked())
        mode = SEARCH_MODE_BODY;
    else if (searchDialog->ui->textScopeInfoRadioButton->isChecked())
        mode = SEARCH_MODE_INFO;
    else
        mode = SEARCH_MODE_ALL;
    settings.setValue("searchDialog/textScopeMode", mode);
    settings.setValue("searchDialog/textUnicode", searchDialog->ui->textUnicodeCheckBox->isChecked());
    settings.setValue("searchDialog/textCaseSensitive", searchDialog->ui->textCaseSensitiveCheckBox->isChecked());

    int index = searchDialog->ui->tabWidget->currentIndex();
    if (index == 0) { // Hex pattern
        searchDialog->ui->hexEdit->setFocus();
        QByteArray pattern = searchDialog->ui->hexEdit->text().toLatin1().replace(" ", "");
        if (pattern.isEmpty())
            return;
        UINT8 mode;
        if (searchDialog->ui->hexScopeHeaderRadioButton->isChecked())
            mode = SEARCH_MODE_HEADER;
        else if (searchDialog->ui->hexScopeBodyRadioButton->isChecked())
            mode = SEARCH_MODE_BODY;
        else
            mode = SEARCH_MODE_ALL;
        ffsFinder->findHexPattern(pattern, mode);
        showFinderMessages();
    }
    else if (index == 1) { // GUID
        searchDialog->ui->guidEdit->setFocus();
        searchDialog->ui->guidEdit->setCursorPosition(0);
        QByteArray pattern = searchDialog->ui->guidEdit->text().toLatin1();
        if (pattern.isEmpty())
            return;
        UINT8 mode;
        if (searchDialog->ui->guidScopeHeaderRadioButton->isChecked())
            mode = SEARCH_MODE_HEADER;
        else if (searchDialog->ui->guidScopeBodyRadioButton->isChecked())
            mode = SEARCH_MODE_BODY;
        else
            mode = SEARCH_MODE_ALL;
        ffsFinder->findGuidPattern(pattern, mode);
        showFinderMessages();
    }
    else if (index == 2) { // Text string
        searchDialog->ui->textEdit->setFocus();
        QString pattern = searchDialog->ui->textEdit->text();
        if (pattern.isEmpty())
            return;
        UINT8 mode;
        if (searchDialog->ui->textScopeHeaderRadioButton->isChecked())
            mode = SEARCH_MODE_HEADER;
        else if (searchDialog->ui->textScopeBodyRadioButton->isChecked())
            mode = SEARCH_MODE_BODY;
        else if (searchDialog->ui->textScopeInfoRadioButton->isChecked())
            mode = SEARCH_MODE_INFO;
        else
            mode = SEARCH_MODE_ALL;
        ffsFinder->findTextPattern(pattern, mode, searchDialog->ui->textUnicodeCheckBox->isChecked(),
                                   (Qt::CaseSensitivity)searchDialog->ui->textCaseSensitiveCheckBox->isChecked());
        showFinderMessages();
    }
}

void UEFITool::applyHexPatch(const QModelIndex & index, const UINT8 mode)
{
    UByteArray patched = hexViewDialog->patchedData();
    if (patched.isEmpty())
        return;

    ffsOps->clearMessages();
    const USTATUS result = ffsOps->replace(index, patched, mode);
    if (result) {
        QMessageBox::critical(this, tr("Applying the patch failed"), errorCodeToUString(result), QMessageBox::Ok);
        return;
    }

    const QModelIndex replaced = ffsOps->getLastReplacement();
    if (replaced.isValid()) {
        ui->structureTreeView->setCurrentIndex(replaced);
        ui->structureTreeView->scrollTo(replaced, QAbstractItemView::PositionAtCenter);
    }
    ui->statusBar->showMessage(tr("Patched, the image is ready to be saved"), 5000);
    imageEdited = true;
    updateWindowTitle();
    scheduleVirtualRefresh();
}

// The item the hex actions open: the last selected tree, because the Virtual view is read-only but its items
// still have bytes to show
UModelIndex UEFITool::activeHexViewIndex(bool & virtualItem)
{
    virtualItem = false;
    if (virtualViewActive && virtualTreeView && virtualProxy) {
        const QModelIndex current = virtualTreeView->currentIndex();
        if (current.isValid()) {
            virtualItem = true;
            return virtualProxy->mapToSource(current);
        }
    }
    return ui->structureTreeView->selectionModel()->currentIndex();
}

void UEFITool::hexView()
{
    bool virtualItem = false;
    const QModelIndex index = activeHexViewIndex(virtualItem);
    if (!index.isValid())
        return;

    const TreeModel* indexModel = static_cast<const TreeModel*>(index.model());
    const UINT8 type = indexModel->type(index);
    const bool canPatch = !virtualItem
        && (type == Types::Volume || type == Types::File || type == Types::Section || type == Types::Region);
    hexViewDialog->setItem(index, HexViewDialog::HexViewType::fullHexView, canPatch);
    if (hexViewDialog->exec() == QDialog::Accepted && hexViewDialog->patchApplied())
        applyHexPatch(index, hexViewDialog->patchMode());
}

void UEFITool::bodyHexView()
{
    bool virtualItem = false;
    const QModelIndex index = activeHexViewIndex(virtualItem);
    if (!index.isValid())
        return;

    const TreeModel* indexModel = static_cast<const TreeModel*>(index.model());
    const UINT8 type = indexModel->type(index);
    const bool canPatch = !virtualItem && (type == Types::Volume || type == Types::File || type == Types::Section);
    hexViewDialog->setItem(index, HexViewDialog::HexViewType::bodyHexView, canPatch);
    if (hexViewDialog->exec() == QDialog::Accepted && hexViewDialog->patchApplied())
        applyHexPatch(index, hexViewDialog->patchMode());
}

void UEFITool::uncompressedHexView()
{
    bool virtualItem = false;
    const QModelIndex index = activeHexViewIndex(virtualItem);
    if (!index.isValid())
        return;

    hexViewDialog->setItem(index, HexViewDialog::HexViewType::uncompressedHexView);
    hexViewDialog->exec();
}

void UEFITool::goToBase()
{
    goToBaseDialog->ui->hexSpinBox->setFocus();
    goToBaseDialog->ui->hexSpinBox->selectAll();
    if (goToBaseDialog->exec() != QDialog::Accepted)
        return;

    UINT32 offset = (UINT32)goToBaseDialog->ui->hexSpinBox->value();
    QModelIndex index = model->findByBase(offset);
    if (index.isValid()) {
        ui->structureTreeView->scrollTo(index, QAbstractItemView::PositionAtCenter);
        ui->structureTreeView->selectionModel()->select(
            index, QItemSelectionModel::Select | QItemSelectionModel::Rows | QItemSelectionModel::Clear);
    }
}

void UEFITool::goToAddress()
{
    goToAddressDialog->ui->hexSpinBox->setFocus();
    goToAddressDialog->ui->hexSpinBox->selectAll();
    goToAddressDialog->ui->bankComboBox->clear();

    UINT32 address;
    QModelIndex index;
    auto indexesAddressDiffs = ffsParser->getIndexesAddressDiffs();
    if (indexesAddressDiffs.size() < 2) {
        goToAddressDialog->ui->bankLabel->setVisible(false);
        goToAddressDialog->ui->bankComboBox->setVisible(false);
        if (goToAddressDialog->exec() != QDialog::Accepted)
            return;

        address = (UINT32)goToAddressDialog->ui->hexSpinBox->value();
        index = model->findByBase(address - (UINT32)ffsParser->getAddressDiff());
    }
    else {
        for (size_t i = 0; i < indexesAddressDiffs.size(); i++) {
            index = indexesAddressDiffs.at(i).first;
            goToAddressDialog->ui->bankComboBox->addItem(
                model->name(model->parent(index)) + " / " + model->name(index));
        }
        goToAddressDialog->ui->bankLabel->setVisible(true);
        goToAddressDialog->ui->bankComboBox->setVisible(true);
        if (goToAddressDialog->exec() != QDialog::Accepted)
            return;

        int selected = goToAddressDialog->ui->bankComboBox->currentIndex();
        address = (UINT32)goToAddressDialog->ui->hexSpinBox->value();
        index = model->findByBase((UINT32)(address - indexesAddressDiffs.at(selected).second),
                                  indexesAddressDiffs.at(selected).first);
    }

    if (index.isValid()) {
        ui->structureTreeView->scrollTo(index, QAbstractItemView::PositionAtCenter);
        ui->structureTreeView->selectionModel()->select(
            index, QItemSelectionModel::Select | QItemSelectionModel::Rows | QItemSelectionModel::Clear);
    }
}

void UEFITool::goToData()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid()
        || model->type(index) != Types::NvarEntry
        || model->subtype(index) != Subtypes::LinkNvarEntry)
        return;

    // Get parent
    QModelIndex parent = model->parent(index);

    for (int i = index.row(); i < model->rowCount(parent); i++) {
        NVAR_ENTRY_PARSING_DATA pdata;
        if (!model->parsingData(index, pdata))
            continue;

        UINT32 offset = model->offset(index);
        if (pdata.next == 0xFFFFFF) {
            ui->structureTreeView->scrollTo(index, QAbstractItemView::PositionAtCenter);
            ui->structureTreeView->selectionModel()->select(
                index, QItemSelectionModel::Select | QItemSelectionModel::Rows | QItemSelectionModel::Clear);
        }

        for (int j = i + 1; j < model->rowCount(parent); j++) {
            QModelIndex currentIndex = parent.model()->index(j, 0, parent);

            if (model->hasEmptyParsingData(currentIndex))
                continue;

            if (model->offset(currentIndex) == offset + pdata.next) {
                index = currentIndex;
                break;
            }
        }
    }
}

void UEFITool::insert(const UINT8 mode)
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    UModelIndex volume;
    UModelIndex reference;
    if (mode == CREATE_MODE_PREPEND) {
        if (model->type(index) != Types::Volume) {
            QMessageBox::critical(this, tr("Insert failed"), tr("Select a volume to insert a file into"),
                                  QMessageBox::Ok);
            return;
        }
        volume = index;
    }
    else {
        if (model->type(index) != Types::File
            || !index.parent().isValid()
            || model->type(index.parent()) != Types::Volume) {
            QMessageBox::critical(this, tr("Insert failed"),
                                  tr("Select a file in a volume to insert before or after it"), QMessageBox::Ok);
            return;
        }
        volume = index.parent();
        reference = index;
    }

    const QString path = QFileDialog::getOpenFileName(this, tr("Select the FFS file to insert"), extractDir,
                                                      tr("FFS files (*.ffs *.bin *.rom *.fd);;All files (*)"));
    if (path.isEmpty())
        return;
    QFile inputFile(path);
    if (!inputFile.open(QFile::ReadOnly)) {
        QMessageBox::critical(this, tr("Insert failed"), tr("Can't open the file to insert"), QMessageBox::Ok);
        return;
    }
    const QByteArray bytes = inputFile.readAll();
    inputFile.close();
    if (bytes.isEmpty()) {
        QMessageBox::critical(this, tr("Insert failed"), tr("The file to insert is empty"), QMessageBox::Ok);
        return;
    }

    UByteArray data(bytes.constData(), bytes.size());
    ffsOps->clearMessages();
    const USTATUS result = ffsOps->insertFile(volume, data, mode, reference);
    if (result) {
        QMessageBox::critical(this, tr("Insert failed"), errorCodeToUString(result), QMessageBox::Ok);
        return;
    }

    extractDir = QFileInfo(path).absolutePath();
    const QModelIndex inserted = ffsOps->getLastReplacement();
    if (inserted.isValid()) {
        ui->structureTreeView->setCurrentIndex(inserted);
        ui->structureTreeView->scrollTo(inserted, QAbstractItemView::PositionAtCenter);
    }
    ui->statusBar->showMessage(tr("Inserted, the volume free space absorbed it"), 5000);
    imageEdited = true;
    updateWindowTitle();
    scheduleVirtualRefresh();
}

void UEFITool::insertInto()
{
    insert(CREATE_MODE_PREPEND);
}

void UEFITool::insertBefore()
{
    insert(CREATE_MODE_BEFORE);
}

void UEFITool::insertAfter()
{
    insert(CREATE_MODE_AFTER);
}

void UEFITool::replaceAsIs()
{
    replace(REPLACE_MODE_AS_IS);
}

void UEFITool::replaceBody()
{
    replace(REPLACE_MODE_BODY);
}

void UEFITool::replaceWithImage()
{
    QModelIndex target = ui->structureTreeView->selectionModel()->currentIndex();
    if (!target.isValid())
        return;
    const UINT8 targetType = model->type(target);
    if (targetType != Types::Volume
        && targetType != Types::File
        && targetType != Types::Section
        && targetType != Types::Region) {
        QMessageBox::critical(this, tr("Replacement failed"), tr("This item can't be replaced"), QMessageBox::Ok);
        return;
    }

    const QString path = QFileDialog::getOpenFileName(
        this, tr("Select the image to copy from"), openImageDir,
        tr("Firmware images (*.bin *.rom *.fd *.cap *.scap *.bio *.wph *.dec);;All files (*)"));
    if (path.isEmpty())
        return;
    QFile inputFile(path);
    if (!inputFile.open(QFile::ReadOnly)) {
        QMessageBox::critical(this, tr("Replacement failed"), tr("Can't open the donor image"), QMessageBox::Ok);
        return;
    }
    const QByteArray bytes = inputFile.readAll();
    inputFile.close();

    TreeModel donorModel;
    FfsParser donorParser(&donorModel);
    (void)donorParser.parse(UByteArray(bytes.constData(), bytes.size()));
    if (donorModel.rowCount() == 0) {
        QMessageBox::critical(this, tr("Replacement failed"),
                              tr("The donor image could not be parsed, or holds no items"), QMessageBox::Ok);
        return;
    }

    QDialog dialog(this);
    dialog.setWindowTitle(tr("Copy an item from %1").arg(QFileInfo(path).fileName()));
    QVBoxLayout* layout = new QVBoxLayout(&dialog);
    QTreeView* donorTree = new QTreeView(&dialog);
    donorTree->setModel(&donorModel);
    donorTree->setSelectionBehavior(QAbstractItemView::SelectRows);
    donorTree->setSelectionMode(QAbstractItemView::SingleSelection);
    donorTree->setEditTriggers(QAbstractItemView::NoEditTriggers);
    donorTree->setUniformRowHeights(true);
    donorTree->setAlternatingRowColors(true);
    donorTree->expandToDepth(1);
    layout->addWidget(donorTree);
    QLabel* hint = new QLabel(
        tr("Choose a %1 to copy. Items of another kind are not accepted.").arg(itemTypeToUString(targetType)),
        &dialog);
    layout->addWidget(hint);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    QPushButton* okButton = buttons->button(QDialogButtonBox::Ok);
    okButton->setEnabled(false);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(donorTree->selectionModel(), &QItemSelectionModel::currentChanged, &dialog,
            [&donorModel, targetType, okButton](const QModelIndex & current, const QModelIndex &) {
                okButton->setEnabled(current.isValid() && donorModel.type(current) == targetType);
            });
    layout->addWidget(buttons);
    dialog.resize(760, 520);
    if (dialog.exec() != QDialog::Accepted)
        return;

    const UModelIndex source = donorTree->currentIndex();
    if (!source.isValid() || donorModel.type(source) != targetType)
        return;

    // The GUID or kind can differ even when the item type matches, and a technician should see that first
    if (donorModel.subtype(source) != model->subtype(target)) {
        const QMessageBox::StandardButton answer = QMessageBox::warning(
            this, tr("Different item kind"),
            tr("The donor item is \"%1\" (%2), the target is \"%3\" (%4).\n\nCopy it anyway?")
                .arg(donorModel.name(source))
                .arg(itemSubtypeToUString(donorModel.type(source), donorModel.subtype(source)))
                .arg(model->name(target))
                .arg(itemSubtypeToUString(model->type(target), model->subtype(target))),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (answer != QMessageBox::Yes)
            return;
    }

    ffsOps->clearMessages();
    const USTATUS result = ffsOps->replaceWithItem(target, donorModel, source);
    if (result) {
        QMessageBox::critical(this, tr("Replacement failed"), errorCodeToUString(result), QMessageBox::Ok);
        return;
    }

    const QModelIndex replaced = ffsOps->getLastReplacement();
    if (replaced.isValid()) {
        ui->structureTreeView->setCurrentIndex(replaced);
        ui->structureTreeView->scrollTo(replaced, QAbstractItemView::PositionAtCenter);
    }
    ui->statusBar->showMessage(
        tr("Copied from %1, the image is ready to be saved").arg(QFileInfo(path).fileName()), 5000);
    imageEdited = true;
    updateWindowTitle();
    scheduleVirtualRefresh();
}

void UEFITool::transplantBlock()
{
    const QModelIndex target = ui->structureTreeView->selectionModel()->currentIndex();
    if (!target.isValid())
        return;
    const UINT8 targetType = model->type(target);
    const UINT8 targetSubtype = model->subtype(target);
    const bool transplantable = targetType == Types::Padding
        || (targetType == Types::Region
            && (targetSubtype == Subtypes::GbeRegion || targetSubtype == Subtypes::EcRegion));
    if (!transplantable) {
        QMessageBox::critical(this, tr("Transplant failed"),
                              tr("A GbE region, EC region or padding block can be transplanted"), QMessageBox::Ok);
        return;
    }

    const QString path = QFileDialog::getOpenFileName(
        this, tr("Select the image to transplant from"), openImageDir,
        tr("Firmware images (*.bin *.rom *.fd *.cap *.scap *.bio *.wph *.dec);;All files (*)"));
    if (path.isEmpty())
        return;
    QFile inputFile(path);
    if (!inputFile.open(QFile::ReadOnly)) {
        QMessageBox::critical(this, tr("Transplant failed"), tr("Can't open the donor image"), QMessageBox::Ok);
        return;
    }
    const QByteArray bytes = inputFile.readAll();
    inputFile.close();

    TreeModel donorModel;
    FfsParser donorParser(&donorModel);
    (void)donorParser.parse(UByteArray(bytes.constData(), bytes.size()));
    if (donorModel.rowCount() == 0) {
        QMessageBox::critical(this, tr("Transplant failed"),
                              tr("The donor image could not be parsed, or holds no items"), QMessageBox::Ok);
        return;
    }

    QDialog dialog(this);
    dialog.setWindowTitle(tr("Transplant from %1").arg(QFileInfo(path).fileName()));
    QVBoxLayout* layout = new QVBoxLayout(&dialog);
    QTreeView* donorTree = new QTreeView(&dialog);
    donorTree->setModel(&donorModel);
    donorTree->setSelectionBehavior(QAbstractItemView::SelectRows);
    donorTree->setSelectionMode(QAbstractItemView::SingleSelection);
    donorTree->setEditTriggers(QAbstractItemView::NoEditTriggers);
    donorTree->setUniformRowHeights(true);
    donorTree->setAlternatingRowColors(true);
    donorTree->expandToDepth(1);
    layout->addWidget(donorTree);
    QLabel* hint =
        new QLabel(tr("Choose the %1 to transplant. A GbE NVM gets both banks and its checksum repaired.")
                       .arg(itemSubtypeToUString(targetType, targetSubtype)),
                   &dialog);
    layout->addWidget(hint);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    QPushButton* okButton = buttons->button(QDialogButtonBox::Ok);
    okButton->setEnabled(false);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(donorTree->selectionModel(), &QItemSelectionModel::currentChanged, &dialog,
            [&donorModel, targetType, targetSubtype, okButton](const QModelIndex & current, const QModelIndex &) {
                okButton->setEnabled(current.isValid()
                                     && donorModel.type(current) == targetType
                                     && donorModel.subtype(current) == targetSubtype);
            });
    layout->addWidget(buttons);
    dialog.resize(760, 520);
    if (dialog.exec() != QDialog::Accepted)
        return;

    const UModelIndex source = donorTree->currentIndex();
    if (!source.isValid())
        return;

    const auto offsetText = [](const TreeModel & tree, const UModelIndex & index) {
        return tree.compressed(index) ? QStringLiteral("decompressed") : usprintf("%08Xh", tree.base(index));
    };
    const QString targetOffset = offsetText(*model, target);
    const QString sourceOffset = offsetText(donorModel, source);

    ffsOps->clearMessages();
    const USTATUS result = ffsOps->transplantBlock(target, donorModel, source);
    if (result) {
        QMessageBox::critical(this, tr("Transplant failed"), errorCodeToUString(result), QMessageBox::Ok);
        return;
    }

    const QModelIndex replaced = ffsOps->getLastReplacement();
    if (replaced.isValid()) {
        ui->structureTreeView->setCurrentIndex(replaced);
        ui->structureTreeView->scrollTo(replaced, QAbstractItemView::PositionAtCenter);
    }
    ui->statusBar->showMessage(tr("Transplanted %1 at %2 from %3 at %4")
                                   .arg(itemSubtypeToUString(targetType, targetSubtype))
                                   .arg(targetOffset)
                                   .arg(QFileInfo(path).fileName())
                                   .arg(sourceOffset),
                               8000);
    imageEdited = true;
    updateWindowTitle();
    scheduleVirtualRefresh();
}

void UEFITool::replace(const UINT8 mode)
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    const UINT8 type = model->type(index);
    if (type != Types::File && type != Types::Section && type != Types::Volume && type != Types::Region) {
        QMessageBox::critical(this, tr("Replacement failed"), tr("This item can't be replaced"), QMessageBox::Ok);
        return;
    }

    const QString path =
        QFileDialog::getOpenFileName(this, tr("Select the replacement file"), extractDir, tr("All files (*)"));
    if (path.isEmpty())
        return;
    QFile inputFile(path);
    if (!inputFile.open(QFile::ReadOnly)) {
        QMessageBox::critical(this, tr("Replacement failed"), tr("Can't open the replacement file"),
                              QMessageBox::Ok);
        return;
    }
    QByteArray data = inputFile.readAll();
    inputFile.close();
    if (data.isEmpty()) {
        QMessageBox::critical(this, tr("Replacement failed"), tr("The replacement file is empty"),
                              QMessageBox::Ok);
        return;
    }

    UByteArray replacement(data.constData(), data.size());
    ffsOps->clearMessages();
    const USTATUS result = ffsOps->replace(index, replacement, mode);
    if (result) {
        QMessageBox::critical(this, tr("Replacement failed"), errorCodeToUString(result), QMessageBox::Ok);
        return;
    }

    extractDir = QFileInfo(path).absolutePath();
    const QModelIndex replaced = ffsOps->getLastReplacement();
    if (replaced.isValid()) {
        ui->structureTreeView->setCurrentIndex(replaced);
        ui->structureTreeView->scrollTo(replaced, QAbstractItemView::PositionAtCenter);
    }
    ui->statusBar->showMessage(tr("Replaced, the image is ready to be saved"), 5000);
    imageEdited = true;
    updateWindowTitle();
    scheduleVirtualRefresh();
}

void UEFITool::rebuild()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    ffsOps->clearMessages();
    const USTATUS result = ffsOps->rebuild(index);
    if (result) {
        QMessageBox::critical(this, tr("Rebuild failed"), errorCodeToUString(result), QMessageBox::Ok);
        return;
    }
    ui->statusBar->showMessage(tr("Marked for rebuilding"), 5000);
    imageEdited = true;
    updateWindowTitle();
    scheduleVirtualRefresh();
}

void UEFITool::remove()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    ffsOps->clearMessages();
    const USTATUS result = ffsOps->remove(index);
    if (result) {
        QMessageBox::critical(this, tr("Remove failed"), errorCodeToUString(result), QMessageBox::Ok);
        return;
    }
    ui->statusBar->showMessage(tr("Removed from the image"), 5000);
    imageEdited = true;
    updateWindowTitle();
    scheduleVirtualRefresh();
}

void UEFITool::extractAsIs()
{
    extract(EXTRACT_MODE_AS_IS);
}

void UEFITool::extractBody()
{
    extract(EXTRACT_MODE_BODY);
}

void UEFITool::extractUncompressed()
{
    extract(EXTRACT_MODE_UNCOMPRESSED);
}

void UEFITool::eraseItem()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    ffsOps->clearMessages();
    const USTATUS result = ffsOps->erase(index);
    if (result) {
        QMessageBox::critical(this, tr("Erase failed"), errorCodeToUString(result), QMessageBox::Ok);
        return;
    }
    ui->statusBar->showMessage(tr("Erased in place, the sizes and offsets are kept"), 5000);
    imageEdited = true;
    updateWindowTitle();
    scheduleVirtualRefresh();
}

void UEFITool::extract(const UINT8 mode)
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    QByteArray extracted;
    QString name;
    USTATUS result = ffsOps->extract(index, name, extracted, mode);
    if (result) {
        QMessageBox::critical(this, tr("Extraction failed"), errorCodeToUString(result), QMessageBox::Ok);
        return;
    }

    name = QDir::toNativeSeparators(extractDir + QDir::separator() + name);

    //ui->statusBar->showMessage(name);

    UINT8 type = model->type(index);
    UINT8 subtype = model->subtype(index);
    QString path;
    if (mode == EXTRACT_MODE_AS_IS) {
        switch (type) {
            case Types::Capsule:
                path = QFileDialog::getSaveFileName(this, tr("Save capsule to file"), name + ".cap",
                                                    tr("Capsule files (*.cap *.bin);;All files (*)"));
                break;
            case Types::Image:
                path = QFileDialog::getSaveFileName(this, tr("Save image to file"), name + ".rom",
                                                    tr("Image files (*.rom *.bin);;All files (*)"));
                break;
            case Types::Region:
            case Types::DirectoryRegion:
                path = QFileDialog::getSaveFileName(this, tr("Save region to file"), name + ".rgn",
                                                    tr("Region files (*.rgn *.bin);;All files (*)"));
                break;
            case Types::Padding:
                path = QFileDialog::getSaveFileName(this, tr("Save padding to file"), name + ".pad",
                                                    tr("Padding files (*.pad *.bin);;All files (*)"));
                break;
            case Types::Volume:
                path = QFileDialog::getSaveFileName(this, tr("Save volume to file"), name + ".vol",
                                                    tr("Volume files (*.vol *.bin);;All files (*)"));
                break;
            case Types::File:
                path = QFileDialog::getSaveFileName(this, tr("Save FFS file to file"), name + ".ffs",
                                                    tr("FFS files (*.ffs *.bin);;All files (*)"));
                break;
            case Types::Section:
                path = QFileDialog::getSaveFileName(this, tr("Save section to file"), name + ".sct",
                                                    tr("Section files (*.sct *.bin);;All files (*)"));
                break;
            case Types::AcpiTable:
                path = QFileDialog::getSaveFileName(this, tr("Save ACPI table to file"),
                                                    name + (subtype == Subtypes::AmlAcpiTable ? ".aml" : ".dat"),
                                                    tr("ACPI table files (*.aml *.dat *.bin);;All files (*)"));
                break;
            case Types::ExecutableImage:
                path =
                    QFileDialog::getSaveFileName(this, tr("Save executable image to file"),
                                                 name + (subtype == Subtypes::TeExecutableImage ? ".te" : ".efi"),
                                                 tr("Executable image files (*.efi *.te *.bin);;All files (*)"));
                break;
            default:
                path = QFileDialog::getSaveFileName(this, tr("Save object to file"), name + ".bin",
                                                    tr("Binary files (*.bin);;All files (*)"));
        }
    }
    else if (mode == EXTRACT_MODE_BODY) {
        switch (type) {
            case Types::Capsule:
                path = QFileDialog::getSaveFileName(this, tr("Save capsule body to image file"), name + ".rom",
                                                    tr("Image files (*.rom *.bin);;All files (*)"));
                break;
            case Types::Volume:
                path = QFileDialog::getSaveFileName(this, tr("Save volume body to file"), name + ".vbd",
                                                    tr("Volume body files (*.vbd *.bin);;All files (*)"));
                break;
            case Types::File:
                path = QFileDialog::getSaveFileName(this, tr("Save FFS file body to file"), name + ".fbd",
                                                    tr("FFS file body files (*.fbd *.bin);;All files (*)"));
                break;
            case Types::Section:
                if (subtype == EFI_SECTION_FIRMWARE_VOLUME_IMAGE) {
                    path =
                        QFileDialog::getSaveFileName(this, tr("Save section body to volume file"), name + ".vol",
                                                     tr("Volume files (*.vol *.bin);;All files (*)"));
                    break;
                }
                else if (subtype == EFI_SECTION_PE32 || subtype == EFI_SECTION_TE || subtype == EFI_SECTION_PIC) {
                    path = QFileDialog::getSaveFileName(this, tr("Save section body to EFI executable file"),
                                                        name + ".efi",
                                                        tr("EFI executable files (*.efi *.bin);;All files (*)"));
                    break;
                }
            default:
                path = QFileDialog::getSaveFileName(this, tr("Save object body to file"), name + ".bin",
                                                    tr("Binary files (*.bin);;All files (*)"));
        }
    }
    else
        path = QFileDialog::getSaveFileName(this, tr("Save object to file"), name + ".bin",
                                            tr("Binary files (*.bin);;All files (*)"));

    if (path.trimmed().isEmpty())
        return;

    QFile outputFile;
    outputFile.setFileName(path);
    if (!outputFile.open(QFile::WriteOnly)) {
        QMessageBox::critical(this, tr("Extraction failed"), tr("Can't open output file for rewriting"),
                              QMessageBox::Ok);
        return;
    }
    outputFile.resize(0);
    outputFile.write(extracted);
    outputFile.close();

    extractDir = QFileInfo(path).absolutePath();
}

void UEFITool::about()
{
    QMessageBox::about(
        this, tr("About %1").arg(tr(PROGRAM_NAME)),
        tr("<b>%1 %2.</b><br><br>"
           "Copyright (c) 2013-2026, Nikolaj (<b>CodeRush</b>) Schlej, Vitaly (<b>vit9696</b>) Cheptsov, <a href=https://github.com/LongSoft/UEFITool/graphs/contributors>et al</a>.<br><br>"
           "Program icon made by <a href=https://www.behance.net/alzhidkov>Alexander Zhidkov</a>.<br><br>"
           "GUI uses QHexView made by <a href=https://github.com/Dax89>Antonio Davide</a>.<br>"
           "Qt-less engine uses Bstrlib made by <a href=https://github.com/websnarf>Paul Hsieh</a>.<br>"
           "Engine uses Tiano compression code made by <a href=https://github.com/tianocore>TianoCore developers</a>.<br>"
           "Engine uses LZMA compression code made by <a href=https://www.7-zip.org/sdk.html>Igor Pavlov</a>.<br>"
           "Engine uses zlib compression code made by <a href=https://github.com/madler>Mark Adler</a>.<br>"
           "Engine uses LibTomCrypt hashing code made by <a href=https://github.com/libtom>LibTom developers</a>.<br>"
           "Engine uses KaitaiStruct runtime made by <a href=https://github.com/kaitai-io>Kaitai team</a>.<br><br>"
           "The program is dedicated to <b>RevoGirl</b>. Rest in peace, young genius.<br><br>"
           "The program and the accompanying materials are licensed and made available under the terms and conditions of the BSD-2-Clause License.<br>"
           "The full text of the license may be found at <a href=https://opensource.org/licenses/BSD-2-Clause>OpenSource.org</a>.<br><br>"
           "<b>THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN \"AS IS\" BASIS, "
           "WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, "
           "EITHER EXPRESS OR IMPLIED.</b>"
           "")
            .arg(tr(PROGRAM_NAME))
            .arg(version));
}

void UEFITool::aboutQt()
{
    QMessageBox::aboutQt(this, tr("About Qt"));
}

void UEFITool::showRepairGuide()
{
    RepairGuideDialog dialog(this);
    dialog.exec();
}

void UEFITool::showRepairGuideForItem()
{
    RepairGuideDialog dialog(this);
    const QModelIndex index = ui->structureTreeView->currentIndex();
    if (model && index.isValid()) {
        const RepairGuideTopic* topic = repairGuideTopicForItem(*model, index);
        if (topic)
            dialog.showTopic(topic->id);
    }
    dialog.exec();
}

void UEFITool::exit()
{
    QCoreApplication::exit(0);
}

// Parse the built bytes again and check what the parser makes of them. The tree is the answer the builder was
// asked for, so a parse failure, an invariant violation or an item count that differs means the edit broke it
bool UEFITool::verifyBuiltImage(const UByteArray & image, QString & failure)
{
    TreeModel verifyModel;
    FfsParser verifyParser(&verifyModel);
    const USTATUS status = verifyParser.parse(image);
    const std::vector<InvariantViolation> violations = ParserInvariants(&verifyModel).verify(image);

    QStringList problems;
    if (status != U_SUCCESS)
        problems << tr("The parser reports %1").arg(errorCodeToUString(status));
    for (size_t i = 0; i < violations.size() && i < 5; i++)
        problems << tr("%1: %2").arg(violations[i].rule).arg(violations[i].text);
    if (violations.size() > 5)
        problems << tr("%1 more invariant violations are not listed").arg((int)violations.size() - 5);

    // The builder keeps every item without a Remove action, and a fresh parse must find the same count
    const int expected = countKeptItems(model, model->index(0, 0));
    const int actual = countAllItems(&verifyModel, verifyModel.index(0, 0));
    if (expected != actual)
        problems << tr("The rebuilt image holds %1 items, but the edited tree keeps %2").arg(actual).arg(expected);

    // The protected ranges and the Boot Guard structures are hashed, so their new checksums have to match
    if (ffsParser && ffsParser->getSecurityInfo() != verifyParser.getSecurityInfo())
        problems << tr("The security information of the rebuilt image differs from the opened one, so a "
                       "protected range or a Boot Guard structure no longer matches its hash");

    // A FIT entry that pointed at an item can point nowhere once an edit moved the item
    std::vector<std::pair<UString, UModelIndex>> openedMessages;
    if (ffsParser)
        openedMessages = ffsParser->getMessages();
    const std::vector<std::pair<UString, UModelIndex>> builtMessages = verifyParser.getMessages();
    for (size_t i = 0; i < builtMessages.size(); i++) {
        const bool fitProblem = builtMessages[i].first.contains(QStringLiteral("FIT entry"))
            && builtMessages[i].first.contains(QStringLiteral("not found"));
        if (!fitProblem)
            continue;
        bool alreadyReported = false;
        for (size_t j = 0; j < openedMessages.size() && !alreadyReported; j++)
            alreadyReported = openedMessages[j].first == builtMessages[i].first;
        if (!alreadyReported)
            problems << builtMessages[i].first;
    }

    failure = problems.join(QStringLiteral("\n"));
    return problems.isEmpty();
}

// The FIT rows point at the items of the opened tree, so the builder can move them with the edits
void UEFITool::configureFitRelocation()
{
    if (!ffsParser || !ffsBuilder)
        return;
    std::vector<UModelIndex> targets;
    const std::vector<std::pair<std::vector<UString>, UModelIndex>> fitTable = ffsParser->getFitTable();
    for (size_t i = 0; i < fitTable.size(); i++)
        targets.push_back(fitTable[i].second);
    ffsBuilder->setFitRelocation(targets, ffsParser->getAddressDiff(), ffsParser->getFitPointer());
}

void UEFITool::saveImageFile()
{
    if (!model || !ffsBuilder || !model->rowCount())
        return;

    // Boot Guard and the vendor hash the IBB and the ranges they cover, and an edit inside one of them makes
    // the machine refuse the image, so it is confirmed before the build starts
    QStringList protectedEdits;
    collectProtectedEdits(model, model->index(0, 0), protectedEdits);
    if (!protectedEdits.isEmpty()) {
        const QMessageBox::StandardButton answer = QMessageBox::warning(
            this, tr("Boot Guard protected range"),
            tr("The edit changes items in a range that Boot Guard or the vendor hashes:\n\n%1\n\n"
               "The machine may refuse to boot. Save anyway?")
                .arg(protectedEdits.join(QStringLiteral("\n"))),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (answer != QMessageBox::Yes)
            return;
    }

    configureFitRelocation();
    ffsBuilder->clearMessages();
    UByteArray image;
    const USTATUS result = ffsBuilder->build(model->index(0, 0), image);
    if (result || image.isEmpty()) {
        showBuilderMessages();
        QMessageBox::critical(this, tr("Saving failed"),
                              result ? errorCodeToUString(result) : tr("The built image is empty"),
                              QMessageBox::Ok);
        return;
    }

    // A shop flashes what it saves, so the result is checked before it leaves the tool
    QString verificationFailure;
    bool verified = verifyBuiltImage(image, verificationFailure);
    if (!verified) {
        const QMessageBox::StandardButton answer = QMessageBox::warning(
            this, tr("The rebuilt image failed verification"),
            tr("The image may brick the machine when flashed:\n\n%1\n\nWrite it anyway?").arg(verificationFailure),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (answer != QMessageBox::Yes)
            return;
    }

    const QFileInfo fileInfo(parsedImagePath);
    QString defaultPath = fileInfo.absolutePath() + QDir::separator() + fileInfo.completeBaseName() + "_modified";
    if (fileInfo.suffix().isEmpty())
        defaultPath += ".bin";
    else
        defaultPath += "." + fileInfo.suffix();
    const QString path =
        QFileDialog::getSaveFileName(this, tr("Save the modified image to file"), defaultPath,
                                     tr("Firmware images (*.bin *.rom *.fd *.cap);;All files (*)"));
    if (path.trimmed().isEmpty())
        return;

    QFile outputFile(path);
    if (!outputFile.open(QFile::WriteOnly)) {
        QMessageBox::critical(this, tr("Saving failed"), tr("Can't open the output file for writing"),
                              QMessageBox::Ok);
        return;
    }
    outputFile.resize(0);
    outputFile.write(image);
    outputFile.close();

    imageEdited = false;
    updateWindowTitle();
    if (!ffsBuilder->getMessages().empty())
        showBuilderMessages();
    ui->statusBar->showMessage(verified ? tr("Saved and verified: %1").arg(QFileInfo(path).fileName())
                                        : tr("Saved without verification: %1").arg(QFileInfo(path).fileName()),
                               5000);
}

void UEFITool::verifyImage()
{
    if (!model || !ffsBuilder || !model->rowCount())
        return;

    configureFitRelocation();
    ffsBuilder->clearMessages();
    UByteArray image;
    const USTATUS result = ffsBuilder->build(model->index(0, 0), image);
    if (result || image.isEmpty()) {
        showBuilderMessages();
        QMessageBox::critical(this, tr("Verification failed"),
                              result ? errorCodeToUString(result) : tr("The built image is empty"),
                              QMessageBox::Ok);
        return;
    }

    QString failure;
    if (verifyBuiltImage(image, failure))
        QMessageBox::information(this, tr("Verification passed"),
                                 tr("The rebuilt image parses cleanly, its tree invariants hold and its item "
                                    "count matches the edited tree."),
                                 QMessageBox::Ok);
    else
        QMessageBox::warning(this, tr("Verification failed"),
                             tr("The image may brick the machine when flashed:\n\n%1").arg(failure),
                             QMessageBox::Ok);
}

void UEFITool::updateWindowTitle()
{
    if (parsedImagePath.isEmpty())
        return;
    const QFileInfo fileInfo(parsedImagePath);
    setWindowTitle(tr("%1 %2 - %3%4")
                       .arg(tr(PROGRAM_NAME))
                       .arg(version)
                       .arg(fileInfo.fileName())
                       .arg(imageEdited ? tr(" *") : QString()));
    updateStatusSummary();
}

void UEFITool::updateStatusSummary()
{
    if (!statusSummaryLabel)
        return;
    if (!model || model->rowCount() == 0) {
        statusSummaryLabel->setText(tr("No image opened"));
        return;
    }

    int regions = 0, volumes = 0, files = 0, edits = 0;
    countImageItems(model, model->index(0, 0), regions, volumes, files, edits);
    const double megabytes = parsedImage.size() / (1024.0 * 1024.0);
    statusSummaryLabel->setText(tr("%1 MB · %2 regions · %3 volumes · %4 files · %5 edits")
                                    .arg(QString::number(megabytes, 'f', 1))
                                    .arg(regions)
                                    .arg(volumes)
                                    .arg(files)
                                    .arg(edits));
}

void UEFITool::closeEvent(QCloseEvent* event)
{
    if (!model || !imageEdited) {
        event->accept();
        return;
    }

    QMessageBox box(QMessageBox::Question, tr("Unsaved changes"),
                    tr("The image has edits that are not saved. Save them before closing?"),
                    QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, this);
    box.setDefaultButton(QMessageBox::Save);
    const int answer = box.exec();
    if (answer == QMessageBox::Save) {
        saveImageFile();
        // A cancelled save dialog leaves the edits in place, and the window open
        if (imageEdited)
            event->ignore();
        else
            event->accept();
    }
    else if (answer == QMessageBox::Discard) {
        event->accept();
    }
    else {
        event->ignore();
    }
}

void UEFITool::onDockStateChange()
{
    QDockWidget* dock = qobject_cast<QDockWidget*>(sender());
    if (dock)
        updateDock(dock);
}

void UEFITool::updateDock(QDockWidget* const dock)
{
    if (!dock || dock->isHidden())
        return;
    if (!dock->widget() || !dock->widget()->layout())
        return;

    QWidget* widget = dock->titleBarWidget();
    QMargins margins = dock->widget()->layout()->contentsMargins();
    int ref = margins.left();
    margins.setTop(ref);

    if (widget) {
        dock->setTitleBarWidget(nullptr);
        delete widget;
    }

    // Floating? Using built-in title
    if (dock->isFloating()) {
        dock->widget()->layout()->setContentsMargins(margins);
        return;
    }

    widget = new QWidget();
    auto layout = new QHBoxLayout(widget);
    dock->setTitleBarWidget(widget);
    QString titleText = dock->windowTitle();

    // Tabified? Using blank title
    if (!tabifiedDockWidgets(dock).isEmpty()) {
        for (auto tabBar : findChildren<QTabBar*>()) {
            for (int i = tabBar->count() - 1; i >= 0; i--) {
                // Hope all docks have different titles
                if (titleText == tabBar->tabText(i)) {
                    layout->setContentsMargins(0, ref, 0, 0);
                    dock->widget()->layout()->setContentsMargins(ref, 0, ref, ref);
                    QPalette palette = QApplication::palette();
                    tabBar->setTabTextColor(
                        i,
                        !dock->isEnabled()      ? palette.color(QPalette::Disabled, QPalette::WindowText)
                            : dock->isVisible() ? palette.color(QPalette::Active, QPalette::WindowText)
                                                : palette.color(QPalette::Inactive, QPalette::WindowText));
                    return;
                }
            }
        }
    }

    // Docked? Setup own title with text
    layout->setContentsMargins(ref, ref / 2, ref, 0);
    auto titleLabel = new QLabel(titleText);
    layout->addWidget(titleLabel);
    dock->widget()->layout()->setContentsMargins(ref, ref / 2, ref, ref);
}

bool UEFITool::checkDock(QDockWidget* const dock)
{
    if (!dock || dock->isHidden())
        return true;
    if (!dock->widget() || !dock->widget()->layout())
        return true;

    QWidget* widget = dock->titleBarWidget();
    // floating dock - no title widget
    if (dock->isFloating())
        return widget ? false : true;
    // tabified dock - title widget with blank layout
    if (!widget || !widget->layout())
        return false;
    if (!tabifiedDockWidgets(dock).isEmpty())
        return true;
    // sticked dock - title widget with layout with text widget(s)
    return widget->layout()->findChildren<QLabel*>().isEmpty() ? false : true;
}

void UEFITool::enableDock(QDockWidget* const dock, const bool enable)
{
    if (!dock)
        return;

    // An empty dock is hidden instead of left as a grey tab, so the bottom strip only shows what has content
    dock->setEnabled(enable);
    dock->setVisible(enable);
    updateDock(dock);
}

void UEFITool::checkAndUpdateDocks()
{
    for (auto dock : findChildren<QDockWidget*>()) {
        if (!checkDock(dock))
            updateDock(dock);
    }
}

// A locked dock can't be moved, floated or closed by an accidental drag, while Reset docks layout still
// arranges them. A floating dock is docked first, as it couldn't be docked again by hand once locked
void UEFITool::lockDocks(const bool locked)
{
    QDockWidget::DockWidgetFeatures unlocked = QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable;
    // floating QDockWidgets are defective in Wayland
    if (!QGuiApplication::platformName().contains("wayland", Qt::CaseInsensitive))
        unlocked |= QDockWidget::DockWidgetFloatable;
    for (auto dock : findChildren<QDockWidget*>()) {
        if (locked && dock->isFloating())
            dock->setFloating(false);
        dock->setFeatures(locked ? QDockWidget::NoDockWidgetFeatures : unlocked);
    }
}

void UEFITool::resetDocks()
{
    selectedHexView.setReadOnly(true);

    addDockWidget(Qt::LeftDockWidgetArea, ui->structureTreeDock);
    addDockWidget(Qt::RightDockWidgetArea, ui->infoDock);
    addDockWidget(Qt::BottomDockWidgetArea, ui->parserMessagesDock);
    tabifyDockWidget(ui->parserMessagesDock, ui->fitDock);
    tabifyDockWidget(ui->fitDock, ui->securityDock);
    tabifyDockWidget(ui->securityDock, ui->finderMessagesDock);
    tabifyDockWidget(ui->finderMessagesDock, ui->bruteForceDock);
    tabifyDockWidget(ui->bruteForceDock, ui->builderMessagesDock);
    ui->parserMessagesDock->raise();
    tabifyDockWidget(ui->infoDock, ui->hexViewDock);
    ui->infoDock->raise();

    QSize mainSize = size();
    int totalWidth = mainSize.width();
    int leftWidth = totalWidth * 2 / 3;
    resizeDocks({ ui->structureTreeDock, ui->infoDock }, { leftWidth, totalWidth - leftWidth }, Qt::Horizontal);

    int totalHeight = mainSize.height();
    int topHeight = totalHeight * 4 / 5;
    resizeDocks({ ui->structureTreeDock, ui->parserMessagesDock }, { topHeight, totalHeight - topHeight },
                Qt::Vertical);

    QMargins margins = ui->structureTreeWidgetContents->layout()->contentsMargins();

    for (auto dock : findChildren<QDockWidget*>()) {
        dock->setContentsMargins(0, 0, 0, 0);
        dock->layout()->setContentsMargins(0, 0, 0, 0);
        dock->widget()->setContentsMargins(0, 0, 0, 0);
        dock->widget()->layout()->setContentsMargins(margins);
        dock->setWindowFlags(dock->windowFlags() | Qt::WindowTitleHint);
        if (dock->isEnabled())
            dock->setHidden(false);
        updateDock(dock);
    }
}

void UEFITool::openImageFile()
{
    QString path = QFileDialog::getOpenFileName(
        this, tr("Open BIOS image file"), openImageDir,
        tr("BIOS image files (*.rom *.bin *.cap *.scap *.bio *.fd *.wph *.dec);;All files (*)"));
    openImageFile(path);
}

void UEFITool::openImageFileInNewWindow()
{
    QString path = QFileDialog::getOpenFileName(
        this, tr("Open BIOS image file in new window"), openImageDir,
        tr("BIOS image files (*.rom *.bin *.cap *.scap *.bio *.fd *.wph *.dec);;All files (*)"));
    if (path.trimmed().isEmpty())
        return;
    QProcess::startDetached(currentProgramPath, QStringList(path));
}

void UEFITool::openRecentImageFile()
{
    QAction* action = qobject_cast<QAction*>(sender());
    if (action) {
        QString fileName = action->data().toString();
        if (!fileName.isEmpty()) {
            openImageFile(fileName);
        }
    }
}

void UEFITool::openImageFile(QString path)
{
    // The window takes no input while it parses, but a drop could still start another parse
    if (parsing || path.trimmed().isEmpty())
        return;

    QFileInfo fileInfo = QFileInfo(path);

    if (!fileInfo.exists()) {
        ui->statusBar->showMessage(tr("Please select existing file"));
        return;
    }

    QFile inputFile;
    inputFile.setFileName(path);

    if (!inputFile.open(QFile::ReadOnly)) {
        QMessageBox::critical(this, tr("Image parsing failed"), tr("Can't open input file for reading"),
                              QMessageBox::Ok);
        return;
    }

    QByteArray buffer = inputFile.readAll();
    inputFile.close();
    parseImage(buffer, path);
}

// The bytes and path of the image parsed last are kept, also when its parse fails, so a brute-force search runs
// on the same bytes, whatever the file holds by then
void UEFITool::parseImageAs(const UINT8 forcedType)
{
    if (!ffsParser || parsedImage.isEmpty() || parsedImagePath.isEmpty())
        return;
    if (imageEdited) {
        const QMessageBox::StandardButton answer =
            QMessageBox::warning(this, tr("Parse the image again"),
                                 tr("Parsing the image as another type discards the edits that are not saved. "
                                    "Go on?"),
                                 QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Cancel);
        if (answer != QMessageBox::Discard)
            return;
    }
    parseImage(parsedImage, parsedImagePath, forcedType);
}

void UEFITool::parseImage(const QByteArray & buffer, const QString & path, const UINT8 forcedType)
{
    const QFileInfo fileInfo = QFileInfo(path);
    parsedImage = buffer;
    parsedImagePath = path;

    init();
    setWindowTitle(tr("%1 %2 - %3").arg(tr(PROGRAM_NAME)).arg(version).arg(fileInfo.fileName()));
    imageEdited = false;

    // Parse the image, as the automatic detection decides or as the user forced it
    parsing = true;
    progressTimer.start();
    USTATUS result = forcedType == FfsParser::ForcedParseAuto ? ffsParser->parse(buffer)
                                                              : ffsParser->parseAs(buffer, forcedType);
    parsing = false;
    ui->statusBar->clearMessage();
    showParserMessages();
    showBruteForceFinds();
    if (result && (forcedType == FfsParser::ForcedParseAuto || model->rowCount(QModelIndex()) == 0)) {
        // The tree shows what the parse got to, and the search can find more in an image the parse fails on
        const bool anyItem = model->rowCount(QModelIndex()) > 0;
        enableDock(ui->structureTreeDock, anyItem);
        ui->actionBruteForce->setEnabled(!ffsParser->getBruteForce() && anyItem);
        QMessageBox::critical(this, tr("Image parsing failed"), errorCodeToUString(result), QMessageBox::Ok);
        // A forced parse that found nothing puts the automatic one back, so the tree is never lost
        if (forcedType != FfsParser::ForcedParseAuto)
            parseImage(buffer, path);
        scheduleVirtualRefresh();
        return;
    }
    else if (result) {
        // The chosen parser found items but reported a problem, which its messages explain
        ui->statusBar->showMessage(tr("Parsed with errors: %1").arg(fileInfo.fileName()));
    }
    else {
        ui->statusBar->showMessage(tr("Opened: %1").arg(fileInfo.fileName()));
    }
    ffsParser->outputInfo();
    enableDock(ui->structureTreeDock, true);

    // Enable or disable FIT tab
    showFitTable();

    // Enable or disable Security tab
    showSecurityInfo();

    // Enable search
    ui->actionSearch->setEnabled(true);
    ui->actionVariableEditor->setEnabled(true);
    ui->actionSaveImageFile->setEnabled(true);
    ui->actionVerifyImage->setEnabled(true);
    scheduleVirtualRefresh();
    // The brute-force search runs once for an opened image
    ui->actionBruteForce->setEnabled(!ffsParser->getBruteForce());

    // Enable goToBase and goToAddress
    ui->actionGoToBase->setEnabled(true);
    if (ffsParser->getAddressDiff() <= 0xFFFFFFFFUL)
        ui->actionGoToAddress->setEnabled(true);

    // Enable generateReport
    ui->actionGenerateReport->setEnabled(true);
    ui->actionIdentityInfo->setEnabled(true);
    ui->actionCompareImages->setEnabled(true);

    // Enable exporting the Boot Guard public keys the image has
    ui->actionExportDiscoveredKeys->setEnabled(!ffsParser->getPublicKeys().empty());

    // Enable saving GUIDs
    ui->actionExportDiscoveredGuids->setEnabled(true);

    // Set current directory
    currentDir = fileInfo.absolutePath();
    openImageDir = currentDir;

    // Set current path
    currentPath = path;

    // Update menu
    updateRecentFilesMenu(currentPath);

    // Open the physical tree down to the first parsed image, which in a vendor container or an installer
    // wrapper can be several items deep, so the firmware is visible without hunting for it
    ui->structureTreeView->expandToDepth(1);
    std::vector<FlashableImage> physicalImages;
    for (int i = 0; i < model->rowCount(); i++)
        collectFlashableImages(*model, model->index(i, 0), physicalImages);
    for (size_t i = 0; i < physicalImages.size(); i++) {
        for (QModelIndex current = physicalImages[i].index; current.isValid(); current = current.parent())
            ui->structureTreeView->expand(current);
    }

    QModelIndex root = model->index(0, 0, QModelIndex());
    ui->structureTreeView->selectionModel()->select(
        root, QItemSelectionModel::Select | QItemSelectionModel::Rows | QItemSelectionModel::Clear);
    updateStatusSummary();

    // After a brute-force search its tab is in front, over the FIT and security ones filled after it, the tree
    // shows the first item it found, and the status bar how many items it found, as its last message does
    if (ffsParser->getBruteForce()) {
        ui->bruteForceDock->raise();
        if (ui->bruteForceTableWidget->rowCount() > 0)
            ui->bruteForceTableWidget->setCurrentCell(0, 0);
        const UINT32 found = ffsParser->getBruteForceItemCount();
        ui->statusBar->showMessage(found == 0 ? tr("Brute-force search found nothing new")
                                              : tr("Brute-force search found %1 new items").arg(found));
    }
}

void UEFITool::enableMessagesCopyActions(QListWidgetItem* item)
{
    ui->menuMessageActions->setEnabled(item != NULL);
    ui->actionMessagesCopy->setEnabled(item != NULL);
    ui->actionMessagesCopyAll->setEnabled(item != NULL);
    ui->actionMessagesClear->setEnabled(item != NULL);
}

// A table row as text, with its cells separated by tabs, or the table's header for row -1
static QString tableRowText(const QTableWidget* table, const int row)
{
    QStringList cells;
    for (int column = 0; column < table->columnCount(); column++) {
        const QTableWidgetItem* item = row < 0 ? table->horizontalHeaderItem(column) : table->item(row, column);
        cells << (item ? item->text() : QString());
    }
    return cells.join("\t");
}

void UEFITool::copyMessage()
{
    clipboard->clear();

    if (contextEventWidget == ui->parserMessagesListWidget) // Parser tab
        clipboard->setText(ui->parserMessagesListWidget->currentItem()->text());
    else if (contextEventWidget == ui->finderMessagesListWidget) // Search tab
        clipboard->setText(ui->finderMessagesListWidget->currentItem()->text());
    else if (contextEventWidget == ui->builderMessagesListWidget) // Builder tab
        clipboard->setText(ui->builderMessagesListWidget->currentItem()->text());
    else if (QTableWidget* table = qobject_cast<QTableWidget*>(contextEventWidget)) // FIT and Brute-force tabs
        clipboard->setText(tableRowText(table, table->currentRow()));
}

void UEFITool::copyAllMessages()
{
    QString text;
    clipboard->clear();

    if (contextEventWidget == ui->parserMessagesListWidget) { // Parser tab
        for (INT32 i = 0; i < ui->parserMessagesListWidget->count(); i++)
            text.append(ui->parserMessagesListWidget->item(i)->text()).append("\n");
        clipboard->setText(text);
    }
    else if (contextEventWidget == ui->finderMessagesListWidget) { // Search tab
        for (INT32 i = 0; i < ui->finderMessagesListWidget->count(); i++)
            text.append(ui->finderMessagesListWidget->item(i)->text()).append("\n");
        clipboard->setText(text);
    }
    else if (contextEventWidget == ui->builderMessagesListWidget) { // Builder tab
        for (INT32 i = 0; i < ui->builderMessagesListWidget->count(); i++)
            text.append(ui->builderMessagesListWidget->item(i)->text()).append("\n");
        clipboard->setText(text);
    }
    else if (QTableWidget* table = qobject_cast<QTableWidget*>(contextEventWidget)) { // FIT and Brute-force tabs
        text.append(tableRowText(table, -1)).append("\n");
        for (int row = 0; row < table->rowCount(); row++)
            text.append(tableRowText(table, row)).append("\n");
        clipboard->setText(text);
    }
}

void UEFITool::clearMessages()
{
    if (contextEventWidget == ui->parserMessagesListWidget) { // Parser tab
        if (ffsParser)
            ffsParser->clearMessages();
        ui->parserMessagesListWidget->clear();
    }
    else if (contextEventWidget == ui->finderMessagesListWidget) { // Search tab
        if (ffsFinder)
            ffsFinder->clearMessages();
        ui->finderMessagesListWidget->clear();
    }
    else if (contextEventWidget == ui->builderMessagesListWidget) { // Builder tab
        if (ffsBuilder)
            ffsBuilder->clearMessages();
        ui->builderMessagesListWidget->clear();
    }

    ui->menuMessageActions->setEnabled(false);
    ui->actionMessagesCopy->setEnabled(false);
    ui->actionMessagesCopyAll->setEnabled(false);
    ui->actionMessagesClear->setEnabled(false);
}

void UEFITool::toggleBootGuardMarking(bool enabled)
{
    model->setMarkingEnabled(enabled);
    markingEnabled = enabled;
}

// The search runs as part of a parse, so the image parsed last is parsed again with it, and the next image opened
// is parsed without it
void UEFITool::bruteForceSearch()
{
    if (parsing || parsedImagePath.isEmpty())
        return;
    const QByteArray buffer = parsedImage;
    const QString path = parsedImagePath;
    bruteForceRequested = true;
    parseImage(buffer, path);
    bruteForceRequested = false;
}

// The parse runs in the GUI thread, so the callback updates the status bar and lets the window repaint, at most
// every 100 ms. User input waits until the parse is done, as the tree is still being built
bool UEFITool::parseProgress(void* context, const UINT8 phase, const UINT64 done, const UINT64 total)
{
    UEFITool* window = static_cast<UEFITool*>(context);
    if (window->progressTimer.elapsed() < 100)
        return true;
    window->progressTimer.restart();

    QString name;
    switch (phase) {
        case FfsParser::ParsePhaseFirstPass:  name = tr("Parsing"); break;
        case FfsParser::ParsePhaseSecondPass: name = tr("Checking FIT and Boot Guard"); break;
        case FfsParser::ParsePhaseBruteForce: name = tr("Brute-force search"); break;
        case FfsParser::ParsePhaseTreeCheck:  name = tr("Checking the tree"); break;
        default:                              name = tr("Parsing"); break;
    }
    // Phases that report only their start and end have no percentage worth showing
    if (total > 1)
        window->ui->statusBar->showMessage(tr("%1: %2%").arg(name).arg((int)(done * 100 / total)));
    else
        window->ui->statusBar->showMessage(name);
    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
    return true;
}

// Emit double click signal of QListWidget on enter/return key pressed
bool UEFITool::eventFilter(QObject* obj, QEvent* event)
{
    if (event->type() == QEvent::KeyPress) {
        QKeyEvent* key = static_cast<QKeyEvent*>(event);

        if (key->key() == Qt::Key_Enter || key->key() == Qt::Key_Return) {
            QListWidget* list = qobject_cast<QListWidget*>(obj);

            if (list != NULL && list->currentItem() != NULL)
                emit list->itemDoubleClicked(list->currentItem());
        }
    }

    return QObject::eventFilter(obj, event);
}

void UEFITool::dragEnterEvent(QDragEnterEvent* event)
{
    if (event->mimeData()->hasFormat("text/uri-list"))
        event->acceptProposedAction();
}

void UEFITool::dropEvent(QDropEvent* event)
{
    if (parsing)
        return;
    QString path = event->mimeData()->urls().at(0).toLocalFile();
    openImageFile(path);
}

void UEFITool::showParserMessages()
{
    ui->parserMessagesListWidget->clear();
    if (!ffsParser)
        return;

    std::vector<std::pair<QString, QModelIndex>> messages = ffsParser->getMessages();

    for (const auto & msg : messages) {
        QListWidgetItem* item = new QListWidgetItem(msg.first, NULL, 0);
        item->setData(Qt::UserRole, QByteArray(reinterpret_cast<const char*>(&msg.second), sizeof(msg.second)));
        ui->parserMessagesListWidget->addItem(item);
    }

    enableDock(ui->parserMessagesDock, true);
    ui->parserMessagesDock->raise();
    ui->parserMessagesListWidget->scrollToBottom();
}

void UEFITool::showFinderMessages()
{
    ui->finderMessagesListWidget->clear();
    if (!ffsParser)
        return;

    std::vector<std::pair<QString, QModelIndex>> messages = ffsFinder->getMessages();

    for (const auto & msg : messages) {
        QListWidgetItem* item = new QListWidgetItem(msg.first, NULL, 0);
        item->setData(Qt::UserRole, QByteArray(reinterpret_cast<const char*>(&msg.second), sizeof(msg.second)));
        ui->finderMessagesListWidget->addItem(item);
    }

    enableDock(ui->finderMessagesDock, true);
    ui->finderMessagesDock->raise();
    ui->finderMessagesListWidget->scrollToBottom();
}

// Lists the items the brute-force search found in a table with the tree's columns and the item each was found
// in, as a find can be a copy of an item the tree already had elsewhere. The tree is opened down to each find
void UEFITool::showBruteForceFinds()
{
    if (!ffsParser || !ffsParser->getBruteForce())
        return;

    // The tab is shown before the table is filled, as the FIT one is, so the last column stretches to the width
    // of the shown table
    const std::vector<QModelIndex> finds = ffsParser->getBruteForceFinds();
    enableDock(ui->bruteForceDock, true);
    ui->bruteForceDock->setWindowTitle(tr("Brute-force (%1)").arg(finds.size()));
    ui->bruteForceTableWidget->clear();
    ui->bruteForceTableWidget->setRowCount((int)finds.size());
    ui->bruteForceTableWidget->setColumnCount(7);
    ui->bruteForceTableWidget->setHorizontalHeaderLabels(QStringList()
                                                         << tr("Found in")
                                                         << tr("Offset")
                                                         << tr("Size")
                                                         << tr("Type")
                                                         << tr("Subtype")
                                                         << tr("Name")
                                                         << tr("Text"));
    ui->bruteForceTableWidget->setEditTriggers(QAbstractItemView::NoEditTriggers);
    ui->bruteForceTableWidget->setSelectionBehavior(QAbstractItemView::SelectRows);
    ui->bruteForceTableWidget->setSelectionMode(QAbstractItemView::SingleSelection);
    ui->bruteForceTableWidget->horizontalHeader()->setStretchLastSection(true);

    for (size_t i = 0; i < finds.size(); i++) {
        const QModelIndex index = finds[i];
        // Items in decompressed data have no offset in the image
        const QModelIndex parent = index.parent();
        const bool hasBase = !model->compressed(index) || (parent.isValid() && !model->compressed(parent));
        QString foundIn = model->name(parent);
        if (!model->text(parent).isEmpty())
            foundIn += QString(" ") + model->text(parent);
        const QStringList columns = QStringList()
            << foundIn
            << (hasBase ? usprintf("%08Xh", model->base(index)) : tr("decompressed"))
            << usprintf("%08Xh", model->fullSize(index))
            << itemTypeToUString(model->type(index))
            << itemSubtypeToUString(model->type(index), model->subtype(index))
            << model->name(index)
            << model->text(index);
        for (int j = 0; j < columns.size(); j++) {
            QTableWidgetItem* item = new SortedTableItem(columns[j]);
            item->setData(Qt::UserRole, QByteArray(reinterpret_cast<const char*>(&index), sizeof(index)));
            ui->bruteForceTableWidget->setItem((int)i, j, item);
        }
        findsDelegate->finds.insert(index.internalPointer());
        for (QModelIndex ancestor = parent; ancestor.isValid(); ancestor = ancestor.parent())
            ui->structureTreeView->expand(ancestor);
    }

    fitTableColumns(ui->bruteForceTableWidget);
}

void UEFITool::showBuilderMessages()
{
    ui->builderMessagesListWidget->clear();
    if (!ffsBuilder)
        return;

    std::vector<std::pair<QString, QModelIndex>> messages = ffsBuilder->getMessages();

    for (const auto & msg : messages) {
        QListWidgetItem* item = new QListWidgetItem(msg.first, NULL, 0);
        item->setData(Qt::UserRole, QByteArray(reinterpret_cast<const char*>(&msg.second), sizeof(msg.second)));
        ui->builderMessagesListWidget->addItem(item);
    }

    enableDock(ui->builderMessagesDock, true);
    ui->builderMessagesDock->raise();
    ui->builderMessagesListWidget->scrollToBottom();
}

void UEFITool::scrollTreeView(QListWidgetItem* item)
{
    if (!item)
        return;

    QByteArray second = item->data(Qt::UserRole).toByteArray();
    QModelIndex index = second.isEmpty()
        ? QModelIndex()
        : model->updatedIndex(reinterpret_cast<const QModelIndex*>(second.constData()));
    if (index.isValid()) {
        ui->structureTreeView->scrollTo(index, QAbstractItemView::PositionAtCenter);
        ui->structureTreeView->selectionModel()->select(
            index, QItemSelectionModel::Select | QItemSelectionModel::Rows | QItemSelectionModel::Clear);
    }
}

void UEFITool::scrollTreeView(QTableWidgetItem* item)
{
    if (!item)
        return;

    QByteArray second = item->data(Qt::UserRole).toByteArray();
    QModelIndex index = second.isEmpty()
        ? QModelIndex()
        : model->updatedIndex(reinterpret_cast<const QModelIndex*>(second.constData()));
    if (index.isValid()) {
        ui->structureTreeView->scrollTo(index, QAbstractItemView::PositionAtCenter);
        ui->structureTreeView->selectionModel()->select(
            index, QItemSelectionModel::Select | QItemSelectionModel::Rows | QItemSelectionModel::Clear);
    }
}

void UEFITool::contextMenuEvent(QContextMenuEvent* event)
{
    if (!event)
        return;

    QPoint gp = event->globalPos();
    for (QListWidget* list :
         { ui->parserMessagesListWidget, ui->finderMessagesListWidget, ui->builderMessagesListWidget }) {
        // The checks involving underMouse do not work well enough on macOS, and result in right-click sometimes
        // not showing any context menu at all. Most likely it is a bug in Qt, which does not affect other systems.
        // For this reason we reimplement this manually. The docks of a tab group lie on top of each other, so
        // only the list in front takes the click
        if (list->isVisible() && list->rect().contains(list->mapFromGlobal(gp))) {
            contextEventWidget = list;
            QListWidgetItem* item = list->itemAt(list->mapFromGlobal(gp));
            if (item)
                enableMessagesCopyActions(item);
            ui->menuMessageActions->exec(gp);
            contextEventWidget = nullptr;
            break;
        }
    }

    // Tables copy their rows as text with the same menu. A right click makes its row the current one
    for (QTableWidget* table : { ui->fitTableWidget, ui->bruteForceTableWidget }) {
        if (table->isVisible() && table->rect().contains(table->mapFromGlobal(gp))) {
            contextEventWidget = table;
            QTableWidgetItem* item = table->itemAt(table->viewport()->mapFromGlobal(gp));
            if (item)
                table->setCurrentItem(item);
            ui->menuMessageActions->setEnabled(true);
            ui->actionMessagesCopy->setEnabled(item != NULL);
            ui->actionMessagesCopyAll->setEnabled(table->rowCount() > 0);
            ui->actionMessagesClear->setEnabled(false);
            ui->menuMessageActions->exec(gp);
            contextEventWidget = nullptr;
            return;
        }
    }

    QPoint pt = event->pos();
    if (!ui->structureTreeView->rect().contains(ui->structureTreeView->mapFromGlobal(gp))) {
        QWidget* widget = childAt(pt);
        while (widget) {
            if (qobject_cast<QDockWidget*>(widget))
                return;
            widget = widget->parentWidget();
        }
        QMenu* menu = this->createPopupMenu();
        if (menu) {
            menu->exec(gp);
            menu->deleteLater();
        }
    }

    QModelIndex index = ui->structureTreeView->indexAt(ui->structureTreeView->viewport()->mapFrom(this, pt));
    if (!index.isValid()) {
        return;
    }

    QMenu* menu = nullptr;
    switch (model->type(index)) {
        case Types::Capsule:                   menu = ui->menuCapsuleActions; break;
        case Types::Image:                     menu = ui->menuImageActions; break;
        case Types::Region:
        case Types::DirectoryRegion:
        case Types::PspFile:                   menu = ui->menuRegionActions; break;
        case Types::Padding:                   menu = ui->menuPaddingActions; break;
        case Types::Volume:                    menu = ui->menuVolumeActions; break;
        case Types::File:                      menu = ui->menuFileActions; break;
        case Types::Section:                   menu = ui->menuSectionActions; break;
        case Types::VssStore:
        case Types::Vss2Store:
        case Types::FdcStore:
        case Types::SysFStore:
        case Types::EvsaStore:
        case Types::FtwStore:
        case Types::PhoenixFlashMapStore:
        case Types::InsydeFlashDeviceMapStore:
        case Types::DellDvarStore:
        case Types::NvarGuidStore:
        case Types::CmdbStore:
        case Types::FptStore:
        case Types::CpdStore:
        case Types::BpdtStore:                 menu = ui->menuStoreActions; break;
        case Types::FreeSpace:                 break; // No menu needed for FreeSpace item
        default:                               menu = ui->menuEntryActions; break;
    }

    if (menu) {
        QList<QAction*> actions = menu->actions();

        // A root item is the whole opened file, so it can be tried as each structure the automatic detection
        // could have mistaken it for. The chosen parser still has to accept the bytes
        QMenu parseAsMenu(tr("Parse image as"), this);
        QAction* rootSeparator = nullptr;
        UINT8 pendingForcedParse = FfsParser::ForcedParseAuto;
        if (!index.parent().isValid()) {
            const std::pair<const char*, UINT8> forcedEntries[] = {
                { "Intel image", FfsParser::ForcedParseIntelImage },
                { "AMD image", FfsParser::ForcedParseAmdImage },
                { "UEFI image (FFS)", FfsParser::ForcedParseUefiImage },
                { "GbE region", FfsParser::ForcedParseGbeRegion },
                { "ME region", FfsParser::ForcedParseMeRegion },
                { "BIOS region", FfsParser::ForcedParseBiosRegion },
                { "EC region", FfsParser::ForcedParseEcRegion },
                { "Microcode region", FfsParser::ForcedParseMicrocodeRegion },
            };
            for (size_t i = 0; i < sizeof(forcedEntries) / sizeof(forcedEntries[0]); i++) {
                QAction* action = parseAsMenu.addAction(tr(forcedEntries[i].first));
                const UINT8 forcedType = forcedEntries[i].second;
                connect(action, &QAction::triggered, this,
                        [&pendingForcedParse, forcedType] { pendingForcedParse = forcedType; });
            }
            rootSeparator = new QAction(nullptr);
            rootSeparator->setSeparator(true);
            actions << rootSeparator << parseAsMenu.menuAction();
        }

        QAction* separator = new QAction(nullptr);
        separator->setSeparator(true);
        QMenu::exec(actions
                        << separator
                        << ui->actionExpandItemRecursively
                        << ui->actionCollapseItemRecursively
                        << repairGuideItemAction,
                    gp);
        delete separator;
        delete rootSeparator;

        // The submenu actions only record the choice; the parse runs after the menu is gone
        if (pendingForcedParse != FfsParser::ForcedParseAuto)
            parseImageAs(pendingForcedParse);
    }
}

// Restoring the dock layout a second time can make Qt use freed layout items it kept from the first one,
// so the window geometry and state are restored only once, from startup(), and not with the other settings
void UEFITool::readWindowSettings()
{
    QSettings settings(this);
    restoreGeometry(settings.value("mainWindow/geometry").toByteArray());
    if (false
        == restoreState(settings.value("mainWindow/windowState").toByteArray(),
                        2)) { // Version 2 added the Brute-force tab, which an older layout lacks
        // We need to reset the UI for state version transition here to prevent a possible crash
        resetDocks();
    }
}

void UEFITool::readSettings()
{
    QSettings settings(this);
    ui->structureTreeView->setColumnWidth(
        0, settings.value("tree/columnWidth0", ui->structureTreeView->columnWidth(0)).toInt());
    ui->structureTreeView->setColumnWidth(
        1, settings.value("tree/columnWidth1", ui->structureTreeView->columnWidth(1)).toInt());
    ui->structureTreeView->setColumnWidth(
        2, settings.value("tree/columnWidth2", ui->structureTreeView->columnWidth(2)).toInt());
    ui->structureTreeView->setColumnWidth(
        3, settings.value("tree/columnWidth3", ui->structureTreeView->columnWidth(3)).toInt());
    ui->structureTreeView->setColumnWidth(
        4, settings.value("tree/columnWidth4", ui->structureTreeView->columnWidth(4)).toInt());
    if (virtualTreeView) {
        const char* virtualWidths[] = { "virtualTree/columnWidth0", "virtualTree/columnWidth1",
                                        "virtualTree/columnWidth2", "virtualTree/columnWidth3",
                                        "virtualTree/columnWidth4" };
        for (int i = 0; i < 5; i++)
            virtualTreeView->setColumnWidth(
                i, settings.value(virtualWidths[i], virtualTreeView->columnWidth(i)).toInt());
    }
    markingEnabled = settings.value("tree/markingEnabled", true).toBool();
    ui->actionToggleBootGuardMarking->setChecked(markingEnabled);
    // Docks are locked unless the user unlocked them, so a stray drag can't take one apart from the others
    ui->actionLockDocks->setChecked(settings.value("mainWindow/docksLocked", true).toBool());
    openImageDir = settings.value("paths/openImageDir", ".").toString();
    openGuidDatabaseDir = settings.value("paths/openGuidDatabaseDir", ".").toString();
    openKeyDatabaseDir = settings.value("paths/openKeyDatabaseDir", ".").toString();
    extractDir = settings.value("paths/extractDir", ".").toString();
    recentFiles = settings.value("paths/recentFiles").toStringList();

    // Set monospace font
    QString fontName;
    int fontSize;
#if defined Q_OS_MACOS
    fontName = settings.value("mainWindow/fontName", QString("Menlo")).toString();
    fontSize = settings.value("mainWindow/fontSize", 10).toInt();
#elif defined Q_OS_WIN
    fontName = settings.value("mainWindow/fontName", QString("Consolas")).toString();
    fontSize = settings.value("mainWindow/fontSize", 9).toInt();
#else
    fontName = settings.value("mainWindow/fontName", QString("Courier New")).toString();
    fontSize = settings.value("mainWindow/fontSize", 10).toInt();
#endif
    currentFont = QFont(fontName, fontSize);
    currentFont.setStyleHint(QFont::Monospace);
    // Only the trees and the raw text keep the monospace font; menus, buttons and dialogs use the desktop font
    QWidget* monospaceWidgets[] = { ui->structureTreeView,
                                    virtualTreeView,
                                    ui->infoEdit,
                                    ui->securityEdit,
                                    ui->parserMessagesListWidget,
                                    ui->finderMessagesListWidget,
                                    ui->builderMessagesListWidget };
    for (size_t i = 0; i < sizeof(monospaceWidgets) / sizeof(monospaceWidgets[0]); i++) {
        if (monospaceWidgets[i])
            monospaceWidgets[i]->setFont(currentFont);
    }
    QFont hexFont = currentFont;
    hexFont.setStretch(QFont::SemiCondensed);
    selectedHexView.setFont(hexFont);
    hexViewDialog->setFont(hexFont);

    // Update recent files list in menu
    updateRecentFilesMenu();
}

void UEFITool::writeSettings()
{
    QSettings settings(this);
    settings.setValue("mainWindow/geometry", saveGeometry());
    settings.setValue("mainWindow/windowState", saveState(2)); // Version 2 added the Brute-force tab
    settings.setValue("tree/columnWidth0", ui->structureTreeView->columnWidth(0));
    settings.setValue("tree/columnWidth1", ui->structureTreeView->columnWidth(1));
    settings.setValue("tree/columnWidth2", ui->structureTreeView->columnWidth(2));
    settings.setValue("tree/columnWidth3", ui->structureTreeView->columnWidth(3));
    settings.setValue("tree/columnWidth4", ui->structureTreeView->columnWidth(4));
    if (virtualTreeView) {
        settings.setValue("virtualTree/columnWidth0", virtualTreeView->columnWidth(0));
        settings.setValue("virtualTree/columnWidth1", virtualTreeView->columnWidth(1));
        settings.setValue("virtualTree/columnWidth2", virtualTreeView->columnWidth(2));
        settings.setValue("virtualTree/columnWidth3", virtualTreeView->columnWidth(3));
        settings.setValue("virtualTree/columnWidth4", virtualTreeView->columnWidth(4));
    }
    settings.setValue("tree/markingEnabled", markingEnabled);
    settings.setValue("mainWindow/docksLocked", ui->actionLockDocks->isChecked());
    settings.setValue("mainWindow/fontName", currentFont.family());
    settings.setValue("mainWindow/fontSize", currentFont.pointSize());
    settings.setValue("paths/openImageDir", openImageDir);
    settings.setValue("paths/openGuidDatabaseDir", openGuidDatabaseDir);
    settings.setValue("paths/openKeyDatabaseDir", openKeyDatabaseDir);
    settings.setValue("paths/extractDir", extractDir);
    settings.setValue("paths/recentFiles", recentFiles);
}

void UEFITool::showFitTable()
{
    std::vector<std::pair<std::vector<UString>, UModelIndex>> fitTable = ffsParser->getFitTable();
    if (fitTable.empty()) {
        // Disable FIT tab
        enableDock(ui->fitDock, false);
        return;
    }

    // Enable FIT tab
    enableDock(ui->fitDock, true);

    // Set up the FIT table
    ui->fitTableWidget->clear();
    ui->fitTableWidget->setRowCount((int)fitTable.size());
    ui->fitTableWidget->setColumnCount(6);
    ui->fitTableWidget->setHorizontalHeaderLabels(QStringList()
                                                  << tr("Address")
                                                  << tr("Size")
                                                  << tr("Version")
                                                  << tr("Checksum")
                                                  << tr("Type")
                                                  << tr("Information"));
    ui->fitTableWidget->setEditTriggers(QAbstractItemView::NoEditTriggers);
    ui->fitTableWidget->setSelectionBehavior(QAbstractItemView::SelectRows);
    ui->fitTableWidget->setSelectionMode(QAbstractItemView::SingleSelection);
    ui->fitTableWidget->horizontalHeader()->setStretchLastSection(true);

    // Add all data to the table widget
    for (size_t i = 0; i < fitTable.size(); i++) {
        for (UINT8 j = 0; j < 6; j++) {
            QTableWidgetItem* item = new SortedTableItem(fitTable[i].first[j]);
            item->setData(SortedTableItem::StaysFirstRole, i == 0);
            item->setData(
                Qt::UserRole,
                QByteArray(reinterpret_cast<const char*>(&fitTable[i].second), sizeof(fitTable[i].second)));
            ui->fitTableWidget->setItem((int)i, j, item);
        }
    }

    fitTableColumns(ui->fitTableWidget);
    ui->fitDock->raise();
}

void UEFITool::showSecurityInfo()
{
    // Get security info
    UString secInfo = ffsParser->getSecurityInfo();
    if (secInfo.isEmpty()) {
        enableDock(ui->securityDock, false);
        return;
    }

    enableDock(ui->securityDock, true);
    ui->securityEdit->setPlainText(secInfo);
    ui->securityDock->raise();
}

void UEFITool::loadGuidDatabase()
{
    QString path = QFileDialog::getOpenFileName(this, tr("Select GUID database file to load"), openGuidDatabaseDir,
                                                tr("Comma-separated values files (*.csv);;All files (*)"));
    if (!path.isEmpty()) {
        initGuidDatabase(path);
        if (!currentPath.isEmpty()
            && QMessageBox::Yes
                == QMessageBox::information(
                    this, tr("New GUID database loaded"),
                    tr("Apply new GUID database on the opened file?\nUnsaved changes and tree position will be lost."),
                    QMessageBox::Yes, QMessageBox::No))
            openImageFile(currentPath);
        openGuidDatabaseDir = QFileInfo(path).absolutePath();
    }
}

void UEFITool::unloadGuidDatabase()
{
    initGuidDatabase();
    if (!currentPath.isEmpty()
        && QMessageBox::Yes
            == QMessageBox::information(
                this, tr("GUID database unloaded"),
                tr("Apply changes on the opened file?\nUnsaved changes and tree position will be lost."),
                QMessageBox::Yes, QMessageBox::No))
        openImageFile(currentPath);
}

void UEFITool::loadDefaultGuidDatabase()
{
    initGuidDatabase(":/guids.csv");
    if (!currentPath.isEmpty()
        && QMessageBox::Yes
            == QMessageBox::information(
                this, tr("Default GUID database loaded"),
                tr("Apply default GUID database on the opened file?\nUnsaved changes and tree position will be lost."),
                QMessageBox::Yes, QMessageBox::No))
        openImageFile(currentPath);
}

void UEFITool::exportDiscoveredGuids()
{
    GuidDatabase db = guidDatabaseFromTreeRecursive(model, model->index(0, 0));
    if (!db.empty()) {
        QString path =
            QFileDialog::getSaveFileName(this, tr("Save parsed GUIDs to database"), currentPath + ".guids.csv",
                                         tr("Comma-separated values files (*.csv);;All files (*)"));
        if (!path.isEmpty())
            guidDatabaseExportToFile(path, db);
    }
}

void UEFITool::loadKeyDatabase()
{
    QString path = QFileDialog::getOpenFileName(this, tr("Select leaked key database file to load"),
                                                openKeyDatabaseDir, tr("PEM files (*.pem);;All files (*)"));
    if (!path.isEmpty()) {
        initKeyDatabase(path);
        if (!currentPath.isEmpty()
            && QMessageBox::Yes
                == QMessageBox::information(this, tr("New leaked key database loaded"),
                                            tr("Apply new leaked key database on the opened file?\nUnsaved "
                                               "changes and tree position will be lost."),
                                            QMessageBox::Yes, QMessageBox::No))
            openImageFile(currentPath);
        openKeyDatabaseDir = QFileInfo(path).absolutePath();
    }
}

void UEFITool::unloadKeyDatabase()
{
    initKeyDatabase(QString());
    if (!currentPath.isEmpty()
        && QMessageBox::Yes
            == QMessageBox::information(this, tr("Leaked key database unloaded"),
                                        tr("Apply changes on the opened file?\nUnsaved changes and tree "
                                           "position will be lost."),
                                        QMessageBox::Yes, QMessageBox::No))
        openImageFile(currentPath);
}

void UEFITool::loadDefaultKeyDatabase()
{
    initKeyDatabase(":/leakedkeys.pem");
    if (!currentPath.isEmpty()
        && QMessageBox::Yes
            == QMessageBox::information(this, tr("Default leaked key database loaded"),
                                        tr("Apply default leaked key database on the opened file?\nUnsaved "
                                           "changes and tree position will be lost."),
                                        QMessageBox::Yes, QMessageBox::No))
        openImageFile(currentPath);
}

// Each key gets a line naming it and the image it came from, which the user can edit before loading the list
void UEFITool::exportDiscoveredKeys()
{
    std::vector<std::pair<QString, QByteArray>> keys = ffsParser->getPublicKeys();
    if (keys.empty())
        return;
    const QString fileName = QFileInfo(currentPath).fileName();
    for (size_t i = 0; i < keys.size(); i++)
        keys[i].first = tr("%1 key from %2").arg(keys[i].first, fileName);
    QString path = QFileDialog::getSaveFileName(this, tr("Save discovered public keys"), currentPath + ".keys.pem",
                                                tr("PEM files (*.pem);;All files (*)"));
    if (!path.isEmpty() && keyDatabaseExportToFile(path, keys) != U_SUCCESS)
        QMessageBox::critical(this, tr("Export failed"), tr("Can't write %1").arg(path), QMessageBox::Ok);
}

void UEFITool::variableEditor()
{
    if (!model || !ffsOps)
        return;

    VariableEditorDialog dialog(model, ffsOps, this);
    dialog.exec();
    if (dialog.hasChanges()) {
        imageEdited = true;
        updateWindowTitle();
        scheduleVirtualRefresh();
    }
}

void UEFITool::generateReport()
{
    QString path = QFileDialog::getSaveFileName(this, tr("Save report to text file"), currentPath + ".report.txt",
                                                tr("Text files (*.txt);;All files (*)"));
    if (!path.isEmpty()) {
        std::vector<QString> report = ffsReport->generate(ffsParser->getBruteForceFinds());
        if (report.size()) {
            QFile file;
            file.setFileName(path);
            if (file.open(QFile::Text | QFile::WriteOnly)) {
                for (size_t i = 0; i < report.size(); i++) {
                    file.write(report[i].toLatin1().append('\n'));
                }
                file.close();
            }
        }
    }
}

void UEFITool::showIdentityInfo()
{
    if (!model)
        return;

    const std::vector<IdentityField> fields = findIdentityFields(*model);
    if (fields.empty()) {
        QMessageBox::information(this, tr("Identity information"),
                                 tr("No MSDM key, SMBIOS identity or GbE MAC was found in this image."),
                                 QMessageBox::Ok);
        return;
    }

    QDialog dialog(this);
    dialog.setWindowTitle(tr("Identity information"));
    QVBoxLayout* layout = new QVBoxLayout(&dialog);
    QTableWidget* table = new QTableWidget(&dialog);
    table->setColumnCount(5);
    table->setHorizontalHeaderLabels(
        QStringList() << tr("Category") << tr("Name") << tr("Value") << tr("Offset") << tr("Source"));
    table->setRowCount((int)fields.size());
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->horizontalHeader()->setStretchLastSection(true);

    for (size_t i = 0; i < fields.size(); i++) {
        UString source = model->name(fields[i].item);
        if (!model->text(fields[i].item).isEmpty())
            source += UString(" ") + model->text(fields[i].item);
        const QStringList columns = QStringList()
            << fields[i].category
            << fields[i].name
            << fields[i].value
            << (fields[i].hasOffset ? usprintf("%08Xh", (UINT32)fields[i].offset) : tr("compressed"))
            << source;
        for (int j = 0; j < columns.size(); j++) {
            table->setItem((int)i, j, new QTableWidgetItem(columns[j]));
        }
    }
    fitTableColumns(table);
    layout->addWidget(table);

    QHBoxLayout* buttons = new QHBoxLayout;
    QPushButton* copyValue = new QPushButton(tr("Copy value"), &dialog);
    QPushButton* copyAll = new QPushButton(tr("Copy all"), &dialog);
    QDialogButtonBox* close = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    connect(close, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(copyValue, &QPushButton::clicked, &dialog, [table] {
        const int row = table->currentRow();
        if (row >= 0 && table->item(row, 2))
            QApplication::clipboard()->setText(table->item(row, 2)->text());
    });
    connect(copyAll, &QPushButton::clicked, &dialog, [table] {
        QStringList lines;
        for (int row = 0; row < table->rowCount(); row++) {
            QStringList cells;
            for (int column = 0; column < table->columnCount(); column++)
                cells << (table->item(row, column) ? table->item(row, column)->text() : QString());
            lines << cells.join(QStringLiteral("\t"));
        }
        QApplication::clipboard()->setText(lines.join(QStringLiteral("\n")));
    });
    buttons->addWidget(copyValue);
    buttons->addWidget(copyAll);
    buttons->addStretch();
    buttons->addWidget(close);
    layout->addLayout(buttons);
    dialog.resize(900, 480);
    dialog.exec();
}

void UEFITool::compareWithImage()
{
    if (!model)
        return;
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Select the image to compare with"), openImageDir,
        tr("Firmware images (*.bin *.rom *.fd *.cap *.scap *.bio *.wph *.dec);;All files (*)"));
    if (path.isEmpty())
        return;
    QFile inputFile(path);
    if (!inputFile.open(QFile::ReadOnly)) {
        QMessageBox::critical(this, tr("Comparison failed"), tr("Can't open the image to compare"),
                              QMessageBox::Ok);
        return;
    }
    const QByteArray bytes = inputFile.readAll();
    inputFile.close();

    TreeModel otherModel;
    FfsParser otherParser(&otherModel);
    (void)otherParser.parse(UByteArray(bytes.constData(), bytes.size()));
    if (otherModel.rowCount() == 0) {
        QMessageBox::critical(this, tr("Comparison failed"),
                              tr("The image to compare could not be parsed, or holds no items"), QMessageBox::Ok);
        return;
    }

    const std::vector<ImageDifference> differences = compareImages(*model, otherModel);
    if (differences.empty()) {
        QMessageBox::information(this, tr("Comparison"),
                                 tr("No item differs between this image and %1.").arg(QFileInfo(path).fileName()),
                                 QMessageBox::Ok);
        return;
    }

    QDialog dialog(this);
    dialog.setWindowTitle(
        tr("Comparison with %1 (%2 differences)").arg(QFileInfo(path).fileName()).arg(differences.size()));
    QVBoxLayout* layout = new QVBoxLayout(&dialog);
    QTableWidget* table = new QTableWidget(&dialog);
    table->setColumnCount(5);
    table->setHorizontalHeaderLabels(
        QStringList() << tr("Change") << tr("Type") << tr("Name") << tr("Base/path") << tr("Detail"));
    table->setRowCount((int)differences.size());
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->horizontalHeader()->setStretchLastSection(true);
    for (size_t i = 0; i < differences.size(); i++) {
        const QStringList columns = QStringList()
            << differences[i].kind
            << differences[i].itemType
            << differences[i].name
            << differences[i].where
            << differences[i].detail;
        for (int j = 0; j < columns.size(); j++)
            table->setItem((int)i, j, new QTableWidgetItem(columns[j]));
    }
    fitTableColumns(table);
    layout->addWidget(table);

    QHBoxLayout* buttons = new QHBoxLayout;
    QPushButton* copyAll = new QPushButton(tr("Copy all"), &dialog);
    QDialogButtonBox* close = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    connect(close, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(copyAll, &QPushButton::clicked, &dialog, [table] {
        QStringList lines;
        for (int row = 0; row < table->rowCount(); row++) {
            QStringList cells;
            for (int column = 0; column < table->columnCount(); column++)
                cells << (table->item(row, column) ? table->item(row, column)->text() : QString());
            lines << cells.join(QStringLiteral("\t"));
        }
        QApplication::clipboard()->setText(lines.join(QStringLiteral("\n")));
    });
    buttons->addWidget(copyAll);
    buttons->addStretch();
    buttons->addWidget(close);
    layout->addLayout(buttons);
    dialog.resize(900, 500);
    dialog.exec();
}

void UEFITool::clearRecentlyOpenedFilesList()
{
    recentFiles.clear();
    updateRecentFilesMenu();
}

void UEFITool::copyItemName()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    clipboard->clear();
    clipboard->setText(model->name(index));
}

void UEFITool::expandItemRecursively()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    // Expand the whole section
    recursivelyUpdateItemExpandedState(index, true);
}

void UEFITool::collapseItemRecursively()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    // Collapse the whole section
    ui->structureTreeView->collapse(index);
    recursivelyUpdateItemExpandedState(index, false);
}

void UEFITool::recursivelyUpdateItemExpandedState(QModelIndex index, bool state)
{
    if (!index.isValid())
        return;

    ui->structureTreeView->setExpanded(index, state);

    for (int i = 0; i < model->rowCount(index); i++) {
        UModelIndex current = model->index(i, 0, index);
        recursivelyUpdateItemExpandedState(current, state);
    }
}

void UEFITool::hashCrc32()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    QByteArray data = model->full(index);
    doCrc32(data);
}

void UEFITool::hashSha1()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    QByteArray data = model->full(index);
    doSha1(data);
}

void UEFITool::hashSha256()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    QByteArray data = model->full(index);
    doSha256(data);
}

void UEFITool::hashSha384()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    QByteArray data = model->full(index);
    doSha384(data);
}

void UEFITool::hashSha512()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    QByteArray data = model->full(index);
    doSha512(data);
}

void UEFITool::hashSm3()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    QByteArray data = model->full(index);
    doSm3(data);
}

void UEFITool::hashBodyCrc32()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    QByteArray data = model->body(index);
    doCrc32(data);
}

void UEFITool::hashBodySha1()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    QByteArray data = model->body(index);
    doSha1(data);
}

void UEFITool::hashBodySha256()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    QByteArray data = model->body(index);
    doSha256(data);
}

void UEFITool::hashBodySha384()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    QByteArray data = model->body(index);
    doSha384(data);
}

void UEFITool::hashBodySha512()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    QByteArray data = model->body(index);
    doSha512(data);
}

void UEFITool::hashBodySm3()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    QByteArray data = model->body(index);
    doSm3(data);
}

void UEFITool::hashUncompressedCrc32()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    QByteArray data = model->uncompressedData(index);
    doCrc32(data);
}

void UEFITool::hashUncompressedSha1()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    QByteArray data = model->uncompressedData(index);
    doSha1(data);
}

void UEFITool::hashUncompressedSha256()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    QByteArray data = model->uncompressedData(index);
    doSha256(data);
}

void UEFITool::hashUncompressedSha384()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    QByteArray data = model->uncompressedData(index);
    doSha384(data);
}

void UEFITool::hashUncompressedSha512()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    QByteArray data = model->uncompressedData(index);
    doSha512(data);
}

void UEFITool::hashUncompressedSm3()
{
    QModelIndex index = ui->structureTreeView->selectionModel()->currentIndex();
    if (!index.isValid())
        return;

    QByteArray data = model->uncompressedData(index);
    doSm3(data);
}

void UEFITool::doCrc32(QByteArray data)
{
    uint32_t crc =
        (uint32_t)crc32(0, reinterpret_cast<const uint8_t*>(data.constData()), (unsigned int)data.size());
    QString value = usprintf("%08X", crc);

    clipboard->clear();
    clipboard->setText(value);
    QMessageBox::information(this, tr("CRC32"), value, QMessageBox::Ok);
}

void UEFITool::doSha1(QByteArray data)
{
    UINT8 digest[SHA1_HASH_SIZE] = { };
    QString value;

    // SHA1
    sha1(data.constData(), data.size(), digest);
    for (UINT8 i = 0; i < SHA1_HASH_SIZE; i++) {
        value += usprintf("%02X", digest[i]);
    }

    clipboard->clear();
    clipboard->setText(value);
    QMessageBox::information(this, tr("SHA1"), value, QMessageBox::Ok);
}

void UEFITool::doSha256(QByteArray data)
{
    UINT8 digest[SHA256_HASH_SIZE] = { };
    QString value;

    // SHA2-256
    sha256(data.constData(), data.size(), digest);
    for (UINT8 i = 0; i < SHA256_HASH_SIZE; i++) {
        value += usprintf("%02X", digest[i]);
    }

    clipboard->clear();
    clipboard->setText(value);
    QMessageBox::information(this, tr("SHA2-256"), value, QMessageBox::Ok);
}

void UEFITool::doSha384(QByteArray data)
{
    UINT8 digest[SHA384_HASH_SIZE] = { };
    QString value;

    // SHA2-384
    sha384(data.constData(), data.size(), digest);
    for (UINT8 i = 0; i < SHA384_HASH_SIZE; i++) {
        value += usprintf("%02X", digest[i]);
    }

    clipboard->clear();
    clipboard->setText(value);
    QMessageBox::information(this, tr("SHA2-384"), value, QMessageBox::Ok);
}

void UEFITool::doSha512(QByteArray data)
{
    UINT8 digest[SHA512_HASH_SIZE] = { };
    QString value;

    // SHA2-512
    sha512(data.constData(), data.size(), digest);
    for (UINT8 i = 0; i < SHA512_HASH_SIZE; i++) {
        value += usprintf("%02X", digest[i]);
    }

    clipboard->clear();
    clipboard->setText(value);
    QMessageBox::information(this, tr("SHA2-512"), value, QMessageBox::Ok);
}

void UEFITool::doSm3(QByteArray data)
{
    UINT8 digest[SM3_HASH_SIZE] = { };
    QString value;

    // SM3
    sm3(data.constData(), data.size(), digest);
    for (UINT8 i = 0; i < SM3_HASH_SIZE; i++) {
        value += usprintf("%02X", digest[i]);
    }

    clipboard->clear();
    clipboard->setText(value);
    QMessageBox::information(this, tr("SM3"), value, QMessageBox::Ok);
}
