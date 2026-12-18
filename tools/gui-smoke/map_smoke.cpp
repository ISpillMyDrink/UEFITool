// Prints the repair guide topic that the selected item types map to. Built and run by run.sh against the
// gui-qt5 build and a real or crafted image in the corpus.

#include <QApplication>
#include <QFile>

#include <cstdio>

#include "ffsparser.h"
#include "repairguide.h"

static UModelIndex findType(const TreeModel & model, const UModelIndex & parent, const UINT8 type,
                            const bool anySubtype, const UINT8 subtype)
{
    if (parent.isValid() && model.type(parent) == type && (anySubtype || model.subtype(parent) == subtype))
        return parent;
    for (int i = 0; i < model.rowCount(parent); i++) {
        const UModelIndex found = findType(model, model.index(i, 0, parent), type, anySubtype, subtype);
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

    QFile file(QString::fromLocal8Bit(argv[1]));
    if (!file.open(QIODevice::ReadOnly))
        return 3;
    const QByteArray raw = file.readAll();
    const UByteArray image(raw.constData(), (int)raw.size());

    TreeModel model;
    FfsParser parser(&model);
    if (parser.parse(image) != U_SUCCESS)
        return 4;

    const struct {
        UINT8 type;
        UINT8 subtype;
        bool anySubtype;
        const char* what;
    } cases[] = {
        { Types::Volume, Subtypes::NvramVolume, false, "nvram" },
        { Types::DirectoryRegion, 0, true, "psp" },
        { Types::Region, Subtypes::MeRegion, false, "me" },
        { Types::Padding, 0, true, "serial" },
        { Types::File, 0, true, "extracting-updates" },
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const UModelIndex index = findType(model, UModelIndex(), cases[i].type, cases[i].anySubtype,
                                           cases[i].subtype);
        if (!index.isValid()) {
            std::printf("%s: not found\n", cases[i].what);
            continue;
        }
        const RepairGuideTopic* topic = repairGuideTopicForItem(model, index);
        std::printf("%s -> %s\n", cases[i].what, topic ? topic->id : "(none)");
    }
    return 0;
}
