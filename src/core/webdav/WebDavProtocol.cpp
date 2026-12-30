/*
 *  KeePassXC WebDAV sync support
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "WebDavProtocol.h"

#include <QLocale>
#include <QRegularExpression>
#include <QTimeZone>
#include <QXmlStreamReader>

namespace
{
    constexpr quint64 kFnvOffsetBasis = 0xcbf29ce484222325ULL;
    constexpr quint64 kFnvPrime = 0x100000001b3ULL;
    constexpr quint64 kFnvMask = 0x7FFFFFFFFFFFFFFFULL;
} // namespace

QString WebDavProtocol::normalizeETag(const QString& raw)
{
    QString value = raw.trimmed();
    if (value.isEmpty()) {
        return {};
    }
    if (value.size() >= 2 && (value.at(0) == 'W' || value.at(0) == 'w') && value.at(1) == '/') {
        value = value.mid(2).trimmed();
    }
    return value;
}

QString WebDavProtocol::encodeDavPath(const QString& rawPath)
{
    QString normalized = rawPath.trimmed();
    while (normalized.contains(QStringLiteral("//"))) {
        normalized.replace(QStringLiteral("//"), QStringLiteral("/"));
    }
    if (normalized.size() > 1 && normalized.endsWith('/')) {
        normalized.chop(1);
    }
    if (normalized.isEmpty()) {
        return {};
    }

    static const QByteArray allowed = QByteArrayLiteral("/!$&'()*+,;=:@%");
    const QByteArray raw = normalized.toUtf8();
    QByteArray encoded;
    encoded.reserve(raw.size() + 16);
    for (const char ch : raw) {
        const auto byte = static_cast<unsigned char>(ch);
        const bool unreserved = (byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z')
                                || (byte >= '0' && byte <= '9') || byte == '-' || byte == '.' || byte == '_'
                                || byte == '~';
        if (unreserved || (byte < 0x80 && allowed.contains(static_cast<char>(byte)))) {
            encoded.append(static_cast<char>(byte));
        } else {
            encoded.append('%');
            encoded.append(QByteArray::number(byte, 16).toUpper().rightJustified(2, '0'));
        }
    }
    return QString::fromLatin1(encoded);
}

QUrl WebDavProtocol::buildUrl(const WebDavConfig& config, const QString& rawPath)
{
    QUrl url(config.serverUrl.trimmed());
    if (!url.isValid() || url.host().isEmpty()) {
        return {};
    }
    const QString scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https")) {
        return {};
    }

    QString basePath = url.path(); // decoded path
    while (basePath.endsWith('/')) {
        basePath.chop(1);
    }
    const QString encodedPath = encodeDavPath(rawPath);
    QString combined = basePath;
    if (!encodedPath.isEmpty()) {
        if (!encodedPath.startsWith('/')) {
            combined += '/';
        }
        combined += encodedPath;
    }
    if (combined.isEmpty()) {
        combined = QStringLiteral("/");
    }
    // TolerantMode keeps already-encoded sequences (%XX) intact while encoding raw characters.
    url.setPath(combined, QUrl::TolerantMode);
    url.setQuery(QString());
    url.setFragment(QString());
    return url;
}

std::optional<QHash<QString, QString>>
WebDavProtocol::buildConditionalUploadHeaders(const std::optional<RemoteFileInfo>& expected, bool force, QString* error)
{
    if (force) {
        return QHash<QString, QString>();
    }
    if (!expected.has_value()) {
        return QHash<QString, QString>{{QStringLiteral("If-None-Match"), QStringLiteral("*")}};
    }
    const QString eTag = normalizeETag(expected->eTag);
    if (!eTag.isEmpty()) {
        return QHash<QString, QString>{{QStringLiteral("If-Match"), eTag}};
    }
    if (expected->hasMTime()) {
        return QHash<QString, QString>{
            {QStringLiteral("If-Unmodified-Since"), formatHttpDate(expected->mTime)}};
    }
    if (error) {
        *error = QStringLiteral("The remote revision has no ETag or Last-Modified validator; "
                                "refusing an unconditional upload.");
    }
    return std::nullopt;
}

QString WebDavProtocol::formatHttpDate(const QDateTime& dateTime)
{
    if (!dateTime.isValid()) {
        return {};
    }
    return QLocale::c().toString(dateTime.toUTC(), QStringLiteral("ddd, dd MMM yyyy HH:mm:ss 'GMT'"));
}

QDateTime WebDavProtocol::parseHttpDate(const QString& value)
{
    const QString trimmed = value.trimmed();
    if (trimmed.isEmpty()) {
        return {};
    }
    QDateTime dt = QDateTime::fromString(trimmed, Qt::RFC2822Date);
    if (!dt.isValid()) {
        dt = QLocale::c().toDateTime(trimmed, QStringLiteral("ddd, dd MMM yyyy HH:mm:ss 'GMT'"));
    }
    if (!dt.isValid()) {
        return {};
    }
    dt.setTimeZone(QTimeZone::utc());
    return dt.toUTC();
}

SyncErrorType WebDavProtocol::classifyHttpStatus(int status)
{
    if (status == 401 || status == 403) {
        return SyncErrorType::Auth;
    }
    if (status == 404) {
        return SyncErrorType::NotFound;
    }
    if (status == 409 || status == 412) {
        return SyncErrorType::Conflict;
    }
    if (status >= 500) {
        return SyncErrorType::ServerError;
    }
    return SyncErrorType::Unknown;
}

QByteArray WebDavProtocol::defaultPropfindBody()
{
    return QByteArrayLiteral("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
                             "<d:propfind xmlns:d=\"DAV:\">\n"
                             "  <d:prop>\n"
                             "    <d:getetag/>\n"
                             "    <d:getlastmodified/>\n"
                             "    <d:getcontentlength/>\n"
                             "    <d:resourcetype/>\n"
                             "  </d:prop>\n"
                             "</d:propfind>\n");
}

bool WebDavProtocol::parsePropfindProps(const QByteArray& xml, RemoteFileInfo* info, bool* isCollection)
{
    if (isCollection) {
        *isCollection = false;
    }
    if (!info) {
        return false;
    }
    *info = RemoteFileInfo{};
    if (xml.trimmed().isEmpty()) {
        return false;
    }

    QXmlStreamReader reader(xml);
    while (!reader.atEnd()) {
        reader.readNext();
        if (!reader.isStartElement()) {
            continue;
        }
        const auto name = reader.name();
        if (name == QLatin1String("getetag")) {
            const QString text = reader.readElementText().trimmed();
            const QString normalized = normalizeETag(text);
            if (!normalized.isEmpty()) {
                info->eTag = normalized;
            }
        } else if (name == QLatin1String("getlastmodified")) {
            const QDateTime parsed = parseHttpDate(reader.readElementText().trimmed());
            if (parsed.isValid()) {
                info->mTime = parsed;
            }
        } else if (name == QLatin1String("collection")) {
            if (isCollection) {
                *isCollection = true;
            }
        }
    }
    return !reader.hasError() && (info->hasAny() || (isCollection && *isCollection));
}

bool WebDavProtocol::isRemoteCurrent(bool pendingUpload,
                                    const QString& cachedETag,
                                    const QDateTime& cachedMTime,
                                    const RemoteFileInfo& remote)
{
    if (pendingUpload) {
        return false;
    }
    const QString localTag = normalizeETag(cachedETag);
    const QString remoteTag = normalizeETag(remote.eTag);
    if (!localTag.isEmpty() && !remoteTag.isEmpty()) {
        return localTag == remoteTag;
    }
    if (cachedMTime.isValid() && remote.mTime.isValid()) {
        return cachedMTime.toUTC() == remote.mTime.toUTC();
    }
    return false;
}

bool WebDavProtocol::hasRemoteChanged(const RemoteFileInfo& lastSynced, const RemoteFileInfo& remote)
{
    if (lastSynced.hasETag() && remote.hasETag()) {
        return normalizeETag(lastSynced.eTag) != normalizeETag(remote.eTag);
    }
    if (lastSynced.hasMTime() && remote.hasMTime()) {
        return lastSynced.mTime.toUTC() != remote.mTime.toUTC();
    }
    return false;
}

QString WebDavProtocol::fnv1a64Hex(const QString& input)
{
    const QByteArray bytes = input.toUtf8();
    quint64 hash = kFnvOffsetBasis;
    for (const char ch : bytes) {
        hash ^= static_cast<quint8>(ch);
        hash = (hash * kFnvPrime) & kFnvMask;
    }
    return QString::number(hash, 16);
}

QString WebDavProtocol::sanitizeFileStem(const QString& filename)
{
    const QString normalized = filename.trimmed();
    const int dotIndex = normalized.lastIndexOf('.');
    const QString stem = dotIndex > 0 ? normalized.left(dotIndex) : normalized;
    QString cleaned = stem;
    cleaned.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9._-]")), QStringLiteral("_"));
    return cleaned.isEmpty() ? QStringLiteral("keepassxc_sync") : cleaned;
}

QString WebDavProtocol::normalizedExtension(const QString& filename)
{
    const QString normalized = filename.trimmed();
    const int dotIndex = normalized.lastIndexOf('.');
    if (dotIndex <= 0 || dotIndex == normalized.size() - 1) {
        return QStringLiteral(".kdbx");
    }
    QString extension = normalized.mid(dotIndex);
    extension.remove(QRegularExpression(QStringLiteral("[^A-Za-z0-9.]")));
    return extension.isEmpty() ? QStringLiteral(".kdbx") : extension;
}

QString WebDavProtocol::cacheFileNameFor(const WebDavConfig& config)
{
    const QString identity = config.serverUrl.trimmed() + QStringLiteral("|") + config.remoteFilePath().trimmed();
    return sanitizeFileStem(config.remoteFilename) + QStringLiteral("_") + fnv1a64Hex(identity)
           + normalizedExtension(config.remoteFilename);
}
