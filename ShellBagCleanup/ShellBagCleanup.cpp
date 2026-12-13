#include "ShellBagCleanup.h"

ShellBagCleanup::ShellBagCleanup(QWidget *parent)
    : QWidget(parent)
    , ui(new Ui::ShellBagCleanupClass())
{
    ui->setupUi(this);
}

ShellBagCleanup::~ShellBagCleanup()
{
    delete ui;
}

