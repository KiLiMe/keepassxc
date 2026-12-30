/*
 *  KeePassXC WebDAV sync support tests
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "TestWebDavSync.h"

#include "core/webdav/WebDavConfig.h"
#include "core/webdav/WebDavProtocol.h"
#include "gui/webdav/WebDavSession.h"
#include "gui/webdav/WebDavSyncService.h"
#include "mock/FakeWebDavServer.h"

#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QHostAddress>
#include <QJsonDocument>
#include <QSet>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>
#include <QTimer>

#include <functional>

using FakeWebDav::FakeWebDavServer;

QTEST_GUILESS_MAIN(TestWebDavSync)

namespace
{

    WebDavConfig testConfig(quint16 port)
    {
        WebDavConfig config;
        config.id = QStringLiteral("webdav_test");
        config.name = QStringLiteral("Test Server");
        config.serverUrl = QStringLiteral("http://127.0.0.1:%1/dav").arg(port);
        config.username = QStringLiteral("alice");
        config.password = QStringLiteral("secret");
        config.remotePath = QStringLiteral("/Vaults");
        config.remoteFilename = QStringLiteral("passwords.kdbx");
        config.enabled = true;
        config.autoUpload = true;
        config.allowInsecureHttp = true;
        return config;
    }

    bool runLoop(const std::function<void(std::function<void()>)>& starter, int timeoutMs = 10000)
    {
        QEventLoop loop;
        QTimer timer;
        timer.setSingleShot(true);
        bool done = false;
        QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
        timer.start(timeoutMs);
        starter([&]() {
            done = true;
            loop.quit();
        });
        if (!done) {
            loop.exec();
        }
        return done;
    }
} // namespace

void TestWebDavSync::testConnection()
{
    FakeWebDavServer server;
    QVERIFY(server.listen());
    server.collections.insert(QStringLiteral("/dav/Vaults"));
    WebDavSyncService sync;

    WebDavConfig config = testConfig(server.port());
    WebDavSyncService::TestConnectionResult result;
    QVERIFY(runLoop([&](auto done) {
        sync.testConnection(config, [&, done](const auto& r) {
            result = r;
            done();
        });
    }));
    QVERIFY(result.status == WebDavSyncService::TestConnectionResult::Status::Success);

    WebDavConfig wrongPassword = config;
    wrongPassword.password = QStringLiteral("wrong");
    QVERIFY(runLoop([&](auto done) {
        sync.testConnection(wrongPassword, [&, done](const auto& r) {
            result = r;
            done();
        });
    }));
    QVERIFY(result.status == WebDavSyncService::TestConnectionResult::Status::AuthFailed);

    WebDavConfig missingFolder = config;
    missingFolder.remotePath = QStringLiteral("/Missing");
    QVERIFY(runLoop([&](auto done) {
        sync.testConnection(missingFolder, [&, done](const auto& r) {
            result = r;
            done();
        });
    }));
    QVERIFY(result.status == WebDavSyncService::TestConnectionResult::Status::PathNotAccessible);
    QCOMPARE(result.detail, QStringLiteral("/Missing"));

    // Plain HTTP must be refused unless the profile explicitly allows it.
    WebDavConfig insecure = config;
    insecure.allowInsecureHttp = false;
    QVERIFY(runLoop([&](auto done) {
        sync.testConnection(insecure, [&, done](const auto& r) {
            result = r;
            done();
        });
    }));
    QVERIFY(result.status == WebDavSyncService::TestConnectionResult::Status::ConnectionFailed);

    // Unreachable server: network error classification (includes retry backoff).
    WebDavConfig unreachable = config;
    unreachable.serverUrl = QStringLiteral("http://127.0.0.1:1/dav");
    QVERIFY(runLoop(
        [&](auto done) {
            sync.testConnection(unreachable, [&, done](const auto& r) {
                result = r;
                done();
            });
        },
        10000));
    QVERIFY(result.status == WebDavSyncService::TestConnectionResult::Status::NetworkFailed);
}

void TestWebDavSync::testEnsureRemoteDirectory()
{
    FakeWebDavServer server;
    QVERIFY(server.listen());
    WebDavSyncService sync;

    WebDavConfig config = testConfig(server.port());
    config.remotePath = QStringLiteral("/Vaults/Sub");
    bool ok = false;
    QString error;
    QVERIFY(runLoop([&](auto done) {
        sync.ensureRemoteDirectory(config, [&, done](bool success, const QString& err, SyncErrorType) {
            ok = success;
            error = err;
            done();
        });
    }));
    QVERIFY2(ok, qPrintable(error));
    QVERIFY(server.collections.contains(QStringLiteral("/dav/Vaults")));
    QVERIFY(server.collections.contains(QStringLiteral("/dav/Vaults/Sub")));

    // Existing collections (MKCOL -> 405) are accepted.
    ok = false;
    QVERIFY(runLoop([&](auto done) {
        sync.ensureRemoteDirectory(config, [&, done](bool success, const QString& err, SyncErrorType) {
            ok = success;
            error = err;
            done();
        });
    }));
    QVERIFY2(ok, qPrintable(error));

    // Empty folder means the server root; nothing to create.
    WebDavConfig root = config;
    root.remotePath.clear();
    int calls = 0;
    QVERIFY(runLoop([&](auto done) {
        sync.ensureRemoteDirectory(root, [&, done](bool success, const QString&, SyncErrorType) {
            ok = success;
            ++calls;
            done();
        });
    }));
    QCOMPARE(calls, 1);
    QVERIFY(ok);

    // Nested folders are created one segment at a time.
    WebDavConfig deep = config;
    deep.remotePath = QStringLiteral("/A/B");
    server.resetState(); // only /dav exists
    ok = true;
    QVERIFY(runLoop([&](auto done) {
        sync.ensureRemoteDirectory(deep, [&, done](bool success, const QString& err, SyncErrorType) {
            ok = success;
            error = err;
            done();
        });
    }));
    // /A is created by the first MKCOL, then /A/B succeeds, so deep creation should work.
    QVERIFY2(ok, qPrintable(error));
}

void TestWebDavSync::testRemoteInfoAndDownload()
{
    FakeWebDavServer server;
    QVERIFY(server.listen());
    const QString filePath = QStringLiteral("/dav/Vaults/passwords.kdbx");
    const QByteArray payload = QByteArrayLiteral("UNIT-TEST-DATABASE-BYTES-v1");
    server.addFile(filePath, payload);

    WebDavSyncService sync;
    const WebDavConfig config = testConfig(server.port());

    bool ok = false;
    bool exists = false;
    RemoteFileInfo info;
    SyncErrorType type = SyncErrorType::Unknown;
    QString error;
    QVERIFY(runLoop([&](auto done) {
        sync.getRemoteFileInfo(config, [&, done](bool success,
                                            bool fileExists,
                                            const RemoteFileInfo& fileInfo,
                                            SyncErrorType errorType,
                                            const QString& err) {
            ok = success;
            exists = fileExists;
            info = fileInfo;
            type = errorType;
            error = err;
            done();
        });
    }));
    QVERIFY2(ok, qPrintable(error));
    QVERIFY(exists);
    QCOMPARE(info.eTag, QStringLiteral("\"v1\""));
    QCOMPARE(info.mTime.toUTC(), server.mtimes.value(filePath).toUTC());

    QVERIFY(runLoop([&](auto done) {
        sync.remoteFileExists(config, [&, done](bool success, bool fileExists, SyncErrorType, const QString& err) {
            ok = success;
            exists = fileExists;
            error = err;
            done();
        });
    }));
    QVERIFY2(ok, qPrintable(error));
    QVERIFY(exists);

    QByteArray payloadCheck;
    QVERIFY(runLoop([&](auto done) {
        sync.downloadWithInfo(config, [&, done](const DownloadResult& result) {
            ok = result.ok;
            exists = result.exists;
            info = result.info;
            type = result.errorType;
            error = result.error;
            payloadCheck = result.bytes;
            done();
        });
    }));
    QVERIFY2(ok, qPrintable(error));
    QVERIFY(exists);
    QCOMPARE(payloadCheck, payload);
    QCOMPARE(info.eTag, QStringLiteral("\"v1\""));
    QCOMPARE(info.mTime.toUTC(), server.mtimes.value(filePath).toUTC());

    // Missing file: 404 is not an error, it means "absent".
    server.files.remove(filePath);
    QVERIFY(runLoop([&](auto done) {
        sync.getRemoteFileInfo(config, [&, done](bool success,
                                            bool fileExists,
                                            const RemoteFileInfo&,
                                            SyncErrorType,
                                            const QString& err) {
            ok = success;
            exists = fileExists;
            error = err;
            done();
        });
    }));
    QVERIFY2(ok, qPrintable(error));
    QVERIFY(!exists);

    QVERIFY(runLoop([&](auto done) {
        sync.downloadWithInfo(config, [&, done](const DownloadResult& result) {
            ok = result.ok;
            exists = result.exists;
            error = result.error;
            done();
        });
    }));
    QVERIFY2(ok, qPrintable(error));
    QVERIFY(!exists);

    QVERIFY(runLoop([&](auto done) {
        sync.remoteFileExists(config, [&, done](bool success, bool fileExists, SyncErrorType, const QString& err) {
            ok = success;
            exists = fileExists;
            error = err;
            done();
        });
    }));
    QVERIFY2(ok, qPrintable(error));
    QVERIFY(!exists);
}

void TestWebDavSync::testUploadConditionsAndConflict()
{
    FakeWebDavServer server;
    QVERIFY(server.listen());
    WebDavSyncService sync;
    WebDavConfig config = testConfig(server.port());
    const QString filePath = QStringLiteral("/dav/Vaults/passwords.kdbx");
    const QByteArray db1 = QByteArrayLiteral("DATABASE-CONTENT-ONE");
    const QByteArray db2 = QByteArrayLiteral("DATABASE-CONTENT-TWO");
    const QByteArray db3 = QByteArrayLiteral("DATABASE-CONTENT-THREE");
    const QByteArray db4 = QByteArrayLiteral("DATABASE-CONTENT-FOUR");

    // First upload: If-None-Match: *.
    UploadResult upload;
    QVERIFY(runLoop([&](auto done) {
        sync.uploadDatabase(config, db1, std::nullopt, false, [&, done](const UploadResult& result) {
            upload = result;
            done();
        });
    }));
    QVERIFY2(upload.ok, qPrintable(upload.error));
    QVERIFY(!upload.info.eTag.isEmpty());
    QCOMPARE(server.files.value(filePath), db1);
    const RemoteFileInfo firstInfo = upload.info;

    // Second upload with matching ETag succeeds.
    QVERIFY(runLoop([&](auto done) {
        sync.uploadDatabase(config, db2, firstInfo, false, [&, done](const UploadResult& result) {
            upload = result;
            done();
        });
    }));
    QVERIFY2(upload.ok, qPrintable(upload.error));
    QVERIFY(upload.info.eTag != firstInfo.eTag);
    QCOMPARE(server.files.value(filePath), db2);
    const RemoteFileInfo secondInfo = upload.info;

    // Stale ETag -> conflict, remote data untouched.
    const int putsBeforeConflict = server.putCount;
    QVERIFY(runLoop([&](auto done) {
        sync.uploadDatabase(config, db3, firstInfo, false, [&, done](const UploadResult& result) {
            upload = result;
            done();
        });
    }));
    QVERIFY(!upload.ok);
    QVERIFY(upload.conflict);
    QCOMPARE(upload.errorType, SyncErrorType::Conflict);
    QCOMPARE(server.files.value(filePath), db2);
    QCOMPARE(server.putCount, putsBeforeConflict + 1);

    // Previously synced remote with no validator refuses upload without contacting the server.
    const int putsBeforeValidator = server.putCount;
    QVERIFY(runLoop([&](auto done) {
        sync.uploadDatabase(config, db3, RemoteFileInfo{}, false, [&, done](const UploadResult& result) {
            upload = result;
            done();
        });
    }));
    QVERIFY(!upload.ok);
    QVERIFY(upload.conflict);
    QCOMPARE(server.putCount, putsBeforeValidator);

    // Empty uploads are refused before touching the network.
    QVERIFY(runLoop([&](auto done) {
        sync.uploadDatabase(config, QByteArray(), std::nullopt, false, [&, done](const UploadResult& result) {
            upload = result;
            done();
        });
    }));
    QVERIFY(!upload.ok);
    QVERIFY(upload.error.contains(QStringLiteral("empty"), Qt::CaseInsensitive));
    QCOMPARE(server.putCount, putsBeforeValidator);

    // Force upload ignores the stale ETag.
    QVERIFY(runLoop([&](auto done) {
        sync.uploadDatabase(config, db4, firstInfo, true, [&, done](const UploadResult& result) {
            upload = result;
            done();
        });
    }));
    QVERIFY2(upload.ok, qPrintable(upload.error));
    QCOMPARE(server.files.value(filePath), db4);

    // Missing ETag/Last-Modified on PUT is backfilled with PROPFIND.
    server.omitPutEtag = true;
    config.remoteFilename = QStringLiteral("noetag.kdbx");
    const QString noEtagPath = QStringLiteral("/dav/Vaults/noetag.kdbx");
    const int propfindsBefore = server.propfindCount;
    QVERIFY(runLoop([&](auto done) {
        sync.uploadDatabase(config, db1, std::nullopt, false, [&, done](const UploadResult& result) {
            upload = result;
            done();
        });
    }));
    QVERIFY2(upload.ok, qPrintable(upload.error));
    QVERIFY(server.propfindCount > propfindsBefore);
    QCOMPARE(upload.info.eTag, server.etags.value(noEtagPath));
    QVERIFY(upload.info.mTime.isValid());
}

void TestWebDavSync::testDownloadToLocal()
{
    FakeWebDavServer server;
    QVERIFY(server.listen());
    const QString filePath = QStringLiteral("/dav/Vaults/passwords.kdbx");
    const QByteArray payload = QByteArrayLiteral("CACHED-DATABASE-CONTENT");
    server.addFile(filePath, payload);

    WebDavSyncService sync;
    const WebDavConfig config = testConfig(server.port());
    QTemporaryDir baseDir;
    QVERIFY(baseDir.isValid());

    CacheDownloadResult download;
    QVERIFY(runLoop([&](auto done) {
        sync.downloadToLocal(config, baseDir.path(), [&, done](const CacheDownloadResult& result) {
            download = result;
            done();
        });
    }));
    QVERIFY2(download.ok, qPrintable(download.error));
    QVERIFY(download.exists);
    QVERIFY(!download.path.isEmpty());
    QCOMPARE(download.path, WebDavSyncService::cachePathFor(config, baseDir.path()));
    QVERIFY(download.path.contains(QStringLiteral("cloud_cache")));
    QCOMPARE(QFileInfo(download.path).size(), payload.size());
    QCOMPARE(WebDavPaths::readFile(download.path), payload);
    QCOMPARE(download.info.eTag, QStringLiteral("\"v1\""));

    const auto perms = QFile::permissions(download.path);
    QVERIFY(perms.testFlag(QFileDevice::ReadOwner));
    QVERIFY(!perms.testFlag(QFileDevice::ReadGroup));
    QVERIFY(!perms.testFlag(QFileDevice::ReadOther));

    // Missing remote file reports exists=false and does not write a cache file.
    server.files.remove(filePath);
    const QString staleCache = download.path;
    QFile::remove(staleCache);
    QVERIFY(runLoop([&](auto done) {
        sync.downloadToLocal(config, baseDir.path(), [&, done](const CacheDownloadResult& result) {
            download = result;
            done();
        });
    }));
    QVERIFY2(download.ok, qPrintable(download.error));
    QVERIFY(!download.exists);
    QVERIFY(!QFile::exists(staleCache));
}

void TestWebDavSync::testRetryTransientGet()
{
    FakeWebDavServer server;
    QVERIFY(server.listen());
    const QString filePath = QStringLiteral("/dav/Vaults/passwords.kdbx");
    server.addFile(filePath, QByteArrayLiteral("RETRY-ME"));
    server.failNextGets = 2;

    WebDavSyncService sync;
    const WebDavConfig config = testConfig(server.port());
    DownloadResult download;
    QVERIFY(runLoop(
        [&](auto done) {
            sync.downloadWithInfo(config, [&, done](const DownloadResult& result) {
                download = result;
                done();
            });
        },
        12000));
    QVERIFY2(download.ok, qPrintable(download.error));
    QCOMPARE(download.bytes, QByteArrayLiteral("RETRY-ME"));
    QCOMPARE(server.getCount, 3);
}

void TestWebDavSync::testAuthFailureOnUpload()
{
    FakeWebDavServer server;
    QVERIFY(server.listen());
    WebDavSyncService sync;
    WebDavConfig config = testConfig(server.port());
    config.password = QStringLiteral("wrong-password");

    UploadResult upload;
    QVERIFY(runLoop([&](auto done) {
        sync.uploadDatabase(config, QByteArrayLiteral("DATA"), std::nullopt, false, [&, done](const UploadResult& result) {
            upload = result;
            done();
        });
    }));
    QVERIFY(!upload.ok);
    QVERIFY(!upload.conflict);
    QCOMPARE(upload.errorType, SyncErrorType::Auth);
    // Rejected by authentication before any database write.
    QCOMPARE(server.putCount, 0);
}

namespace
{
    struct SessionOutcome
    {
        bool completed = false;
        bool success = false;
        bool conflict = false;
        QString error;
    };

    bool triggerAndWait(WebDavSession& session, const std::function<void()>& trigger, SessionOutcome* outcome, int timeoutMs = 6000)
    {
        outcome->completed = false;
        QEventLoop loop;
        QTimer timer;
        timer.setSingleShot(true);
        QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
        auto c1 = QObject::connect(&session, &WebDavSession::syncSucceeded, &loop, [&](const QString&, const RemoteFileInfo&) {
            outcome->completed = true;
            outcome->success = true;
            loop.quit();
        });
        auto c2 = QObject::connect(&session, &WebDavSession::syncFailed, &loop, [&](const QString& message) {
            outcome->completed = true;
            outcome->error = message;
            loop.quit();
        });
        auto c3 = QObject::connect(&session, &WebDavSession::conflictDetected, &loop, [&](const QString& message) {
            outcome->completed = true;
            outcome->conflict = true;
            outcome->error = message;
            loop.quit();
        });
        timer.start(timeoutMs);
        trigger();
        if (!outcome->completed) {
            loop.exec();
        }
        QObject::disconnect(c1);
        QObject::disconnect(c2);
        QObject::disconnect(c3);
        return outcome->completed;
    }

    QByteArray readAllBytes(const QString& path)
    {
        return WebDavPaths::readFile(path);
    }

    bool writeBytes(const QString& path, const QByteArray& bytes)
    {
        return WebDavPaths::writeFilePreservingPermissions(path, bytes);
    }
} // namespace

void TestWebDavSync::testSessionSaveUploadAndConflict()
{
    FakeWebDavServer server;
    QVERIFY(server.listen());
    server.collections.insert(QStringLiteral("/dav/Vaults"));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString webdavDir = dir.filePath(QStringLiteral("webdav"));
    const QString localPath = dir.filePath(QStringLiteral("local.kdbx"));

    WebDavConfig config = testConfig(server.port());
    config.id = QStringLiteral("webdav_session");
    config.serverUrl = server.baseUrl();
    config.remotePath = QStringLiteral("/Vaults");
    config.remoteFilename = QStringLiteral("passwords.kdbx");

    WebDavSettingsService settings(webdavDir);
    QString error;
    QVERIFY2(settings.saveProfile(config, &error), qPrintable(error));

    const QByteArray v1 = QByteArrayLiteral("SESSION-DB-V1");
    const QByteArray v2 = QByteArrayLiteral("SESSION-DB-V2");
    const QByteArray v3 = QByteArrayLiteral("SESSION-DB-V3");
    QVERIFY(writeBytes(localPath, v1));

    // Initial upload and cloud binding record (what the link flow writes).
    WebDavSyncService sync;
    UploadResult initial;
    QVERIFY(runLoop([&](auto done) {
        sync.uploadDatabase(config, v1, std::nullopt, false, [&, done](const UploadResult& result) {
            initial = result;
            done();
        });
    }));
    QVERIFY2(initial.ok, qPrintable(initial.error));

    WebDavStateStore state(webdavDir);
    CloudFileRecord record;
    record.path = localPath;
    record.isCloud = true;
    record.remotePath = config.remoteFilePath();
    record.webDavProfileId = config.id;
    record.lastSyncedETag = initial.info.eTag;
    record.lastSyncedMTime = initial.info.mTime;
    record.pendingUpload = false;
    QVERIFY2(state.upsert(record, &error), qPrintable(error));

    WebDavSession session(nullptr, webdavDir);
    session.setDatabasePath(localPath);
    QVERIFY(session.isBound());
    QVERIFY(!session.hasPendingUpload());

    // Local save -> conditional upload succeeds and updates the recorded revision.
    QVERIFY(writeBytes(localPath, v2));
    SessionOutcome outcome;
    QVERIFY(triggerAndWait(session, [&]() { session.onLocalSaveSucceeded(); }, &outcome));
    QVERIFY2(outcome.success, qPrintable(outcome.error));
    QVERIFY(!session.hasPendingUpload());
    QVERIFY(!session.hasConflict());
    QCOMPARE(server.files.value(QStringLiteral("/dav/Vaults/passwords.kdbx")), v2);

    WebDavStateStore stateAfter(webdavDir);
    QVERIFY(stateAfter.load());
    auto updated = stateAfter.recordForPath(localPath);
    QVERIFY(updated.has_value());
    QVERIFY(!updated->pendingUpload);
    QCOMPARE(updated->lastSyncedETag, session.lastSyncedInfo().eTag);
    QVERIFY(updated->lastSyncedETag != initial.info.eTag);

    // Another device updates the remote database.
    const QByteArray remoteNew = QByteArrayLiteral("OTHER-DEVICE-CONTENT");
    server.addFile(QStringLiteral("/dav/Vaults/passwords.kdbx"), remoteNew);
    QVERIFY(writeBytes(localPath, v3));

    // Local save detects the conflict and must not overwrite the remote file.
    QVERIFY(triggerAndWait(session, [&]() { session.onLocalSaveSucceeded(); }, &outcome));
    QVERIFY(outcome.conflict);
    QVERIFY(session.hasConflict());
    QVERIFY(session.hasPendingUpload());
    QCOMPARE(server.files.value(QStringLiteral("/dav/Vaults/passwords.kdbx")), remoteNew);
    QCOMPARE(readAllBytes(localPath), v3);

    WebDavStateStore stateConflict(webdavDir);
    QVERIFY(stateConflict.load());
    const auto pendingRecord = stateConflict.recordForPath(localPath);
    QVERIFY(pendingRecord.has_value());
    QVERIFY(pendingRecord->pendingUpload);

    // Resolve by overwriting the remote with the local database.
    QVERIFY(triggerAndWait(session, [&]() { session.forceUploadCurrent(); }, &outcome, 8000));
    QVERIFY2(outcome.success, qPrintable(outcome.error));
    QCOMPARE(server.files.value(QStringLiteral("/dav/Vaults/passwords.kdbx")), v3);
    QVERIFY(!session.hasPendingUpload());
    QVERIFY(!session.hasConflict());

    WebDavStateStore stateResolved(webdavDir);
    QVERIFY(stateResolved.load());
    const auto resolved = stateResolved.recordForPath(localPath);
    QVERIFY(resolved.has_value());
    QVERIFY(!resolved->pendingUpload);
}

void TestWebDavSync::testSessionPendingResume()
{
    FakeWebDavServer server;
    QVERIFY(server.listen());
    server.collections.insert(QStringLiteral("/dav/Vaults"));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString webdavDir = dir.filePath(QStringLiteral("webdav"));
    const QString localPath = dir.filePath(QStringLiteral("local.kdbx"));

    WebDavConfig config = testConfig(server.port());
    config.id = QStringLiteral("webdav_pending");
    config.serverUrl = server.baseUrl();
    config.remotePath = QStringLiteral("/Vaults");
    config.remoteFilename = QStringLiteral("passwords.kdbx");

    WebDavSettingsService settings(webdavDir);
    QString error;
    QVERIFY2(settings.saveProfile(config, &error), qPrintable(error));

    const QByteArray v1 = QByteArrayLiteral("PENDING-DB-V1");
    const QByteArray v2 = QByteArrayLiteral("PENDING-DB-V2");
    QVERIFY(writeBytes(localPath, v1));

    WebDavSyncService sync;
    UploadResult initial;
    QVERIFY(runLoop([&](auto done) {
        sync.uploadDatabase(config, v1, std::nullopt, false, [&, done](const UploadResult& result) {
            initial = result;
            done();
        });
    }));
    QVERIFY2(initial.ok, qPrintable(initial.error));

    // Simulate an offline save: local file is newer, state record has pendingUpload=true.
    QVERIFY(writeBytes(localPath, v2));
    WebDavStateStore state(webdavDir);
    CloudFileRecord record;
    record.path = localPath;
    record.isCloud = true;
    record.remotePath = config.remoteFilePath();
    record.webDavProfileId = config.id;
    record.lastSyncedETag = initial.info.eTag;
    record.lastSyncedMTime = initial.info.mTime;
    record.pendingUpload = true;
    QVERIFY2(state.upsert(record, &error), qPrintable(error));

    WebDavSession session(nullptr, webdavDir);
    session.setDatabasePath(localPath);
    QVERIFY(session.isBound());
    QVERIFY(session.hasPendingUpload());

    SessionOutcome outcome;
    QVERIFY(triggerAndWait(session, [&]() { session.resumePendingIfNeeded(); }, &outcome));
    QVERIFY2(outcome.success, qPrintable(outcome.error));
    QCOMPARE(server.files.value(QStringLiteral("/dav/Vaults/passwords.kdbx")), v2);
    QVERIFY(!session.hasPendingUpload());

    WebDavStateStore stateAfter(webdavDir);
    QVERIFY(stateAfter.load());
    const auto afterRecord = stateAfter.recordForPath(localPath);
    QVERIFY(afterRecord.has_value());
    QVERIFY(!afterRecord->pendingUpload);
    QVERIFY(afterRecord->lastSyncedETag != initial.info.eTag);

    // Another device changes the remote; a pending resume must report a conflict.
    server.addFile(QStringLiteral("/dav/Vaults/passwords.kdbx"), QByteArrayLiteral("REMOTE-CHANGED"));
    const QByteArray v3 = QByteArrayLiteral("PENDING-DB-V3");
    QVERIFY(writeBytes(localPath, v3));
    WebDavStateStore staleState(webdavDir);
    QVERIFY(staleState.load());
    auto staleRecord = staleState.recordForPath(localPath);
    QVERIFY(staleRecord.has_value());
    staleRecord->pendingUpload = true;
    // Keep the previous revision ETag so the resume sees a conflict.
    staleRecord->lastSyncedETag = afterRecord->lastSyncedETag;
    QVERIFY(staleState.upsert(*staleRecord, &error));

    WebDavSession session2(nullptr, webdavDir);
    session2.setDatabasePath(localPath);
    QVERIFY(session2.hasPendingUpload());
    QVERIFY(triggerAndWait(session2, [&]() { session2.resumePendingIfNeeded(); }, &outcome));
    QVERIFY(outcome.conflict);
    QCOMPARE(server.files.value(QStringLiteral("/dav/Vaults/passwords.kdbx")), QByteArrayLiteral("REMOTE-CHANGED"));
}

void TestWebDavSync::testResumeAllPending()
{
    FakeWebDavServer server;
    QVERIFY(server.listen());
    server.collections.insert(QStringLiteral("/dav/Vaults"));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString webdavDir = dir.filePath(QStringLiteral("webdav"));
    const QString localPath = dir.filePath(QStringLiteral("local.kdbx"));

    WebDavConfig config = testConfig(server.port());
    config.id = QStringLiteral("webdav_resume_all");
    config.serverUrl = server.baseUrl();
    config.remotePath = QStringLiteral("/Vaults");
    config.remoteFilename = QStringLiteral("passwords.kdbx");

    WebDavSettingsService settings(webdavDir);
    QString error;
    QVERIFY2(settings.saveProfile(config, &error), qPrintable(error));

    // First upload to establish a remote revision, then mark a pending local change.
    const QByteArray v1 = QByteArrayLiteral("RESUME-ALL-V1");
    const QByteArray v2 = QByteArrayLiteral("RESUME-ALL-V2");
    QVERIFY(writeBytes(localPath, v1));
    WebDavSyncService sync;
    UploadResult initial;
    QVERIFY(runLoop([&](auto done) {
        sync.uploadDatabase(config, v1, std::nullopt, false, [&, done](const UploadResult& result) {
            initial = result;
            done();
        });
    }));
    QVERIFY2(initial.ok, qPrintable(initial.error));
    QVERIFY(writeBytes(localPath, v2));

    WebDavStateStore state(webdavDir);
    CloudFileRecord record;
    record.path = localPath;
    record.isCloud = true;
    record.remotePath = config.remoteFilePath();
    record.webDavProfileId = config.id;
    record.lastSyncedETag = initial.info.eTag;
    record.lastSyncedMTime = initial.info.mTime;
    record.pendingUpload = true;
    QVERIFY2(state.upsert(record, &error), qPrintable(error));

    QObject context;
    bool doneCalled = false;
    int synced = 0;
    int conflicts = 0;
    int failed = 0;
    QString lastError;
    QVERIFY(runLoop([&](auto done) {
        WebDavSession::resumeAllPending(&context, webdavDir, [&, done](int s, int c, int f, const QString& e) {
            synced = s;
            conflicts = c;
            failed = f;
            lastError = e;
            doneCalled = true;
            done();
        });
    }));
    QVERIFY(doneCalled);
    QCOMPARE(synced, 1);
    QCOMPARE(conflicts, 0);
    QCOMPARE(failed, 0);
    QVERIFY2(lastError.isEmpty(), qPrintable(lastError));
    QCOMPARE(server.files.value(QStringLiteral("/dav/Vaults/passwords.kdbx")), v2);

    WebDavStateStore afterState(webdavDir);
    QVERIFY(afterState.load());
    const auto afterRecord = afterState.recordForPath(localPath);
    QVERIFY(afterRecord.has_value());
    QVERIFY(!afterRecord->pendingUpload);
    QVERIFY(afterRecord->lastSyncedETag != initial.info.eTag);
}

