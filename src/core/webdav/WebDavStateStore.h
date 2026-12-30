/*
 *  KeePassXC WebDAV sync support
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef KEEPASSX_WEBDAVSTATESTORE_H
#define KEEPASSX_WEBDAVSTATESTORE_H

#include "core/webdav/WebDavConfig.h"

#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <optional>

// Per-local-file cloud binding and last synchronized revision.
// Never stored inside the KDBX file (that would mutate the database and its hash).
struct CloudFileRecord
{
    QString path;
    bool isCloud = false;
    QString remotePath;
    QString webDavProfileId;
    QString lastSyncedETag;
    QDateTime lastSyncedMTime;
    bool pendingUpload = false;

    QJsonObject toJson() const;
    static CloudFileRecord fromJson(const QJsonObject& json);
};

class WebDavStateStore
{
public:
    explicit WebDavStateStore(const QString& baseDir = {});

    bool load(QString* error = nullptr);
    std::optional<CloudFileRecord> recordForPath(const QString& path) const;
    QList<CloudFileRecord> allRecords() const;
    QList<CloudFileRecord> pendingRecords() const;

    bool upsert(const CloudFileRecord& record, QString* error = nullptr);
    bool remove(const QString& path, QString* error = nullptr);

private:
    bool loadFromFile(const QString& path, QList<CloudFileRecord>* records) const;
    bool persist(QString* error = nullptr);
    static QString normalizedKey(const QString& path);

    QString m_baseDir;
    QString m_stateFilePath;
    QString m_backupFilePath;
    QList<CloudFileRecord> m_records;
};

#endif // KEEPASSX_WEBDAVSTATESTORE_H
