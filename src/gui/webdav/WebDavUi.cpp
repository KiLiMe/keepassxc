/*
 *  KeePassXC WebDAV sync support
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "WebDavUi.h"

#include "core/webdav/WebDavConfig.h"
#include "core/webdav/WebDavProtocol.h"
#include "core/webdav/WebDavSettingsService.h"
#include "core/webdav/WebDavStateStore.h"
#include "gui/webdav/WebDavSettingsDialog.h"
#include "gui/webdav/WebDavSyncService.h"

#include <QCoreApplication>
#include <QAbstractButton>
#include <QDateTime>
#include <QFile>
#include <QInputDialog>
#include <QMessageBox>
#include <QPointer>
#include <QProgressDialog>
#include <QPushButton>

namespace
{
    QString tr(const char* sourceText)
    {
        return QCoreApplication::translate("WebDavUi", sourceText);
    }

    QProgressDialog* showBusy(QWidget* parent, const QString& text)
    {
        auto* dialog = new QProgressDialog(text, QString(), 0, 0, parent);
        dialog->setWindowTitle(tr("WebDAV"));
        dialog->setWindowModality(Qt::WindowModal);
        dialog->setCancelButton(nullptr);
        dialog->setMinimumDuration(0);
        dialog->setAutoClose(false);
        dialog->setAutoReset(false);
        dialog->setRange(0, 0);
        dialog->show();
        return dialog;
    }

    std::optional<WebDavConfig> chooseProfile(QWidget* parent, const QString& baseDir, bool allowOpenSettings)
    {
        for (int attempt = 0; attempt < 2; ++attempt) {
            WebDavSettingsService settings(baseDir);
            QString loadError;
            settings.load(&loadError);

            QList<WebDavConfig> enabled;
            QStringList labels;
            int activeIndex = 0;
            const auto& profiles = settings.profiles();
            for (const auto& profile : profiles) {
                if (!profile.enabled) {
                    continue;
                }
                if (profile.id == settings.activeProfileId()) {
                    activeIndex = enabled.size();
                }
                enabled.append(profile);
                const QString label = profile.name.trimmed().isEmpty()
                                          ? profile.serverUrl.trimmed()
                                          : QStringLiteral("%1 — %2").arg(profile.name.trimmed(), profile.serverUrl.trimmed());
                labels.append(label);
            }

            if (enabled.isEmpty()) {
                if (attempt == 0 && allowOpenSettings) {
                    const auto answer = QMessageBox::question(
                        parent,
                        tr("WebDAV"),
                        loadError.isEmpty()
                            ? tr("No enabled WebDAV profile is configured. Open WebDAV settings now?")
                            : tr("Unable to read WebDAV profiles:\n%1\n\nOpen WebDAV settings now?").arg(loadError),
                        QMessageBox::Yes | QMessageBox::No,
                        QMessageBox::Yes);
                    if (answer == QMessageBox::Yes) {
                        WebDavUi::showSettingsDialog(parent, baseDir);
                        continue;
                    }
                }
                return std::nullopt;
            }
            if (enabled.size() == 1) {
                return enabled.first();
            }

            bool ok = false;
            const QString selected = QInputDialog::getItem(parent,
                                                           tr("WebDAV Profile"),
                                                           tr("Select a WebDAV profile:"),
                                                           labels,
                                                           activeIndex,
                                                           false,
                                                           &ok);
            if (!ok) {
                return std::nullopt;
            }
            const int index = labels.indexOf(selected);
            if (index < 0 || index >= enabled.size()) {
                return std::nullopt;
            }
            return enabled.at(index);
        }
        return std::nullopt;
    }
} // namespace

namespace WebDavUi
{
    ConflictChoice askConflictChoice(QWidget* parent, const QString& detail, bool allowMerge)
    {
        QMessageBox box(parent);
        box.setIcon(QMessageBox::Warning);
        box.setWindowTitle(tr("WebDAV Sync Conflict"));
        box.setText(tr("The database on the WebDAV server was modified by another device since it was last synchronized."));
        box.setInformativeText(
            tr("Your local database has been saved. Choose how to resolve the conflict:\n\n%1").arg(detail));
        QPushButton* overwrite = box.addButton(tr("Overwrite Cloud"), QMessageBox::DestructiveRole);
        QPushButton* download = box.addButton(tr("Download Cloud Version"), QMessageBox::AcceptRole);
        QPushButton* merge = allowMerge ? box.addButton(tr("Merge"), QMessageBox::ActionRole) : nullptr;
        QPushButton* cancel = box.addButton(QMessageBox::Cancel);
        box.setDefaultButton(cancel);
        box.exec();
        if (box.clickedButton() == overwrite) {
            return ConflictChoice::OverwriteCloud;
        }
        if (box.clickedButton() == download) {
            return ConflictChoice::DownloadCloud;
        }
        if (merge && box.clickedButton() == merge) {
            return ConflictChoice::Merge;
        }
        return ConflictChoice::Cancel;
    }

    void showSettingsDialog(QWidget* parent, const QString& baseDir)
    {
        WebDavSettingsDialog dialog(parent, baseDir);
        dialog.exec();
    }

    void openFromWebDav(QWidget* parent,
                        const QString& baseDir,
                        std::function<void(const QString& localPath)> openLocalFile)
    {
        const auto profileOpt = chooseProfile(parent, baseDir, true);
        if (!profileOpt.has_value()) {
            return;
        }
        const WebDavConfig config = *profileOpt;
        auto* sync = new WebDavSyncService(parent);
        QPointer<QWidget> parentGuard(parent);

        auto finish = [sync]() { sync->deleteLater(); };

        auto* busy = showBusy(parent, tr("Checking the WebDAV server…"));
        sync->getRemoteFileInfo(config, [=](bool ok,
                                            bool exists,
                                            const RemoteFileInfo& remoteInfo,
                                            SyncErrorType,
                                            const QString& error) {
            if (busy) {
                busy->close();
                busy->deleteLater();
            }
            if (!parentGuard) {
                finish();
                return;
            }
            if (!ok) {
                finish();
                QMessageBox::warning(parentGuard,
                                     tr("WebDAV"),
                                     tr("Unable to check the remote database:\n%1").arg(error));
                return;
            }
            const QString cachePath = WebDavSyncService::cachePathFor(config, baseDir);
            WebDavStateStore state(baseDir);
            state.load();
            const auto record = state.recordForPath(cachePath);
            const bool cacheExists = QFile::exists(cachePath);

            auto ensureCacheBound = [=]() {
                if (record.has_value() && record->isCloud) {
                    return;
                }
                WebDavStateStore store(baseDir);
                CloudFileRecord cacheRecord;
                cacheRecord.path = cachePath;
                cacheRecord.isCloud = true;
                cacheRecord.remotePath = config.remoteFilePath();
                cacheRecord.webDavProfileId = config.id;
                // Revision is intentionally left empty: the next upload must not
                // assume this cached copy matches any particular remote revision.
                cacheRecord.pendingUpload = false;
                store.upsert(cacheRecord);
            };

            if (!exists) {
                if (cacheExists) {
                    const auto answer = QMessageBox::question(
                        parentGuard,
                        tr("WebDAV"),
                        tr("No database exists on the WebDAV server at:\n%1\n\n"
                           "Open the local cached database instead?")
                            .arg(config.remoteFilePath()),
                        QMessageBox::Yes | QMessageBox::No,
                        QMessageBox::Yes);
                    finish();
                    if (answer == QMessageBox::Yes) {
                        ensureCacheBound();
                        openLocalFile(cachePath);
                    }
                    return;
                }
                finish();
                QMessageBox::information(
                    parentGuard,
                    tr("WebDAV"),
                    tr("No database exists on the WebDAV server at:\n%1\n\nUse \"Link Current Database to "
                       "WebDAV…\" from the Remote Sync menu to upload a local database first.")
                        .arg(config.remoteFilePath()));
                return;
            }

            const bool pendingUpload = record.has_value() && record->pendingUpload;
            const bool current = WebDavProtocol::isRemoteCurrent(pendingUpload,
                                                                 record.has_value() ? record->lastSyncedETag : QString(),
                                                                 record.has_value() ? record->lastSyncedMTime : QDateTime(),
                                                                 remoteInfo);
            if (cacheExists && current) {
                finish();
                ensureCacheBound();
                openLocalFile(cachePath);
                return;
            }

            if (cacheExists) {
                QMessageBox box(parentGuard);
                box.setIcon(QMessageBox::Question);
                box.setWindowTitle(tr("WebDAV Database"));
                box.setText(tr("The cloud database has been modified on the WebDAV server."));
                box.setInformativeText(tr("Download the latest version, or open the local cached database?"));
                QPushButton* downloadButton = box.addButton(tr("Download Latest"), QMessageBox::AcceptRole);
                QPushButton* cacheButton = box.addButton(tr("Open Local Cache"), QMessageBox::ActionRole);
                QPushButton* cancelButton = box.addButton(QMessageBox::Cancel);
                box.setDefaultButton(downloadButton);
                box.exec();
                const QAbstractButton* clicked = box.clickedButton();
                if (clicked == nullptr || clicked == cancelButton) {
                    finish();
                    return;
                }
                if (clicked == cacheButton) {
                    finish();
                    ensureCacheBound();
                    openLocalFile(cachePath);
                    return;
                }
            }

            if (cacheExists && pendingUpload) {
                bool readOk = false;
                const QByteArray oldBytes = WebDavPaths::readFile(cachePath, &readOk);
                QString backupError;
                if (!readOk) {
                    finish();
                    QMessageBox::warning(parentGuard,
                                         tr("WebDAV"),
                                         tr("Unable to read the pending local cache before downloading. "
                                            "The download was cancelled to protect local changes."));
                    return;
                }
                if (!WebDavPaths::writePrivateFileAtomically(cachePath + QStringLiteral(".webdav-backup"),
                                                             oldBytes,
                                                             &backupError)) {
                    finish();
                    QMessageBox::warning(parentGuard,
                                         tr("WebDAV"),
                                         tr("Unable to back up the pending local cache before downloading:\n%1")
                                             .arg(backupError));
                    return;
                }
            }

            auto* downloadBusy = showBusy(parentGuard, tr("Downloading database…"));
            sync->downloadToLocal(config, baseDir, [=](const CacheDownloadResult& download) {
                if (downloadBusy) {
                    downloadBusy->close();
                    downloadBusy->deleteLater();
                }
                if (!parentGuard) {
                    finish();
                    return;
                }
                if (!download.ok) {
                    if (cacheExists) {
                        const auto answer = QMessageBox::warning(
                            parentGuard,
                            tr("WebDAV Download Failed"),
                            tr("Downloading the database failed:\n%1\n\nOpen the local cached database instead?")
                                .arg(download.error),
                            QMessageBox::Yes | QMessageBox::No,
                            QMessageBox::Yes);
                        finish();
                        if (answer == QMessageBox::Yes) {
                            ensureCacheBound();
                            openLocalFile(cachePath);
                        }
                    } else {
                        finish();
                        QMessageBox::warning(parentGuard,
                                             tr("WebDAV Download Failed"),
                                             tr("Downloading the database failed:\n%1").arg(download.error));
                    }
                    return;
                }
                if (!download.exists) {
                    finish();
                    QMessageBox::information(parentGuard,
                                             tr("WebDAV"),
                                             tr("The remote database no longer exists on the WebDAV server."));
                    return;
                }

                WebDavStateStore store(baseDir);
                CloudFileRecord newRecord;
                newRecord.path = download.path;
                newRecord.isCloud = true;
                newRecord.remotePath = config.remoteFilePath();
                newRecord.webDavProfileId = config.id;
                newRecord.lastSyncedETag = WebDavProtocol::normalizeETag(download.info.eTag);
                newRecord.lastSyncedMTime = download.info.mTime;
                newRecord.pendingUpload = false;
                QString stateError;
                const bool stateOk = store.upsert(newRecord, &stateError);
                finish();
                if (!stateOk) {
                    QMessageBox::warning(parentGuard,
                                         tr("WebDAV"),
                                         tr("The database was downloaded, but its WebDAV sync state could not be saved:\n%1")
                                             .arg(stateError));
                }
                openLocalFile(download.path);
            });
        });
    }

    void linkDatabase(QWidget* parent,
                      const QString& localPath,
                      const QString& baseDir,
                      std::function<void(bool linked, const QString& error)> done)
    {
        if (localPath.isEmpty() || !QFile::exists(localPath)) {
            const QString error = tr("No local database file is open.");
            QMessageBox::warning(parent, tr("WebDAV"), error);
            done(false, error);
            return;
        }
        const auto profileOpt = chooseProfile(parent, baseDir, true);
        if (!profileOpt.has_value()) {
            return;
        }
        const WebDavConfig config = *profileOpt;
        auto* sync = new WebDavSyncService(parent);
        QPointer<QWidget> parentGuard(parent);
        auto finish = [sync]() { sync->deleteLater(); };

        auto* busy = showBusy(parent, tr("Checking the WebDAV server…"));
        sync->getRemoteFileInfo(config, [=](bool ok,
                                            bool exists,
                                            const RemoteFileInfo&,
                                            SyncErrorType,
                                            const QString& error) {
            if (busy) {
                busy->close();
                busy->deleteLater();
            }
            if (!parentGuard) {
                finish();
                return;
            }
            if (!ok) {
                finish();
                QMessageBox::warning(parentGuard, tr("WebDAV"), tr("Unable to check the remote database:\n%1").arg(error));
                done(false, error);
                return;
            }

            bool force = false;
            std::optional<RemoteFileInfo> expected;
            if (exists) {
                const auto answer = QMessageBox::warning(
                    parentGuard,
                    tr("Remote Database Exists"),
                    tr("A database already exists on the WebDAV server at:\n%1\n\nOverwrite it with the current "
                       "local database? This replaces the remote copy.")
                        .arg(config.remoteFilePath()),
                    QMessageBox::Yes | QMessageBox::No,
                    QMessageBox::No);
                if (answer != QMessageBox::Yes) {
                    finish();
                    done(false, {});
                    return;
                }
                force = true;
            } else {
                // First upload uses If-None-Match: * so an unexpected existing file is never overwritten.
                expected = std::nullopt;
            }

            bool readOk = false;
            const QByteArray bytes = WebDavPaths::readFile(localPath, &readOk);
            if (!readOk || bytes.isEmpty()) {
                finish();
                const QString readError = tr("Unable to read the local database file.");
                QMessageBox::warning(parentGuard, tr("WebDAV"), readError);
                done(false, readError);
                return;
            }

            auto* uploadBusy = showBusy(parentGuard, tr("Uploading database…"));
            sync->uploadDatabase(config, bytes, expected, force, [=](const UploadResult& result) {
                if (uploadBusy) {
                    uploadBusy->close();
                    uploadBusy->deleteLater();
                }
                if (!parentGuard) {
                    finish();
                    return;
                }
                if (!result.ok) {
                    finish();
                    const QString message = result.conflict
                                                ? tr("The remote database changed while linking. Please try again.")
                                                : result.error;
                    QMessageBox::warning(parentGuard,
                                         tr("WebDAV Upload Failed"),
                                         tr("Unable to upload the database:\n%1").arg(message));
                    done(false, message);
                    return;
                }

                WebDavStateStore store(baseDir);
                CloudFileRecord record;
                record.path = WebDavPaths::normalizeLocalPath(localPath);
                record.isCloud = true;
                record.remotePath = config.remoteFilePath();
                record.webDavProfileId = config.id;
                record.lastSyncedETag = WebDavProtocol::normalizeETag(result.info.eTag);
                record.lastSyncedMTime = result.info.mTime;
                record.pendingUpload = false;
                QString stateError;
                if (!store.upsert(record, &stateError)) {
                    finish();
                    QMessageBox::warning(parentGuard,
                                         tr("WebDAV"),
                                         tr("The database was uploaded, but its WebDAV sync state could not be saved:\n%1")
                                             .arg(stateError));
                    done(false, stateError);
                    return;
                }
                finish();
                QMessageBox::information(
                    parentGuard,
                    tr("WebDAV"),
                    config.autoUpload
                        ? tr("Database linked to WebDAV profile \"%1\". Future saves will be uploaded automatically.")
                              .arg(config.displayName())
                        : tr("Database linked to WebDAV profile \"%1\". Automatic upload is disabled for this profile.")
                              .arg(config.displayName()));
                done(true, {});
            });
        });
    }
} // namespace WebDavUi
