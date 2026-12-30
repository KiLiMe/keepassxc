/*
 *  KeePassXC WebDAV sync support
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef KEEPASSX_WEBDAVSESSION_H
#define KEEPASSX_WEBDAVSESSION_H

#include "core/webdav/WebDavConfig.h"
#include "core/webdav/WebDavSettingsService.h"
#include "core/webdav/WebDavStateStore.h"
#include "core/webdav/WebDavTypes.h"
#include "gui/webdav/WebDavSyncService.h"

#include <QByteArray>
#include <QObject>
#include <QString>

#include <functional>
#include <optional>

// Per-database WebDAV binding and synchronization state.
// Mirrors keestone's cloud session: local saves are uploaded conditionally,
// failures leave a durable pendingUpload marker, and conflicts never overwrite
// the remote database silently.
class WebDavSession : public QObject
{
    Q_OBJECT

public:
    explicit WebDavSession(QObject* parent = nullptr, const QString& baseDir = {});

    void setDatabasePath(const QString& path);
    QString databasePath() const;
    void refreshBinding();

    bool isBound() const;
    bool isOpenedFromCloud() const;
    bool hasPendingUpload() const;
    bool hasConflict() const;
    QString profileId() const;
    QString remotePath() const;
    RemoteFileInfo lastSyncedInfo() const;

    bool currentProfile(WebDavConfig* out, QString* error = nullptr) const;

    // Called after DatabaseWidget successfully saves the local database.
    void onLocalSaveSucceeded();
    // Manually uploads the current local file (ignores the autoUpload toggle).
    void syncNow();
    // Called after a database is unlocked; retries a pending conditional upload.
    void resumePendingIfNeeded();
    // Replaces the remote version with the local file (no conditional headers).
    void forceUploadCurrent();
    // Uploads merged bytes using the downloaded remote revision as If-Match.
    void uploadMergedBytes(const QByteArray& bytes, const RemoteFileInfo& expected);
    // Downloads the remote database with revision metadata.
    void downloadWithInfo(std::function<void(const DownloadResult&, const WebDavConfig&)> callback);
    // Records that the local database now matches the downloaded remote revision.
    void recordRemoteDownloaded(const RemoteFileInfo& info);
    void clearConflict();

    // Retries all durable pending uploads (e.g. after a crash or offline save).
    static void resumeAllPending(QObject* context,
                                 const QString& baseDir,
                                 std::function<void(int synced, int conflicts, int failed, const QString& lastError)>
                                     done);

signals:
    void syncSucceeded(const QString& profileName, const RemoteFileInfo& info);
    void syncFailed(const QString& message);
    void conflictDetected(const QString& message);
    void bindingChanged();

private:
    bool writeState(bool pending,
                    const RemoteFileInfo& info,
                    const QString& remotePath,
                    const QString& profileId,
                    QString* error);
    QByteArray readLocalBytes(QString* error) const;
    void startUpload(const QByteArray& bytes,
                     const std::optional<RemoteFileInfo>& expected,
                     bool force,
                     bool resumeMode);
    void handleUploadResult(const UploadResult& result, bool resumeMode, const WebDavConfig& usedProfile);
    void continueQueuedUpload();

    QString m_baseDir;
    mutable WebDavSettingsService m_settings;
    WebDavStateStore m_state;
    WebDavSyncService* m_sync;

    QString m_path;
    bool m_bound = false;
    bool m_openedFromCloud = false;
    bool m_pendingUpload = false;
    bool m_conflict = false;
    bool m_uploadInFlight = false;
    bool m_uploadQueued = false;
    QString m_profileId;
    QString m_remotePath;
    RemoteFileInfo m_lastInfo;
};

#endif // KEEPASSX_WEBDAVSESSION_H
