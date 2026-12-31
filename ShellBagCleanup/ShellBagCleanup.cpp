#include "ShellBagCleanup.h"
#include "..\ShellBagCore\ShellBagCore.h"

#include <QtCore/QDir>
#include <QtCore/QDateTime>
#include <QtCore/QCoreApplication>
#include <QtCore/QMetaObject>
#include <QtCore/QSettings>
#include <QtCore/QSignalBlocker>
#include <QtCore/QUuid>
#include <QtGui/QCloseEvent>
#include <QtWidgets/QApplication>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QDialog>
#include <QtWidgets/QDialogButtonBox>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QListWidget>
#include <QtWidgets/QMenu>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPlainTextEdit>
#include <QtWidgets/QProgressDialog>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QTreeWidget>
#include <QtWidgets/QTreeWidgetItem>
#include <QtWidgets/QVBoxLayout>

#include <algorithm>
#include <chrono>
#include <exception>
#include <stdexcept>
#include <thread>
#include <utility>

namespace
{
    QString normalizedFolderPath(const QString &path)
    {
        if (path.isEmpty()) return {};
        auto normalized = QDir::cleanPath(QDir::fromNativeSeparators(path));
        if (normalized.startsWith(QStringLiteral("//")))
        {
            while (normalized.size() > 2 && normalized.endsWith(QLatin1Char('/')))
                normalized.chop(1);
            const auto rest = normalized.mid(2);
            if (!rest.contains(QLatin1Char('/')))
            {
                if (rest.isEmpty() || rest == QLatin1String(".") || rest == QLatin1String("..") ||
                    rest == QLatin1String("?"))
                    return {};
                const auto isInvalidHostChar = [](QChar c) {
                    return c.isSpace() || c == QLatin1Char('<') || c == QLatin1Char('>') ||
                        c == QLatin1Char(':') || c == QLatin1Char('"') || c == QLatin1Char('|') ||
                        c == QLatin1Char('?') || c == QLatin1Char('*');
                };
                if (std::any_of(rest.begin(), rest.end(), isInvalidHostChar))
                    return {};
                return normalized;
            }
            return QDir::isAbsolutePath(normalized) ? normalized : QString();
        }
        return QDir::isAbsolutePath(normalized) ? normalized : QString();
    }

    struct FolderPathRule
    {
        QString basePath;
        bool subfoldersOnly = false;
    };

    std::optional<FolderPathRule> parseFolderPathRule(const QString &input)
    {
        const auto trimmed = input.trimmed();
        if (trimmed.isEmpty()) return std::nullopt;
        auto candidate = QDir::fromNativeSeparators(trimmed);
        bool subfoldersOnly = false;
        if (candidate.endsWith(QStringLiteral("/*")))
        {
            subfoldersOnly = true;
            candidate.chop(1); // keep trailing '/' so "D:/*" -> "D:/" and "//NAS/*" -> "//NAS/"
            if (candidate.size() > 3 && !candidate.startsWith(QStringLiteral("//")))
                candidate.chop(1);
        }
        if (candidate.contains(QLatin1Char('*')))
            return std::nullopt;
        const auto normalized = normalizedFolderPath(candidate);
        if (normalized.isEmpty())
            return std::nullopt;
        return FolderPathRule{normalized, subfoldersOnly};
    }

    bool isDescendant(const QString &parent, const QString &child, QChar separator)
    {
        if (parent.isEmpty() || child.isEmpty()) return false;
        const auto prefix = parent.endsWith(separator) ? parent : parent + separator;
        return child.size() > prefix.size() && child.startsWith(prefix, Qt::CaseInsensitive);
    }

    class NodeTreeWidgetItem : public QTreeWidgetItem
    {
    public:
        using QTreeWidgetItem::QTreeWidgetItem;

        bool operator<(const QTreeWidgetItem &other) const override
        {
            constexpr int nodeSlotColumn = 5;
            if (treeWidget() && treeWidget()->sortColumn() == nodeSlotColumn)
            {
                bool thisIsNumber = false;
                bool otherIsNumber = false;
                const auto thisSlot = text(nodeSlotColumn).toULongLong(&thisIsNumber);
                const auto otherSlot = other.text(nodeSlotColumn).toULongLong(&otherIsNumber);
                if (thisIsNumber != otherIsNumber) return thisIsNumber;
                if (thisIsNumber && thisSlot != otherSlot) return thisSlot < otherSlot;
            }
            return QTreeWidgetItem::operator<(other);
        }
    };

    class NonClosableProgressDialog : public QProgressDialog
    {
    public:
        using QProgressDialog::QProgressDialog;

        void setClosable(bool closable) { canClose = closable; }

        void reject() override
        {
            if (canClose) QProgressDialog::reject();
        }

    protected:
        void closeEvent(QCloseEvent *event) override
        {
            if (canClose) QProgressDialog::closeEvent(event);
            else event->ignore();
        }

    private:
        bool canClose = false;
    };

    template <typename Work>
    void runWithProgressDialog(QWidget *parent, const QString &title, const QString &message, Work &&work)
    {
        NonClosableProgressDialog dialog(message, QString(), 0, 0, parent);
        dialog.setWindowTitle(title);
        dialog.setWindowModality(Qt::WindowModal);
        dialog.setCancelButton(nullptr);
        dialog.setMinimumDuration(0);
        dialog.setAutoClose(false);
        dialog.setAutoReset(false);
        dialog.setWindowFlags((dialog.windowFlags() & ~Qt::WindowCloseButtonHint) | Qt::CustomizeWindowHint);

        std::exception_ptr error;
        std::thread worker([&dialog, &error, &work]() {
            try
            {
                work();
            }
            catch (...)
            {
                error = std::current_exception();
            }
            QMetaObject::invokeMethod(&dialog, [&dialog]() {
                dialog.setClosable(true);
                dialog.accept();
            }, Qt::QueuedConnection);
        });

        dialog.exec();
        worker.join();

        if (error)
            std::rethrow_exception(error);
    }

    template <typename Work>
    void runWithDeterminateProgressDialog(QWidget *parent, const QString &title, const QString &message,
        int maximum, Work &&work)
    {
        NonClosableProgressDialog dialog(message, QString(), 0, maximum, parent);
        dialog.setWindowTitle(title);
        dialog.setWindowModality(Qt::WindowModal);
        dialog.setCancelButton(nullptr);
        dialog.setMinimumDuration(0);
        dialog.setAutoClose(false);
        dialog.setAutoReset(false);
        dialog.setWindowFlags((dialog.windowFlags() & ~Qt::WindowCloseButtonHint) | Qt::CustomizeWindowHint);

        std::exception_ptr error;
        auto lastUpdate = std::chrono::steady_clock::now();
        const auto reportProgress = [&dialog, maximum, &lastUpdate](int value) {
            const auto now = std::chrono::steady_clock::now();
            if (value == maximum || now - lastUpdate >= std::chrono::milliseconds(30))
            {
                lastUpdate = now;
                QMetaObject::invokeMethod(&dialog, [&dialog, value]() {
                    dialog.setValue(value);
                }, Qt::QueuedConnection);
            }
        };

        std::thread worker([&dialog, &error, &work, &reportProgress]() {
            try
            {
                work(reportProgress);
            }
            catch (...)
            {
                error = std::current_exception();
            }
            QMetaObject::invokeMethod(&dialog, [&dialog]() {
                dialog.setClosable(true);
                dialog.accept();
            }, Qt::QueuedConnection);
        });

        dialog.exec();
        worker.join();

        if (error)
            std::rethrow_exception(error);
    }
}

ShellBagCleanup::ShellBagCleanup(QWidget *parent)
    : QWidget(parent)
    , ui(new Ui::ShellBagCleanupClass())
{
    ui->setupUi(this);

    QSettings settings;
    ui->excludedFoldersLineEdit->setText(settings.value(QStringLiteral("folderRules/excludedFolders")).toString());
    ui->foldersToRemoveLineEdit->setText(settings.value(QStringLiteral("folderRules/foldersToRemove")).toString());

    ui->mainSplitter->setStretchFactor(0, 3);
    ui->mainSplitter->setStretchFactor(1, 1);

    const auto updateDiagnosticsVisibility = [this]() {
        const bool hasDiagnostics = !ui->diagnosticsTextEdit->toPlainText().isEmpty();
        ui->diagnosticsWidget->setVisible(hasDiagnostics);
    };
    connect(ui->diagnosticsTextEdit, &QPlainTextEdit::textChanged, this, updateDiagnosticsVisibility);
    updateDiagnosticsVisibility();

    ui->nodesTreeWidget->setSelectionMode(QAbstractItemView::ExtendedSelection);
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
            hasSelectableItems |= ui->nodesTreeWidget->topLevelItem(i)->flags().testFlag(Qt::ItemIsUserCheckable);
            if (ui->nodesTreeWidget->topLevelItem(i)->checkState(0) == Qt::Checked) ++count;
        }
        ui->selectionLabel->setText(tr("Selected: %1 (selection only; nothing is deleted)").arg(count));
        ui->clearSelectionButton->setEnabled(count != 0);
        ui->previewSelectionButton->setEnabled(count != 0 && scanResult.has_value() && folderRulesValid);
        ui->removeSelectionButton->setEnabled(count != 0 && scanSnapshot.has_value() && folderRulesValid);
        ui->cleanOrphanedBagsButton->setEnabled(scanSnapshot.has_value() && scanResult.has_value() &&
            !scanResult->orphanedBagSlots.empty());
        ui->selectMissingButton->setEnabled(hasSelectableItems);
        ui->selectAllButton->setEnabled(hasSelectableItems);
    };

    folderSettingsSaveFailed = settings.status() != QSettings::NoError;
    const auto applyFolderRules = [this, updateSelection]() {
        QStringList invalidPaths;
        const auto parsePaths = [&invalidPaths](const QString &text) {
            std::vector<FolderPathRule> paths;
            for (const auto &part : text.split(QLatin1Char(';'), Qt::SkipEmptyParts))
            {
                const auto trimmed = part.trimmed();
                const auto rule = parseFolderPathRule(trimmed);
                if (!rule) invalidPaths << trimmed;
                else paths.push_back(*rule);
            }
            return paths;
        };
        const auto excludedPaths = parsePaths(ui->excludedFoldersLineEdit->text());
        const auto removalPaths = parsePaths(ui->foldersToRemoveLineEdit->text());
        folderRulesValid = invalidPaths.isEmpty();
        if (!folderRulesValid)
        {
            ui->folderPathRulesStatusLabel->setText(tr("Enter absolute folder paths separated by semicolons (append \\* for subfolders only). Invalid entries prevent preview and removal."));
            if (folderSettingsSaveFailed)
                ui->folderPathRulesStatusLabel->setText(ui->folderPathRulesStatusLabel->text() + QLatin1Char('\n') +
                    tr("Could not save folder path settings."));
            ui->folderPathRulesStatusLabel->setVisible(true);
            updateSelection();
            return;
        }

        const auto matchesAny = [](const QString &path, const std::vector<FolderPathRule> &scopes) {
            return std::any_of(scopes.begin(), scopes.end(), [&path](const FolderPathRule &scope) {
                if (scope.subfoldersOnly)
                    return isDescendant(scope.basePath, path, QLatin1Char('/'));
                return path.compare(scope.basePath, Qt::CaseInsensitive) == 0 ||
                    isDescendant(scope.basePath, path, QLatin1Char('/'));
            });
        };
        const bool hasPathRules = !excludedPaths.empty() || !removalPaths.empty();
        std::size_t excludedMatches = 0;
        std::size_t removalMatches = 0;
        const bool sortingEnabled = ui->nodesTreeWidget->isSortingEnabled();
        ui->nodesTreeWidget->setSortingEnabled(false);
        {
            const QSignalBlocker blocker(ui->nodesTreeWidget);
            for (int i = 0; i < ui->nodesTreeWidget->topLevelItemCount(); ++i)
            {
                auto *item = ui->nodesTreeWidget->topLevelItem(i);
                if (item->text(1) != QStringLiteral("BagMRU"))
                    item->setFlags(item->flags() | Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
            }
            for (const auto &registryPath : pathRuleSelectedItems)
            {
                for (int i = 0; i < ui->nodesTreeWidget->topLevelItemCount(); ++i)
                {
                    auto *item = ui->nodesTreeWidget->topLevelItem(i);
                    if (item->text(1) == registryPath && item->checkState(0) == Qt::Checked)
                    {
                        item->setCheckState(0, Qt::Unchecked);
                        autoSelectedMissing.remove(registryPath);
                        break;
                    }
                }
            }
            pathRuleSelectedItems.clear();
            for (int i = 0; i < ui->nodesTreeWidget->topLevelItemCount(); ++i)
            {
                auto *item = ui->nodesTreeWidget->topLevelItem(i);
                const auto registryPath = item->text(1);
                if (registryPath == QStringLiteral("BagMRU") ||
                    !item->flags().testFlag(Qt::ItemIsUserCheckable)) continue;

                const auto folderPath = normalizedFolderPath(item->text(2));
                const bool excluded = !folderPath.isEmpty() && matchesAny(folderPath, excludedPaths);
                if (excluded)
                {
                    item->setCheckState(0, Qt::Unchecked);
                    autoSelectedMissing.remove(registryPath);
                    pathRuleSelectedItems.remove(registryPath);
                    item->setFlags(item->flags() & ~(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable));
                    ++excludedMatches;
                    continue;
                }

                if (!folderPath.isEmpty() && matchesAny(folderPath, removalPaths))
                {
                    if (item->checkState(0) != Qt::Checked)
                    {
                        item->setCheckState(0, Qt::Checked);
                        pathRuleSelectedItems.insert(registryPath);
                    }
                    ++removalMatches;
                }
            }
        }
        ui->nodesTreeWidget->setSortingEnabled(sortingEnabled);
        if (hasPathRules)
            ui->folderPathRulesStatusLabel->setText(tr("Matched for removal: %1; excluded: %2. Exclusions take precedence.")
                .arg(removalMatches).arg(excludedMatches));
        else
            ui->folderPathRulesStatusLabel->clear();
        if (folderSettingsSaveFailed)
            ui->folderPathRulesStatusLabel->setText(ui->folderPathRulesStatusLabel->text() +
                (ui->folderPathRulesStatusLabel->text().isEmpty() ? QString() : QStringLiteral("\n")) +
                tr("Could not save folder path settings."));
        ui->folderPathRulesStatusLabel->setVisible(hasPathRules || folderSettingsSaveFailed);
        updateSelection();
    };

    connect(ui->excludedFoldersLineEdit, &QLineEdit::textChanged, this,
        [this, applyFolderRules](const QString &) {
            QSettings settings;
            settings.setValue(QStringLiteral("folderRules/excludedFolders"), ui->excludedFoldersLineEdit->text());
            settings.setValue(QStringLiteral("folderRules/foldersToRemove"), ui->foldersToRemoveLineEdit->text());
            settings.sync();
            folderSettingsSaveFailed = settings.status() != QSettings::NoError;
            applyFolderRules();
        });
    connect(ui->foldersToRemoveLineEdit, &QLineEdit::textChanged, this,
        [this, applyFolderRules](const QString &) {
            QSettings settings;
            settings.setValue(QStringLiteral("folderRules/excludedFolders"), ui->excludedFoldersLineEdit->text());
            settings.setValue(QStringLiteral("folderRules/foldersToRemove"), ui->foldersToRemoveLineEdit->text());
            settings.sync();
            folderSettingsSaveFailed = settings.status() != QSettings::NoError;
            applyFolderRules();
        });

    const auto editFolderPathList = [this](const QString &title, QLineEdit *lineEdit) {
        QDialog dialog(this);
        dialog.setWindowTitle(title);
        dialog.resize(620, 420);
        auto *layout = new QVBoxLayout(&dialog);

        auto *toolbar = new QHBoxLayout();
        auto *addButton = new QPushButton(tr("Add"), &dialog);
        auto *browseButton = new QPushButton(tr("Browse..."), &dialog);
        auto *removeButton = new QPushButton(tr("Remove"), &dialog);
        auto *toggleSubfoldersButton = new QPushButton(tr("Subfolders only (\\*)"), &dialog);
        auto *moveUpButton = new QPushButton(tr("Move Up"), &dialog);
        auto *moveDownButton = new QPushButton(tr("Move Down"), &dialog);
        auto *sortButton = new QPushButton(tr("Sort A-Z"), &dialog);
        toolbar->addWidget(addButton);
        toolbar->addWidget(browseButton);
        toolbar->addWidget(removeButton);
        toolbar->addWidget(toggleSubfoldersButton);
        toolbar->addWidget(moveUpButton);
        toolbar->addWidget(moveDownButton);
        toolbar->addWidget(sortButton);
        toolbar->addStretch();
        layout->addLayout(toolbar);

        auto *listWidget = new QListWidget(&dialog);
        listWidget->setDragDropMode(QAbstractItemView::InternalMove);
        listWidget->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);
        const auto appendEditableItem = [listWidget](const QString &text) {
            auto *item = new QListWidgetItem(text, listWidget);
            item->setFlags(item->flags() | Qt::ItemIsEditable);
            return item;
        };
        for (const auto &part : lineEdit->text().split(QLatin1Char(';'), Qt::SkipEmptyParts))
        {
            const auto trimmed = part.trimmed();
            if (!trimmed.isEmpty()) appendEditableItem(trimmed);
        }
        layout->addWidget(listWidget);

        const auto updateButtons = [listWidget, removeButton, toggleSubfoldersButton, moveUpButton, moveDownButton, sortButton]() {
            const int row = listWidget->currentRow();
            const int count = listWidget->count();
            removeButton->setEnabled(row >= 0);
            toggleSubfoldersButton->setEnabled(row >= 0);
            moveUpButton->setEnabled(row > 0);
            moveDownButton->setEnabled(row >= 0 && row + 1 < count);
            sortButton->setEnabled(count > 1);
        };
        connect(listWidget, &QListWidget::currentRowChanged, &dialog, [updateButtons](int) { updateButtons(); });
        connect(addButton, &QPushButton::clicked, &dialog, [listWidget, appendEditableItem, updateButtons]() {
            auto *item = appendEditableItem(QString());
            listWidget->setCurrentItem(item);
            listWidget->editItem(item);
            updateButtons();
        });
        connect(browseButton, &QPushButton::clicked, &dialog, [&dialog, listWidget, appendEditableItem, updateButtons]() {
            const auto dir = QFileDialog::getExistingDirectory(&dialog, tr("Choose a folder"));
            if (dir.isEmpty()) return;
            auto *item = appendEditableItem(QDir::toNativeSeparators(dir));
            listWidget->setCurrentItem(item);
            updateButtons();
        });
        connect(removeButton, &QPushButton::clicked, &dialog, [listWidget, updateButtons]() {
            const int row = listWidget->currentRow();
            if (row >= 0) delete listWidget->takeItem(row);
            updateButtons();
        });
        connect(toggleSubfoldersButton, &QPushButton::clicked, &dialog, [listWidget]() {
            auto *item = listWidget->currentItem();
            if (!item) return;
            auto text = item->text().trimmed();
            if (text.isEmpty()) return;
            if (text.endsWith(QStringLiteral("\\*")) || text.endsWith(QStringLiteral("/*")))
            {
                text.chop(1);
                const bool isDriveRoot = text.size() == 3 && text[1] == QLatin1Char(':');
                if (!isDriveRoot && (text.endsWith(QLatin1Char('\\')) || text.endsWith(QLatin1Char('/'))))
                    text.chop(1);
            }
            else if (text.endsWith(QLatin1Char('\\')) || text.endsWith(QLatin1Char('/')))
            {
                text += QLatin1Char('*');
            }
            else
            {
                text += QStringLiteral("\\*");
            }
            item->setText(text);
        });
        connect(moveUpButton, &QPushButton::clicked, &dialog, [listWidget, updateButtons]() {
            const int row = listWidget->currentRow();
            if (row <= 0) return;
            auto *item = listWidget->takeItem(row);
            listWidget->insertItem(row - 1, item);
            listWidget->setCurrentRow(row - 1);
            updateButtons();
        });
        connect(moveDownButton, &QPushButton::clicked, &dialog, [listWidget, updateButtons]() {
            const int row = listWidget->currentRow();
            if (row < 0 || row + 1 >= listWidget->count()) return;
            auto *item = listWidget->takeItem(row);
            listWidget->insertItem(row + 1, item);
            listWidget->setCurrentRow(row + 1);
            updateButtons();
        });
        connect(sortButton, &QPushButton::clicked, &dialog, [listWidget, appendEditableItem, updateButtons]() {
            QStringList items;
            for (int i = 0; i < listWidget->count(); ++i)
                items.push_back(listWidget->item(i)->text());
            std::sort(items.begin(), items.end(), [](const QString &a, const QString &b) {
                return QString::compare(a, b, Qt::CaseInsensitive) < 0;
            });
            listWidget->clear();
            for (const auto &text : items) appendEditableItem(text);
            if (listWidget->count() > 0) listWidget->setCurrentRow(0);
            updateButtons();
        });
        updateButtons();

        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
        connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        layout->addWidget(buttons);

        if (dialog.exec() != QDialog::Accepted) return;
        QStringList result;
        for (int i = 0; i < listWidget->count(); ++i)
        {
            for (const auto &part : listWidget->item(i)->text().split(QLatin1Char(';'), Qt::SkipEmptyParts))
            {
                const auto trimmed = part.trimmed();
                if (!trimmed.isEmpty()) result.push_back(trimmed);
            }
        }
        lineEdit->setText(result.join(QLatin1Char(';')));
    };

    connect(ui->editExcludedFoldersButton, &QPushButton::clicked, this, [this, editFolderPathList]() {
        editFolderPathList(tr("Edit excluded folders"), ui->excludedFoldersLineEdit);
    });
    connect(ui->editFoldersToRemoveButton, &QPushButton::clicked, this, [this, editFolderPathList]() {
        editFolderPathList(tr("Edit folders to remove"), ui->foldersToRemoveLineEdit);
    });

    connect(ui->nodesTreeWidget, &QTreeWidget::itemClicked, this,
        [](QTreeWidgetItem *item, int column) {
            if (!item || column == 0 || !item->flags().testFlag(Qt::ItemIsUserCheckable)) return;
            const auto newState = item->checkState(0) == Qt::Checked ? Qt::Unchecked : Qt::Checked;
            item->setCheckState(0, newState);
        });

    connect(ui->nodesTreeWidget, &QTreeWidget::itemChanged, this,
        [this, updateSelection](QTreeWidgetItem *item, int column) {
            if (column == 0) {
                const auto registryPath = item->text(1);
                const auto targetState = item->checkState(0);
                autoSelectedMissing.remove(registryPath);
                pathRuleSelectedItems.remove(registryPath);

                if (QApplication::keyboardModifiers().testFlag(Qt::ShiftModifier) &&
                    !lastToggledRegistryPath.isEmpty() && lastToggledRegistryPath != registryPath)
                {
                    int anchorRow = -1;
                    const int currentRow = ui->nodesTreeWidget->indexOfTopLevelItem(item);
                    for (int i = 0; i < ui->nodesTreeWidget->topLevelItemCount(); ++i)
                    {
                        if (ui->nodesTreeWidget->topLevelItem(i)->text(1) == lastToggledRegistryPath)
                        {
                            anchorRow = i;
                            break;
                        }
                    }
                    if (anchorRow >= 0 && currentRow >= 0 && anchorRow != currentRow)
                    {
                        const int firstRow = std::min(anchorRow, currentRow);
                        const int lastRow = std::max(anchorRow, currentRow);
                        const bool sortingEnabled = ui->nodesTreeWidget->isSortingEnabled();
                        ui->nodesTreeWidget->setSortingEnabled(false);
                        {
                            const QSignalBlocker blocker(ui->nodesTreeWidget);
                            for (int i = firstRow; i <= lastRow; ++i)
                            {
                                auto *rangeItem = ui->nodesTreeWidget->topLevelItem(i);
                                if (!rangeItem->flags().testFlag(Qt::ItemIsUserCheckable)) continue;
                                rangeItem->setCheckState(0, targetState);
                                const auto rangePath = rangeItem->text(1);
                                autoSelectedMissing.remove(rangePath);
                                pathRuleSelectedItems.remove(rangePath);
                            }
                        }
                        ui->nodesTreeWidget->setSortingEnabled(sortingEnabled);
                    }
                }

                lastToggledRegistryPath = registryPath;
                updateSelection();
            }
        });

    connect(ui->previewSelectionButton, &QPushButton::clicked, this, [this]() {
        if (!scanResult) return;
        std::vector<std::wstring> selectedPaths;
        for (int i = 0; i < ui->nodesTreeWidget->topLevelItemCount(); ++i)
        {
            const auto *item = ui->nodesTreeWidget->topLevelItem(i);
            if (item->checkState(0) == Qt::Checked)
                selectedPaths.push_back(item->text(1).toStdWString());
        }
        try
        {
            const auto preview = ShellBagCore::previewSelection(*scanResult, selectedPaths);
            QStringList lines;
            for (const auto &item : preview.items)
            {
                lines << tr("BagMRU key: %1").arg(QString::fromStdWString(item.node.registryPath));
                lines << tr("Folder path: %1").arg(item.node.folderPath
                    ? QString::fromStdWString(*item.node.folderPath) : tr("Unavailable"));
                lines << tr("Shell name: %1").arg(item.node.shellDisplayName
                    ? QString::fromStdWString(*item.node.shellDisplayName) : tr("Unavailable"));
                lines << tr("NodeSlot: %1").arg(item.node.slot ? QString::number(*item.node.slot) : tr("None"));
                lines << tr("Unselected descendants: %1").arg(item.unselectedDescendants.size());
                for (const auto &path : item.unselectedDescendants)
                    lines << tr("  Retain: %1").arg(QString::fromStdWString(path));
                if (item.node.slot)
                {
                    lines << tr("Unselected nodes referencing this slot: %1").arg(item.unselectedSlotReferences.size());
                    for (const auto &path : item.unselectedSlotReferences)
                        lines << tr("  Retain reference: %1").arg(QString::fromStdWString(path));
                }
                lines << QString();
            }
            QDialog dialog(this);
            dialog.setWindowTitle(tr("Selection preview (read-only)"));
            dialog.resize(800, 600);
            auto *layout = new QVBoxLayout(&dialog);
            auto *summary = new QLabel(tr("Selected: %1; scan diagnostics: %2. This is not an executable deletion plan.\n"
                "Unselected descendants must be retained; slots referenced by unselected nodes must not be deleted.\n"
                "The scan may be stale or incomplete. No registry data or files will be changed.")
                .arg(preview.items.size()).arg(preview.diagnosticCount), &dialog);
            summary->setWordWrap(true);
            layout->addWidget(summary);
            auto *details = new QPlainTextEdit(&dialog);
            details->setObjectName(QStringLiteral("selectionPreviewDetails"));
            details->setReadOnly(true);
            details->setPlainText(lines.join(QLatin1Char('\n')));
            layout->addWidget(details);
            auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
            connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
            layout->addWidget(buttons);
            dialog.exec();
        }
        catch (const std::exception &error)
        {
            QMessageBox::critical(this, tr("Preview failed"), QString::fromLocal8Bit(error.what()));
        }
    });
    connect(ui->removeSelectionButton, &QPushButton::clicked, this, [this, updateSelection]() {
        if (!scanResult || !scanSnapshot) return;
        bool applyStarted = false;
        const auto invalidateScan = [this, updateSelection]() {
            scanSnapshot.reset();
            scanResult.reset();
            autoSelectedMissing.clear();
            lastToggledRegistryPath.clear();
            ui->nodesTreeWidget->clear();
            ui->diagnosticsTextEdit->clear();
            ui->summaryLabel->setTextFormat(Qt::PlainText);
            ui->summaryLabel->setText(tr("Results invalidated. Rescan before removing anything."));
            updateSelection();
        };
        const auto reportFailure = [this, &applyStarted, &invalidateScan](const QString &reason) {
            unsetCursor();
            invalidateScan();
            const auto outcome = applyStarted
                ? tr("Removal failed or could not be verified. Registry changes may have committed. This operation does not create backups; do not assume that nothing changed.")
                : tr("Removal was not started; no registry changes were made by this attempt.");
            QMessageBox::critical(this, tr("Removal failed; rescan required"),
                outcome + tr("\n\n%1\n\nRescan before another removal.").arg(reason));
        };
        try
        {
            std::vector<std::wstring> selectedPaths;
            for (int i = 0; i < ui->nodesTreeWidget->topLevelItemCount(); ++i)
            {
                const auto *item = ui->nodesTreeWidget->topLevelItem(i);
                if (item->checkState(0) == Qt::Checked)
                    selectedPaths.push_back(item->text(1).toStdWString());
            }
            if (selectedPaths.empty()) throw std::runtime_error("No nodes are selected.");
            const auto plan = ShellBagCore::planSelectedRemoval(*scanSnapshot, selectedPaths);
            QStringList lines;
            lines << tr("Selected nodes to remove: %1").arg(plan.removedNodePaths.size());
            lines << tr("Bags slots to remove: %1").arg(plan.removedBagSlots.size());
            lines << QString() << tr("Selected nodes and folder paths:");
            for (const auto &path : plan.removedNodePaths)
            {
                const ShellBagCore::Node *found = nullptr;
                for (const auto &node : scanResult->nodes)
                    if (node.registryPath == path) { found = &node; break; }
                if (!found) throw std::runtime_error("A planned node is missing from the associated scan.");
                lines << tr("  %1\n    Folder: %2").arg(QString::fromStdWString(path),
                    found->folderPath ? QString::fromStdWString(*found->folderPath) : tr("Unavailable"));
            }
            lines << QString() << tr("Registry paths affected (relative to the ShellBag roots):");
            for (const auto &[path, key] : plan.before.keys)
            {
                const auto after = plan.after.keys.find(path);
                if (after == plan.after.keys.end() || !(after->second == key))
                    lines << tr("  %1%2").arg(QString::fromStdWString(path),
                        after == plan.after.keys.end() ? tr(" (removed)") : tr(" (modified)"));
            }
            for (const auto &[path, key] : plan.after.keys)
                if (!plan.before.keys.contains(path)) lines << tr("  %1 (added)").arg(QString::fromStdWString(path));
            lines << QString() << tr("Removed Bag slots:");
            for (const auto slot : plan.removedBagSlots) lines << tr("  Bags\\%1").arg(slot);

            QDialog dialog(this);
            dialog.setWindowTitle(tr("Confirm removal"));
            dialog.resize(850, 650);
            auto *layout = new QVBoxLayout(&dialog);
            auto *warning = new QLabel(tr("EXPERIMENTAL: use only in Windows Sandbox or a disposable test account. "
                "This permanently removes the listed registry data and its folder view settings. "
                "Unrelated changes may be preserved and the parent MRU order recalculated from current data. "
                "No backup is created by this operation. Use Export backup... first if you want REG backups; both files should be kept together. "
                "Manual REG import merges data and may overwrite newer settings or leave conflicts; there is no automatic restore. "
                "Removed slots clear their NodeSlots byte as Explorer does, but capacity reuse is not guaranteed. "
                "A commit may complete even if a later verification fails. "
                "Exports are not an atomic snapshot and do not preserve key permissions. Use only in Windows Sandbox or a disposable test account."), &dialog);
            warning->setWordWrap(true);
            layout->addWidget(warning);
            auto *details = new QPlainTextEdit(&dialog);
            details->setReadOnly(true);
            details->setPlainText(lines.join(QLatin1Char('\n')));
            layout->addWidget(details);
            auto *skipChangedCheckBox = new QCheckBox(
                tr("Skip items changed since the scan and continue with remaining safe items"), &dialog);
            layout->addWidget(skipChangedCheckBox);
            auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
            auto *confirm = buttons->addButton(tr("Confirm removal"), QDialogButtonBox::AcceptRole);
            confirm->setAutoDefault(false);
            buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
            connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
            connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
            layout->addWidget(buttons);
            if (dialog.exec() != QDialog::Accepted) return;

            const bool skipChanged = skipChangedCheckBox->isChecked();
            std::vector<std::wstring> autoSelectedFolders;
            for (int i = 0; i < ui->nodesTreeWidget->topLevelItemCount(); ++i)
            {
                const auto *item = ui->nodesTreeWidget->topLevelItem(i);
                if (item->checkState(0) != Qt::Checked || !autoSelectedMissing.contains(item->text(1))) continue;
                autoSelectedFolders.push_back(item->text(2).toStdWString());
            }
            ShellBagCore::ApplyRemovalResult removalResult;
            runWithProgressDialog(this, tr("Removing entries"),
                tr("Removing selected ShellBag entries... Please wait."),
                [&autoSelectedFolders, &applyStarted, &plan, skipChanged, &removalResult]() {
                    for (const auto &folder : autoSelectedFolders)
                    {
                        if (folder.empty() || ShellBagCore::probeFolder(folder).status != ShellBagCore::FolderProbeStatus::Missing)
                            throw std::runtime_error("An automatically selected folder is no longer confirmed missing; removal was stopped.");
                    }
                    applyStarted = true;
                    removalResult = ShellBagCore::applyCurrentUserRemoval(plan, skipChanged);
                });
            invalidateScan();
            if (removalResult.removedNodePaths.empty() && !removalResult.skippedNodes.empty())
            {
                QStringList skippedDetails;
                for (const auto &entry : removalResult.skippedNodes)
                    skippedDetails << tr("%1: %2").arg(QString::fromStdWString(entry.registryPath),
                        QString::fromStdWString(entry.reason));
                QMessageBox message(QMessageBox::Information, tr("No items removed"),
                    tr("All %1 selected items changed since the scan and were skipped. No registry changes were made.\n\n"
                       "Rescan before another removal.").arg(removalResult.skippedNodes.size()),
                    QMessageBox::Ok, this);
                message.setDetailedText(skippedDetails.join(QLatin1Char('\n')));
                message.exec();
            }
            else if (!removalResult.skippedNodes.empty())
            {
                QStringList skippedDetails;
                for (const auto &entry : removalResult.skippedNodes)
                    skippedDetails << tr("%1: %2").arg(QString::fromStdWString(entry.registryPath),
                        QString::fromStdWString(entry.reason));
                QMessageBox message(QMessageBox::Information, tr("Removal completed"),
                    tr("Removed nodes: %1\nRemoved Bag slots: %2\nSkipped changed nodes: %3\n\n"
                       "No backup was created by this operation. If you exported REG backups separately, they can be imported manually "
                       "but may conflict with newer settings. There is no automatic restore. Rescan before another removal.")
                        .arg(removalResult.removedNodePaths.size())
                        .arg(removalResult.removedBagSlots.size())
                        .arg(removalResult.skippedNodes.size()),
                    QMessageBox::Ok, this);
                message.setDetailedText(skippedDetails.join(QLatin1Char('\n')));
                message.exec();
            }
            else
            {
                QMessageBox::information(this, tr("Removal completed"),
                    tr("The confirmed removal completed. No backup was created by this operation.\n\n"
                       "If you exported REG backups separately, they can be imported manually but may conflict with newer settings. "
                       "There is no automatic restore. Rescan before another removal."));
            }
        }
        catch (const std::exception &error)
        {
            reportFailure(QString::fromLocal8Bit(error.what()));
        }
        catch (...)
        {
            reportFailure(tr("An unknown error occurred."));
        }
    });

    connect(ui->cleanOrphanedBagsButton, &QPushButton::clicked, this, [this, updateSelection]() {
        if (!scanResult || !scanSnapshot || scanResult->orphanedBagSlots.empty()) return;
        bool applyStarted = false;
        const auto invalidateScan = [this, updateSelection]() {
            scanSnapshot.reset();
            scanResult.reset();
            autoSelectedMissing.clear();
            pathRuleSelectedItems.clear();
            lastToggledRegistryPath.clear();
            ui->nodesTreeWidget->clear();
            ui->diagnosticsTextEdit->clear();
            ui->summaryLabel->setTextFormat(Qt::PlainText);
            ui->summaryLabel->setText(tr("Results invalidated. Rescan before removing anything."));
            updateSelection();
        };
        const auto reportFailure = [this, &applyStarted, &invalidateScan](const QString &reason) {
            unsetCursor();
            invalidateScan();
            const auto outcome = applyStarted
                ? tr("Cleanup failed or could not be verified. Registry changes may have committed. This operation does not create backups; do not assume that nothing changed.")
                : tr("Cleanup was not started; no registry changes were made by this attempt.");
            QMessageBox::critical(this, tr("Orphaned Bags cleanup failed; rescan required"),
                outcome + tr("\n\n%1\n\nRescan before another operation.").arg(reason));
        };
        try
        {
            const auto plan = ShellBagCore::planOrphanedBagRemoval(*scanSnapshot, scanResult->orphanedBagSlots);
            QStringList lines;
            lines << tr("Orphaned Bag slots to remove: %1").arg(plan.removedBagSlots.size());
            lines << QString() << tr("Removed Bag slots:");
            for (const auto slot : plan.removedBagSlots) lines << tr("  Bags\\%1").arg(slot);
            lines << QString() << tr("Registry paths affected (relative to the ShellBag roots):");
            for (const auto &[path, key] : plan.before.keys)
            {
                const auto after = plan.after.keys.find(path);
                if (after == plan.after.keys.end() || !(after->second == key))
                    lines << tr("  %1%2").arg(QString::fromStdWString(path),
                        after == plan.after.keys.end() ? tr(" (removed)") : tr(" (modified)"));
            }

            QDialog dialog(this);
            dialog.setWindowTitle(tr("Confirm orphaned Bags cleanup"));
            dialog.resize(800, 600);
            auto *layout = new QVBoxLayout(&dialog);
            auto *warning = new QLabel(tr("This permanently removes the listed unreferenced Bags keys and clears their NodeSlots bytes (if present). "
                "No backup is created by this operation. Use Export backup... first if you want REG backups; both files should be kept together. "
                "A commit may complete even if a later verification fails."), &dialog);
            warning->setWordWrap(true);
            layout->addWidget(warning);
            auto *details = new QPlainTextEdit(&dialog);
            details->setReadOnly(true);
            details->setPlainText(lines.join(QLatin1Char('\n')));
            layout->addWidget(details);
            auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
            auto *confirm = buttons->addButton(tr("Confirm cleanup"), QDialogButtonBox::AcceptRole);
            confirm->setAutoDefault(false);
            buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
            connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
            connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
            layout->addWidget(buttons);
            if (dialog.exec() != QDialog::Accepted) return;

            runWithProgressDialog(this, tr("Cleaning orphaned Bags"),
                tr("Removing orphaned Bag entries... Please wait."),
                [&applyStarted, &plan]() {
                    applyStarted = true;
                    ShellBagCore::applyCurrentUserRemoval(plan);
                });
            invalidateScan();
            QMessageBox::information(this, tr("Cleanup completed"),
                tr("The confirmed orphaned Bags cleanup completed. No backup was created by this operation.\n\n"
                   "Rescan before another operation."));
        }
        catch (const std::exception &error)
        {
            reportFailure(QString::fromLocal8Bit(error.what()));
        }
        catch (...)
        {
            reportFailure(tr("An unknown error occurred."));
        }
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
        autoSelectedMissing.clear();
        pathRuleSelectedItems.clear();
        lastToggledRegistryPath.clear();
        updateSelection();
    });

    connect(ui->selectAllButton, &QPushButton::clicked, this, [this, updateSelection]() {
        const bool sortingEnabled = ui->nodesTreeWidget->isSortingEnabled();
        ui->nodesTreeWidget->setSortingEnabled(false);
        {
            const QSignalBlocker blocker(ui->nodesTreeWidget);
            for (int i = 0; i < ui->nodesTreeWidget->topLevelItemCount(); ++i)
            {
                auto *item = ui->nodesTreeWidget->topLevelItem(i);
                if (item->flags().testFlag(Qt::ItemIsUserCheckable)) item->setCheckState(0, Qt::Checked);
            }
        }
        ui->nodesTreeWidget->setSortingEnabled(sortingEnabled);
        autoSelectedMissing.clear();
        pathRuleSelectedItems.clear();
        lastToggledRegistryPath.clear();
        updateSelection();
    });

    connect(ui->exportBackupButton, &QPushButton::clicked, this, [this]() {
        const auto parent = QFileDialog::getExistingDirectory(this, tr("Choose a backup location"));
        if (parent.isEmpty()) return;
        const auto name = QStringLiteral("ShellBagBackup-%1-%2")
            .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")),
                QUuid::createUuid().toString(QUuid::WithoutBraces));
        const auto directory = QDir::toNativeSeparators(QDir(parent).filePath(name));
        setCursor(Qt::WaitCursor);
        try
        {
            ShellBagCore::exportCurrentUserBackup(directory.toStdWString());
            unsetCursor();
            QMessageBox::information(this, tr("Backup exported"),
                tr("BagMRU.reg and Bags.reg were exported to:\n%1\n\n"
                   "Keep both files together in a protected location. The exports are not an atomic snapshot.")
                    .arg(directory));
        }
        catch (const std::exception &error)
        {
            unsetCursor();
            QMessageBox::critical(this, tr("Backup incomplete"),
                tr("The backup could not be completed. Any files already created have been retained at:\n%1\n\n%2")
                    .arg(directory, QString::fromLocal8Bit(error.what())));
        }
    });

    connect(ui->aboutButton, &QPushButton::clicked, this, [this]() {
        QDialog dialog(this);
        dialog.setWindowTitle(tr("About"));
        auto *layout = new QVBoxLayout(&dialog);
        auto *information = new QLabel(
            tr("<h3>%1 %2</h3><p><a href=\"https://github.com/KHeresy/ShellBagCleanup\">GitHub project</a></p>"
               "<p>Selective cleanup of Windows Explorer folder view settings.</p><hr>"
               "<p>This application uses Qt %3 (Core, Gui, Widgets), licensed under LGPLv3.</p>"
               "<p>"
               "<a href=\"https://www.gnu.org/licenses/lgpl-3.0.html\">GNU LGPL v3 license</a><br>"
               "<a href=\"https://doc.qt.io/qt-6.11/licensing.html\">Qt licensing information</a></p>")
                .arg(QCoreApplication::applicationName(), QCoreApplication::applicationVersion(),
                    QString::fromLatin1(qVersion())),
            &dialog);
        information->setTextFormat(Qt::RichText);
        information->setTextInteractionFlags(Qt::TextBrowserInteraction);
        information->setOpenExternalLinks(true);
        layout->addWidget(information);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        layout->addWidget(buttons);
        dialog.exec();
    });

    connect(ui->selectMissingButton, &QPushButton::clicked, this, [this, updateSelection]() {
        struct ProbeEntry
        {
            int row = 0;
            QString registryPath;
            QString folderPath;
            std::optional<ShellBagCore::FolderProbeResult> result;
        };

        std::vector<ProbeEntry> entries;
        for (int i = 0; i < ui->nodesTreeWidget->topLevelItemCount(); ++i)
        {
            auto *item = ui->nodesTreeWidget->topLevelItem(i);
            if (!item->flags().testFlag(Qt::ItemIsUserCheckable)) continue;
            entries.push_back({i, item->text(1), item->text(2), std::nullopt});
        }

        if (!entries.empty())
        {
            runWithDeterminateProgressDialog(this, tr("Checking folders"),
                tr("Checking whether folders still exist... Please wait."),
                static_cast<int>(entries.size()),
                [&entries](const auto &reportProgress) {
                    for (std::size_t idx = 0; idx < entries.size(); ++idx)
                    {
                        if (!entries[idx].folderPath.isEmpty())
                            entries[idx].result = ShellBagCore::probeFolder(entries[idx].folderPath.toStdWString());
                        reportProgress(static_cast<int>(idx + 1));
                    }
                });
        }

        int selected = 0, alreadySelected = 0, exists = 0, skipped = 0;
        QStringList details;
        const bool sortingEnabled = ui->nodesTreeWidget->isSortingEnabled();
        ui->nodesTreeWidget->setSortingEnabled(false);
        {
            const QSignalBlocker blocker(ui->nodesTreeWidget);
            for (const auto &entry : entries)
            {
                auto *item = ui->nodesTreeWidget->topLevelItem(entry.row);
                if (!item || !item->flags().testFlag(Qt::ItemIsUserCheckable)) continue;
                QString reason;
                if (entry.folderPath.isEmpty())
                    reason = tr("Filesystem path unavailable");
                else
                {
                    const auto &result = *entry.result;
                    switch (result.status)
                    {
                    case ShellBagCore::FolderProbeStatus::Exists:
                        ++exists;
                        continue;
                    case ShellBagCore::FolderProbeStatus::Missing:
                        if (item->checkState(0) == Qt::Checked) ++alreadySelected;
                        else {
                            item->setCheckState(0, Qt::Checked);
                            autoSelectedMissing.insert(entry.registryPath);
                            ++selected;
                        }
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
                details << tr("%1: %2%3").arg(entry.registryPath, reason,
                    entry.folderPath.isEmpty() ? QString() : tr(" - %1").arg(entry.folderPath));
            }
        }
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
                    if (matches && item->flags().testFlag(Qt::ItemIsUserCheckable))
                        item->setCheckState(0, Qt::Checked);
                }
            }
            ui->nodesTreeWidget->setSortingEnabled(sortingEnabled);
            updateSelection();
        });

    connect(ui->scanButton, &QPushButton::clicked, this, [this, updateSelection, applyFolderRules]() {
        if (ui->clearSelectionButton->isEnabled() &&
            QMessageBox::question(this, tr("Rescan registry"),
                tr("Rescanning clears the checked items. Continue?")) != QMessageBox::Yes)
            return;
        ui->scanButton->setEnabled(false);
        ui->nodesTreeWidget->setSortingEnabled(false);
        ui->nodesTreeWidget->clear();
        scanResult.reset();
        scanSnapshot.reset();
        autoSelectedMissing.clear();
        pathRuleSelectedItems.clear();
        lastToggledRegistryPath.clear();
        updateSelection();
        ui->diagnosticsTextEdit->clear();
        try
        {
            ShellBagCore::RegistrySnapshot before;
            ShellBagCore::ScanResult scanned;
            ShellBagCore::RegistrySnapshot after;
            runWithProgressDialog(this, tr("Scanning registry"),
                tr("Scanning ShellBag registry entries... Please wait."),
                [&before, &scanned, &after]() {
                    before = ShellBagCore::captureCurrentUserSnapshot();
                    scanned = ShellBagCore::scanCurrentUser();
                    after = ShellBagCore::captureCurrentUserSnapshot();
                });
            scanResult = std::move(scanned);
            const auto &result = *scanResult;
            const bool hasErrorDiagnostics = std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                [](const auto &entry) {
                    return entry.severity == ShellBagCore::Diagnostic::Severity::Error;
                });
            if (before == after && !hasErrorDiagnostics)
                scanSnapshot = std::move(before);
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
                auto *item = new NodeTreeWidgetItem({QString(), QString::fromStdWString(node.registryPath),
                    node.folderPath ? QString::fromStdWString(*node.folderPath) : QString(),
                    node.shellDisplayName ? QString::fromStdWString(*node.shellDisplayName) : QString(), pathStatus, slot});
                if (node.registryPath == L"BagMRU")
                {
                    item->setFlags(item->flags() & ~Qt::ItemIsUserCheckable);
                    item->setToolTip(0, tr("The BagMRU root cannot be selected."));
                }
                else
                    item->setCheckState(0, Qt::Unchecked);
                ui->nodesTreeWidget->addTopLevelItem(item);
            }
            applyFolderRules();
            for (const auto &entry : result.diagnostics)
            {
                const auto prefix = entry.severity == ShellBagCore::Diagnostic::Severity::Warning
                    ? tr("[Warning] ")
                    : tr("[Error] ");
                ui->diagnosticsTextEdit->appendPlainText(prefix + QString::fromStdWString(entry.location) + ": " +
                    QString::fromStdWString(entry.message));
            }
            constexpr std::uint64_t defaultBagMruSize = 5000;
            const std::uint64_t bagLimit = result.bagMruSize.has_value()
                ? static_cast<std::uint64_t>(*result.bagMruSize)
                : defaultBagMruSize;
            const QString limitText = result.bagMruSize.has_value()
                ? QString::number(*result.bagMruSize)
                : tr("%1 (default)").arg(defaultBagMruSize);
            QString usageText = QStringLiteral("%1 / %2").arg(result.bagCount).arg(limitText);
            if (bagLimit > 0)
            {
                const auto bagCount = static_cast<std::uint64_t>(result.bagCount);
                const double percent = static_cast<double>(bagCount) * 100.0 / static_cast<double>(bagLimit);
                usageText += QStringLiteral(" (%1%)").arg(QString::number(percent, 'f', 1));
                if (bagCount * 10 > bagLimit * 9)
                    usageText = QStringLiteral("<span style=\"color:#d32f2f; font-weight:bold;\">%1</span>").arg(usageText.toHtmlEscaped());
                else if (bagCount * 10 > bagLimit * 8)
                    usageText = QStringLiteral("<span style=\"color:#c79100; font-weight:bold;\">%1</span>").arg(usageText.toHtmlEscaped());
                else
                    usageText = usageText.toHtmlEscaped();
            }
            else
            {
                usageText = usageText.toHtmlEscaped();
            }
            QString summaryText = tr("BagMRU nodes: %1; filesystem paths resolved: %2; Shell names: %3; numeric Bags: %4; diagnostics: %5.")
                .arg(result.nodes.size()).arg(resolvedPaths).arg(shellNames).arg(usageText).arg(result.diagnostics.size());
            if (!scanSnapshot)
            {
                summaryText += tr(" Removal unavailable; rescan required.");
                ui->summaryLabel->setTextFormat(Qt::RichText);
                ui->summaryLabel->setText(summaryText);
                QMessageBox::warning(this, tr("Rescan required"),
                    tr("The registry snapshot changed during scanning or the scan reported diagnostics. "
                       "These results cannot be used for removal. Rescan before removing anything."));
            }
            else
            {
                ui->summaryLabel->setTextFormat(Qt::RichText);
                ui->summaryLabel->setText(summaryText);
            }
        }
        catch (const std::exception &error)
        {
            scanResult.reset();
            scanSnapshot.reset();
            ui->nodesTreeWidget->clear();
            ui->summaryLabel->setTextFormat(Qt::PlainText);
            ui->summaryLabel->setText(tr("Scan failed; no results are available. Rescan is required."));
            QMessageBox::critical(this, tr("Scan failed"),
                tr("%1\n\nRescan before removing anything.").arg(QString::fromLocal8Bit(error.what())));
        }
        catch (...)
        {
            scanResult.reset();
            scanSnapshot.reset();
            ui->nodesTreeWidget->clear();
            ui->summaryLabel->setTextFormat(Qt::PlainText);
            ui->summaryLabel->setText(tr("Scan failed; no results are available. Rescan is required."));
            QMessageBox::critical(this, tr("Scan failed"), tr("An unknown error occurred. Rescan is required."));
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

