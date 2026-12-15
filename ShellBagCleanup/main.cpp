#include "ShellBagCleanup.h"
#include <QtWidgets/QApplication>

namespace
{
    constexpr char applicationVersion[] = "0.1.0";
}

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("ShellBagCleanup"));
    app.setApplicationName(QStringLiteral("ShellBagCleanup"));
    app.setApplicationVersion(QString::fromLatin1(applicationVersion));
    ShellBagCleanup window;
    window.setWindowTitle(app.applicationName() + QStringLiteral(" ") + app.applicationVersion());
    window.show();
    return app.exec();
}
