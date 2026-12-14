#include "ShellBagCleanup.h"
#include "..\ShellBagCore\ShellBagCore.h"

#include <QtWidgets/QHeaderView>
#include <QtWidgets/QLabel>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPlainTextEdit>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QTreeWidget>
#include <QtWidgets/QVBoxLayout>

#include <system_error>

ShellBagCleanup::ShellBagCleanup(QWidget *parent)
    : QWidget(parent)
    , ui(new Ui::ShellBagCleanupClass())
{
    ui->setupUi(this);

    auto *layout = new QVBoxLayout(this);
    auto *scanButton = new QPushButton(tr("Scan registry (read-only)"), this);
    auto *summary = new QLabel(tr("No scan has been performed."), this);
    auto *nodes = new QTreeWidget(this);
    nodes->setColumnCount(4);
    nodes->setHeaderLabels({tr("BagMRU key"), tr("Folder path"), tr("Path status"), tr("NodeSlot")});
    nodes->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    nodes->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    auto *diagnostics = new QPlainTextEdit(this);
    diagnostics->setReadOnly(true);
    diagnostics->setPlaceholderText(tr("Scan diagnostics"));
    layout->addWidget(scanButton);
    layout->addWidget(summary);
    layout->addWidget(nodes, 3);
    layout->addWidget(new QLabel(tr("Diagnostics"), this));
    layout->addWidget(diagnostics, 1);

    connect(scanButton, &QPushButton::clicked, this, [this, scanButton, summary, nodes, diagnostics]() {
        scanButton->setEnabled(false);
        nodes->clear();
        diagnostics->clear();
        try
        {
            const auto result = ShellBagCore::scanCurrentUser();
            std::size_t resolvedPaths = 0;
            for (const auto &node : result.nodes)
            {
                const auto slot = node.slot ? QString::number(*node.slot) : tr("None");
                QString pathStatus;
                switch (node.pathStatus)
                {
                case ShellBagCore::Node::PathStatus::Resolved:
                    pathStatus = tr("Resolved");
                    ++resolvedPaths;
                    break;
                case ShellBagCore::Node::PathStatus::ShellPathUnavailable:
                    pathStatus = tr("Not a filesystem path or Shell conversion failed");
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
                new QTreeWidgetItem(nodes, {QString::fromStdWString(node.registryPath),
                    node.folderPath ? QString::fromStdWString(*node.folderPath) : QString(), pathStatus, slot});
            }
            for (const auto &entry : result.diagnostics)
                diagnostics->appendPlainText(QString::fromStdWString(entry.location) + ": " +
                    QString::fromStdWString(entry.message));
            summary->setText(tr("BagMRU nodes: %1; filesystem paths resolved: %2; numeric Bags: %3; diagnostics: %4.")
                .arg(result.nodes.size()).arg(resolvedPaths).arg(result.bagCount).arg(result.diagnostics.size()));
        }
        catch (const std::system_error &error)
        {
            summary->setText(tr("Scan failed; no results are available."));
            QMessageBox::critical(this, tr("Scan failed"), QString::fromLocal8Bit(error.what()));
        }
        scanButton->setEnabled(true);
    });
}

ShellBagCleanup::~ShellBagCleanup()
{
    delete ui;
}

