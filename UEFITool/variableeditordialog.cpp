/* variableeditordialog.cpp

Copyright (c) 2026, Nikolaj Schlej. All rights reserved.
This program and the accompanying materials
are licensed and made available under the terms and conditions of the BSD License
which accompanies this distribution.  The full text of the license may be found at
http://opensource.org/licenses/bsd-license.php.

THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

*/

#include "variableeditordialog.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QMenu>
#include <QColor>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTextBrowser>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QVBoxLayout>

#include "../common/formats/uefi/uefi_section.h"
#include "../common/types.h"
#include "../common/utility.h"

namespace {

const int VARIABLE_DIALOG_WIDTH = 1100;
const int VARIABLE_DIALOG_HEIGHT = 700;
const int QUESTION_COLUMNS = 3;
const int VISIBILITY_COLUMN = 2;
const int VISIBILITY_COLUMN_WIDTH = 330;
const int QUESTION_FLEX = 3;
const int VARIABLE_COLUMNS = 6;
const int VARIABLE_NAME_COLUMN = 0;
const int VARIABLE_GUID_COLUMN = 1;
const int VARIABLE_SIZE_COLUMN = 2;
const int VARIABLE_COPIES_COLUMN = 3;
const int VARIABLE_DEFAULTS_COLUMN = 4;
const int VARIABLE_ATTRIBUTES_COLUMN = 5;
const int BUTTON_VALUE = 1;
const int BUTTON_DISABLED = 0;
const int DECIMAL_RADIX = 10;
const int HIDDEN_RED = 0xB0;
const int HIDDEN_GREEN = 0x40;
const int HIDDEN_BLUE = 0x00;
const int GRAY_RED = 0x80;
const int GRAY_GREEN = 0x60;
const int GRAY_BLUE = 0x00;

} // namespace

static QString expandedValue(const Hii::Question & question, const UINT64 value)
{
    QString text = Hii::formatValue(question, value);
    if (question.valueType == Hii::ValueTypeNumeric || question.valueType == Hii::ValueTypeOneOf)
        text += QString(" (0x%1)").arg(value, 0, 16);
    return text;
}

VariableEditorDialog::VariableEditorDialog(TreeModel* treeModel, FfsOperations* ffsOperations, QWidget* parent)
    : QDialog(parent),
      model(treeModel),
      operations(ffsOperations),
      changed(false),
      currentQuestion(-1),
      moduleCombo(NULL),
      filterEdit(NULL),
      questionTree(NULL),
      details(NULL),
      valueCombo(NULL),
      defaultsCheck(NULL),
      applyButton(NULL),
      variableTable(NULL),
      statusLabel(NULL)
{
    buildUi();
    scan();
}

void VariableEditorDialog::buildUi()
{
    setWindowTitle(tr("UEFI Variables and Setup Visibility"));
    resize(VARIABLE_DIALOG_WIDTH, VARIABLE_DIALOG_HEIGHT);

    QVBoxLayout* layout = new QVBoxLayout(this);

    QHBoxLayout* moduleRow = new QHBoxLayout;
    moduleRow->addWidget(new QLabel(tr("Setup module:"), this));
    moduleCombo = new QComboBox(this);
    moduleCombo->setObjectName("moduleCombo");
    moduleCombo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    moduleRow->addWidget(moduleCombo, 1);
    moduleRow->addWidget(new QLabel(tr("Filter:"), this));
    filterEdit = new QLineEdit(this);
    filterEdit->setObjectName("filterEdit");
    filterEdit->setClearButtonEnabled(true);
    moduleRow->addWidget(filterEdit, 1);
    layout->addLayout(moduleRow);

    QSplitter* splitter = new QSplitter(Qt::Vertical, this);

    QSplitter* questionSplitter = new QSplitter(Qt::Horizontal, splitter);
    questionTree = new QTreeWidget(questionSplitter);
    questionTree->setObjectName("questionTree");
    questionTree->setColumnCount(QUESTION_COLUMNS);
    questionTree->setHeaderLabels(
        QStringList() << tr("Setup question") << tr("Current value") << tr("Visibility"));
    questionTree->setSelectionMode(QAbstractItemView::SingleSelection);
    questionTree->setAlternatingRowColors(true);
    questionTree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    questionTree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    questionTree->header()->setSectionResizeMode(VISIBILITY_COLUMN, QHeaderView::Interactive);
    questionTree->setColumnWidth(VISIBILITY_COLUMN, VISIBILITY_COLUMN_WIDTH);

    QWidget* detailWidget = new QWidget(questionSplitter);
    QVBoxLayout* detailLayout = new QVBoxLayout(detailWidget);
    details = new QTextBrowser(detailWidget);
    detailLayout->addWidget(details, 1);

    QHBoxLayout* editRow = new QHBoxLayout;
    editRow->addWidget(new QLabel(tr("Value:"), detailWidget));
    valueCombo = new QComboBox(detailWidget);
    valueCombo->setObjectName("valueCombo");
    valueCombo->setEditable(false);
    editRow->addWidget(valueCombo, 1);
    defaultsCheck = new QCheckBox(tr("Also update default copies"), detailWidget);
    defaultsCheck->setObjectName("defaultsCheck");
    editRow->addWidget(defaultsCheck);
    applyButton = new QPushButton(tr("Apply"), detailWidget);
    applyButton->setObjectName("applyButton");
    editRow->addWidget(applyButton);
    detailLayout->addLayout(editRow);

    questionSplitter->addWidget(questionTree);
    questionSplitter->addWidget(detailWidget);
    questionSplitter->setStretchFactor(0, QUESTION_FLEX);
    questionSplitter->setStretchFactor(1, 2);

    QGroupBox* variableBox = new QGroupBox(tr("NVRAM variables"), splitter);
    QVBoxLayout* variableLayout = new QVBoxLayout(variableBox);
    variableTable = new QTableWidget(variableBox);
    variableTable->setObjectName("variableTable");
    variableTable->setColumnCount(VARIABLE_COLUMNS);
    variableTable->setHorizontalHeaderLabels(QStringList()
                                             << tr("Name")
                                             << tr("GUID")
                                             << tr("Size")
                                             << tr("Live copies")
                                             << tr("Default copies")
                                             << tr("Attributes"));
    variableTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    variableTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    variableTable->setAlternatingRowColors(true);
    variableTable->horizontalHeader()->setStretchLastSection(true);
    variableLayout->addWidget(variableTable);

    splitter->addWidget(questionSplitter);
    splitter->addWidget(variableBox);
    splitter->setStretchFactor(0, QUESTION_FLEX);
    splitter->setStretchFactor(1, 1);
    layout->addWidget(splitter, 1);

    QHBoxLayout* bottomRow = new QHBoxLayout;
    statusLabel = new QLabel(this);
    statusLabel->setObjectName("statusLabel");
    statusLabel->setWordWrap(true);
    bottomRow->addWidget(statusLabel, 1);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    bottomRow->addWidget(buttons);
    layout->addLayout(bottomRow);

    connect(buttons, SIGNAL(rejected()), this, SLOT(reject()));
    connect(moduleCombo, SIGNAL(currentIndexChanged(int)), this, SLOT(moduleChanged(int)));
    connect(questionTree, SIGNAL(currentItemChanged(QTreeWidgetItem*, QTreeWidgetItem*)), this,
            SLOT(questionChanged()));
    connect(filterEdit, SIGNAL(textChanged(const QString &)), this, SLOT(filterChanged(const QString &)));
    connect(applyButton, SIGNAL(clicked()), this, SLOT(applyValue()));
    questionTree->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(questionTree, SIGNAL(customContextMenuRequested(const QPoint &)), this,
            SLOT(questionContextMenu(const QPoint &)));
    variableTable->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(variableTable, SIGNAL(customContextMenuRequested(const QPoint &)), this,
            SLOT(variableContextMenu(const QPoint &)));

    applyButton->setEnabled(false);
    valueCombo->setEnabled(false);
    defaultsCheck->setEnabled(false);
}

void VariableEditorDialog::scan()
{
    QApplication::setOverrideCursor(Qt::WaitCursor);
    std::vector<UString> messages;
    variables = NvramEditor::collect(model, &messages);
    modules.clear();
    collectSections(UModelIndex());
    populateModules();
    populateVariables();
    populateQuestions();
    QApplication::restoreOverrideCursor();

    if (modules.empty() && variables.empty())
        statusLabel->setText(tr("No HII setup forms and no NVRAM variables were found in this image."));
    else if (modules.empty())
        statusLabel->setText(tr("No HII setup forms were found; the NVRAM variables are listed below."));
    else if (variables.empty())
        statusLabel->setText(tr("No NVRAM variables were found; visibility is shown without live values."));
    else
        statusLabel->setText(tr("Select a setup question to see its value and the scope that controls it."));

    for (size_t i = 0; i < messages.size(); i++)
        statusLabel->setText(statusLabel->text() + QString("\n") + messages[i]);
}

void VariableEditorDialog::collectHiiModules(const UModelIndex & item)
{
    const UByteArray body = model->body(item);
    std::vector<UINT32> offsets;
    if (body.isEmpty() || Hii::findFormPackages(body, offsets) != U_SUCCESS)
        return;
    for (size_t j = 0; j < offsets.size(); j++) {
        Hii::Database database;
        if (Hii::parseFormPackage(body, offsets[j], database) != U_SUCCESS)
            continue;
        Module module;
        module.source = item;
        module.database = database;
        modules.push_back(module);
    }
}

void VariableEditorDialog::collectSections(const UModelIndex & parent)
{
    for (int i = 0; i < model->rowCount(parent); i++) {
        const UModelIndex item = model->index(i, 0, parent);
        const UINT8 subtype = model->subtype(item);
        const bool imageSection =
            subtype == EFI_SECTION_PE32 || subtype == EFI_SECTION_PIC || subtype == EFI_SECTION_TE;
        if (model->type(item) == Types::Section && imageSection)
            collectHiiModules(item);
        collectSections(item);
    }
}

void VariableEditorDialog::populateModules()
{
    const QSignalBlocker blocker(moduleCombo);
    moduleCombo->clear();
    for (size_t i = 0; i < modules.size(); i++) {
        const Hii::Database & database = modules[i].database;
        QString title = database.formSets.empty() ? tr("Setup forms") : database.formSets[0].title;
        if (title.isEmpty())
            title = tr("Setup forms");
        QString source = model->name(modules[i].source);
        if (!model->text(modules[i].source).isEmpty())
            source = model->text(modules[i].source);
        const QString label = source.isEmpty() ? title : title + QString(" - ") + source;
        moduleCombo->addItem(label);
    }
    if (!modules.empty())
        moduleCombo->setCurrentIndex(0);
}

void VariableEditorDialog::populateVariables()
{
    groups.clear();
    std::map<UString, VariableGroup> byKey;
    for (size_t i = 0; i < variables.size(); i++) {
        const NvramVariable & variable = variables[i];
        const UString key = variable.guid + UString("|") + variable.name;
        std::map<UString, VariableGroup>::iterator found = byKey.find(key);
        if (found == byKey.end()) {
            VariableGroup group;
            group.guid = variable.guid;
            group.name = variable.name;
            group.size = variable.bodySize;
            group.attributes = variable.attributes;
            found = byKey.insert(std::make_pair(key, group)).first;
        }
        if (variable.isDefault)
            found->second.defaults++;
        else
            found->second.copies++;
    }
    for (std::map<UString, VariableGroup>::const_iterator it = byKey.begin(); it != byKey.end(); ++it)
        groups.push_back(it->second);

    variableTable->setRowCount((int)groups.size());
    for (size_t i = 0; i < groups.size(); i++) {
        const VariableGroup & group = groups[i];
        const QString name = group.name.isEmpty() ? tr("(unnamed)") : group.name;
        variableTable->setItem((int)i, VARIABLE_NAME_COLUMN, new QTableWidgetItem(name));
        variableTable->setItem((int)i, VARIABLE_GUID_COLUMN, new QTableWidgetItem(group.guid));
        variableTable->setItem((int)i, VARIABLE_SIZE_COLUMN,
                               new QTableWidgetItem(QString("0x%1").arg(group.size, 0, 16)));
        variableTable->setItem((int)i, VARIABLE_COPIES_COLUMN,
                               new QTableWidgetItem(QString::number(group.copies)));
        variableTable->setItem((int)i, VARIABLE_DEFAULTS_COLUMN,
                               new QTableWidgetItem(QString::number(group.defaults)));
        variableTable->setItem((int)i, VARIABLE_ATTRIBUTES_COLUMN,
                               new QTableWidgetItem(QString("0x%1").arg(group.attributes, 0, 16)));
    }
    variableTable->resizeColumnsToContents();
    variableTable->horizontalHeader()->setStretchLastSection(true);
}

void VariableEditorDialog::populateQuestions()
{
    questionTree->clear();
    storeBodies.clear();
    values.clear();
    prompts.clear();
    questionById.clear();
    currentQuestion = -1;

    const int moduleIndex = moduleCombo->currentIndex();
    if (moduleIndex < 0 || (size_t)moduleIndex >= modules.size()) {
        applyButton->setEnabled(false);
        valueCombo->setEnabled(false);
        defaultsCheck->setEnabled(false);
        details->clear();
        return;
    }

    const Hii::Database & database = modules[(size_t)moduleIndex].database;
    for (size_t i = 0; i < database.varStores.size(); i++) {
        const Hii::VarStore & varStore = database.varStores[i];
        if (varStore.guid.isEmpty())
            continue;
        UByteArray body;
        if (NvramEditor::findBody(model, variables, varStore.guid, varStore.name, varStore.size, body, NULL))
            storeBodies[varStore.id] = body;
    }

    // Read every question's value and prompt before evaluating any scope, as a scope can name a question that
    // comes later in the forms package
    for (size_t i = 0; i < database.questions.size(); i++) {
        const Hii::Question & question = database.questions[i];
        prompts[question.questionId] = question.prompt;
        questionById[question.questionId] = &question;
        UINT64 value = 0;
        if (Hii::readQuestionValue(question, storeBodies, value))
            values[question.questionId] = value;
    }

    QMap<UINT16, QTreeWidgetItem*> formItems;
    for (size_t i = 0; i < database.questions.size(); i++) {
        const Hii::Question & question = database.questions[i];
        QTreeWidgetItem* formItem = formItems.value(question.formId, NULL);
        if (!formItem) {
            QString title = question.formTitle;
            if (title.isEmpty())
                title = question.formId ? QString("Form %1").arg(question.formId, 0, 16) : tr("Form");
            formItem = new QTreeWidgetItem(questionTree);
            formItem->setText(0, title);
            formItem->setFirstColumnSpanned(true);
            formItems.insert(question.formId, formItem);
        }

        const Hii::Visibility visibility = Hii::evaluateVisibility(question, values, prompts);
        QTreeWidgetItem* item = new QTreeWidgetItem(formItem);
        QString prompt = question.prompt;
        if (prompt.isEmpty())
            prompt = Hii::questionKindName(question.opcode) + QString(" %1").arg(question.questionId, 0, 16);
        item->setText(0, prompt);
        item->setText(1, valueText(question));
        item->setText(2, visibility.reason);
        item->setData(0, Qt::UserRole, (int)i);
        item->setData(0, Qt::UserRole + 1, question.formId);
        item->setData(0, Qt::UserRole + 2, question.questionId);
        item->setToolTip(1, valueText(question));
        item->setToolTip(2, visibility.reason);
        if (visibility.state == Hii::UnconditionallyHidden)
            item->setForeground(2, QColor(Qt::red));
        else if (visibility.state == Hii::ConditionallyHidden || visibility.state == Hii::Disabled)
            item->setForeground(2, QColor(HIDDEN_RED, HIDDEN_GREEN, HIDDEN_BLUE));
        else if (visibility.state == Hii::GrayedOut)
            item->setForeground(2, QColor(GRAY_RED, GRAY_GREEN, GRAY_BLUE));
        else if (visibility.state == Hii::UnknownVisibility)
            item->setForeground(2, QColor(Qt::darkGray));
    }

    questionTree->expandAll();
    applyFilter();
    if (questionTree->topLevelItemCount() > 0) {
        QTreeWidgetItem* first = questionTree->topLevelItem(0);
        if (first->childCount() > 0)
            questionTree->setCurrentItem(first->child(0));
    }
}

UString VariableEditorDialog::valueText(const Hii::Question & question) const
{
    if (question.opcode == Hii::RefOp)
        return QString("Form 0x%1").arg(question.targetFormId, 0, 16);
    if (question.valueType == Hii::ValueTypeString || question.valueType == Hii::ValueTypePassword)
        return tr("(not readable as a number)");
    if (question.valueSize == 0)
        return QString();
    const std::map<UINT16, UINT64>::const_iterator found = values.find(question.questionId);
    if (found == values.end())
        return tr("(no live variable)");
    return expandedValue(question, found->second);
}

void VariableEditorDialog::moduleChanged(int index)
{
    if (index >= 0)
        populateQuestions();
}

void VariableEditorDialog::questionChanged()
{
    QTreeWidgetItem* item = questionTree->currentItem();
    if (!item || item->data(0, Qt::UserRole).isNull()) {
        currentQuestion = -1;
        details->clear();
        applyButton->setEnabled(false);
        valueCombo->setEnabled(false);
        defaultsCheck->setEnabled(false);
        return;
    }
    const int index = item->data(0, Qt::UserRole).toInt();
    currentQuestion = index;
    showQuestion(index);
}

const Hii::Question* VariableEditorDialog::selectedQuestion() const
{
    const int moduleIndex = moduleCombo->currentIndex();
    if (moduleIndex < 0
        || (size_t)moduleIndex >= modules.size()
        || currentQuestion < 0
        || (size_t)currentQuestion >= modules[(size_t)moduleIndex].database.questions.size())
        return NULL;
    return &modules[(size_t)moduleIndex].database.questions[(size_t)currentQuestion];
}

void VariableEditorDialog::showQuestion(const int questionIndex)
{
    const int moduleIndex = moduleCombo->currentIndex();
    if (moduleIndex < 0 || (size_t)moduleIndex >= modules.size())
        return;
    const Hii::Database & database = modules[(size_t)moduleIndex].database;
    if (questionIndex < 0 || (size_t)questionIndex >= database.questions.size())
        return;
    const Hii::Question & question = database.questions[(size_t)questionIndex];
    const Hii::Visibility visibility = Hii::evaluateVisibility(question, values, prompts);

    QString html;
    QString questionTitle = question.prompt;
    if (questionTitle.isEmpty())
        questionTitle = Hii::questionKindName(question.opcode);
    html += QString("<b>%1</b><br>").arg(questionTitle.toHtmlEscaped());
    if (!question.help.isEmpty())
        html += QString("<p>%1</p>").arg(question.help.toHtmlEscaped());
    html += QString("<table>");
    html +=
        QString("<tr><td>Kind</td><td>%1</td></tr>").arg(Hii::questionKindName(question.opcode).toHtmlEscaped());
    html += QString("<tr><td>Question ID</td><td>0x%1</td></tr>").arg(question.questionId, 0, 16);
    html += QString("<tr><td>Form</td><td>%1 (0x%2)</td></tr>")
                .arg(question.formTitle.toHtmlEscaped())
                .arg(question.formId, 0, 16);
    QString formSetTitle = question.formSetTitle;
    if (formSetTitle.isEmpty())
        formSetTitle = question.formSetGuid;
    html += QString("<tr><td>Form set</td><td>%1</td></tr>").arg(formSetTitle.toHtmlEscaped());
    if (!question.varStoreGuid.isEmpty()) {
        const QString varStore = question.varStoreName.isEmpty() ? question.varStoreGuid : question.varStoreName;
        html += QString("<tr><td>Var store</td><td>%1 (0x%2, 0x%3 bytes)</td></tr>")
                    .arg(varStore.toHtmlEscaped())
                    .arg(question.varStoreId, 0, 16)
                    .arg(question.varStoreSize, 0, 16);
        if (question.varStoreNameValue)
            html += QString("<tr><td>Variable name</td><td>%1</td></tr>").arg(question.varName.toHtmlEscaped());
        else
            html += QString("<tr><td>Offset</td><td>0x%1</td></tr>").arg(question.varStoreInfo, 0, 16);
    }
    if (question.opcode == Hii::RefOp)
        html += QString("<tr><td>Target form</td><td>0x%1</td></tr>").arg(question.targetFormId, 0, 16);
    html += QString("<tr><td>IFR offset</td><td>0x%1</td></tr>").arg(question.ifrOffset, 0, 16);
    html += QString("<tr><td>Visibility</td><td><b>%1</b></td></tr>").arg(visibility.reason.toHtmlEscaped());
    const UString suggestion = Hii::suggestVisibility(question, values, prompts, questionById);
    if (!suggestion.isEmpty())
        html += QString("<tr><td>To reveal</td><td>%1</td></tr>").arg(suggestion.toHtmlEscaped());
    if (!question.options.empty()) {
        QString options;
        for (size_t i = 0; i < question.options.size(); i++) {
            if (i)
                options += QString(", ");
            options +=
                QString("%1 = %2").arg(question.options[i].text.toHtmlEscaped()).arg(question.options[i].value);
            if (question.options[i].isDefault)
                options += tr(" (default)");
        }
        html += QString("<tr><td>Options</td><td>%1</td></tr>").arg(options);
    }
    html += QString("</table>");
    details->setHtml(html);

    const bool editableType = question.valueType == Hii::ValueTypeCheckBox
        || question.valueType == Hii::ValueTypeOneOf
        || question.valueType == Hii::ValueTypeNumeric;
    const bool editableField =
        !question.varStoreGuid.isEmpty() && !question.varStoreNameValue && question.valueSize > 0 && editableType;
    const bool hasStore = storeBodies.find(question.varStoreId) != storeBodies.end();
    const bool editable = editableField && hasStore;
    valueCombo->clear();
    if (editable) {
        const std::map<UINT16, UINT64>::const_iterator current = values.find(question.questionId);
        const UINT64 value = current == values.end() ? 0 : current->second;
        if (!question.options.empty()) {
            valueCombo->setEditable(false);
            for (size_t i = 0; i < question.options.size(); i++) {
                valueCombo->addItem(question.options[i].text,
                                    QVariant::fromValue<qulonglong>(question.options[i].value));
                if (question.options[i].value == value)
                    valueCombo->setCurrentIndex((int)i);
            }
        }
        else if (question.valueType == Hii::ValueTypeCheckBox) {
            valueCombo->setEditable(false);
            valueCombo->addItem(tr("Disabled"), QVariant::fromValue<qulonglong>(BUTTON_DISABLED));
            valueCombo->addItem(tr("Enabled"), QVariant::fromValue<qulonglong>(BUTTON_VALUE));
            if (value)
                valueCombo->setCurrentIndex(BUTTON_VALUE);
            else
                valueCombo->setCurrentIndex(BUTTON_DISABLED);
        }
        else {
            valueCombo->setEditable(true);
            valueCombo->addItem(QString::number(value));
            valueCombo->setCurrentIndex(0);
        }
        valueCombo->setEnabled(true);
        defaultsCheck->setEnabled(true);
        applyButton->setEnabled(true);
    }
    else {
        valueCombo->setEditable(false);
        valueCombo->setEnabled(false);
        defaultsCheck->setEnabled(false);
        applyButton->setEnabled(false);
        if (question.valueType == Hii::ValueTypeString || question.valueType == Hii::ValueTypePassword)
            valueCombo->addItem(tr("String/password values are read-only here"));
        else
            valueCombo->addItem(tr("This item has no editable varstore value"));
    }
}

void VariableEditorDialog::applyValue()
{
    const Hii::Question* question = selectedQuestion();
    if (!question)
        return;
    bool ok = false;
    qulonglong value = 0;
    if (!valueCombo->isEditable() && valueCombo->currentData().isValid()) {
        value = valueCombo->currentData().toULongLong(&ok);
    }
    else {
        const QString text = valueCombo->currentText().trimmed();
        value = text.toULongLong(&ok, 0);
        if (!ok)
            value = text.toULongLong(&ok, DECIMAL_RADIX);
    }
    if (!ok) {
        QMessageBox::warning(this, tr("Invalid value"), tr("Enter a decimal or 0x-prefixed value."));
        return;
    }
    if (!question->options.empty()) {
        bool found = false;
        for (size_t i = 0; i < question->options.size(); i++) {
            if (question->options[i].value == (UINT64)value) {
                found = true;
                break;
            }
        }
        if (!found) {
            QMessageBox::warning(this, tr("Invalid value"), tr("Choose one of the listed options."));
            return;
        }
    }
    else if (question->valueType == Hii::ValueTypeCheckBox) {
        value = value ? 1 : 0;
    }
    else if (question->valueSize > 0 && (UINT64)value < question->minValue) {
        QMessageBox::warning(this, tr("Invalid value"), tr("The value is below the question's minimum."));
        return;
    }
    else if (question->valueSize > 0 && (UINT64)value > question->maxValue) {
        QMessageBox::warning(this, tr("Invalid value"), tr("The value is above the question's maximum."));
        return;
    }

    UByteArray bytes((int)question->valueSize, '\0');
    for (UINT32 i = 0; i < question->valueSize; i++)
        bytes[(int)i] = (char)(UINT8)(value >> (8 * i));

    const UString formSetGuid = question->formSetGuid;
    const UINT16 formId = question->formId;
    const UINT16 questionId = question->questionId;
    std::vector<UString> messages;
    UINT32 patched = 0;
    const USTATUS result = NvramEditor::applyValue(
        model, operations, variables, question->varStoreGuid, question->varStoreName, question->varStoreSize,
        question->varStoreInfo, bytes, defaultsCheck->isChecked(), messages, patched);
    if (result) {
        QString text = errorCodeToUString(result);
        for (size_t i = 0; i < messages.size(); i++)
            text += QString("\n") + messages[i];
        QMessageBox::warning(this, tr("Writing the variable failed"), text);
        return;
    }

    changed = true;
    scan();
    selectQuestion(formSetGuid, formId, questionId);
    statusLabel->setText(tr("Patched %1 NVRAM copy/copies. Save the image to keep the change.").arg(patched));
}

void VariableEditorDialog::selectQuestion(const UString & formSetGuid, const UINT16 formId,
                                          const UINT16 questionId)
{
    for (size_t i = 0; i < modules.size(); i++) {
        const Hii::Database & database = modules[i].database;
        bool hasFormSet = formSetGuid.isEmpty();
        for (size_t j = 0; j < database.formSets.size(); j++) {
            if (database.formSets[j].guid == formSetGuid)
                hasFormSet = true;
        }
        if (!hasFormSet)
            continue;
        {
            const QSignalBlocker blocker(moduleCombo);
            moduleCombo->setCurrentIndex((int)i);
        }
        populateQuestions();
        QTreeWidgetItemIterator it(questionTree);
        while (*it) {
            QTreeWidgetItem* item = *it;
            if (!item->data(0, Qt::UserRole).isNull()
                && item->data(0, Qt::UserRole + 1).toUInt() == formId
                && item->data(0, Qt::UserRole + 2).toUInt() == questionId) {
                questionTree->setCurrentItem(item);
                return;
            }
            ++it;
        }
    }
}

void VariableEditorDialog::filterChanged(const QString & text)
{
    Q_UNUSED(text);
    applyFilter();
}

void VariableEditorDialog::applyFilter()
{
    const QString filter = filterEdit->text().trimmed();
    for (int i = 0; i < questionTree->topLevelItemCount(); i++) {
        QTreeWidgetItem* form = questionTree->topLevelItem(i);
        bool any = false;
        for (int j = 0; j < form->childCount(); j++) {
            QTreeWidgetItem* item = form->child(j);
            const bool match = filter.isEmpty()
                || item->text(0).contains(filter, Qt::CaseInsensitive)
                || item->text(1).contains(filter, Qt::CaseInsensitive)
                || item->text(2).contains(filter, Qt::CaseInsensitive);
            item->setHidden(!match);
            any = any || match;
        }
        form->setHidden(!any);
    }
}

void VariableEditorDialog::questionContextMenu(const QPoint & position)
{
    QMenu menu(this);
    QAction* copy = menu.addAction(tr("Copy"));
    QAction* copyAll = menu.addAction(tr("Copy all"));
    QAction* chosen = menu.exec(questionTree->viewport()->mapToGlobal(position));
    if (chosen == copy)
        copyQuestions(false);
    else if (chosen == copyAll)
        copyQuestions(true);
}

void VariableEditorDialog::variableContextMenu(const QPoint & position)
{
    QMenu menu(this);
    QAction* copy = menu.addAction(tr("Copy"));
    QAction* copyAll = menu.addAction(tr("Copy all"));
    QAction* chosen = menu.exec(variableTable->viewport()->mapToGlobal(position));
    if (chosen == copy)
        copyVariables(false);
    else if (chosen == copyAll)
        copyVariables(true);
}

void VariableEditorDialog::copyQuestions(const bool all)
{
    QString text;
    QTreeWidgetItemIterator it(questionTree);
    while (*it) {
        QTreeWidgetItem* item = *it;
        if (!item->data(0, Qt::UserRole).isNull() && (all || item == questionTree->currentItem())) {
            if (!text.isEmpty())
                text += QLatin1Char('\n');
            text += item->text(0) + QLatin1Char('\t') + item->text(1) + QLatin1Char('\t') + item->text(2);
        }
        ++it;
    }
    QApplication::clipboard()->setText(text);
}

void VariableEditorDialog::copyVariables(const bool all)
{
    QString text;
    const int current = variableTable->currentRow();
    for (int row = 0; row < variableTable->rowCount(); row++) {
        if (!all && row != current)
            continue;
        QString line;
        for (int column = 0; column < variableTable->columnCount(); column++) {
            if (column)
                line += QLatin1Char('\t');
            line += variableTable->item(row, column) ? variableTable->item(row, column)->text() : QString();
        }
        if (!text.isEmpty())
            text += QLatin1Char('\n');
        text += line;
    }
    QApplication::clipboard()->setText(text);
}
