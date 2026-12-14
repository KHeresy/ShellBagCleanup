#include "ShellBagCleanup.h"
#include "..\ShellBagCore\ShellBagCore.h"

#include <QtCore/QDir>
#include <QtCore/QSignalBlocker>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QMenu>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QTreeWidget>

#include <system_error>

namespace
{
    QString normalizedFolderPath(const QString &path)
    {
        if (path.isEmpty()) return {};
        const auto normalized = QDir::cleanPath(QDir::fromNativeSeparators(path));
        return QDir::isAbsolutePath(normalized) ? normalized : QString();
    }

    bool isDescendant(const QString &parent, const QString &child, QChar separator)
    {
        if (parent.isEmpty() || child.isEmpty()) return false;
        const auto prefix = parent.endsWith(separator) ? parent : parent + separator;
        return child.size() > prefix.size() && child.startsWith(prefix, Qt::CaseInsensitive);
    }
}

ShellBagCleanup::ShellBagCleanup(QWidget *parent)
    : QWidget(parent)
    , ui(new Ui::ShellBagCleanupClass())
{
    ui->setupUi(this);

    const auto updateDiagnosticsVisibility = [this]() {
        const bool hasDiagnostics = !ui->diagnosticsTextEdit->toPlainText().isEmpty();
        ui->diagnosticsLabel->setVisible(hasDiagnostics);
        ui->diagnosticsTextEdit->setVisible(hasDiagnostics);
    };
    connect(ui->diagnosticsTextEdit, &QPlainTextEdit::textChanged, this, updateDiagnosticsVisibility);
    updateDiagnosticsVisibility();

    auto *header = ui->nodesTreeWidget->header();
    header->setSectionResizeMode(QHeaderView::Interactive);
    header->setStretchLastSection(false);
    ui->nodesTreeWidget->setColumnWidth(0, 60);
    ui->nodesTreeWidget->setColumnWidth(1, 130);
    ui->nodesTreeWidget->setColumnWidth(2, 200);
    ui->nodesTreeWidget->setColumnWidth(3, 150);
    ui->nodesTreeWidget->setColumnWidth(4, 180);
    ui->nodesTreeWidget->setColumnWidth(5, 70);

    const auto updateSelection = [this]() {
        int count = 0;
        bool hasSelectableItems = false;
        for (int i = 0; i < ui->nodesTreeWidget->topLevelItemCount(); ++i)
        {
            hasSelectableItems |= ui->nodesTreeWidget->topLevelItem(i)->data(0, Qt::CheckStateRole).isValid();
            if (ui->nodesTreeWidget->topLevelItem(i)->checkState(0) == Qt::Checked) ++count;
        }
        ui->selectionLabel->setText(tr("Selected: %1 (selection only; nothing is deleted)").arg(count));
        ui->clearSelectionButton->setEnabled(count != 0);
        ui->selectMissingButton->setEnabled(hasSelectableItems);
    };

    connect(ui->nodesTreeWidget, &QTreeWidget::itemChanged, this,
        [updateSelection](QTreeWidgetItem *, int column) {
            if (column == 0) updateSelection();
        });
    connect(ui->clearSelectionButton, &QPushButton::clicked, this, [this, updateSelection]() {
        const bool sortingEnabled = ui->nodesTreeWidget->isSortingEnabled();
        ui->nodesTreeWidget->setSortingEnabled(false);
        {
            const QSignalBlocker blocker(ui->nodesTreeWidget);
            for (int i = 0; i < ui->nodesTreeWidget->topLevelItemCount(); ++i)
            {
                auto *item = ui->nodesTreeWidget->topLevelItem(i);
                if (item->checkState(0) == Qt::Checked) item->setCheckState(0, Qt::Unchecked);
            }
        }
        ui->nodesTreeWidget->setSortingEnabled(sortingEnabled);
        updateSelection();
    });

    connect(ui->selectMissingButton, &QPushButton::clicked, this, [this, updateSelection]() {
        int selected = 0, alreadySelected = 0, exists = 0, skipped = 0;
        QStringList details;
        const bool sortingEnabled = ui->nodesTreeWidget->isSortingEnabled();
        ui->nodesTreeWidget->setSortingEnabled(false);
        setCursor(Qt::WaitCursor);
        {
            const QSignalBlocker blocker(ui->nodesTreeWidget);
            for (int i = 0; i < ui->nodesTreeWidget->topLevelItemCount(); ++i)
            {
                auto *item = ui->nodesTreeWidget->topLevelItem(i);
                if (!item->data(0, Qt::CheckStateRole).isValid()) continue;
                const auto path = item->text(2);
                QString reason;
                if (path.isEmpty())
                    reason = tr("Filesystem path unavailable");
                else
                {
                    const auto result = ShellBagCore::probeFolder(path.toStdWString());
                    switch (result.status)
                    {
                    case ShellBagCore::FolderProbeStatus::Exists:
                        ++exists;
                        continue;
                    case ShellBagCore::FolderProbeStatus::Missing:
                        if (item->checkState(0) == Qt::Checked) ++alreadySelected;
                        else { item->setCheckState(0, Qt::Checked); ++selected; }
                        continue;
                    case ShellBagCore::FolderProbeStatus::UnsupportedPath:
                        reason = tr("Unsupported path or non-fixed drive");
                        break;
                    case ShellBagCore::FolderProbeStatus::ReparsePoint:
                        reason = tr("Reparse point in path");
                        break;
                    case ShellBagCore::FolderProbeStatus::NotDirectory:
                        reason = tr("Path component is not a directory");
                        break;
                    case ShellBagCore::FolderProbeStatus::Error:
                        reason = tr("Filesystem query failed (Windows error %1)").arg(result.errorCode);
                        break;
                    }
                }
                ++skipped;
                details << tr("%1: %2%3").arg(item->text(1), reason,
                    path.isEmpty() ? QString() : tr(" - %1").arg(path));
            }
        }
        unsetCursor();
        ui->nodesTreeWidget->setSortingEnabled(sortingEnabled);
        updateSelection();
        QMessageBox message(QMessageBox::Information, tr("Select missing folders"),
            tr("Newly selected: %1\nAlready selected and missing: %2\nExisting folders: %3\nSkipped: %4\n\n"
               "Existing selections were retained. No data was deleted. Results reflect the time of the check.")
                .arg(selected).arg(alreadySelected).arg(exists).arg(skipped), QMessageBox::Ok, this);
        if (!details.isEmpty()) message.setDetailedText(details.join(QLatin1Char('\n')));
        message.exec();
    });

    connect(ui->nodesTreeWidget, &QTreeWidget::customContextMenuRequested, this,
        [this, updateSelection](const QPoint &position) {
            const auto *selectedItem = ui->nodesTreeWidget->itemAt(position);
            if (!selectedItem) return;

            const auto registryPath = selectedItem->text(1);
            const auto folderPath = normalizedFolderPath(selectedItem->text(2));
            QMenu menu(this);
            auto *selectSubItems = menu.addAction(tr("Select all sub-items"));
            auto *selectSubfolders = menu.addAction(tr("Select all subfolders"));
            selectSubfolders->setEnabled(!folderPath.isEmpty());
            if (folderPath.isEmpty())
                selectSubfolders->setText(tr("Select all subfolders (folder path unavailable)"));
            const auto *action = menu.exec(ui->nodesTreeWidget->viewport()->mapToGlobal(position));
            if (action != selectSubItems && action != selectSubfolders) return;

            const bool sortingEnabled = ui->nodesTreeWidget->isSortingEnabled();
            ui->nodesTreeWidget->setSortingEnabled(false);
            {
                const QSignalBlocker blocker(ui->nodesTreeWidget);
                for (int i = 0; i < ui->nodesTreeWidget->topLevelItemCount(); ++i)
                {
                    auto *item = ui->nodesTreeWidget->topLevelItem(i);
                    const bool matches = action == selectSubItems
                        ? isDescendant(registryPath, item->text(1), QLatin1Char('\\'))
                        : isDescendant(folderPath, normalizedFolderPath(item->text(2)), QLatin1Char('/'));
                    if (matches && item->data(0, Qt::CheckStateRole).isValid())
                        item->setCheckState(0, Qt::Checked);
                }
            }
            ui->nodesTreeWidget->setSortingEnabled(sortingEnabled);
            updateSelection();
        });

    connect(ui->scanButton, &QPushButton::clicked, this, [this, updateSelection]() {
        if (ui->clearSelectionButton->isEnabled() &&
            QMessageBox::question(this, tr("Rescan registry"),
                tr("Rescanning clears the checked items. Continue?")) != QMessageBox::Yes)
            return;
        ui->scanButton->setEnabled(false);
        ui->nodesTreeWidget->setSortingEnabled(false);
        ui->nodesTreeWidget->clear();
        updateSelection();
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
                auto *item = new QTreeWidgetItem({QString(), QString::fromStdWString(node.registryPath),
                    node.folderPath ? QString::fromStdWString(*node.folderPath) : QString(),
                    node.shellDisplayName ? QString::fromStdWString(*node.shellDisplayName) : QString(), pathStatus, slot});
                if (node.registryPath == L"BagMRU")
                    item->setToolTip(0, tr("The BagMRU root cannot be selected."));
                else
                    item->setCheckState(0, Qt::Unchecked);
                ui->nodesTreeWidget->addTopLevelItem(item);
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
        updateSelection();
        ui->scanButton->setEnabled(true);
    });
}

ShellBagCleanup::~ShellBagCleanup()
{
    delete ui;
}

