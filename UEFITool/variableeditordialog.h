/* variableeditordialog.h

Copyright (c) 2026, Nikolaj Schlej. All rights reserved.
This program and the accompanying materials
are licensed and made available under the terms and conditions of the BSD License
which accompanies this distribution.  The full text of the license may be found at
http://opensource.org/licenses/bsd-license.php.

THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

*/

#ifndef VARIABLEEDITORDIALOG_H
#define VARIABLEEDITORDIALOG_H

#include <QDialog>
#include <QMap>
#include <QPoint>
#include <QString>
#include <map>
#include <vector>

#include "../common/ffsbuilder.h"
#include "../common/hiiparser.h"
#include "../common/nvrameditor.h"
#include "../common/treemodel.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;
class QTextBrowser;
class QTreeWidget;
class QTreeWidgetItem;

// Shows the setup questions of every HII forms package in the image next to their live NVRAM values, the
// scope that hides or grays each one out, and a small editor for the value types that fit a fixed varstore
// field. The dialog edits the tree through FfsOperations, so the main window's save path sees the change.
class VariableEditorDialog : public QDialog {
    Q_OBJECT

public:
    explicit VariableEditorDialog(TreeModel* model, FfsOperations* operations, QWidget* parent = 0);

    bool hasChanges() const { return changed; }

private slots:
    void moduleChanged(int index);
    void questionChanged();
    void applyValue();
    void filterChanged(const QString & text);
    void questionContextMenu(const QPoint & position);
    void variableContextMenu(const QPoint & position);
    void copyQuestions(const bool all);
    void copyVariables(const bool all);

private:
    struct Module {
        UModelIndex source;
        Hii::Database database;
    };
    struct VariableGroup {
        UString guid;
        UString name;
        UINT32 size;
        UINT32 attributes;
        UINT32 copies;
        UINT32 defaults;

        VariableGroup() : size(0), attributes(0), copies(0), defaults(0) { }
    };

    TreeModel* model;
    FfsOperations* operations;
    bool changed;

    std::vector<Module> modules;
    std::vector<NvramVariable> variables;
    std::vector<VariableGroup> groups;
    std::map<UINT16, UByteArray> storeBodies;
    std::map<UINT16, UINT64> values;
    std::map<UINT16, UString> prompts;
    std::map<UINT16, const Hii::Question*> questionById;
    int currentQuestion;

    QComboBox* moduleCombo;
    QLineEdit* filterEdit;
    QTreeWidget* questionTree;
    QTextBrowser* details;
    QComboBox* valueCombo;
    QCheckBox* defaultsCheck;
    QPushButton* applyButton;
    QTableWidget* variableTable;
    QLabel* statusLabel;

    void buildUi();
    void scan();
    void collectSections(const UModelIndex & parent);
    void collectHiiModules(const UModelIndex & item);
    void populateModules();
    void populateQuestions();
    void populateVariables();
    void showQuestion(const int questionIndex);
    void applyFilter();
    void selectQuestion(const UString & formSetGuid, const UINT16 formId, const UINT16 questionId);
    const Hii::Question* selectedQuestion() const;
    UString valueText(const Hii::Question & question) const;
};

#endif // VARIABLEEDITORDIALOG_H
