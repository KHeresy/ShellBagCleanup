#include "ShellBagCleanup.h"
#include "..\ShellBagCore\ShellBagCore.h"

#include <QtWidgets/QHeaderView>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QTreeWidget>

#include <system_error>

ShellBagCleanup::ShellBagCleanup(QWidget *parent)
    : QWidget(parent)
    , ui(new Ui::ShellBagCleanupClass())
{
    ui->setupUi(this);

    auto *header = ui->nodesTreeWidget->header();
    header->setSectionResizeMode(QHeaderView::Interactive);
    header->setStretchLastSection(false);
    ui->nodesTreeWidget->setColumnWidth(0, 130);
    ui->nodesTreeWidget->setColumnWidth(1, 200);
    ui->nodesTreeWidget->setColumnWidth(2, 150);
    ui->nodesTreeWidget->setColumnWidth(3, 180);
    ui->nodesTreeWidget->setColumnWidth(4, 70);

    connect(ui->scanButton, &QPushButton::clicked, this, [this]() {
        ui->scanButton->setEnabled(false);
        ui->nodesTreeWidget->setSortingEnabled(false);
        ui->nodesTreeWidget->clear();
        ui->diagnosticsTextEdit->clear();
        try
        {
            const auto result = ShellBagCore::scanCurrentUser();
            std::size_t resolvedPaths = 0;
            std::size_t shellNames = 0;
            for (const auto &node : result.nodes)
            {
                if (node.shellDisplayName) ++shellNames;
                const auto slot = node.slot ? QString::number(*node.slot) : tr("None");
                QString pathStatus;
                switch (node.pathStatus)
                {
                case ShellBagCore::Node::PathStatus::Resolved:
                    pathStatus = tr("Resolved");
                    ++resolvedPaths;
                    break;
                case ShellBagCore::Node::PathStatus::NonFileSystem:
                    pathStatus = tr("Non-filesystem Shell item");
                    break;
                case ShellBagCore::Node::PathStatus::FileSystemPathUnavailable:
                    pathStatus = tr("Filesystem item; path conversion failed");
                    break;
                case ShellBagCore::Node::PathStatus::ShellInfoUnavailable:
                    pathStatus = tr("Shell details unavailable");
                    break;
                case ShellBagCore::Node::PathStatus::InvalidItemList:
                    pathStatus = tr("Invalid Shell item list");
                    break;
                case ShellBagCore::Node::PathStatus::MissingItemData:
                    pathStatus = tr("Missing child item data");
                    break;
                case ShellBagCore::Node::PathStatus::ParentUnresolved:
                    pathStatus = tr("Parent PIDL unavailable");
                    break;
                }
                new QTreeWidgetItem(ui->nodesTreeWidget, {QString::fromStdWString(node.registryPath),
                    node.folderPath ? QString::fromStdWString(*node.folderPath) : QString(),
                    node.shellDisplayName ? QString::fromStdWString(*node.shellDisplayName) : QString(), pathStatus, slot});
            }
            for (const auto &entry : result.diagnostics)
                ui->diagnosticsTextEdit->appendPlainText(QString::fromStdWString(entry.location) + ": " +
                    QString::fromStdWString(entry.message));
            ui->summaryLabel->setText(tr("BagMRU nodes: %1; filesystem paths resolved: %2; Shell names: %3; numeric Bags: %4; diagnostics: %5.")
                .arg(result.nodes.size()).arg(resolvedPaths).arg(shellNames).arg(result.bagCount).arg(result.diagnostics.size()));
        }
        catch (const std::system_error &error)
        {
            ui->summaryLabel->setText(tr("Scan failed; no results are available."));
            QMessageBox::critical(this, tr("Scan failed"), QString::fromLocal8Bit(error.what()));
        }
        ui->nodesTreeWidget->setSortingEnabled(true);
        ui->scanButton->setEnabled(true);
    });
}

ShellBagCleanup::~ShellBagCleanup()
{
    delete ui;
}

