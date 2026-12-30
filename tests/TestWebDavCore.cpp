/*
 *  KeePassXC WebDAV sync support tests
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "TestWebDavCore.h"

#include "core/webdav/WebDavConfig.h"
#include "core/webdav/WebDavCrypto.h"
#include "core/webdav/WebDavProtocol.h"
#include "core/webdav/WebDavSettingsService.h"
#include "core/webdav/WebDavStateStore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QTest>

QTEST_GUILESS_MAIN(TestWebDavCore)

namespace
{
    WebDavConfig sampleConfig()
    {
        WebDavConfig config;
        config.id = QStringLiteral("webdav_1760000000000000");
        config.name = QStringLiteral("Test Profile");
        config.serverUrl = QStringLiteral("https://h.invalid/remote.php/dav/files/alice");
        config.username = QStringLiteral("alice");
        config.password = QStringLiteral("S3cret-Pass-密码!");
        config.remotePath = QStringLiteral("/Vaults");
        config.remoteFilename = QStringLiteral("passwords.kdbx");
        config.enabled = true;
        config.autoUpload = true;
        return config;
    }

    QDateTime utcDate(int year, int month, int day, int hour, int minute, int second)
    {
        return QDateTime(QDate(year, month, day), QTime(hour, minute, second), QTimeZone::utc());
    }
} // namespace

void TestWebDavCore::testNormalizeETag()
{
    QCOMPARE(WebDavProtocol::normalizeETag(QStringLiteral("W/\"abc123\"")), QStringLiteral("\"abc123\""));
    QCOMPARE(WebDavProtocol::normalizeETag(QStringLiteral("w/\"abc123\"")), QStringLiteral("\"abc123\""));
    QCOMPARE(WebDavProtocol::normalizeETag(QStringLiteral("  \"abc123\"  ")), QStringLiteral("\"abc123\""));
    QCOMPARE(WebDavProtocol::normalizeETag(QStringLiteral("\"abc123\"")), QStringLiteral("\"abc123\""));
    QCOMPARE(WebDavProtocol::normalizeETag(QStringLiteral("abc123")), QStringLiteral("abc123"));
    QVERIFY(WebDavProtocol::normalizeETag(QString()).isEmpty());
    QVERIFY(WebDavProtocol::normalizeETag(QStringLiteral("   ")).isEmpty());
    QVERIFY(WebDavProtocol::normalizeETag(QStringLiteral("W/")).isEmpty());
}

void TestWebDavCore::testEncodeDavPath()
{
    QCOMPARE(WebDavProtocol::encodeDavPath(QStringLiteral("//a//b//")), QStringLiteral("/a/b"));
    QCOMPARE(WebDavProtocol::encodeDavPath(QStringLiteral("a/b/")), QStringLiteral("a/b"));
    QCOMPARE(WebDavProtocol::encodeDavPath(QStringLiteral("/")), QStringLiteral("/"));
    QVERIFY(WebDavProtocol::encodeDavPath(QStringLiteral("   ")).isEmpty());
    QCOMPARE(WebDavProtocol::encodeDavPath(QStringLiteral("/my docs/db#1.kdbx")),
             QStringLiteral("/my%20docs/db%231.kdbx"));
    QCOMPARE(WebDavProtocol::encodeDavPath(QStringLiteral("/a?b.kdbx")), QStringLiteral("/a%3Fb.kdbx"));
    QCOMPARE(WebDavProtocol::encodeDavPath(QString::fromUtf8("/KeePass/密码库.kdbx")),
             QStringLiteral("/KeePass/%E5%AF%86%E7%A0%81%E5%BA%93.kdbx"));
    QCOMPARE(WebDavProtocol::encodeDavPath(QStringLiteral("/a%20b/c@d,e~f")), QStringLiteral("/a%20b/c@d,e~f"));
}

void TestWebDavCore::testBuildUrl()
{
    const WebDavConfig config = sampleConfig();
    QCOMPARE(WebDavProtocol::buildUrl(config, QStringLiteral("/Vaults/passwords.kdbx")).toEncoded(),
             QByteArray("https://h.invalid/remote.php/dav/files/alice/Vaults/passwords.kdbx"));
    QCOMPARE(WebDavProtocol::buildUrl(config, QStringLiteral("Vaults/passwords.kdbx")).toEncoded(),
             QByteArray("https://h.invalid/remote.php/dav/files/alice/Vaults/passwords.kdbx"));
    QCOMPARE(WebDavProtocol::buildUrl(config, QStringLiteral("/Vaults/my doc #1.kdbx")).toEncoded(),
             QByteArray("https://h.invalid/remote.php/dav/files/alice/Vaults/my%20doc%20%231.kdbx"));

    WebDavConfig trailing = config;
    trailing.serverUrl += QStringLiteral("/");
    QCOMPARE(WebDavProtocol::buildUrl(trailing, QStringLiteral("/Vaults/passwords.kdbx")).toEncoded(),
             QByteArray("https://h.invalid/remote.php/dav/files/alice/Vaults/passwords.kdbx"));

    WebDavConfig bad = config;
    bad.serverUrl = QStringLiteral("ftp://h.invalid");
    QVERIFY(!WebDavProtocol::buildUrl(bad, QStringLiteral("/x")).isValid());
}

void TestWebDavCore::testNormalizeFullFileUrl()
{
    const QByteArray expectedEncoded(
        "https://h.invalid/dav/%E6%B5%8B%E8%AF%95%E7%9B%AE%E5%BD%95/Keepass/Database.kdbx");
    const QString expectedServer = QString::fromUtf8("https://h.invalid/dav/测试目录/Keepass");

    // Plain (non-encoded) Chinese full file URL.
    {
        WebDavConfig config;
        config.serverUrl = QString::fromUtf8(
            "https://h.invalid/dav/测试目录/Keepass/Database.kdbx");
        config.remotePath = QStringLiteral("/StaleFolder");
        config.remoteFilename = QStringLiteral("stale.kdbx");
        QVERIFY(config.normalizeFullFileUrl());
        QCOMPARE(config.serverUrl, expectedServer);
        QVERIFY(config.remotePath.isEmpty());
        QCOMPARE(config.remoteFilename, QStringLiteral("Database.kdbx"));
        QVERIFY(config.isValid());
        QCOMPARE(WebDavProtocol::buildUrl(config, config.remoteFilePath()).toEncoded(), expectedEncoded);
        // Already-normalized config is a no-op (idempotent).
        QVERIFY(!config.normalizeFullFileUrl());
        QCOMPARE(config.serverUrl, expectedServer);
        QVERIFY(config.remotePath.isEmpty());
        QCOMPARE(config.remoteFilename, QStringLiteral("Database.kdbx"));
    }

    // Already percent-encoded full file URL must not be double-encoded.
    {
        WebDavConfig config;
        config.serverUrl = QStringLiteral(
            "https://h.invalid/dav/%E6%B5%8B%E8%AF%95%E7%9B%AE%E5%BD%95/Keepass/Database.kdbx");
        config.remotePath = QStringLiteral("/Vaults");
        config.remoteFilename = QStringLiteral("other.kdbx");
        QVERIFY(config.normalizeFullFileUrl());
        QCOMPARE(config.serverUrl, expectedServer);
        QVERIFY(config.remotePath.isEmpty());
        QCOMPARE(config.remoteFilename, QStringLiteral("Database.kdbx"));
        QCOMPARE(WebDavProtocol::buildUrl(config, config.remoteFilePath()).toEncoded(), expectedEncoded);
        QVERIFY(!config.normalizeFullFileUrl());
    }

    // Spaces, encoded spaces and an uppercase .KDBX extension.
    {
        WebDavConfig config;
        config.serverUrl = QStringLiteral(
            "https://host.example.com/dav/My%20Vault/My%20Database.KDBX");
        QVERIFY(config.normalizeFullFileUrl());
        QCOMPARE(config.serverUrl, QStringLiteral("https://host.example.com/dav/My Vault"));
        QVERIFY(config.remotePath.isEmpty());
        QCOMPARE(config.remoteFilename, QStringLiteral("My Database.KDBX"));
        QCOMPARE(WebDavProtocol::buildUrl(config, config.remoteFilePath()).toEncoded(),
                 QByteArray("https://host.example.com/dav/My%20Vault/My%20Database.KDBX"));
    }

    // File in the server root.
    {
        WebDavConfig config;
        config.serverUrl = QStringLiteral("https://h.invalid/Database.kdbx");
        config.remotePath = QStringLiteral("/Vaults");
        config.remoteFilename = QStringLiteral("old.kdbx");
        QVERIFY(config.normalizeFullFileUrl());
        QCOMPARE(config.serverUrl, QStringLiteral("https://h.invalid/"));
        QVERIFY(config.remotePath.isEmpty());
        QCOMPARE(config.remoteFilename, QStringLiteral("Database.kdbx"));
        QCOMPARE(WebDavProtocol::buildUrl(config, config.remoteFilePath()).toEncoded(),
                 QByteArray("https://h.invalid/Database.kdbx"));
        QVERIFY(!config.normalizeFullFileUrl());
    }

    // Directory URL with remote folder and filename stays untouched.
    {
        WebDavConfig config = sampleConfig();
        const WebDavConfig before = config;
        QVERIFY(!config.normalizeFullFileUrl());
        QCOMPARE(config.serverUrl, before.serverUrl);
        QCOMPARE(config.remotePath, before.remotePath);
        QCOMPARE(config.remoteFilename, before.remoteFilename);

        config.serverUrl += QStringLiteral("/");
        const WebDavConfig trailingBefore = config;
        QVERIFY(!config.normalizeFullFileUrl());
        QCOMPARE(config.serverUrl, trailingBefore.serverUrl);
        QCOMPARE(config.remotePath, trailingBefore.remotePath);
        QCOMPARE(config.remoteFilename, trailingBefore.remoteFilename);
    }

    // Last segment matches the configured remote filename even without a .kdbx extension.
    {
        WebDavConfig config;
        config.serverUrl = QStringLiteral("https://host.example.com/dav/Vaults/CustomVault");
        config.remotePath = QStringLiteral("/Vaults");
        config.remoteFilename = QStringLiteral("CustomVault");
        QVERIFY(config.normalizeFullFileUrl());
        QCOMPARE(config.serverUrl, QStringLiteral("https://host.example.com/dav/Vaults"));
        QVERIFY(config.remotePath.isEmpty());
        QCOMPARE(config.remoteFilename, QStringLiteral("CustomVault"));
    }

    // A full file URL also wins over a stale duplicate remote folder/filename.
    {
        WebDavConfig config;
        config.serverUrl = QStringLiteral("https://host.example.com/dav/Vaults/passwords.kdbx");
        config.remotePath = QStringLiteral("/Vaults");
        config.remoteFilename = QStringLiteral("passwords.kdbx");
        QVERIFY(config.normalizeFullFileUrl());
        QCOMPARE(config.serverUrl, QStringLiteral("https://host.example.com/dav/Vaults"));
        QVERIFY(config.remotePath.isEmpty());
        QCOMPARE(config.remoteFilename, QStringLiteral("passwords.kdbx"));
    }

    // Query/fragment are not stripped and validation still rejects them.
    {
        WebDavConfig config;
        const QString withQuery = QStringLiteral("https://host.example.com/dav/Database.kdbx?download=1");
        config.serverUrl = withQuery;
        QVERIFY(!config.normalizeFullFileUrl());
        QCOMPARE(config.serverUrl, withQuery);
        QString error;
        QVERIFY(!config.isValid(&error));
        QVERIFY(!error.isEmpty());

        const QString withFragment = QStringLiteral("https://host.example.com/dav/Database.kdbx#frag");
        config.serverUrl = withFragment;
        QVERIFY(!config.normalizeFullFileUrl());
        QCOMPARE(config.serverUrl, withFragment);
        QVERIFY(!config.isValid(&error));
    }

    // saveProfile normalizes before validating and persisting.
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        WebDavConfig config;
        config.id = QStringLiteral("webdav_example");
        config.name = QStringLiteral("Example Server");
        config.serverUrl = QString::fromUtf8(
            "https://h.invalid/dav/测试目录/Keepass/Database.kdbx");
        config.username = QStringLiteral("alice");
        config.password = QStringLiteral("secret");
        config.remotePath = QStringLiteral("/StaleFolder");
        config.remoteFilename = QStringLiteral("stale.kdbx");

        WebDavSettingsService service(dir.path());
        QString error;
        QVERIFY2(service.saveProfile(config, &error), qPrintable(error));
        const auto stored = service.profileById(config.id);
        QVERIFY(stored.has_value());
        QCOMPARE(stored->serverUrl, expectedServer);
        QVERIFY(stored->remotePath.isEmpty());
        QCOMPARE(stored->remoteFilename, QStringLiteral("Database.kdbx"));
        QCOMPARE(WebDavProtocol::buildUrl(*stored, stored->remoteFilePath()).toEncoded(), expectedEncoded);

        const QByteArray raw = WebDavPaths::readFile(service.profilesFilePath());
        const auto doc = QJsonDocument::fromJson(raw);
        QVERIFY(doc.isObject());
        const auto saved = doc.object().value(QStringLiteral("profiles")).toArray().at(0).toObject();
        QCOMPARE(saved.value(QStringLiteral("serverUrl")).toString(), expectedServer);
        QVERIFY(saved.value(QStringLiteral("remotePath")).toString().isEmpty());
        QCOMPARE(saved.value(QStringLiteral("remoteFilename")).toString(), QStringLiteral("Database.kdbx"));
    }
}

void TestWebDavCore::testConditionalHeaders()
{
    QString error;
    auto headers = WebDavProtocol::buildConditionalUploadHeaders(std::nullopt, false, &error);
    QVERIFY(headers.has_value());
    QCOMPARE(headers->value(QStringLiteral("If-None-Match")), QStringLiteral("*"));
    QCOMPARE(headers->size(), 1);

    RemoteFileInfo weak;
    weak.eTag = QStringLiteral("W/\"abc\"");
    headers = WebDavProtocol::buildConditionalUploadHeaders(weak, false, &error);
    QVERIFY(headers.has_value());
    QCOMPARE(headers->value(QStringLiteral("If-Match")), QStringLiteral("\"abc\""));

    RemoteFileInfo mtimeOnly;
    mtimeOnly.mTime = utcDate(1994, 11, 6, 8, 49, 37);
    headers = WebDavProtocol::buildConditionalUploadHeaders(mtimeOnly, false, &error);
    QVERIFY(headers.has_value());
    QCOMPARE(headers->value(QStringLiteral("If-Unmodified-Since")),
             QStringLiteral("Sun, 06 Nov 1994 08:49:37 GMT"));

    // Previously synced remote without any validator must refuse an unconditional upload.
    error.clear();
    headers = WebDavProtocol::buildConditionalUploadHeaders(RemoteFileInfo{}, false, &error);
    QVERIFY(!headers.has_value());
    QVERIFY(error.contains(QStringLiteral("validator")));

    // Explicit force bypasses conditional headers.
    headers = WebDavProtocol::buildConditionalUploadHeaders(RemoteFileInfo{}, true, &error);
    QVERIFY(headers.has_value());
    QVERIFY(headers->isEmpty());
}

void TestWebDavCore::testHttpDate()
{
    const QDateTime date = utcDate(1994, 11, 6, 8, 49, 37);
    const QString formatted = WebDavProtocol::formatHttpDate(date);
    QCOMPARE(formatted, QStringLiteral("Sun, 06 Nov 1994 08:49:37 GMT"));
    const QDateTime parsed = WebDavProtocol::parseHttpDate(formatted);
    QVERIFY(parsed.isValid());
    QCOMPARE(parsed.toUTC(), date);
    QVERIFY(!WebDavProtocol::parseHttpDate(QStringLiteral("not a date")).isValid());
    QVERIFY(WebDavProtocol::formatHttpDate(QDateTime()).isEmpty());
}

void TestWebDavCore::testPropfindParser()
{
    const QByteArray xml = QByteArrayLiteral(
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<d:multistatus xmlns:d=\"DAV:\">\n"
        "  <d:response>\n"
        "    <d:href>/remote.php/dav/files/alice/Vaults/passwords.kdbx</d:href>\n"
        "    <d:propstat>\n"
        "      <d:prop>\n"
        "        <d:getetag>W/\"v2\"</d:getetag>\n"
        "        <d:getlastmodified>Wed, 30 Dec 2026 11:00:00 GMT</d:getlastmodified>\n"
        "        <d:resourcetype/>\n"
        "      </d:prop>\n"
        "      <d:status>HTTP/1.1 200 OK</d:status>\n"
        "    </d:propstat>\n"
        "  </d:response>\n"
        "</d:multistatus>");
    RemoteFileInfo info;
    bool isCollection = true;
    QVERIFY(WebDavProtocol::parsePropfindProps(xml, &info, &isCollection));
    QCOMPARE(info.eTag, QStringLiteral("\"v2\""));
    QCOMPARE(info.mTime.toUTC(), utcDate(2026, 12, 30, 11, 0, 0));
    QVERIFY(!isCollection);

    const QByteArray collectionXml = QByteArrayLiteral(
        "<?xml version=\"1.0\"?><d:multistatus xmlns:d=\"DAV:\"><d:response><d:propstat><d:prop>"
        "<d:resourcetype><d:collection/></d:resourcetype></d:prop></d:propstat></d:response></d:multistatus>");
    RemoteFileInfo collectionInfo;
    isCollection = false;
    QVERIFY(WebDavProtocol::parsePropfindProps(collectionXml, &collectionInfo, &isCollection));
    QVERIFY(isCollection);
    QVERIFY(!collectionInfo.hasAny());

    RemoteFileInfo emptyInfo;
    QVERIFY(!WebDavProtocol::parsePropfindProps(QByteArrayLiteral("not xml"), &emptyInfo, nullptr));
}

void TestWebDavCore::testRemoteCurrentAndChanged()
{
    RemoteFileInfo remote;
    remote.eTag = QStringLiteral("\"v2\"");
    remote.mTime = utcDate(2026, 12, 30, 11, 0, 0);

    QVERIFY(WebDavProtocol::isRemoteCurrent(false, QStringLiteral("\"v2\""), QDateTime(), remote));
    QVERIFY(WebDavProtocol::isRemoteCurrent(false, QStringLiteral("W/\"v2\""), QDateTime(), remote));
    QVERIFY(!WebDavProtocol::isRemoteCurrent(true, QStringLiteral("\"v2\""), QDateTime(), remote));
    QVERIFY(!WebDavProtocol::isRemoteCurrent(false, QStringLiteral("\"v1\""), QDateTime(), remote));
    QVERIFY(WebDavProtocol::isRemoteCurrent(false, QString(), utcDate(2026, 12, 30, 11, 0, 0), remote));
    QVERIFY(!WebDavProtocol::isRemoteCurrent(false, QString(), QDateTime(), remote));

    RemoteFileInfo last;
    last.eTag = QStringLiteral("\"v1\"");
    QVERIFY(WebDavProtocol::hasRemoteChanged(last, remote));
    last = remote;
    QVERIFY(!WebDavProtocol::hasRemoteChanged(last, remote));
    RemoteFileInfo lastTime;
    lastTime.mTime = utcDate(2026, 12, 30, 10, 0, 0);
    QVERIFY(WebDavProtocol::hasRemoteChanged(lastTime, remote));
    QVERIFY(!WebDavProtocol::hasRemoteChanged(RemoteFileInfo{}, remote));
}

void TestWebDavCore::testCacheFileName()
{
    const WebDavConfig config = sampleConfig();
    const QString identity = config.serverUrl.trimmed() + QStringLiteral("|") + config.remoteFilePath().trimmed();
    QCOMPARE(WebDavProtocol::fnv1a64Hex(identity), QStringLiteral("641370515e631e1d"));
    QCOMPARE(WebDavProtocol::cacheFileNameFor(config), QStringLiteral("passwords_641370515e631e1d.kdbx"));

    WebDavConfig odd = config;
    odd.remoteFilename = QStringLiteral("My Vault (work).KDBX");
    QCOMPARE(WebDavProtocol::sanitizeFileStem(odd.remoteFilename), QStringLiteral("My_Vault__work_"));
    QCOMPARE(WebDavProtocol::normalizedExtension(odd.remoteFilename), QStringLiteral(".KDBX"));
    QVERIFY(WebDavProtocol::cacheFileNameFor(odd).startsWith(QStringLiteral("My_Vault__work__")));
    QVERIFY(WebDavProtocol::cacheFileNameFor(odd).endsWith(QStringLiteral(".KDBX")));

    WebDavConfig noExt = config;
    noExt.remoteFilename = QStringLiteral("vault");
    QCOMPARE(WebDavProtocol::normalizedExtension(noExt.remoteFilename), QStringLiteral(".kdbx"));
    QCOMPARE(WebDavProtocol::sanitizeFileStem(QStringLiteral("   ")), QStringLiteral("keepassxc_sync"));
}

void TestWebDavCore::testCrypto()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString keyPath = dir.filePath(QStringLiteral("device.key"));
    WebDavCrypto crypto(keyPath);

    QString error;
    QVERIFY2(crypto.ensureKey(&error), qPrintable(error));
    QVERIFY(QFile::exists(keyPath));
    QCOMPARE(QFileInfo(keyPath).size(), 32);
    const auto keyPerms = QFile::permissions(keyPath);
    QVERIFY(keyPerms.testFlag(QFileDevice::ReadOwner));
    QVERIFY(keyPerms.testFlag(QFileDevice::WriteOwner));
    QVERIFY(!keyPerms.testFlag(QFileDevice::ReadGroup));
    QVERIFY(!keyPerms.testFlag(QFileDevice::ReadOther));

    const QString plain = QString::fromUtf8("S3cret-Pass-密码!");
    QString encrypted;
    QVERIFY2(crypto.encrypt(plain, &encrypted, &error), qPrintable(error));
    QVERIFY(encrypted.startsWith(QStringLiteral("ENC2:")));
    QVERIFY(!encrypted.contains(plain));

    QString decrypted;
    QVERIFY2(crypto.decrypt(encrypted, &decrypted, &error), qPrintable(error));
    QCOMPARE(decrypted, plain);

    // Random nonces mean encryptions differ.
    QString encryptedAgain;
    QVERIFY(crypto.encrypt(plain, &encryptedAgain, &error));
    QVERIFY(encryptedAgain != encrypted);

    // Another instance with the same key file can decrypt.
    WebDavCrypto crypto2(keyPath);
    decrypted.clear();
    QVERIFY(crypto2.decrypt(encrypted, &decrypted, &error));
    QCOMPARE(decrypted, plain);

    // Tampering is detected.
    QByteArray raw = QByteArray::fromBase64(
        encrypted.mid(5).toLatin1(),
        QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
    QVERIFY(raw.size() > 16);
    raw[raw.size() - 1] = static_cast<char>(raw.at(raw.size() - 1) ^ 0x01);
    const QString tampered =
        QStringLiteral("ENC2:")
        + QString::fromLatin1(raw.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
    decrypted.clear();
    error.clear();
    QVERIFY(!crypto.decrypt(tampered, &decrypted, &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(decrypted.isEmpty());

    // A different device key cannot decrypt.
    QTemporaryDir otherDir;
    WebDavCrypto otherCrypto(otherDir.filePath(QStringLiteral("device.key")));
    decrypted.clear();
    QVERIFY(!otherCrypto.decrypt(encrypted, &decrypted, &error));

    // Legacy plaintext values are returned unchanged for migration.
    decrypted.clear();
    QVERIFY(crypto.decrypt(QStringLiteral("legacy-plain"), &decrypted, &error));
    QCOMPARE(decrypted, QStringLiteral("legacy-plain"));

    // Malformed ciphertext fails closed.
    decrypted.clear();
    QVERIFY(!crypto.decrypt(QStringLiteral("ENC2:not-base64!"), &decrypted, &error));
}

void TestWebDavCore::testSettingsService()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    WebDavConfig config = sampleConfig();
    {
        WebDavSettingsService service(dir.path());
        QString error;
        QVERIFY2(service.saveProfile(config, &error), qPrintable(error));
        QCOMPARE(service.activeProfileId(), config.id);
        QCOMPARE(service.profiles().size(), 1);

        const QByteArray raw = WebDavPaths::readFile(service.profilesFilePath());
        QVERIFY(!raw.isEmpty());
        QVERIFY(!raw.contains(config.password.toUtf8()));
        QVERIFY(raw.contains("ENC2:"));
        const auto doc = QJsonDocument::fromJson(raw);
        QVERIFY(doc.isObject());
        const auto stored = doc.object().value(QStringLiteral("profiles")).toArray().at(0).toObject();
        QVERIFY(stored.value(QStringLiteral("password")).toString().startsWith(QStringLiteral("ENC2:")));
        QCOMPARE(stored.value(QStringLiteral("serverUrl")).toString(), config.serverUrl);
        QCOMPARE(QFile::permissions(service.profilesFilePath()).testFlag(QFileDevice::ReadOther), false);
    }

    {
        WebDavSettingsService service(dir.path());
        QString error;
        QVERIFY2(service.load(&error), qPrintable(error));
        const auto loaded = service.profileById(config.id);
        QVERIFY(loaded.has_value());
        QCOMPARE(loaded->password, config.password);
        QCOMPARE(loaded->remoteFilePath(), QStringLiteral("/Vaults/passwords.kdbx"));
        QCOMPARE(loaded->autoUpload, true);
        QCOMPARE(service.activeProfile()->id, config.id);

        WebDavConfig second = config;
        second.id = QStringLiteral("webdav_2");
        second.name = QStringLiteral("Work");
        second.serverUrl = QStringLiteral("https://work.example.com/dav");
        second.password = QStringLiteral("other-password");
        QVERIFY(service.saveProfile(second, &error));
        QCOMPARE(service.profiles().size(), 2);
        QCOMPARE(service.activeProfileId(), second.id);

        QVERIFY(service.setActiveProfile(config.id, &error));
        QCOMPARE(service.activeProfileId(), config.id);

        WebDavConfig invalid = config;
        invalid.id = QStringLiteral("bad");
        invalid.remoteFilename = QStringLiteral("../evil.kdbx");
        QVERIFY(!service.saveProfile(invalid, &error));
        invalid = config;
        invalid.id = QStringLiteral("bad2");
        invalid.serverUrl = QStringLiteral("ftp://example.com");
        QVERIFY(!service.saveProfile(invalid, &error));

        QVERIFY(service.deleteProfile(second.id, &error));
        QCOMPARE(service.profiles().size(), 1);
        QVERIFY(!service.deleteProfile(QStringLiteral("missing"), &error));
    }

    // Plaintext migration: a legacy profiles file must be re-written with ENC2.
    QTemporaryDir migrationDir;
    QVERIFY(migrationDir.isValid());
    const QString migrationPath = WebDavPaths::profilesFile(migrationDir.path());
    QJsonObject legacyProfile = config.toJson();
    legacyProfile.insert(QStringLiteral("password"), QStringLiteral("plaintext-secret"));
    QJsonObject root;
    root.insert(QStringLiteral("activeProfileId"), config.id);
    root.insert(QStringLiteral("profiles"), QJsonArray{legacyProfile});
    QString writeError;
    QVERIFY(WebDavPaths::writePrivateFileAtomically(
        migrationPath, QJsonDocument(root).toJson(QJsonDocument::Compact), &writeError));

    WebDavSettingsService migrationService(migrationDir.path());
    QString migrationError;
    QVERIFY2(migrationService.load(&migrationError), qPrintable(migrationError));
    const auto migrated = migrationService.profileById(config.id);
    QVERIFY(migrated.has_value());
    QCOMPARE(migrated->password, QStringLiteral("plaintext-secret"));
    const QByteArray upgraded = WebDavPaths::readFile(migrationPath);
    QVERIFY(!upgraded.contains("plaintext-secret"));
    QVERIFY(upgraded.contains("ENC2:"));
}

void TestWebDavCore::testStateStore()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString stateDir = dir.filePath(QStringLiteral("webdav"));
    const QString localPath = dir.filePath(QStringLiteral("cache.kdbx"));
    {
        QFile f(localPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("not-a-real-kdbx");
    }

    WebDavStateStore store(stateDir);
    QVERIFY(store.load());
    QVERIFY(store.allRecords().isEmpty());

    CloudFileRecord record;
    record.path = localPath;
    record.isCloud = true;
    record.remotePath = QStringLiteral("/Vaults/passwords.kdbx");
    record.webDavProfileId = QStringLiteral("webdav_1");
    record.lastSyncedETag = QStringLiteral("\"v1\"");
    record.lastSyncedMTime = utcDate(2026, 12, 30, 10, 0, 0);
    record.pendingUpload = true;
    QString error;
    QVERIFY2(store.upsert(record, &error), qPrintable(error));

    WebDavStateStore reloaded(stateDir);
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    const auto found = reloaded.recordForPath(localPath);
    QVERIFY(found.has_value());
    QCOMPARE(found->webDavProfileId, QStringLiteral("webdav_1"));
    QCOMPARE(found->lastSyncedETag, QStringLiteral("\"v1\""));
    QCOMPARE(found->lastSyncedMTime.toUTC(), utcDate(2026, 12, 30, 10, 0, 0));
    QVERIFY(found->pendingUpload);
    QCOMPARE(reloaded.pendingRecords().size(), 1);

    // Second write creates a backup of the first state.
    record.pendingUpload = false;
    record.lastSyncedETag = QStringLiteral("\"v2\"");
    record.remotePath = QStringLiteral("/Vaults/renamed.kdbx");
    QVERIFY(reloaded.upsert(record, &error));

    // Corrupt the main state file; loading must recover from the backup generation.
    QFile stateFile(WebDavPaths::stateFile(stateDir));
    QVERIFY(stateFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
    stateFile.write("{ broken json");
    stateFile.close();

    WebDavStateStore recovered(stateDir);
    QString recoveryMessage;
    QVERIFY(recovered.load(&recoveryMessage));
    QVERIFY(!recoveryMessage.isEmpty());
    const auto recoveredRecord = recovered.recordForPath(localPath);
    QVERIFY(recoveredRecord.has_value());
    QCOMPARE(recoveredRecord->lastSyncedETag, QStringLiteral("\"v1\""));
    QVERIFY(recoveredRecord->pendingUpload);

    // Removing a record works and persists.
    QVERIFY(recovered.remove(localPath, &error));
    WebDavStateStore afterRemove(stateDir);
    QVERIFY(afterRemove.load());
    QVERIFY(!afterRemove.recordForPath(localPath).has_value());
}
