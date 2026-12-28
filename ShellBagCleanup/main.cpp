#include "ShellBagCleanup.h"
#include <QtCore/QLibraryInfo>
#include <QtCore/QLocale>
#include <QtCore/QTranslator>
#include <QtGui/QIcon>
#include <QtWidgets/QApplication>

namespace
{
    constexpr char applicationVersion[] = "0.1.2";

    void installTranslations(QApplication &app, QTranslator &qtTranslator, QTranslator &appTranslator)
    {
        const auto locale = QLocale::system();
        const auto appTranslationsDir = QCoreApplication::applicationDirPath() + QStringLiteral("/translations");
        const auto qtTranslationsDir = QLibraryInfo::path(QLibraryInfo::TranslationsPath);

        if (qtTranslator.load(locale, QStringLiteral("qtbase"), QStringLiteral("_"), appTranslationsDir) ||
            qtTranslator.load(locale, QStringLiteral("qtbase"), QStringLiteral("_"), qtTranslationsDir))
        {
            app.installTranslator(&qtTranslator);
        }

        if (appTranslator.load(locale, QStringLiteral("ShellBagCleanup"), QStringLiteral("_"), appTranslationsDir))
        {
            app.installTranslator(&appTranslator);
        }
    }
}

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("ShellBagCleanup"));
    app.setApplicationName(QStringLiteral("ShellBagCleanup"));
    app.setApplicationVersion(QString::fromLatin1(applicationVersion));
    app.setWindowIcon(QIcon(QStringLiteral(":/ShellBagCleanup/AppIcon.ico")));

    QTranslator qtTranslator;
    QTranslator appTranslator;
    installTranslations(app, qtTranslator, appTranslator);

    ShellBagCleanup window;
    window.setWindowTitle(app.applicationName() + QStringLiteral(" ") + app.applicationVersion());
    window.show();
    return app.exec();
}
