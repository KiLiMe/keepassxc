/*
 *  KeePassXC WebDAV sync support
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "WebDavSession.h"

#include "core/webdav/WebDavProtocol.h"

#include <QFile>

namespace
{
    class ResumeRunner : public QObject
    {
    public:
        ResumeRunner(QObject* parent, const QString& baseDir)
            : QObject(parent)
            , m_settingsService(baseDir)
            , m_stateStore(baseDir)
        {
        }

        void start(std::function<void(int, int, int, const QString&)> done)
        {
            m_done = std::move(done);
            m_settingsService.load();
            m_stateStore.load();
            m_pending = m_stateStore.pendingRecords();
            next();
        }

    private:
        void finish()
        {
            if (m_done) {
                m_done(m_synced, m_conflicts, m_failed, m_lastError);
            }
            deleteLater();
        }

        void next()
        {
            if (m_index >= m_pending.size()) {
                finish();
                return;
            }
            const CloudFileRecord record = m_pending.at(m_index++);

            const auto profile = m_settingsService.profileById(record.webDavProfileId);
            if (!profile || !profile->enabled) {
                ++m_failed;
                m_lastError = WebDavSession::tr("The WebDAV profile for %1 is unavailable or disabled.").arg(record.path);
                next();
                return;
            }
            QString validationError;
            if (!profile->isValid(&validationError) || !profile->isTransportAllowed(&validationError)) {
                ++m_failed;
                m_lastError = validationError;
                next();
                return;
            }

            bool readOk = false;
            const QByteArray bytes = WebDavPaths::readFile(record.path, &readOk);
            if (!readOk || bytes.isEmpty()) {
                ++m_failed;
                m_lastError = WebDavSession::tr("The local database for a pending WebDAV upload is unavailable: %1").arg(record.path);
                next();
                return;
            }

            const RemoteFileInfo lastInfo{record.lastSyncedETag, record.lastSyncedMTime};
            std::optional<RemoteFileInfo> expected;
            if (lastInfo.hasAny()) {
                expected = lastInfo;
            }

            m_syncService.uploadDatabase(
                *profile, bytes, expected, false, [this, profile = *profile, record](const UploadResult& result) {
                    if (result.ok) {
                        CloudFileRecord updated = record;
                        updated.isCloud = true;
                        updated.remotePath = profile.remoteFilePath();
                        updated.webDavProfileId = profile.id;
                        updated.lastSyncedETag = WebDavProtocol::normalizeETag(result.info.eTag);
                        updated.lastSyncedMTime = result.info.mTime;
                        updated.pendingUpload = false;
                        QString stateError;
                        if (!m_stateStore.upsert(updated, &stateError)) {
                            ++m_failed;
                            m_lastError = stateError;
                        } else {
                            ++m_synced;
                        }
                    } else if (result.conflict) {
                        ++m_conflicts;
                    } else {
                        ++m_failed;
                        m_lastError = result.error;
                    }
                    next();
                });
        }

        WebDavSettingsService m_settingsService;
        WebDavStateStore m_stateStore;
        WebDavSyncService m_syncService; // must not be parented to *this (value member)
        QList<CloudFileRecord> m_pending;
        int m_index = 0;
        int m_synced = 0;
        int m_conflicts = 0;
        int m_failed = 0;
        QString m_lastError;
        std::function<void(int, int, int, const QString&)> m_done;
    };
} // namespace

WebDavSession::WebDavSession(QObject* parent, const QString& baseDir)
    : QObject(parent)
    , m_baseDir(WebDavPaths::baseDir(baseDir))
    , m_settings(m_baseDir)
    , m_state(m_baseDir)
    , m_sync(new WebDavSyncService(this))
{
}

void WebDavSession::setDatabasePath(const QString& path)
{
    m_path = WebDavPaths::normalizeLocalPath(path);
    refreshBinding();
}

QString WebDavSession::databasePath() const
{
    return m_path;
}

void WebDavSession::refreshBinding()
{
    m_bound = false;
    m_openedFromCloud = false;
    m_pendingUpload = false;
    m_conflict = false;
    m_profileId.clear();
    m_remotePath.clear();
    m_lastInfo = RemoteFileInfo{};

    if (!m_path.isEmpty()) {
        m_settings.load();
        m_state.load();
        const auto record = m_state.recordForPath(m_path);
        if (record.has_value() && record->isCloud) {
            const auto profile = m_settings.profileById(record->webDavProfileId);
            if (profile.has_value() && profile->enabled) {
                m_bound = true;
                m_openedFromCloud = true;
                m_profileId = profile->id;
                m_remotePath = profile->remoteFilePath();
                m_lastInfo.eTag = WebDavProtocol::normalizeETag(record->lastSyncedETag);
                m_lastInfo.mTime = record->lastSyncedMTime;
                m_pendingUpload = record->pendingUpload;
            }
        }
    }
    emit bindingChanged();
}

bool WebDavSession::isBound() const
{
    return m_bound;
}

bool WebDavSession::isOpenedFromCloud() const
{
    return m_openedFromCloud;
}

bool WebDavSession::hasPendingUpload() const
{
    return m_pendingUpload;
}

bool WebDavSession::hasConflict() const
{
    return m_conflict;
}

QString WebDavSession::profileId() const
{
    return m_profileId;
}

QString WebDavSession::remotePath() const
{
    return m_remotePath;
}

RemoteFileInfo WebDavSession::lastSyncedInfo() const
{
    return m_lastInfo;
}

bool WebDavSession::currentProfile(WebDavConfig* out, QString* error) const
{
    if (!m_bound) {
        if (error) {
            *error = tr("This database is not linked to a WebDAV profile.");
        }
        return false;
    }
    m_settings.load();
    const auto profile = m_settings.profileById(m_profileId);
    if (!profile.has_value()) {
        if (error) {
            *error = tr("The linked WebDAV profile no longer exists. Check WebDAV settings.");
        }
        return false;
    }
    if (!profile->enabled) {
        if (error) {
            *error = tr("The linked WebDAV profile is disabled. Enable it in WebDAV settings to sync.");
        }
        return false;
    }
    QString validationError;
    if (!profile->isValid(&validationError)) {
        if (error) {
            *error = validationError;
        }
        return false;
    }
    if (!profile->isTransportAllowed(&validationError)) {
        if (error) {
            *error = validationError;
        }
        return false;
    }
    if (out) {
        *out = *profile;
    }
    return true;
}

QByteArray WebDavSession::readLocalBytes(QString* error) const
{
    if (m_path.isEmpty()) {
        if (error) {
            *error = tr("The database file path is unavailable.");
        }
        return {};
    }
    bool ok = false;
    const QByteArray bytes = WebDavPaths::readFile(m_path, &ok);
    if (!ok || bytes.isEmpty()) {
        if (error) {
            *error = tr("Unable to read the local database file for WebDAV sync: %1").arg(m_path);
        }
        return {};
    }
    return bytes;
}

bool WebDavSession::writeState(bool pending,
                               const RemoteFileInfo& info,
                               const QString& remotePath,
                               const QString& profileId,
                               QString* error)
{
    CloudFileRecord record;
    record.path = m_path;
    record.isCloud = true;
    record.remotePath = remotePath;
    record.webDavProfileId = profileId;
    record.lastSyncedETag = WebDavProtocol::normalizeETag(info.eTag);
    record.lastSyncedMTime = info.mTime.isValid() ? info.mTime.toUTC() : QDateTime();
    record.pendingUpload = pending;
    return m_state.upsert(record, error);
}

void WebDavSession::onLocalSaveSucceeded()
{
    if (!m_bound || m_path.isEmpty()) {
        return;
    }

    m_settings.load();
    const auto profileOpt = m_settings.profileById(m_profileId);
    if (!profileOpt.has_value() || !profileOpt->enabled || !profileOpt->autoUpload) {
        return;
    }
    QString validationError;
    if (!profileOpt->isValid(&validationError) || !profileOpt->isTransportAllowed(&validationError)) {
        emit syncFailed(validationError);
        return;
    }

    m_remotePath = profileOpt->remoteFilePath();
    if (m_uploadInFlight) {
        m_uploadQueued = true;
        return;
    }

    QString error;
    if (!writeState(true, m_lastInfo, m_remotePath, m_profileId, &error)) {
        emit syncFailed(error);
        return;
    }
    m_pendingUpload = true;
    m_conflict = false;

    const QByteArray bytes = readLocalBytes(&error);
    if (bytes.isEmpty()) {
        emit syncFailed(error);
        return;
    }
    std::optional<RemoteFileInfo> expected;
    if (m_lastInfo.hasAny()) {
        expected = m_lastInfo;
    }
    startUpload(bytes, expected, false, false);
}

void WebDavSession::syncNow()
{
    if (!m_bound || m_path.isEmpty()) {
        emit syncFailed(tr("This database is not linked to a WebDAV profile."));
        return;
    }
    if (m_uploadInFlight) {
        m_uploadQueued = true;
        return;
    }
    WebDavConfig profile;
    QString error;
    if (!currentProfile(&profile, &error)) {
        emit syncFailed(error);
        return;
    }
    m_remotePath = profile.remoteFilePath();
    if (!writeState(true, m_lastInfo, m_remotePath, m_profileId, &error)) {
        emit syncFailed(error);
        return;
    }
    m_pendingUpload = true;
    m_conflict = false;
    const QByteArray bytes = readLocalBytes(&error);
    if (bytes.isEmpty()) {
        emit syncFailed(error);
        return;
    }
    std::optional<RemoteFileInfo> expected;
    if (m_lastInfo.hasAny()) {
        expected = m_lastInfo;
    }
    startUpload(bytes, expected, false, false);
}

void WebDavSession::resumePendingIfNeeded()
{
    if (!m_bound || m_path.isEmpty() || m_uploadInFlight || !m_pendingUpload) {
        return;
    }

    WebDavConfig profile;
    QString error;
    if (!currentProfile(&profile, &error)) {
        return;
    }
    const QByteArray bytes = readLocalBytes(&error);
    if (bytes.isEmpty()) {
        emit syncFailed(error);
        return;
    }
    m_remotePath = profile.remoteFilePath();
    m_conflict = false;
    std::optional<RemoteFileInfo> expected;
    if (m_lastInfo.hasAny()) {
        expected = m_lastInfo;
    }
    startUpload(bytes, expected, false, true);
}

void WebDavSession::forceUploadCurrent()
{
    if (!m_bound || m_path.isEmpty()) {
        emit syncFailed(tr("This database is not linked to a WebDAV profile."));
        return;
    }
    if (m_uploadInFlight) {
        emit syncFailed(tr("A WebDAV sync is already in progress. Please try again in a moment."));
        return;
    }
    WebDavConfig profile;
    QString error;
    if (!currentProfile(&profile, &error)) {
        emit syncFailed(error);
        return;
    }
    m_remotePath = profile.remoteFilePath();
    if (!writeState(true, m_lastInfo, m_remotePath, m_profileId, &error)) {
        emit syncFailed(error);
        return;
    }
    m_pendingUpload = true;
    const QByteArray bytes = readLocalBytes(&error);
    if (bytes.isEmpty()) {
        emit syncFailed(error);
        return;
    }
    startUpload(bytes, std::nullopt, true, false);
}

void WebDavSession::uploadMergedBytes(const QByteArray& bytes, const RemoteFileInfo& expected)
{
    if (!m_bound || m_path.isEmpty()) {
        emit syncFailed(tr("This database is not linked to a WebDAV profile."));
        return;
    }
    if (bytes.isEmpty()) {
        emit syncFailed(tr("Refusing to upload an empty database file."));
        return;
    }
    if (m_uploadInFlight) {
        emit syncFailed(tr("A WebDAV sync is already in progress. Please try again in a moment."));
        return;
    }
    WebDavConfig profile;
    QString error;
    if (!currentProfile(&profile, &error)) {
        emit syncFailed(error);
        return;
    }
    m_remotePath = profile.remoteFilePath();
    if (!writeState(true, m_lastInfo, m_remotePath, m_profileId, &error)) {
        emit syncFailed(error);
        return;
    }
    m_pendingUpload = true;
    m_conflict = false;
    std::optional<RemoteFileInfo> expectedOpt;
    if (expected.hasAny()) {
        expectedOpt = expected;
    }
    startUpload(bytes, expectedOpt, false, false);
}

void WebDavSession::downloadWithInfo(std::function<void(const DownloadResult&, const WebDavConfig&)> callback)
{
    WebDavConfig profile;
    QString error;
    if (!currentProfile(&profile, &error)) {
        DownloadResult result;
        result.error = error;
        callback(result, profile);
        return;
    }
    m_sync->downloadWithInfo(profile, [callback, profile](const DownloadResult& result) {
        callback(result, profile);
    });
}

void WebDavSession::recordRemoteDownloaded(const RemoteFileInfo& info)
{
    if (m_path.isEmpty()) {
        return;
    }
    m_settings.load();
    const auto profile = m_settings.profileById(m_profileId);
    const QString remotePath = profile.has_value() ? profile->remoteFilePath() : m_remotePath;
    const RemoteFileInfo normalized{WebDavProtocol::normalizeETag(info.eTag), info.mTime};
    QString error;
    if (!writeState(false, normalized, remotePath, m_profileId, &error)) {
        emit syncFailed(error);
        return;
    }
    m_remotePath = remotePath;
    m_lastInfo = normalized;
    m_pendingUpload = false;
    m_conflict = false;
    emit bindingChanged();
}

void WebDavSession::clearConflict()
{
    m_conflict = false;
}

void WebDavSession::startUpload(const QByteArray& bytes,
                                const std::optional<RemoteFileInfo>& expected,
                                bool force,
                                bool resumeMode)
{
    WebDavConfig profile;
    QString error;
    if (!currentProfile(&profile, &error)) {
        emit syncFailed(error);
        return;
    }
    m_remotePath = profile.remoteFilePath();
    m_uploadInFlight = true;
    m_sync->uploadDatabase(profile,
                           bytes,
                           expected,
                           force,
                           [this, resumeMode, profile](const UploadResult& result) {
                               handleUploadResult(result, resumeMode, profile);
                           });
}

void WebDavSession::handleUploadResult(const UploadResult& result, bool resumeMode, const WebDavConfig& usedProfile)
{
    Q_UNUSED(resumeMode);
    m_uploadInFlight = false;

    if (result.ok) {
        QString stateError;
        const bool stateOk = writeState(false, result.info, usedProfile.remoteFilePath(), m_profileId, &stateError);
        m_lastInfo = result.info;
        m_pendingUpload = !stateOk;
        m_conflict = false;
        if (stateOk) {
            emit syncSucceeded(usedProfile.displayName(), result.info);
        } else {
            emit syncFailed(stateError);
        }
        if (m_uploadQueued) {
            continueQueuedUpload();
        }
        return;
    }

    if (result.conflict) {
        m_conflict = true;
        m_pendingUpload = true;
        m_uploadQueued = false;
        emit conflictDetected(result.error.isEmpty()
                                  ? tr("The remote database was modified by another device.")
                                  : result.error);
        return;
    }

    m_pendingUpload = true;
    m_uploadQueued = false;
    emit syncFailed(result.error.isEmpty() ? tr("WebDAV sync failed.") : result.error);
}

void WebDavSession::continueQueuedUpload()
{
    m_uploadQueued = false;
    if (!m_bound || m_path.isEmpty()) {
        return;
    }
    m_settings.load();
    const auto profileOpt = m_settings.profileById(m_profileId);
    if (!profileOpt.has_value() || !profileOpt->enabled || !profileOpt->autoUpload) {
        return;
    }
    QString error;
    if (!profileOpt->isValid(&error) || !profileOpt->isTransportAllowed(&error)) {
        emit syncFailed(error);
        return;
    }
    m_remotePath = profileOpt->remoteFilePath();
    if (!writeState(true, m_lastInfo, m_remotePath, m_profileId, &error)) {
        emit syncFailed(error);
        return;
    }
    m_pendingUpload = true;
    const QByteArray bytes = readLocalBytes(&error);
    if (bytes.isEmpty()) {
        emit syncFailed(error);
        return;
    }
    std::optional<RemoteFileInfo> expected;
    if (m_lastInfo.hasAny()) {
        expected = m_lastInfo;
    }
    startUpload(bytes, expected, false, false);
}

void WebDavSession::resumeAllPending(QObject* context,
                                     const QString& baseDir,
                                     std::function<void(int synced, int conflicts, int failed, const QString& lastError)>
                                         done)
{
    auto* runner = new ResumeRunner(context, baseDir);
    runner->start(std::move(done));
}
