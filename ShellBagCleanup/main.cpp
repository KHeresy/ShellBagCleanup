#include "ShellBagCleanup.h"
#include <QtWidgets/QApplication>

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    ShellBagCleanup window;
    window.show();
    return app.exec();
}
