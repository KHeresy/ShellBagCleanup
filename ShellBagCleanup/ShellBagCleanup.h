#pragma once

#include <QtWidgets/QWidget>
#include "ui_ShellBagCleanup.h"

QT_BEGIN_NAMESPACE
namespace Ui { class ShellBagCleanupClass; };
QT_END_NAMESPACE

class ShellBagCleanup : public QWidget
{
    Q_OBJECT

public:
    ShellBagCleanup(QWidget *parent = nullptr);
    ~ShellBagCleanup();

private:
    Ui::ShellBagCleanupClass *ui;
};

