// Checks that the GUI builds the repair guide entry points and can construct the dialog without a display.
// Built and run by run.sh against the gui-qt5 build in .local/builds.

#include <QAction>
#include <QApplication>

#include <cstdio>

#include "repairguide.h"
#include "uefitool.h"

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    UEFITool tool;

    bool helpAction = false;
    bool itemAction = false;
    bool variableAction = false;
    for (QAction* action : tool.findChildren<QAction*>()) {
        if (action->text() == "UEFI Repair Guide")
            helpAction = true;
        if (action->text() == "Repair Guide for Selected Item")
            itemAction = true;
        if (action->objectName() == "actionVariableEditor")
            variableAction = true;
    }

    RepairGuideDialog dialog(NULL);
    dialog.showTopic("bootguard");

    std::printf("help action: %s, context action: %s, variable action: %s\n", helpAction ? "yes" : "no",
                itemAction ? "yes" : "no", variableAction ? "yes" : "no");
    return helpAction && itemAction && variableAction ? 0 : 1;
}
