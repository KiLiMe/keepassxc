/*
 *  KeePassXC WebDAV sync support
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "WebDavSettingsService.h"

#include <algorithm>

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

WebDavSettingsService::WebDavSettingsService(const QString& baseDir)
    : m_baseDir(WebDavPaths::baseDir(baseDir))
    , m_profilesFilePath(WebDavPaths::profilesFile(m_baseDir))
    , m_crypto(WebDavPaths::deviceKeyFile(m_baseDir))
{
}

QString WebDavSettingsService::baseDir() const
{
    return m_baseDir;
}

QString WebDavSettingsService::profilesFilePath() const
{
    return m_profilesFilePath;
}

QString WebDavSettingsService::generateProfileId()
{
    return QStringLiteral("webdav_%1").arg(QDateTime::currentMSecsSinceEpoch());
}

bool WebDavSettingsService::load(QString* error)
{
    m_profiles.clear();
    m_activeProfileId.clear();

    bool readOk = false;
    const QByteArray raw = WebDavPaths::readFile(m_profilesFilePath, &readOk);
    if (!readOk) {
        return true; // no profile file yet
    }
    if (raw.trimmed().isEmpty()) {
        return true;
    }

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error) {
            *error = QStringLiteral("The WebDAV profiles file is corrupted: %1").arg(parseError.errorString());
        }
        return false;
    }
    const QJsonObject root = doc.object();
    m_activeProfileId = root.value(QStringLiteral("activeProfileId")).toString();

    bool needsUpgrade = false;
    QStringList decryptErrors;
    const QJsonArray profilesArray = root.value(QStringLiteral("profiles")).toArray();
    for (const auto& value : profilesArray) {
        if (!value.isObject()) {
            continue;
        }
        WebDavConfig config = WebDavConfig::fromJson(value.toObject());
        if (config.id.isEmpty()) {
            config.id = generateProfileId();
        }
        if (!config.password.isEmpty()) {
            if (WebDavCrypto::isEncrypted(config.password)) {
                QString decrypted;
                QString decryptError;
                if (m_crypto.decrypt(config.password, &decrypted, &decryptError)) {
                    config.password = decrypted;
                } else {
                    config.password.clear();
                    decryptErrors << QStringLiteral("%1 (%2)").arg(config.displayName(), decryptError);
                }
            } else {
                // Legacy plaintext password: keep in memory and re-save encrypted below.
                needsUpgrade = true;
            }
        }
        m_profiles.append(config);
    }

    if (m_profiles.isEmpty()) {
        m_activeProfileId.clear();
    } else if (m_activeProfileId.isEmpty()
               || !std::any_of(m_profiles.cbegin(), m_profiles.cend(), [this](const WebDavConfig& profile) {
                      return profile.id == m_activeProfileId;
                  })) {
        m_activeProfileId = m_profiles.first().id;
    }

    if (needsUpgrade) {
        QString persistError;
        if (!persist(&persistError)) {
            if (error) {
                *error = persistError;
            }
            return false;
        }
    }

    if (!decryptErrors.isEmpty() && error) {
        *error = QStringLiteral("Some WebDAV passwords could not be decrypted and must be re-entered: %1")
                     .arg(decryptErrors.join(QStringLiteral("; ")));
    }
    return true;
}

const QList<WebDavConfig>& WebDavSettingsService::profiles() const
{
    return m_profiles;
}

QString WebDavSettingsService::activeProfileId() const
{
    return m_activeProfileId;
}

std::optional<WebDavConfig> WebDavSettingsService::activeProfile() const
{
    if (!m_activeProfileId.isEmpty()) {
        for (const auto& profile : m_profiles) {
            if (profile.id == m_activeProfileId) {
                return profile;
            }
        }
    }
    if (!m_profiles.isEmpty()) {
        return m_profiles.first();
    }
    return std::nullopt;
}

std::optional<WebDavConfig> WebDavSettingsService::profileById(const QString& id) const
{
    for (const auto& profile : m_profiles) {
        if (profile.id == id) {
            return profile;
        }
    }
    return std::nullopt;
}

bool WebDavSettingsService::saveProfile(const WebDavConfig& config, QString* error)
{
    WebDavConfig stored = config;
    // Never persist a raw full-file URL: split it so remotePath/remoteFilename stay
    // authoritative and the remote path cannot be appended twice.
    stored.normalizeFullFileUrl();
    if (!stored.isValid(error)) {
        return false;
    }

    QString loadError;
    if (!load(&loadError)) {
        if (error) {
            *error = loadError;
        }
        return false;
    }

    if (stored.id.isEmpty()) {
        stored.id = generateProfileId();
    }
    bool replaced = false;
    for (auto& profile : m_profiles) {
        if (profile.id == stored.id) {
            profile = stored;
            replaced = true;
            break;
        }
    }
    if (!replaced) {
        m_profiles.append(stored);
    }
    m_activeProfileId = stored.id;

    if (!persist(error)) {
        return false;
    }
    load(); // reload decrypted state after persist
    return true;
}

bool WebDavSettingsService::deleteProfile(const QString& id, QString* error)
{
    QString loadError;
    if (!load(&loadError)) {
        if (error) {
            *error = loadError;
        }
        return false;
    }

    const auto before = m_profiles.size();
    m_profiles.erase(std::remove_if(m_profiles.begin(),
                                    m_profiles.end(),
                                    [&id](const WebDavConfig& profile) { return profile.id == id; }),
                     m_profiles.end());
    if (m_profiles.size() == before) {
        if (error) {
            *error = QStringLiteral("The selected WebDAV profile does not exist.");
        }
        return false;
    }
    if (m_activeProfileId == id) {
        m_activeProfileId = m_profiles.isEmpty() ? QString() : m_profiles.first().id;
    }
    if (!persist(error)) {
        return false;
    }
    load();
    return true;
}

bool WebDavSettingsService::setActiveProfile(const QString& id, QString* error)
{
    QString loadError;
    if (!load(&loadError)) {
        if (error) {
            *error = loadError;
        }
        return false;
    }
    const bool exists = std::any_of(m_profiles.cbegin(), m_profiles.cend(), [&id](const WebDavConfig& profile) {
        return profile.id == id;
    });
    if (!exists) {
        if (error) {
            *error = QStringLiteral("The selected WebDAV profile does not exist.");
        }
        return false;
    }
    m_activeProfileId = id;
    if (!persist(error)) {
        return false;
    }
    load();
    return true;
}

bool WebDavSettingsService::persist(QString* error)
{
    QJsonArray profilesArray;
    for (const auto& profile : m_profiles) {
        WebDavConfig stored = profile;
        if (!stored.password.isEmpty()) {
            QString encrypted;
            QString encryptError;
            if (!m_crypto.encrypt(stored.password, &encrypted, &encryptError)) {
                if (error) {
                    *error = encryptError;
                }
                return false;
            }
            stored.password = encrypted;
        }
        profilesArray.append(stored.toJson());
    }

    QJsonObject root;
    root.insert(QStringLiteral("activeProfileId"), m_activeProfileId);
    root.insert(QStringLiteral("profiles"), profilesArray);
    const QByteArray payload = QJsonDocument(root).toJson(QJsonDocument::Compact);
    return WebDavPaths::writePrivateFileAtomically(m_profilesFilePath, payload, error);
}
