/*
 *  KeePassXC WebDAV sync support
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "WebDavCrypto.h"

#include "core/webdav/WebDavConfig.h"
#include "crypto/Random.h"
#include "config-keepassx.h"

#include <botan/aead.h>
#include <botan/secmem.h>

#include <QFile>
#include <QFileInfo>

namespace
{
    constexpr int kNonceSize = 12;
    constexpr int kTagSize = 16;
    constexpr int kKeySize = 32;

    QByteArray base64UrlDecodeWithPadding(const QByteArray& input)
    {
        QByteArray padded = input;
        const int remainder = padded.size() % 4;
        if (remainder == 1) {
            return {};
        }
        if (remainder != 0) {
            padded.append(QByteArray(4 - remainder, '='));
        }
        return QByteArray::fromBase64(padded, QByteArray::Base64UrlEncoding);
    }
} // namespace

WebDavCrypto::WebDavCrypto(const QString& keyFilePath)
    : m_keyFilePath(keyFilePath.isEmpty() ? WebDavPaths::deviceKeyFile() : keyFilePath)
{
}

QString WebDavCrypto::keyFilePath() const
{
    return m_keyFilePath;
}

bool WebDavCrypto::isEncrypted(const QString& value)
{
    return value.startsWith(QLatin1String(kEncryptedPrefix));
}

bool WebDavCrypto::ensureKey(QString* error)
{
    if (m_key.size() == kKeySize) {
        return true;
    }

    const QFileInfo info(m_keyFilePath);
    if (info.exists()) {
        bool ok = false;
        const QByteArray existing = WebDavPaths::readFile(m_keyFilePath, &ok);
        if (!ok || existing.size() != kKeySize) {
            if (error) {
                *error = QStringLiteral("The WebDAV device key file is invalid: %1").arg(m_keyFilePath);
            }
            return false;
        }
        m_key = existing;
        return true;
    }

    QByteArray generated = Random::instance()->randomArray(kKeySize);
    if (generated.size() != kKeySize) {
        if (error) {
            *error = QStringLiteral("Unable to generate a WebDAV device key.");
        }
        return false;
    }
    if (!WebDavPaths::writePrivateFileAtomically(m_keyFilePath, generated, error)) {
        return false;
    }
    m_key = generated;
    return true;
}

bool WebDavCrypto::encrypt(const QString& plaintext, QString* ciphertext, QString* error)
{
    if (!ciphertext) {
        return false;
    }
    if (plaintext.isEmpty()) {
        *ciphertext = QString();
        return true;
    }
    if (!ensureKey(error)) {
        return false;
    }

    try {
        auto mode = Botan::AEAD_Mode::create_or_throw(
            "AES-256/GCM",
#ifdef WITH_BOTAN3
            Botan::Cipher_Dir::Encryption
#else
            Botan::Cipher_Dir::ENCRYPTION
#endif
        );
        mode->set_key(reinterpret_cast<const uint8_t*>(m_key.constData()), m_key.size());

        const QByteArray nonce = Random::instance()->randomArray(kNonceSize);
        if (nonce.size() != kNonceSize) {
            if (error) {
                *error = QStringLiteral("Unable to generate a WebDAV encryption nonce.");
            }
            return false;
        }
        mode->start(reinterpret_cast<const uint8_t*>(nonce.constData()), nonce.size());

        const QByteArray plainBytes = plaintext.toUtf8();
        Botan::secure_vector<uint8_t> buffer(plainBytes.begin(), plainBytes.end());
        mode->finish(buffer);

        QByteArray combined;
        combined.reserve(kNonceSize + static_cast<int>(buffer.size()));
        combined.append(nonce);
        combined.append(reinterpret_cast<const char*>(buffer.data()), static_cast<int>(buffer.size()));
        *ciphertext = QLatin1String(kEncryptedPrefix)
                      + QString::fromLatin1(combined.toBase64(QByteArray::Base64UrlEncoding
                                                              | QByteArray::OmitTrailingEquals));
        return true;
    } catch (const std::exception& e) {
        if (error) {
            *error = QStringLiteral("Unable to encrypt WebDAV credentials: %1").arg(QString::fromUtf8(e.what()));
        }
        return false;
    }
}

bool WebDavCrypto::decrypt(const QString& storedValue, QString* plaintext, QString* error)
{
    if (!plaintext) {
        return false;
    }
    if (storedValue.isEmpty()) {
        *plaintext = QString();
        return true;
    }
    if (!isEncrypted(storedValue)) {
        // Legacy plaintext value: return as-is so callers can migrate it.
        *plaintext = storedValue;
        return true;
    }
    if (!ensureKey(error)) {
        return false;
    }

    const QByteArray combined = base64UrlDecodeWithPadding(
        storedValue.mid(static_cast<int>(qstrlen(kEncryptedPrefix))).toLatin1());
    if (combined.size() < kNonceSize + kTagSize) {
        if (error) {
            *error = QStringLiteral("The stored WebDAV password is malformed.");
        }
        return false;
    }

    try {
        const QByteArray nonce = combined.left(kNonceSize);
        const QByteArray cipherAndTag = combined.mid(kNonceSize);

        auto mode = Botan::AEAD_Mode::create_or_throw(
            "AES-256/GCM",
#ifdef WITH_BOTAN3
            Botan::Cipher_Dir::Decryption
#else
            Botan::Cipher_Dir::DECRYPTION
#endif
        );
        mode->set_key(reinterpret_cast<const uint8_t*>(m_key.constData()), m_key.size());
        mode->start(reinterpret_cast<const uint8_t*>(nonce.constData()), nonce.size());

        Botan::secure_vector<uint8_t> buffer(cipherAndTag.begin(), cipherAndTag.end());
        mode->finish(buffer);
        *plaintext = QString::fromUtf8(reinterpret_cast<const char*>(buffer.data()),
                                       static_cast<int>(buffer.size()));
        return true;
    } catch (const std::exception&) {
        // Do not include ciphertext or key material in the error message.
        if (error) {
            *error = QStringLiteral("Unable to decrypt the stored WebDAV password. "
                                    "The credentials may be corrupted or the device key changed.");
        }
        return false;
    }
}
