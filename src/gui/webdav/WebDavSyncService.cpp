/*
 *  KeePassXC WebDAV sync support
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "WebDavSyncService.h"

#include "core/webdav/WebDavProtocol.h"

#include <QCoreApplication>

#include <QDir>
#include <QFile>
#include <QFileInfo>

namespace
{
    QString tr(const char* sourceText)
    {
        return QCoreApplication::translate("WebDavSyncService", sourceText);
    }

    QString responseError(const WebDavHttpResponse& response, const QString& fallback)
    {
        if (!response.errorMessage.trimmed().isEmpty()) {
            return response.errorMessage;
        }
        if (response.status > 0) {
            return QStringLiteral("%1 (HTTP %2)").arg(fallback).arg(response.status);
        }
        return fallback;
    }

    SyncErrorType responseType(const WebDavHttpResponse& response)
    {
        if (response.errorType != SyncErrorType::Unknown) {
            return response.errorType;
        }
        if (response.status > 0) {
            return WebDavProtocol::classifyHttpStatus(response.status);
        }
        return SyncErrorType::Unknown;
    }

    RemoteFileInfo infoFromHeaders(const QHash<QString, QString>& headers)
    {
        RemoteFileInfo info;
        if (headers.contains(QStringLiteral("etag"))) {
            info.eTag = WebDavProtocol::normalizeETag(headers.value(QStringLiteral("etag")));
        }
        if (headers.contains(QStringLiteral("last-modified"))) {
            info.mTime = WebDavProtocol::parseHttpDate(headers.value(QStringLiteral("last-modified")));
        }
        return info;
    }
} // namespace

QString WebDavSyncService::TestConnectionResult::errorKey() const
{
    switch (status) {
    case Status::Success:
        return {};
    case Status::AuthFailed:
        return QStringLiteral("auth_failed");
    case Status::PathNotAccessible:
        return QStringLiteral("path_not_accessible:%1").arg(detail);
    case Status::NetworkFailed:
        return QStringLiteral("network_failed");
    case Status::ConnectionFailed:
        return QStringLiteral("connection_failed:%1").arg(detail);
    }
    return {};
}

WebDavSyncService::WebDavSyncService(QObject* parent)
    : QObject(parent)
    , m_client(new WebDavClient(this))
{
}

QString WebDavSyncService::cacheFileNameFor(const WebDavConfig& config)
{
    return WebDavProtocol::cacheFileNameFor(config);
}

QString WebDavSyncService::cachePathFor(const WebDavConfig& config, const QString& baseDir)
{
    return QDir(WebDavPaths::cacheDir(baseDir)).absoluteFilePath(cacheFileNameFor(config));
}

bool WebDavSyncService::validate(const WebDavConfig& config, QString* error) const
{
    return config.isValid(error) && config.isTransportAllowed(error);
}

void WebDavSyncService::testConnection(const WebDavConfig& config, TestCallback callback)
{
    QString error;
    if (!validate(config, &error)) {
        TestConnectionResult result;
        result.status = TestConnectionResult::Status::ConnectionFailed;
        result.detail = error;
        callback(result);
        return;
    }

    QString dir = config.remotePath.trimmed();
    if (dir.isEmpty()) {
        dir = QStringLiteral("/");
    }
    m_client->propfind(config, dir, 0, [config, dir, callback](const WebDavHttpResponse& response) {
        TestConnectionResult result;
        if (!response.received) {
            result.status = WebDavSyncService::TestConnectionResult::Status::NetworkFailed;
            result.detail = response.errorMessage;
            callback(result);
            return;
        }
        if (response.status == 200 || response.status == 207) {
            result.status = WebDavSyncService::TestConnectionResult::Status::Success;
            callback(result);
            return;
        }
        if (response.status == 401 || response.status == 403) {
            result.status = WebDavSyncService::TestConnectionResult::Status::AuthFailed;
            result.detail = QStringLiteral("HTTP %1").arg(response.status);
            callback(result);
            return;
        }
        if (response.status == 404) {
            if (dir == QStringLiteral("/")) {
                result.status = WebDavSyncService::TestConnectionResult::Status::Success;
            } else {
                result.status = WebDavSyncService::TestConnectionResult::Status::PathNotAccessible;
                result.detail = dir;
            }
            callback(result);
            return;
        }
        result.status = WebDavSyncService::TestConnectionResult::Status::ConnectionFailed;
        result.detail = responseError(response, tr("Connection test failed"));
        callback(result);
    });
}

void WebDavSyncService::ensureRemoteDirectory(const WebDavConfig& config, EnsureDirCallback callback)
{
    QString error;
    if (!validate(config, &error)) {
        callback(false, error, SyncErrorType::Unknown);
        return;
    }

    QString path = config.remotePath.trimmed();
    while (path.contains(QStringLiteral("//"))) {
        path.replace(QStringLiteral("//"), QStringLiteral("/"));
    }
    while (path.endsWith('/')) {
        path.chop(1);
    }
    if (path.isEmpty() || path == QStringLiteral("/")) {
        callback(true, {}, SyncErrorType::None);
        return;
    }

    QStringList prefixes;
    QString current;
    const QStringList segments = path.split('/', Qt::SkipEmptyParts);
    for (const auto& segment : segments) {
        current += QStringLiteral("/") + segment;
        prefixes.append(current);
    }
    mkcolNext(config, prefixes, 0, std::move(callback));
}

void WebDavSyncService::mkcolNext(const WebDavConfig& config,
                                  const QStringList& prefixes,
                                  int index,
                                  EnsureDirCallback callback)
{
    if (index >= prefixes.size()) {
        callback(true, {}, SyncErrorType::None);
        return;
    }
    m_client->mkcol(config, prefixes.at(index), [this, config, prefixes, index, callback](
                                                       const WebDavHttpResponse& response) {
        if (response.received
            && (response.status == 200 || response.status == 201 || response.status == 204
                || response.status == 405)) {
            // 405 means the collection already exists.
            mkcolNext(config, prefixes, index + 1, callback);
            return;
        }
        if (response.received && response.status == 404) {
            callback(false,
                     tr("The WebDAV server does not allow creating folders at %1").arg(prefixes.at(index)),
                     SyncErrorType::NotFound);
            return;
        }
        callback(false,
                 responseError(response, tr("Unable to create remote folder %1").arg(prefixes.at(index))),
                 responseType(response));
    });
}

void WebDavSyncService::getRemoteFileInfo(const WebDavConfig& config, FileInfoCallback callback)
{
    QString error;
    if (!validate(config, &error)) {
        callback(false, false, {}, SyncErrorType::Unknown, error);
        return;
    }

    m_client->propfind(config, config.remoteFilePath(), 0, [callback](const WebDavHttpResponse& response) {
        if (!response.received) {
            callback(false,
                     false,
                     {},
                     response.errorType,
                     response.errorMessage.isEmpty() ? tr("WebDAV request failed") : response.errorMessage);
            return;
        }
        if (response.status == 404) {
            callback(true, false, {}, SyncErrorType::None, {});
            return;
        }
        if (response.status != 200 && response.status != 207) {
            callback(false,
                     false,
                     {},
                     responseType(response),
                     responseError(response, tr("Unable to read remote file information")));
            return;
        }

        RemoteFileInfo info;
        WebDavProtocol::parsePropfindProps(response.body, &info);
        const RemoteFileInfo headerInfo = infoFromHeaders(response.headers);
        if (!info.hasETag() && headerInfo.hasETag()) {
            info.eTag = headerInfo.eTag;
        }
        if (!info.hasMTime() && headerInfo.hasMTime()) {
            info.mTime = headerInfo.mTime;
        }
        callback(true, true, info, SyncErrorType::None, {});
    });
}

void WebDavSyncService::downloadWithInfo(const WebDavConfig& config, DownloadCallback callback)
{
    QString error;
    if (!validate(config, &error)) {
        DownloadResult result;
        result.error = error;
        callback(result);
        return;
    }

    m_client->get(config, config.remoteFilePath(), [callback](const WebDavHttpResponse& response) {
        DownloadResult result;
        if (!response.received) {
            result.errorType = response.errorType;
            result.error = response.errorMessage.isEmpty() ? tr("WebDAV download failed")
                                                           : response.errorMessage;
            callback(result);
            return;
        }
        if (response.status == 404) {
            result.ok = true;
            result.exists = false;
            callback(result);
            return;
        }
        if (response.status != 200) {
            result.errorType = responseType(response);
            result.error = responseError(response, tr("Unable to download the remote database"));
            callback(result);
            return;
        }
        if (response.body.isEmpty()) {
            result.errorType = SyncErrorType::ServerError;
            result.error = tr("The WebDAV server returned an empty database response.");
            callback(result);
            return;
        }
        result.ok = true;
        result.exists = true;
        result.bytes = response.body;
        result.info = infoFromHeaders(response.headers);
        callback(result);
    });
}

void WebDavSyncService::downloadToLocal(const WebDavConfig& config,
                                        const QString& baseDir,
                                        CacheCallback callback)
{
    downloadWithInfo(config, [callback, config, baseDir](const DownloadResult& download) {
        CacheDownloadResult result;
        if (!download.ok) {
            result.errorType = download.errorType;
            result.error = download.error;
            callback(result);
            return;
        }
        if (!download.exists) {
            result.ok = true;
            result.exists = false;
            callback(result);
            return;
        }

        const QString cachePath = WebDavSyncService::cachePathFor(config, baseDir);
        const QString cacheDir = QFileInfo(cachePath).absolutePath();
        QString error;
        if (!WebDavPaths::ensurePrivateDir(cacheDir, &error)) {
            result.error = error;
            result.errorType = SyncErrorType::Unknown;
            callback(result);
            return;
        }
        if (!WebDavPaths::writePrivateFileAtomically(cachePath, download.bytes, &error)) {
            result.error = error;
            result.errorType = SyncErrorType::Unknown;
            callback(result);
            return;
        }
        result.ok = true;
        result.exists = true;
        result.path = cachePath;
        result.info = download.info;
        callback(result);
    });
}

void WebDavSyncService::uploadDatabase(const WebDavConfig& config,
                                       const QByteArray& bytes,
                                       std::optional<RemoteFileInfo> expected,
                                       bool force,
                                       UploadCallback callback)
{
    UploadResult result;
    if (bytes.isEmpty()) {
        result.error = tr("Refusing to upload an empty database file.");
        result.errorType = SyncErrorType::Unknown;
        callback(result);
        return;
    }
    QString error;
    if (!validate(config, &error)) {
        result.error = error;
        result.errorType = SyncErrorType::Unknown;
        callback(result);
        return;
    }

    QString headerError;
    const auto headers = WebDavProtocol::buildConditionalUploadHeaders(expected, force, &headerError);
    if (!headers.has_value()) {
        result.conflict = true;
        result.errorType = SyncErrorType::Conflict;
        result.error = headerError.isEmpty()
                           ? tr("The remote revision cannot be verified; refusing to overwrite it.")
                           : headerError;
        callback(result);
        return;
    }

    m_client->put(config, config.remoteFilePath(), bytes, *headers, [this, callback, config](
                                                                          const WebDavHttpResponse& response) {
        UploadResult result;
        if (!response.received) {
            result.errorType = response.errorType;
            result.error = response.errorMessage.isEmpty() ? tr("WebDAV upload failed")
                                                           : response.errorMessage;
            callback(result);
            return;
        }
        if (response.status == 409 || response.status == 412) {
            result.conflict = true;
            result.errorType = SyncErrorType::Conflict;
            result.error = tr("The remote database was modified by another device.");
            callback(result);
            return;
        }
        if (response.status != 200 && response.status != 201 && response.status != 204) {
            result.errorType = responseType(response);
            result.error = responseError(response, tr("Unable to upload the database"));
            callback(result);
            return;
        }

        result.ok = true;
        result.info = infoFromHeaders(response.headers);
        if (!result.info.hasAny()) {
            // Some servers omit ETag/Last-Modified on PUT; refresh metadata before
            // reporting success so the next save can be a conditional upload.
            getRemoteFileInfo(config,
                              [callback, result](bool infoOk,
                                                 bool exists,
                                                 const RemoteFileInfo& info,
                                                 SyncErrorType,
                                                 const QString&) mutable {
                                  if (infoOk && exists) {
                                      result.info = info;
                                  }
                                  callback(result);
                              });
            return;
        }
        callback(result);
    });
}

void WebDavSyncService::remoteFileExists(const WebDavConfig& config, ExistsCallback callback)
{
    getRemoteFileInfo(config, [callback](bool ok,
                                         bool exists,
                                         const RemoteFileInfo&,
                                         SyncErrorType type,
                                         const QString& error) { callback(ok, exists, type, error); });
}
