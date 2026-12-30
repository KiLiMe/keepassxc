/*
 *  KeePassXC WebDAV sync support
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef KEEPASSX_WEBDAVCONFIG_H
#define KEEPASSX_WEBDAVCONFIG_H

#include "core/webdav/WebDavTypes.h"

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QUrl>

struct WebDavConfig
{
    QString id;
    QString name;
    QString serverUrl;
    QString username;
    QString password;
    QString remotePath;
    QString remoteFilename = QStringLiteral("database.kdbx");
    bool enabled = true;
    bool autoUpload = true;
    bool allowInsecureHttp = false;

    QUrl serverUri() const;
    QString remoteFilePath() const;
    QString displayName() const;
    bool usesInsecureHttp() const;

    // If serverUrl points directly to a database file (for example a pasted
    // full .kdbx URL), split it into serverUrl (parent folder), remotePath and
    // remoteFilename. Returns true when the configuration was modified.
    bool normalizeFullFileUrl();

    // Validates URL syntax, filename and remote path safety.
    bool isValid(QString* error = nullptr) const;
    // Validates that the configured scheme is permitted (HTTP requires allowInsecureHttp).
    bool isTransportAllowed(QString* error = nullptr) const;

    QJsonObject toJson() const;
    static WebDavConfig fromJson(const QJsonObject& json);
};

namespace WebDavPaths
{
    QString defaultBaseDir();
    QString baseDir(const QString& overrideDir = {});
    QString profilesFile(const QString& baseDir = {});
    QString stateFile(const QString& baseDir = {});
    QString backupStateFile(const QString& baseDir = {});
    QString deviceKeyFile(const QString& baseDir = {});
    QString cacheDir(const QString& baseDir = {});
    bool ensurePrivateDir(const QString& path, QString* error = nullptr);
    bool writePrivateFileAtomically(const QString& path, const QByteArray& data, QString* error = nullptr);
    // Atomically replaces an existing user file while preserving its permissions and parent directory.
    bool writeFilePreservingPermissions(const QString& path, const QByteArray& data, QString* error = nullptr);
    QByteArray readFile(const QString& path, bool* ok = nullptr);
    QString normalizeLocalPath(const QString& path);
} // namespace WebDavPaths

#endif // KEEPASSX_WEBDAVCONFIG_H
