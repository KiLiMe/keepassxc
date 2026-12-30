/*
 *  KeePassXC WebDAV sync support
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef KEEPASSX_WEBDAVSYNCSERVICE_H
#define KEEPASSX_WEBDAVSYNCSERVICE_H

#include "core/webdav/WebDavConfig.h"
#include "core/webdav/WebDavTypes.h"
#include "gui/webdav/WebDavClient.h"

#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

class WebDavSyncService : public QObject
{
    Q_OBJECT

public:
    struct TestConnectionResult
    {
        enum class Status
        {
            Success,
            AuthFailed,
            PathNotAccessible,
            NetworkFailed,
            ConnectionFailed
        };

        Status status = Status::ConnectionFailed;
        QString detail;

        bool isSuccess() const
        {
            return status == Status::Success;
        }
        QString errorKey() const;
    };

    using TestCallback = std::function<void(const TestConnectionResult&)>;
    using EnsureDirCallback = std::function<void(bool ok, const QString& error, SyncErrorType type)>;
    using FileInfoCallback = std::function<void(
        bool ok, bool exists, const RemoteFileInfo& info, SyncErrorType type, const QString& error)>;
    using DownloadCallback = std::function<void(const DownloadResult&)>;
    using UploadCallback = std::function<void(const UploadResult&)>;
    using CacheCallback = std::function<void(const CacheDownloadResult&)>;
    using ExistsCallback = std::function<void(bool ok, bool exists, SyncErrorType type, const QString& error)>;

    explicit WebDavSyncService(QObject* parent = nullptr);

    static QString cacheFileNameFor(const WebDavConfig& config);
    static QString cachePathFor(const WebDavConfig& config, const QString& baseDir = {});

    void testConnection(const WebDavConfig& config, TestCallback callback);
    void ensureRemoteDirectory(const WebDavConfig& config, EnsureDirCallback callback);
    void getRemoteFileInfo(const WebDavConfig& config, FileInfoCallback callback);
    void downloadWithInfo(const WebDavConfig& config, DownloadCallback callback);
    void downloadToLocal(const WebDavConfig& config, const QString& baseDir, CacheCallback callback);
    void uploadDatabase(const WebDavConfig& config,
                        const QByteArray& bytes,
                        std::optional<RemoteFileInfo> expected,
                        bool force,
                        UploadCallback callback);
    void remoteFileExists(const WebDavConfig& config, ExistsCallback callback);

private:
    bool validate(const WebDavConfig& config, QString* error) const;
    void mkcolNext(const WebDavConfig& config,
                   const QStringList& prefixes,
                   int index,
                   EnsureDirCallback callback);

    WebDavClient* m_client;
};

#endif // KEEPASSX_WEBDAVSYNCSERVICE_H
