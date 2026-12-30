/*
 *  KeePassXC WebDAV sync support
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef KEEPASSX_WEBDAVSETTINGSSERVICE_H
#define KEEPASSX_WEBDAVSETTINGSSERVICE_H

#include "core/webdav/WebDavConfig.h"
#include "core/webdav/WebDavCrypto.h"

#include <QList>
#include <QString>
#include <optional>

struct WebDavProfilesState
{
    QList<WebDavConfig> profiles;
    QString activeProfileId;
};

class WebDavSettingsService
{
public:
    explicit WebDavSettingsService(const QString& baseDir = {});

    QString baseDir() const;
    QString profilesFilePath() const;

    // Loads profiles from disk, decrypts passwords and migrates legacy plaintext passwords.
    bool load(QString* error = nullptr);

    const QList<WebDavConfig>& profiles() const;
    QString activeProfileId() const;
    std::optional<WebDavConfig> activeProfile() const;
    std::optional<WebDavConfig> profileById(const QString& id) const;

    // Persists the profile with its password encrypted; makes the profile active.
    bool saveProfile(const WebDavConfig& config, QString* error = nullptr);
    bool deleteProfile(const QString& id, QString* error = nullptr);
    bool setActiveProfile(const QString& id, QString* error = nullptr);

private:
    bool persist(QString* error);
    static QString generateProfileId();

    QString m_baseDir;
    QString m_profilesFilePath;
    WebDavCrypto m_crypto;
    QList<WebDavConfig> m_profiles;
    QString m_activeProfileId;
};

#endif // KEEPASSX_WEBDAVSETTINGSSERVICE_H
