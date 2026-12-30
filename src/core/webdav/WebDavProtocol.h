/*
 *  KeePassXC WebDAV sync support
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef KEEPASSX_WEBDAVPROTOCOL_H
#define KEEPASSX_WEBDAVPROTOCOL_H

#include "core/webdav/WebDavConfig.h"
#include "core/webdav/WebDavTypes.h"

#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QString>
#include <QUrl>
#include <optional>

namespace WebDavProtocol
{
    QString normalizeETag(const QString& raw);

    // Normalizes and percent-encodes a WebDAV path. Existing percent escapes are preserved.
    QString encodeDavPath(const QString& rawPath);

    // Builds the request URL from the profile base URL and a raw WebDAV path.
    QUrl buildUrl(const WebDavConfig& config, const QString& rawPath);

    // Returns conditional request headers for an upload. Returns nullopt when the
    // remote revision cannot be verified (no ETag and no Last-Modified).
    std::optional<QHash<QString, QString>>
    buildConditionalUploadHeaders(const std::optional<RemoteFileInfo>& expected, bool force, QString* error = nullptr);

    QString formatHttpDate(const QDateTime& dateTime);
    QDateTime parseHttpDate(const QString& value);

    SyncErrorType classifyHttpStatus(int status);

    QByteArray defaultPropfindBody();
    bool parsePropfindProps(const QByteArray& xml, RemoteFileInfo* info, bool* isCollection = nullptr);

    // A cached copy is current only when it has no pending upload and its last synced
    // validator (normalized ETag, else modification time) matches the remote file.
    bool isRemoteCurrent(bool pendingUpload,
                         const QString& cachedETag,
                         const QDateTime& cachedMTime,
                         const RemoteFileInfo& remote);

    // Returns true only when a previously recorded remote revision can be compared
    // and differs from the current remote revision.
    bool hasRemoteChanged(const RemoteFileInfo& lastSynced, const RemoteFileInfo& remote);

    // keestone-compatible FNV-1a variant (63-bit mask, non-zero-padded lowercase hex).
    QString fnv1a64Hex(const QString& input);
    QString sanitizeFileStem(const QString& filename);
    QString normalizedExtension(const QString& filename);
    QString cacheFileNameFor(const WebDavConfig& config);
} // namespace WebDavProtocol

#endif // KEEPASSX_WEBDAVPROTOCOL_H
