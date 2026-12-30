/*
 *  KeePassXC WebDAV sync support
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "WebDavStateStore.h"

#include <algorithm>

#include <QJsonArray>
#include <QJsonDocument>

QJsonObject CloudFileRecord::toJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("path"), path);
    obj.insert(QStringLiteral("isCloud"), isCloud);
    obj.insert(QStringLiteral("remotePath"), remotePath);
    obj.insert(QStringLiteral("webDavProfileId"), webDavProfileId);
    obj.insert(QStringLiteral("lastSyncedETag"), lastSyncedETag);
    if (lastSyncedMTime.isValid()) {
        obj.insert(QStringLiteral("lastSyncedMTime"), lastSyncedMTime.toUTC().toString(Qt::ISODateWithMs));
    }
    obj.insert(QStringLiteral("pendingUpload"), pendingUpload);
    return obj;
}

CloudFileRecord CloudFileRecord::fromJson(const QJsonObject& json)
{
    CloudFileRecord record;
    record.path = json.value(QStringLiteral("path")).toString();
    record.isCloud = json.value(QStringLiteral("isCloud")).toBool(false);
    record.remotePath = json.value(QStringLiteral("remotePath")).toString();
    record.webDavProfileId = json.value(QStringLiteral("webDavProfileId")).toString();
    record.lastSyncedETag = json.value(QStringLiteral("lastSyncedETag")).toString();
    const QString mTimeText = json.value(QStringLiteral("lastSyncedMTime")).toString();
    if (!mTimeText.isEmpty()) {
        QDateTime parsed = QDateTime::fromString(mTimeText, Qt::ISODateWithMs);
        if (!parsed.isValid()) {
            parsed = QDateTime::fromString(mTimeText, Qt::ISODate);
        }
        if (parsed.isValid()) {
            record.lastSyncedMTime = parsed.toUTC();
        }
    }
    record.pendingUpload = json.value(QStringLiteral("pendingUpload")).toBool(false);
    return record;
}

WebDavStateStore::WebDavStateStore(const QString& baseDir)
    : m_baseDir(WebDavPaths::baseDir(baseDir))
    , m_stateFilePath(WebDavPaths::stateFile(m_baseDir))
    , m_backupFilePath(WebDavPaths::backupStateFile(m_baseDir))
{
}

QString WebDavStateStore::normalizedKey(const QString& path)
{
    return WebDavPaths::normalizeLocalPath(path);
}

bool WebDavStateStore::loadFromFile(const QString& path, QList<CloudFileRecord>* records) const
{
    if (!records) {
        return false;
    }
    records->clear();
    bool readOk = false;
    const QByteArray raw = WebDavPaths::readFile(path, &readOk);
    if (!readOk) {
        return false;
    }
    if (raw.trimmed().isEmpty()) {
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isArray()) {
        return false;
    }
    for (const auto& value : doc.array()) {
        if (value.isObject()) {
            records->append(CloudFileRecord::fromJson(value.toObject()));
        }
    }
    return true;
}

bool WebDavStateStore::load(QString* error)
{
    m_records.clear();
    QList<CloudFileRecord> mainRecords;
    if (loadFromFile(m_stateFilePath, &mainRecords)) {
        m_records = mainRecords;
        return true;
    }
    QList<CloudFileRecord> backupRecords;
    if (loadFromFile(m_backupFilePath, &backupRecords)) {
        m_records = backupRecords;
        if (error) {
            *error = QStringLiteral("The WebDAV state file was unreadable; recovered from the backup copy.");
        }
        return true;
    }
    // No state yet is fine; an existing but unparsable file is reported.
    bool readOk = false;
    const QByteArray raw = WebDavPaths::readFile(m_stateFilePath, &readOk);
    if (readOk && !raw.trimmed().isEmpty()) {
        if (error) {
            *error = QStringLiteral("The WebDAV state file is corrupted and no valid backup is available.");
        }
        return false;
    }
    return true;
}

std::optional<CloudFileRecord> WebDavStateStore::recordForPath(const QString& path) const
{
    const QString key = normalizedKey(path);
    if (key.isEmpty()) {
        return std::nullopt;
    }
    for (const auto& record : m_records) {
        if (normalizedKey(record.path) == key) {
            return record;
        }
    }
    return std::nullopt;
}

QList<CloudFileRecord> WebDavStateStore::allRecords() const
{
    return m_records;
}

QList<CloudFileRecord> WebDavStateStore::pendingRecords() const
{
    QList<CloudFileRecord> pending;
    for (const auto& record : m_records) {
        if (record.isCloud && record.pendingUpload) {
            pending.append(record);
        }
    }
    return pending;
}

bool WebDavStateStore::upsert(const CloudFileRecord& record, QString* error)
{
    const QString key = normalizedKey(record.path);
    if (key.isEmpty()) {
        if (error) {
            *error = QStringLiteral("Cannot store a WebDAV state record without a local file path.");
        }
        return false;
    }
    QString loadError;
    if (!load(&loadError)) {
        if (error) {
            *error = loadError;
        }
        return false;
    }

    CloudFileRecord normalized = record;
    normalized.path = key;
    if (normalized.lastSyncedMTime.isValid()) {
        normalized.lastSyncedMTime = normalized.lastSyncedMTime.toUTC();
    }

    bool replaced = false;
    for (auto& existing : m_records) {
        if (normalizedKey(existing.path) == key) {
            existing = normalized;
            replaced = true;
            break;
        }
    }
    if (!replaced) {
        m_records.append(normalized);
    }
    return persist(error);
}

bool WebDavStateStore::remove(const QString& path, QString* error)
{
    const QString key = normalizedKey(path);
    QString loadError;
    if (!load(&loadError)) {
        if (error) {
            *error = loadError;
        }
        return false;
    }
    m_records.erase(std::remove_if(m_records.begin(),
                                   m_records.end(),
                                   [&key](const CloudFileRecord& record) {
                                       return normalizedKey(record.path) == key;
                                   }),
                    m_records.end());
    return persist(error);
}

bool WebDavStateStore::persist(QString* error)
{
    if (!WebDavPaths::ensurePrivateDir(m_baseDir, error)) {
        return false;
    }

    // Preserve the previous generation as a backup before replacing the main file.
    bool mainReadable = false;
    const QByteArray previous = WebDavPaths::readFile(m_stateFilePath, &mainReadable);
    if (mainReadable && !previous.trimmed().isEmpty()) {
        QString backupError;
        WebDavPaths::writePrivateFileAtomically(m_backupFilePath, previous, &backupError);
    }

    QJsonArray array;
    for (const auto& record : m_records) {
        array.append(record.toJson());
    }
    const QByteArray payload = QJsonDocument(array).toJson(QJsonDocument::Compact);
    return WebDavPaths::writePrivateFileAtomically(m_stateFilePath, payload, error);
}
