// Checks that the UEFI variable editor constructs with an empty tree and, when an image is given, over the
// setup forms and NVRAM variables the image holds. Built and run by run.sh against the gui-qt5 build.

#include <QApplication>
#include <QComboBox>
#include <QFile>
#include <QPushButton>
#include <QTableWidget>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

#include <cstdio>

#include "ffsbuilder.h"
#include "nvrameditor.h"
#include "ffsparser.h"
#include "variableeditordialog.h"

int main(int argc, char** argv)
{
    QApplication app(argc, argv);

    TreeModel empty;
    FfsOperations emptyOperations(&empty);
    VariableEditorDialog emptyDialog(&empty, &emptyOperations);
    QTreeWidget* emptyTree = emptyDialog.findChild<QTreeWidget*>("questionTree");
    QTableWidget* emptyTable = emptyDialog.findChild<QTableWidget*>("variableTable");
    if (!emptyTree || !emptyTable) {
        std::printf("empty tree: widgets missing\n");
        return 1;
    }
    std::printf("empty tree: questions=%d variables=%d\n", emptyTree->topLevelItemCount(), emptyTable->rowCount());

    if (argc < 2)
        return 0;

    QFile file(QString::fromLocal8Bit(argv[1]));
    if (!file.open(QIODevice::ReadOnly))
        return 2;
    const QByteArray raw = file.readAll();
    const UByteArray image(raw.constData(), (int)raw.size());
    TreeModel model;
    FfsParser parser(&model);
    if (parser.parse(image) != U_SUCCESS)
        return 3;
    FfsOperations operations(&model);
    VariableEditorDialog dialog(&model, &operations);
    QTreeWidget* tree = dialog.findChild<QTreeWidget*>("questionTree");
    QTableWidget* table = dialog.findChild<QTableWidget*>("variableTable");
    if (!tree || !table)
        return 4;
    std::printf("image: questions=%d variables=%d\n", tree->topLevelItemCount(), table->rowCount());

    // Edit a known fixed-size setting when the image has it. The model is changed in memory only.
    QTreeWidgetItemIterator it(tree);
    while (*it) {
        if ((*it)->text(0).contains("VT-d", Qt::CaseInsensitive))
            break;
        ++it;
    }
    if (*it) {
        tree->setCurrentItem(*it);
        QComboBox* value = dialog.findChild<QComboBox*>("valueCombo");
        QPushButton* apply = dialog.findChild<QPushButton*>("applyButton");
        if (value && apply && value->isEnabled()) {
            const int disabled = value->findText("Disabled");
            if (disabled >= 0)
                value->setCurrentIndex(disabled);
            else
                value->setEditText("0");
            apply->click();
            std::vector<NvramVariable> variables = NvramEditor::collect(&model);
            UByteArray body;
            const bool found = NvramEditor::findBody(&model, variables,
                                                     UString("EC87D643-EBA4-4BB5-A1E5-3F3E36B20DA9"),
                                                     UString("Setup"), 0x1669, body);
            std::printf("edited: changed=%d value42=%d\n", dialog.hasChanges(),
                        found ? (int)body.at(0x42) : -1);
            if (!dialog.hasChanges() || !found || body.at(0x42) != 0)
                return 5;
        }
    }
    return 0;
}
