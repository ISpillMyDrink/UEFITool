/* repairguide.h

  Copyright (c) 2026, Nikolaj Schlej. All rights reserved.
  This program and the accompanying materials
  are licensed and made available under the terms and conditions of the BSD License
  which accompanies this distribution.  The full text of the license may be found at
  http://opensource.org/licenses/bsd-license.php

  THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
  WITHWARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

  */

#ifndef REPAIRGUIDE_H
#define REPAIRGUIDE_H

#include <QDialog>
#include <vector>

#include "../common/treemodel.h"

class QListWidget;
class QPushButton;
class QTextBrowser;

// A topic links a short, original summary to a page of the UEFI Repair Guide. Only pages that exist and whose
// claims were checked against this build are listed
struct RepairGuideTopic {
    const char* id;
    const char* title;
    const char* summary;
    const char* url;
    const char* extraTitle; // optional second link, or NULL
    const char* extraUrl;
};

const std::vector<RepairGuideTopic> & repairGuideTopics();
const RepairGuideTopic* repairGuideTopicById(const char* id);
const RepairGuideTopic* repairGuideTopicForItem(const TreeModel & model, const UModelIndex & index);

class RepairGuideDialog : public QDialog {
    Q_OBJECT

public:
    explicit RepairGuideDialog(QWidget* parent = 0);
    void showTopic(const char* id);

private slots:
    void showSelectedTopic(int row);
    void openSelectedTopic();

private:
    QListWidget* topicList;
    QTextBrowser* text;
    QPushButton* openButton;
};

#endif // REPAIRGUIDE_H
