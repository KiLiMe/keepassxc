/*
 *  KeePassXC WebDAV sync support
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef KEEPASSX_WEBDAVTYPES_H
#define KEEPASSX_WEBDAVTYPES_H

#include <QByteArray>
#include <QDateTime>
#include <QString>

enum class SyncErrorType
{
    None,
    Network,
    Auth,
    NotFound,
    Timeout,
    Conflict,
    ServerError,
    Unknown
};

struct RemoteFileInfo
{
    QString eTag;
    QDateTime mTime;

    bool hasETag() const
    {
        return !eTag.trimmed().isEmpty();
    }
    bool hasMTime() const
    {
        return mTime.isValid();
    }
    bool hasAny() const
    {
        return hasETag() || hasMTime();
    }
};

struct DownloadResult
{
    bool ok = false;
    bool exists = false;
    QByteArray bytes;
    RemoteFileInfo info;
    SyncErrorType errorType = SyncErrorType::Unknown;
    QString error;
};

struct UploadResult
{
    bool ok = false;
    bool conflict = false;
    RemoteFileInfo info;
    SyncErrorType errorType = SyncErrorType::Unknown;
    QString error;
};

struct CacheDownloadResult
{
    bool ok = false;
    bool exists = false;
    QString path;
    RemoteFileInfo info;
    SyncErrorType errorType = SyncErrorType::Unknown;
    QString error;
};

#endif // KEEPASSX_WEBDAVTYPES_H
