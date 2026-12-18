/* hexviewdialog.cpp

 Copyright (c) 2016, Nikolaj Schlej. All rights reserved.
 This program and the accompanying materials
 are licensed and made available under the terms and conditions of the BSD License
 which accompanies this distribution.  The full text of the license may be found at
 http://opensource.org/licenses/bsd-license.php

 THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
 WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

 */

#include "hexviewdialog.h"

#include <QDialogButtonBox>
#include <QPushButton>

#include "../common/basetypes.h"

HexViewDialog::HexViewDialog(QWidget* parent)
    : QDialog(parent, Qt::WindowTitleHint | Qt::WindowSystemMenuHint | Qt::WindowCloseButtonHint),
      ui(new Ui::HexViewDialog),
      hexView(NULL),
      applyButton(NULL),
      currentType(fullHexView),
      patchEnabled(false)
{
    // Create UI
    ui->setupUi(this);
    hexView = new QHexView(this);
    hexView->setReadOnly(true);
    ui->layout->addWidget(hexView);

    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Close, this);
    applyButton = buttons->button(QDialogButtonBox::Apply);
    applyButton->setObjectName("hexApplyButton");
    applyButton->setText(tr("Apply patch"));
    applyButton->setEnabled(false);
    connect(applyButton, &QPushButton::clicked, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(hexView->hexDocument(), &QHexDocument::changed, this,
            [this] { applyButton->setEnabled(patchEnabled && hexView->isModified()); });
    ui->layout->addWidget(buttons);
}

HexViewDialog::~HexViewDialog()
{
    delete hexView;
    delete ui;
}

void HexViewDialog::setFont(const QFont & font)
{
    hexView->setFont(font);
}

void HexViewDialog::setItem(const UModelIndex & index, HexViewType type, const bool allowPatch)
{
    currentType = type;
    patchEnabled = allowPatch && type != uncompressedHexView;
    hexView->setReadOnly(!patchEnabled);
    applyButton->setEnabled(false);
    hexView->clearChanges();

    const TreeModel* model = static_cast<const TreeModel*>(index.model());
    UString itemName = model->name(index);
    UString itemText = model->text(index);

    // Set hex data and dialog title
    QByteArray hexdata;
    UString dialogTitle;

    switch (type) {
        case fullHexView:
            dialogTitle = UString("Hex view: ");
            hexdata = model->full(index);
            // A derived virtual root has no bytes of its own, only the assembled image
            if (hexdata.isEmpty())
                hexdata = model->uncompressedData(index);
            break;
        case bodyHexView:
            dialogTitle = UString("Body hex view: ");
            hexdata = model->body(index);
            break;
        case uncompressedHexView:
            dialogTitle = UString("Uncompressed hex view: ");
            hexdata = model->uncompressedData(index);
            break;
    }

    dialogTitle += itemText.isEmpty() ? itemName : itemName + " | " + itemText;
    setWindowTitle(dialogTitle);
    hexView->setData(hexdata);
    // setData replaces the bytes and drops the changes, so the button follows the new document
    applyButton->setEnabled(false);
}

UByteArray HexViewDialog::patchedData() const
{
    QHexDocument* document = hexView->hexDocument();
    if (!document)
        return UByteArray();
    const QByteArray bytes = document->read(0, (int)document->length());
    return UByteArray(bytes.constData(), bytes.size());
}

UINT8 HexViewDialog::patchMode() const
{
    return currentType == bodyHexView ? REPLACE_MODE_BODY : REPLACE_MODE_AS_IS;
}

bool HexViewDialog::patchApplied() const
{
    return patchEnabled && hexView->isModified();
}
