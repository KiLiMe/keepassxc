/*
 *  KeePassXC WebDAV sync support
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "WebDavConfig.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>

namespace
{
    QString tr(const char* sourceText)
    {
        return QCoreApplication::translate("WebDavConfig", sourceText);
    }

    QString normalizeRemotePath(const QString& rawPath)
    {
        QString path = rawPath.trimmed();
        path.replace('\\', '/');
        while (path.contains("//")) {
            path.replace("//", "/");
        }
        if (path.isEmpty() || path == "/") {
            return {};
        }
        if (!path.startsWith('/')) {
            path.prepend('/');
        }
        if (path.endsWith('/')) {
            path.chop(1);
        }
        return path;
    }

    bool looksLikeFileName(const QString& fileName)
    {
        if (fileName.isEmpty() || fileName == QStringLiteral(".") || fileName == QStringLiteral("..")) {
            return false;
        }
        return !fileName.contains('/') && !fileName.contains('\\');
    }
} // namespace

QUrl WebDavConfig::serverUri() const
{
    return QUrl(serverUrl.trimmed());
}

QString WebDavConfig::remoteFilePath() const
{
    const QString path = normalizeRemotePath(remotePath);
    QString name = remoteFilename.trimmed();
    if (name.isEmpty()) {
        name = QStringLiteral("database.kdbx");
    }
    if (path.isEmpty()) {
        return QStringLiteral("/") + name;
    }
    return path + QStringLiteral("/") + name;
}

bool WebDavConfig::normalizeFullFileUrl()
{
    const QString trimmedUrl = serverUrl.trimmed();
    if (trimmedUrl.isEmpty()) {
        return false;
    }
    const QUrl url(trimmedUrl);
    if (!url.isValid() || url.host().isEmpty() || url.hasQuery() || url.hasFragment()) {
        return false;
    }
    const QString scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https")) {
        return false;
    }

    // Work with the encoded path so existing percent escapes are preserved and only
    // the final segment is decoded. This avoids double-encoding pasted URLs.
    const QString encodedPath = url.path(QUrl::FullyEncoded);
    if (encodedPath.isEmpty() || encodedPath.endsWith('/')) {
        // Directory URLs (including server roots) are never split.
        return false;
    }
    const int slash = encodedPath.lastIndexOf('/');
    const QString encodedName = encodedPath.mid(slash + 1);
    const QString fileName = QUrl::fromPercentEncoding(encodedName.toUtf8());
    if (!looksLikeFileName(fileName)) {
        return false;
    }

    const QString configuredName = remoteFilename.trimmed();
    const bool hasKdbxExtension = fileName.endsWith(QStringLiteral(".kdbx"), Qt::CaseInsensitive);
    const bool matchesConfigured = !configuredName.isEmpty()
                                   && fileName.compare(configuredName, Qt::CaseInsensitive) == 0;
    if (!hasKdbxExtension && !matchesConfigured) {
        return false;
    }

    const QString encodedParent = encodedPath.left(slash);
    const QString decodedParent = QUrl::fromPercentEncoding(encodedParent.toUtf8());
    QUrl parentUrl = url;
    if (decodedParent.isEmpty()) {
        // File in the server root: keep the conventional trailing slash.
        parentUrl.setPath(QStringLiteral("/"), QUrl::DecodedMode);
    } else {
        parentUrl.setPath(decodedParent, QUrl::DecodedMode);
    }

    serverUrl = parentUrl.toString();
    remotePath.clear();
    remoteFilename = fileName;
    return true;
}

QString WebDavConfig::displayName() const
{
    if (!name.trimmed().isEmpty()) {
        return name.trimmed();
    }
    return serverUrl.trimmed();
}

bool WebDavConfig::usesInsecureHttp() const
{
    return serverUri().scheme().compare(QStringLiteral("http"), Qt::CaseInsensitive) == 0;
}

bool WebDavConfig::isValid(QString* error) const
{
    const QUrl url(serverUrl.trimmed());
    if (!url.isValid() || url.host().isEmpty()) {
        if (error) {
            *error = tr("The server address must be a valid HTTP or HTTPS URL.");
        }
        return false;
    }
    const QString scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https")) {
        if (error) {
            *error = tr("The server address must use HTTP or HTTPS.");
        }
        return false;
    }
    if (url.hasQuery() || url.hasFragment()) {
        if (error) {
            *error = tr("The server address must not contain a query or fragment.");
        }
        return false;
    }

    const QString name = remoteFilename.trimmed();
    if (name.isEmpty() || name == QStringLiteral(".") || name == QStringLiteral("..")
        || name.contains('/') || name.contains('\\')) {
        if (error) {
            *error = tr("The remote file name must be a plain file name without path separators.");
        }
        return false;
    }

    const QString path = normalizeRemotePath(remotePath);
    if (!path.isEmpty()) {
        const QStringList segments = path.split('/', Qt::SkipEmptyParts);
        for (const auto& segment : segments) {
            if (segment == QStringLiteral(".") || segment == QStringLiteral("..")) {
                if (error) {
                    *error = tr("The remote folder must not contain '.' or '..' path segments.");
                }
                return false;
            }
        }
    }
    return true;
}

bool WebDavConfig::isTransportAllowed(QString* error) const
{
    if (usesInsecureHttp() && !allowInsecureHttp) {
        if (error) {
            *error = tr("This profile uses unencrypted HTTP. Enable 'Allow insecure HTTP' "
                                    "for this profile to store credentials and sync over plain HTTP.");
        }
        return false;
    }
    return true;
}

QJsonObject WebDavConfig::toJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("id"), id);
    obj.insert(QStringLiteral("name"), name);
    obj.insert(QStringLiteral("serverUrl"), serverUrl);
    obj.insert(QStringLiteral("username"), username);
    obj.insert(QStringLiteral("password"), password);
    obj.insert(QStringLiteral("remotePath"), remotePath);
    obj.insert(QStringLiteral("remoteFilename"), remoteFilename);
    obj.insert(QStringLiteral("enabled"), enabled);
    obj.insert(QStringLiteral("autoUpload"), autoUpload);
    obj.insert(QStringLiteral("allowInsecureHttp"), allowInsecureHttp);
    return obj;
}

WebDavConfig WebDavConfig::fromJson(const QJsonObject& json)
{
    WebDavConfig config;
    config.id = json.value(QStringLiteral("id")).toString();
    config.name = json.value(QStringLiteral("name")).toString();
    config.serverUrl = json.value(QStringLiteral("serverUrl")).toString();
    config.username = json.value(QStringLiteral("username")).toString();
    config.password = json.value(QStringLiteral("password")).toString();
    config.remotePath = json.value(QStringLiteral("remotePath")).toString();
    config.remoteFilename =
        json.value(QStringLiteral("remoteFilename")).toString(QStringLiteral("database.kdbx"));
    config.enabled = json.value(QStringLiteral("enabled")).toBool(true);
    config.autoUpload = json.value(QStringLiteral("autoUpload")).toBool(true);
    config.allowInsecureHttp = json.value(QStringLiteral("allowInsecureHttp")).toBool(false);
    return config;
}

namespace WebDavPaths
{
    QString defaultBaseDir()
    {
        QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        if (base.isEmpty()) {
            base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        }
        if (base.isEmpty()) {
            base = QDir::homePath() + QStringLiteral("/.local/share/KeePassXC");
        }
        return QDir(base).absoluteFilePath(QStringLiteral("webdav"));
    }

    QString baseDir(const QString& overrideDir)
    {
        return overrideDir.isEmpty() ? defaultBaseDir() : QDir(overrideDir).absolutePath();
    }

    QString profilesFile(const QString& base)
    {
        return QDir(baseDir(base)).absoluteFilePath(QStringLiteral("profiles.json"));
    }

    QString stateFile(const QString& base)
    {
        return QDir(baseDir(base)).absoluteFilePath(QStringLiteral("state.json"));
    }

    QString backupStateFile(const QString& base)
    {
        return QDir(baseDir(base)).absoluteFilePath(QStringLiteral("state.json.bak"));
    }

    QString deviceKeyFile(const QString& base)
    {
        return QDir(baseDir(base)).absoluteFilePath(QStringLiteral("device.key"));
    }

    QString cacheDir(const QString& base)
    {
        return QDir(baseDir(base)).absoluteFilePath(QStringLiteral("cloud_cache"));
    }

    bool ensurePrivateDir(const QString& path, QString* error)
    {
        const QDir dir(path);
        if (!dir.exists() && !QDir().mkpath(path)) {
            if (error) {
                *error = QStringLiteral("Unable to create WebDAV storage directory: %1").arg(path);
            }
            return false;
        }
        // Best-effort hardening on POSIX. Ignore failure on filesystems without permissions.
        QFile::setPermissions(path,
                              QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        return true;
    }

    bool writePrivateFileAtomically(const QString& path, const QByteArray& data, QString* error)
    {
        const QFileInfo info(path);
        if (!ensurePrivateDir(info.absolutePath(), error)) {
            return false;
        }
        QSaveFile saveFile(path);
        saveFile.setDirectWriteFallback(false);
        if (!saveFile.open(QIODevice::WriteOnly)) {
            if (error) {
                *error = QStringLiteral("Unable to open %1 for writing: %2").arg(path, saveFile.errorString());
            }
            return false;
        }
        if (saveFile.write(data) != data.size()) {
            if (error) {
                *error = QStringLiteral("Unable to write %1: %2").arg(path, saveFile.errorString());
            }
            saveFile.cancelWriting();
            return false;
        }
        if (!saveFile.commit()) {
            if (error) {
                *error = QStringLiteral("Unable to commit %1: %2").arg(path, saveFile.errorString());
            }
            return false;
        }
        QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        return true;
    }

    bool writeFilePreservingPermissions(const QString& path, const QByteArray& data, QString* error)
    {
        const QFileInfo info(path);
        QDir parentDir = info.absoluteDir();
        if (!parentDir.exists() && !QDir().mkpath(parentDir.absolutePath())) {
            if (error) {
                *error = QStringLiteral("Unable to create directory %1").arg(parentDir.absolutePath());
            }
            return false;
        }
        const bool existed = info.exists();
        const auto permissions =
            existed ? QFile::permissions(path) : (QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        QSaveFile saveFile(path);
        saveFile.setDirectWriteFallback(false);
        if (!saveFile.open(QIODevice::WriteOnly)) {
            if (error) {
                *error = QStringLiteral("Unable to open %1 for writing: %2").arg(path, saveFile.errorString());
            }
            return false;
        }
        if (saveFile.write(data) != data.size()) {
            if (error) {
                *error = QStringLiteral("Unable to write %1: %2").arg(path, saveFile.errorString());
            }
            saveFile.cancelWriting();
            return false;
        }
        if (!saveFile.commit()) {
            if (error) {
                *error = QStringLiteral("Unable to commit %1: %2").arg(path, saveFile.errorString());
            }
            return false;
        }
        QFile::setPermissions(path, permissions);
        return true;
    }

    QByteArray readFile(const QString& path, bool* ok)
    {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            if (ok) {
                *ok = false;
            }
            return {};
        }
        if (ok) {
            *ok = true;
        }
        return file.readAll();
    }

    QString normalizeLocalPath(const QString& path)
    {
        if (path.trimmed().isEmpty()) {
            return {};
        }
        const QFileInfo info(QDir::cleanPath(path));
        const QString canonical = info.canonicalFilePath();
        if (!canonical.isEmpty()) {
            return canonical;
        }
        return QDir::cleanPath(info.absoluteFilePath());
    }
} // namespace WebDavPaths
