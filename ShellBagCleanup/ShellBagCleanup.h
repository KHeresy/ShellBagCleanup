#pragma once

#include "..\ShellBagCore\ShellBagCore.h"
#include <QtWidgets/QWidget>
#include <QtCore/QSet>
#include "ui_ShellBagCleanup.h"

#include <optional>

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
    std::optional<ShellBagCore::ScanResult> scanResult;
    std::optional<ShellBagCore::RegistrySnapshot> scanSnapshot;
    QSet<QString> autoSelectedMissing;
    QSet<QString> pathRuleSelectedItems;
    QString lastToggledRegistryPath;
    bool folderRulesValid = true;
    bool folderSettingsSaveFailed = false;
};

