/*
 *  KeePassXC WebDAV sync support
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef KEEPASSX_WEBDAVCRYPTO_H
#define KEEPASSX_WEBDAVCRYPTO_H

#include <QByteArray>
#include <QString>

// Encrypts WebDAV credentials with AES-256-GCM using a device-bound 256-bit key.
// Stored format: "ENC2:" + base64url(nonce[12] || ciphertext || tag[16]).
// Legacy plaintext values are accepted by decrypt() so they can be migrated on load;
// decryption failures are reported as errors and never treated as plaintext.
class WebDavCrypto
{
public:
    static constexpr const char* kEncryptedPrefix = "ENC2:";

    explicit WebDavCrypto(const QString& keyFilePath = {});

    QString keyFilePath() const;
    bool ensureKey(QString* error = nullptr);
    bool encrypt(const QString& plaintext, QString* ciphertext, QString* error = nullptr);
    bool decrypt(const QString& storedValue, QString* plaintext, QString* error = nullptr);

    static bool isEncrypted(const QString& value);

private:
    QString m_keyFilePath;
    QByteArray m_key;
};

#endif // KEEPASSX_WEBDAVCRYPTO_H
