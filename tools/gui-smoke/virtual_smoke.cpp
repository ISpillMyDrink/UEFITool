// Opens an image in the GUI and prints the Virtual view's top-level rows. Used by run.sh to check that a PFAT
// shows the assembled flashable image as a derived root and that the Physical view keeps only its blocks.

#include <QAbstractItemModel>
#include <QApplication>
#include <QCheckBox>
#include <QSortFilterProxyModel>
#include <QAction>
#include <QDockWidget>
#include <QFontMetricsF>
#include <QHexView/model/qhexdocument.h>
#include <QHexView/qhexview.h>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTreeView>

#include <cstring>

#include <cstdio>

#include "ffsbuilder.h"
#include "treemodel.h"
#include "uefitool.h"

static void countStates(const TreeModel & model, const QModelIndex & index, int & changed, int & derived)
{
    if (index.isValid()) {
        if (model.viewState(index) == ViewStateChanged)
            changed++;
        else if (model.viewState(index) == ViewStateDerived)
            derived++;
    }
    for (int i = 0; i < model.rowCount(index); i++)
        countStates(model, model.index(i, 0, index), changed, derived);
}

static void printChanged(const TreeModel & model, const QModelIndex & index, int & shown)
{
    if (index.isValid() && model.viewState(index) == ViewStateChanged && shown < 20) {
        std::printf("    changed: %s | %s | %s | base=%08X size=%u compressed=%d\n",
                    qPrintable(model.name(index)), qPrintable(model.text(index)),
                    qPrintable(model.data(index.sibling(index.row(), 2), Qt::DisplayRole).toString()),
                    model.base(index), model.fullSize(index), (int)model.compressed(index));
        shown++;
    }
    for (int i = 0; i < model.rowCount(index); i++)
        printChanged(model, model.index(i, 0, index), shown);
}

static int countRows(const QAbstractItemModel & model, const QModelIndex & parent)
{
    int count = 0;
    for (int i = 0; i < model.rowCount(parent); i++) {
        count++;
        count += countRows(model, model.index(i, 0, parent));
    }
    return count;
}

static UModelIndex findText(const TreeModel & model, const UModelIndex & parent, const QString & text)
{
    if (parent.isValid() && model.text(parent) == text)
        return parent;
    for (int i = 0; i < model.rowCount(parent); i++) {
        const UModelIndex found = findText(model, model.index(i, 0, parent), text);
        if (found.isValid())
            return found;
    }
    return UModelIndex();
}

static UModelIndex findFile(const TreeModel & model, const UModelIndex & parent)
{
    if (parent.isValid() && model.type(parent) == Types::File && model.bodySize(parent) > 16)
        return parent;
    for (int i = 0; i < model.rowCount(parent); i++) {
        const UModelIndex found = findFile(model, model.index(i, 0, parent));
        if (found.isValid())
            return found;
    }
    return UModelIndex();
}

static UModelIndex findType(const TreeModel & model, const UModelIndex & parent, const UINT8 type)
{
    if (parent.isValid() && model.type(parent) == type)
        return parent;
    for (int i = 0; i < model.rowCount(parent); i++) {
        const UModelIndex found = findType(model, model.index(i, 0, parent), type);
        if (found.isValid())
            return found;
    }
    return UModelIndex();
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    if (argc < 2)
        return 2;

    UEFITool tool;
    tool.openImageFile(QString::fromLocal8Bit(argv[1]));
    const bool invoked = QMetaObject::invokeMethod(&tool, "refreshVirtualView", Qt::DirectConnection);
    std::printf("refresh invoked: %s\n", invoked ? "yes" : "no");

    QTreeView* physical = tool.findChild<QTreeView*>("structureTreeView");
    QTreeView* virtualView = tool.findChild<QTreeView*>("virtualTreeView");
    if (!physical || !virtualView || !virtualView->model())
        return 3;

    std::printf("physical roots: %d\n", physical->model()->rowCount());
    TreeModel* physicalModel = static_cast<TreeModel*>(physical->model());
    const UModelIndex nestedImage = findText(*physicalModel, QModelIndex(), "BIOSIMG");
    if (nestedImage.isValid())
        std::printf("physical expands to iFlash image: %s\n", physical->isExpanded(nestedImage) ? "yes" : "no");
    else
        std::printf("physical root expanded: %s\n",
                    physical->isExpanded(physical->model()->index(0, 0)) ? "yes" : "no");
    std::printf("extract button removed: %s\n",
                tool.findChild<QWidget*>("virtualExtractButton") ? "no" : "yes");
    std::printf("virtual context menu: %s\n",
                virtualView->contextMenuPolicy() == Qt::CustomContextMenu ? "yes" : "no");
    std::printf("hex patch button: %s\n", tool.findChild<QPushButton*>("hexApplyButton") ? "yes" : "no");
    QAction* replaceWithImage = tool.findChild<QAction*>("actionReplaceWithImage");
    std::printf("cross-image replace action: %s\n", replaceWithImage ? "yes" : "no");
    QAction* identity = tool.findChild<QAction*>("actionIdentityInfo");
    std::printf("identity information action: %s\n", identity ? "yes" : "no");
    QAction* transplant = tool.findChild<QAction*>("actionTransplantBlock");
    std::printf("transplant block action: %s\n", transplant ? "yes" : "no");
    QAction* compare = tool.findChild<QAction*>("actionCompareImages");
    std::printf("compare images action: %s\n", compare ? "yes" : "no");
    QAction* insertInto = tool.findChild<QAction*>("actionInsertInto");
    QAction* insertBefore = tool.findChild<QAction*>("actionInsertBefore");
    QAction* insertAfter = tool.findChild<QAction*>("actionInsertAfter");
    QAction* hexAction = tool.findChild<QAction*>("actionHexView");
    QAction* bodyHexAction = tool.findChild<QAction*>("actionBodyHexView");
    std::printf("insert actions: %s\n",
                insertInto && insertBefore && insertAfter ? "yes" : "no");
    QDockWidget* hexDock = tool.findChild<QDockWidget*>("hexViewDock");
    QHexView* hexView = hexDock ? hexDock->findChild<QHexView*>() : nullptr;
    const QAbstractItemModel* model = virtualView->model();
    const int initialRoots = model->rowCount();
    std::printf("virtual roots: %d\n", initialRoots);
    for (int row = 0; row < model->rowCount(); row++) {
        const QModelIndex index = model->index(row, 0);
        std::printf("  %s | %s | %s | %s | %s\n",
                    qPrintable(model->data(index, Qt::DisplayRole).toString()),
                    qPrintable(model->data(index.sibling(row, 2), Qt::DisplayRole).toString()),
                    qPrintable(model->data(index.sibling(row, 3), Qt::DisplayRole).toString()),
                    qPrintable(model->data(index.sibling(row, 4), Qt::DisplayRole).toString()),
                    qPrintable(model->data(index, Qt::UserRole).toString().left(80)));
    }
    const QSortFilterProxyModel* proxy = qobject_cast<const QSortFilterProxyModel*>(model);
    if (proxy) {
        const TreeModel* source = static_cast<const TreeModel*>(proxy->sourceModel());
        const QModelIndex sourceRoot = proxy->mapToSource(model->index(0, 0));
        std::printf("root state: %u\n", (unsigned)source->viewState(sourceRoot));
    }
    if (model->rowCount() > 0) {
        virtualView->setCurrentIndex(model->index(0, 0));
        QCoreApplication::processEvents();
        QAction* replace = tool.findChild<QAction*>("actionReplace");
        QAction* save = tool.findChild<QAction*>("actionSaveImageFile");
        QPlainTextEdit* info = tool.findChild<QPlainTextEdit*>("infoEdit");
        std::printf("virtual selection disables Replace: %s, keeps Save: %s\n",
                    replace && !replace->isEnabled() ? "yes" : "no",
                    save && save->isEnabled() ? "yes" : "no");
        std::printf("info mentions read-only: %s, source blocks: %s\n",
                    info && info->toPlainText().contains("Read-only") ? "yes" : "no",
                    info && info->toPlainText().contains("Source blocks:") ? "yes" : "no");

        if (proxy && hexView) {
            const TreeModel* source = static_cast<const TreeModel*>(proxy->sourceModel());
            const QModelIndex rootSource = proxy->mapToSource(model->index(0, 0));
            const qint64 rootShown = hexView->hexDocument() ? hexView->hexDocument()->length() : 0;
            std::printf("virtual root hex view: %lld of %u bytes, action enabled: %s\n",
                        (long long)rootShown, source->fullSize(rootSource),
                        hexAction && hexAction->isEnabled() ? "yes" : "no");

            const UModelIndex fileSource = findType(*source, QModelIndex(), Types::File);
            const QModelIndex fileProxy = proxy->mapFromSource(fileSource);
            if (fileProxy.isValid()) {
                virtualView->setCurrentIndex(fileProxy);
                QCoreApplication::processEvents();
                const qint64 shown = hexView->hexDocument() ? hexView->hexDocument()->length() : 0;
                std::printf("virtual file hex view: %lld of %u bytes, body/hex actions: %s/%s\n",
                            (long long)shown, source->fullSize(fileSource),
                            bodyHexAction && bodyHexAction->isEnabled() ? "yes" : "no",
                            hexAction && hexAction->isEnabled() ? "yes" : "no");
            }

            // Both the dock and the dialog hex views size their rows from font metrics
            bool fontTracks = true;
            const QList<QHexView*> hexViews = tool.findChildren<QHexView*>();
            for (QHexView* view : hexViews) {
                QFont largerFont = view->font();
                largerFont.setPointSize(largerFont.pointSize() + 4);
                view->setFont(largerFont);
                QCoreApplication::processEvents();
                fontTracks = fontTracks
                    && qAbs(view->headerRect().height() - QFontMetricsF(largerFont).height()) < 0.5;
            }
            std::printf("hex line height follows font in %d views: %s\n", (int)hexViews.size(),
                        fontTracks ? "yes" : "no");
        }

        physical->setCurrentIndex(physical->model()->index(0, 0));
        QCoreApplication::processEvents();
        QAction* rebuild = tool.findChild<QAction*>("actionRebuild");
        std::printf("physical selection re-enables Rebuild: %s\n",
                    rebuild && rebuild->isEnabled() ? "yes" : "no");
        if (hexView) {
            const QModelIndex physicalRoot = physical->model()->index(0, 0);
            const qint64 shown = hexView->hexDocument() ? hexView->hexDocument()->length() : 0;
            std::printf("physical root hex view: %lld of %u bytes\n", (long long)shown,
                        physicalModel->fullSize(physicalRoot));
        }
        const UModelIndex file = findFile(*physicalModel, QModelIndex());
        if (file.isValid()) {
            physical->setCurrentIndex(file);
            QCoreApplication::processEvents();
            std::printf("physical file enables insert before/after: %s/%s\n",
                        insertBefore && insertBefore->isEnabled() ? "yes" : "no",
                        insertAfter && insertAfter->isEnabled() ? "yes" : "no");
        }
    }
    QCheckBox* onlyChanges = tool.findChild<QCheckBox*>("virtualOnlyChanges");
    if (onlyChanges) {
        onlyChanges->setChecked(true);
        std::printf("virtual roots with only-changes: %d\n", model->rowCount());
    }
    if (argc > 2 && strcmp(argv[2], "--edit") == 0) {
        TreeModel* source = static_cast<TreeModel*>(physical->model());
        const UModelIndex file = findFile(*source, QModelIndex());
        if (!file.isValid())
            return 5;
        UByteArray replacement = source->body(file);
        replacement[0] = (char)(replacement[0] ^ 0xFF);
        FfsOperations operations(source);
        if (operations.replace(file, replacement, REPLACE_MODE_BODY) != U_SUCCESS)
            return 6;
        QMetaObject::invokeMethod(&tool, "refreshVirtualView", Qt::DirectConnection);
        std::printf("edited image virtual roots: %d\n", model->rowCount());
        if (model->rowCount() > 0) {
            const QModelIndex root = model->index(0, 0);
            std::printf("  edited root: %s | %s | %s\n",
                        qPrintable(model->data(root, Qt::DisplayRole).toString()),
                        qPrintable(model->data(root.sibling(0, 4), Qt::DisplayRole).toString()),
                        qPrintable(model->data(root, Qt::UserRole).toString().left(40)));
        }
        const QSortFilterProxyModel* editProxy = qobject_cast<const QSortFilterProxyModel*>(model);
        if (editProxy) {
            const TreeModel* edited = static_cast<const TreeModel*>(editProxy->sourceModel());
            int changed = 0, derived = 0;
            for (int i = 0; i < edited->rowCount(); i++)
                countStates(*edited, edited->index(i, 0), changed, derived);
            std::printf("edited states: changed=%d derived=%d total=%d\n", changed, derived,
                        countRows(*edited, QModelIndex()));
            int shown = 0;
            for (int i = 0; i < edited->rowCount(); i++)
                printChanged(*edited, edited->index(i, 0), shown);
        }
        if (onlyChanges) {
            onlyChanges->setChecked(true);
            std::printf("edited roots with only-changes: %d, visible items: %d\n", model->rowCount(),
                        countRows(*model, QModelIndex()));
        }
    }
    return initialRoots > 0 ? 0 : 1;
}
