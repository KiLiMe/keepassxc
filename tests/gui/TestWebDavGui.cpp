/*
 *  KeePassXC WebDAV sync support tests
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "TestWebDavGui.h"

#include "config-keepassx.h"
#include "config-keepassx-tests.h"
#include "core/Config.h"
#include "core/Database.h"
#include "core/Entry.h"
#include "core/Group.h"
#include "core/Metadata.h"
#include "core/webdav/WebDavConfig.h"
#include "core/webdav/WebDavProtocol.h"
#include "core/webdav/WebDavSettingsService.h"
#include "core/webdav/WebDavStateStore.h"
#include "crypto/Crypto.h"
#include "gui/Application.h"
#include "gui/DatabaseWidget.h"
#include "gui/webdav/WebDavSession.h"
#include "gui/webdav/WebDavSettingsDialog.h"
#include "gui/webdav/WebDavSyncService.h"
#include "gui/webdav/WebDavUi.h"
#include "keeshare/KeeShare.h"
#include "keys/CompositeKey.h"
#include "keys/PasswordKey.h"
#include "mock/FakeWebDavServer.h"
#include "util/TemporaryFile.h"

#include <QAbstractButton>
#include <QApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QWidget>

using FakeWebDav::FakeWebDavServer;

int main(int argc, char* argv[])
{
    QTemporaryDir homeDir;
    if (!homeDir.isValid()) {
        return 1;
    }
    QDir().mkpath(homeDir.filePath(QStringLiteral("data")));
    QDir().mkpath(homeDir.filePath(QStringLiteral("config")));
    QDir().mkpath(homeDir.filePath(QStringLiteral("cache")));
    qputenv("XDG_DATA_HOME", homeDir.filePath(QStringLiteral("data")).toUtf8());
    qputenv("XDG_CONFIG_HOME", homeDir.filePath(QStringLiteral("config")).toUtf8());
    qputenv("XDG_CACHE_HOME", homeDir.filePath(QStringLiteral("cache")).toUtf8());

    Application app(argc, argv);
    app.setApplicationName("KeePassXC");
    app.setApplicationVersion(KEEPASSXC_VERSION);
    app.setQuitOnLastWindowClosed(false);
    TestWebDavGui tc;
    QTEST_SET_MAIN_SOURCE_PATH
    return QTest::qExec(&tc, argc, argv);
}

namespace
{
    template<typename T, typename Starter>
    T waitForResult(Starter starter, int timeoutMs = 10000)
    {
        QEventLoop loop;
        QTimer timer;
        timer.setSingleShot(true);
        QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
        T result{};
        bool done = false;
        starter([&](const T& value) {
            result = value;
            done = true;
            loop.quit();
        });
        if (!done) {
            timer.start(timeoutMs);
            loop.exec();
        }
        return result;
    }

    QByteArray savedFileBytes(const QString& path)
    {
        return WebDavPaths::readFile(path);
    }

    // Clicks a button with the given text as soon as the conflict dialog becomes active.
    void installConflictClicker(QTimer* clicker, const QString& buttonText)
    {
        clicker->setInterval(50);
        QObject::connect(clicker, &QTimer::timeout, clicker, [clicker, buttonText]() {
            auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if (!box) {
                return;
            }
            for (auto* button : box->buttons()) {
                if (button->text().remove('&') == buttonText) {
                    clicker->stop();
                    button->click();
                    return;
                }
            }
        });
        clicker->start();
    }
} // namespace

void TestWebDavGui::initTestCase()
{
    QVERIFY(Crypto::init());
    const auto configFile = TemporaryFile::createTempConfigFile();
    Config::createConfigFromFile(configFile, configFile);
    QLocale::setDefault(QLocale::c());
    Application::bootstrap();
    KeeShare::init(qApp);
    config()->set(Config::Security_QuickUnlock, false);
    config()->set(Config::UseAtomicSaves, false);
    config()->set(Config::AutoSaveAfterEveryChange, false);
}

void TestWebDavGui::testDatabaseWidgetWebDavFlows()
{
    FakeWebDavServer server;
    QVERIFY(server.listen());
    server.collections.insert(QStringLiteral("/dav/Vaults"));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    WebDavConfig profile;
    profile.id = QStringLiteral("webdav_gui");
    profile.name = QStringLiteral("WebDAV GUI Test");
    profile.serverUrl = server.baseUrl();
    profile.username = QStringLiteral("alice");
    profile.password = QStringLiteral("secret");
    profile.remotePath = QStringLiteral("/Vaults");
    profile.remoteFilename = QStringLiteral("passwords.kdbx");
    profile.enabled = true;
    profile.autoUpload = true;
    profile.allowInsecureHttp = true;

    WebDavSettingsService settings;
    QString error;
    QVERIFY2(settings.saveProfile(profile, &error), qPrintable(error));

    const QString serverPath = QStringLiteral("/dav/Vaults/passwords.kdbx");
    const QString localPath = dir.filePath(QStringLiteral("local.kdbx"));
    QVERIFY(QFile::copy(QStringLiteral(KEEPASSX_TEST_DATA_DIR "/NewDatabase.kdbx"), localPath));

    auto key = QSharedPointer<CompositeKey>::create();
    key->addKey(QSharedPointer<PasswordKey>::create(QStringLiteral("a")));
    auto db = QSharedPointer<Database>::create(localPath);
    QString openError;
    QVERIFY2(db->open(key, &openError), qPrintable(openError));

    WebDavSyncService sync;
    const QByteArray initialBytes = savedFileBytes(localPath);
    const auto initialUpload = waitForResult<UploadResult>([&](auto done) {
        sync.uploadDatabase(profile, initialBytes, std::nullopt, false, [&, done](const UploadResult& result) {
            done(result);
        });
    });
    QVERIFY2(initialUpload.ok, qPrintable(initialUpload.error));
    QCOMPARE(server.files.value(serverPath), initialBytes);

    WebDavStateStore state;
    CloudFileRecord record;
    record.path = localPath;
    record.isCloud = true;
    record.remotePath = profile.remoteFilePath();
    record.webDavProfileId = profile.id;
    record.lastSyncedETag = initialUpload.info.eTag;
    record.lastSyncedMTime = initialUpload.info.mTime;
    record.pendingUpload = false;
    QVERIFY2(state.upsert(record, &error), qPrintable(error));

    DatabaseWidget widget(db);
    widget.refreshWebDavBinding();
    QVERIFY(widget.isWebDavBound());

    // 1. A normal save triggers a conditional upload of the saved bytes.
    widget.database()->metadata()->setName(QStringLiteral("WebDAV Sync Test 1"));
    QVERIFY(widget.save());

    QTRY_VERIFY_WITH_TIMEOUT(server.files.value(serverPath) == savedFileBytes(localPath), 8000);
    QTRY_VERIFY_WITH_TIMEOUT(
        ([&]() {
            WebDavStateStore store;
            store.load();
            const auto rec = store.recordForPath(localPath);
            return rec.has_value() && !rec->pendingUpload && rec->lastSyncedETag != initialUpload.info.eTag;
        })(),
        8000);
    QCOMPARE(widget.database()->metadata()->name(), QStringLiteral("WebDAV Sync Test 1"));

    // 2. Concurrent remote change -> 412 -> conflict dialog -> Overwrite Cloud.
    const QByteArray otherDeviceBytes = QByteArrayLiteral("OTHER-DEVICE-CONTENT");
    server.addFile(serverPath, otherDeviceBytes);
    widget.database()->metadata()->setName(QStringLiteral("WebDAV Sync Test 2"));
    QTimer overwriteClicker;
    installConflictClicker(&overwriteClicker, QStringLiteral("Overwrite Cloud"));
    QVERIFY(widget.save());
    QTRY_VERIFY_WITH_TIMEOUT(server.files.value(serverPath) == savedFileBytes(localPath), 10000);
    overwriteClicker.stop();
    QVERIFY(!server.files.value(serverPath).isEmpty());
    QVERIFY(server.files.value(serverPath) != otherDeviceBytes);
    QTRY_VERIFY_WITH_TIMEOUT(
        ([&]() {
            WebDavStateStore store;
            store.load();
            const auto rec = store.recordForPath(localPath);
            return rec.has_value() && !rec->pendingUpload;
        })(),
        8000);
    QCOMPARE(widget.database()->metadata()->name(), QStringLiteral("WebDAV Sync Test 2"));

    // 3. Conflict -> Download Cloud Version replaces the local database with a valid remote KDBX.
    const QString remoteSource = dir.filePath(QStringLiteral("remote-source.kdbx"));
    QVERIFY(QFile::copy(QStringLiteral(KEEPASSX_TEST_DATA_DIR "/NewDatabase.kdbx"), remoteSource));
    auto remoteDb = QSharedPointer<Database>::create(remoteSource);
    QVERIFY2(remoteDb->open(key, &openError), qPrintable(openError));
    remoteDb->metadata()->setName(QStringLiteral("Remote Database Name"));
    QString saveError;
    QVERIFY2(remoteDb->save(Database::Atomic, {}, &saveError), qPrintable(saveError));
    const QByteArray remoteBytes = savedFileBytes(remoteSource);
    remoteDb.clear();
    server.addFile(serverPath, remoteBytes);

    const auto oldDbPtr = widget.database();
    widget.database()->metadata()->setName(QStringLiteral("Local Before Download"));
    QTimer downloadClicker;
    installConflictClicker(&downloadClicker, QStringLiteral("Download Cloud Version"));
    QVERIFY(widget.save());
    QTRY_VERIFY_WITH_TIMEOUT(widget.database() != oldDbPtr, 10000);
    downloadClicker.stop();
    QCOMPARE(widget.database()->metadata()->name(), QStringLiteral("Remote Database Name"));
    QCOMPARE(savedFileBytes(localPath), remoteBytes);
    QTRY_VERIFY_WITH_TIMEOUT(
        ([&]() {
            WebDavStateStore store;
            store.load();
            const auto rec = store.recordForPath(localPath);
            return rec.has_value() && !rec->pendingUpload
                   && rec->lastSyncedETag == server.etags.value(serverPath);
        })(),
        8000);
    QVERIFY(widget.isWebDavBound());
    QVERIFY(!widget.hasWebDavConflict());

    // 4. Conflict -> Merge applies remote changes to the local database and uploads the result.
    const QString remoteMergeSource = dir.filePath(QStringLiteral("remote-merge-source.kdbx"));
    QVERIFY(QFile::copy(localPath, remoteMergeSource));
    auto mergeRemoteDb = QSharedPointer<Database>::create(remoteMergeSource);
    QVERIFY2(mergeRemoteDb->open(key, &openError), qPrintable(openError));
    auto* remoteEntry = new Entry();
    remoteEntry->setUuid(QUuid::createUuid());
    remoteEntry->setGroup(mergeRemoteDb->rootGroup());
    remoteEntry->setTitle(QStringLiteral("Remote Merge Entry"));
    remoteEntry->setUsername(QStringLiteral("remote-user"));
    QVERIFY2(mergeRemoteDb->save(Database::Atomic, {}, &saveError), qPrintable(saveError));
    const QByteArray remoteMergeBytes = savedFileBytes(remoteMergeSource);
    mergeRemoteDb.clear();
    server.addFile(serverPath, remoteMergeBytes);

    widget.database()->metadata()->setName(QStringLiteral("Local Before Merge"));
    QTimer mergeClicker;
    installConflictClicker(&mergeClicker, QStringLiteral("Merge"));
    QVERIFY(widget.save());
    auto hasMergedRemoteEntry = [&]() {
        const auto entries = widget.database()->rootGroup()->entriesRecursive();
        return std::any_of(entries.cbegin(), entries.cend(), [](const Entry* entry) {
            return entry->title() == QStringLiteral("Remote Merge Entry");
        });
    };
    QTRY_VERIFY_WITH_TIMEOUT(hasMergedRemoteEntry(), 10000);
    mergeClicker.stop();
    QTRY_VERIFY_WITH_TIMEOUT(server.files.value(serverPath) == savedFileBytes(localPath), 10000);
    QTRY_VERIFY_WITH_TIMEOUT(
        ([&]() {
            WebDavStateStore store;
            store.load();
            const auto rec = store.recordForPath(localPath);
            return rec.has_value() && !rec->pendingUpload
                   && rec->lastSyncedETag == server.etags.value(serverPath);
        })(),
        8000);
    QVERIFY(widget.isWebDavBound());
    QVERIFY(!widget.hasWebDavConflict());
}

void TestWebDavGui::testWebDavUiOpenAndLinkFlows()
{
    QWidget parentWidget;
    FakeWebDavServer server;
    QVERIFY(server.listen());
    server.collections.insert(QStringLiteral("/dav/Vaults"));

    QTemporaryDir baseDir;
    QVERIFY(baseDir.isValid());
    QTemporaryDir filesDir;
    QVERIFY(filesDir.isValid());

    WebDavConfig profile;
    profile.id = QStringLiteral("webdav_ui");
    profile.name = QStringLiteral("WebDAV UI Test");
    profile.serverUrl = server.baseUrl();
    profile.username = QStringLiteral("alice");
    profile.password = QStringLiteral("secret");
    profile.remotePath = QStringLiteral("/Vaults");
    profile.remoteFilename = QStringLiteral("ui.kdbx");
    profile.enabled = true;
    profile.autoUpload = true;
    profile.allowInsecureHttp = true;

    WebDavSettingsService settings(baseDir.path());
    QString error;
    QVERIFY2(settings.saveProfile(profile, &error), qPrintable(error));

    const QString serverPath = QStringLiteral("/dav/Vaults/ui.kdbx");
    const QString fixtureCopy = filesDir.filePath(QStringLiteral("fixture.kdbx"));
    QVERIFY(QFile::copy(QStringLiteral(KEEPASSX_TEST_DATA_DIR "/NewDatabase.kdbx"), fixtureCopy));
    const QByteArray remote1 = WebDavPaths::readFile(fixtureCopy);
    server.addFile(serverPath, remote1);

    // 1. No local cache yet -> downloads the remote database and reports the cache path.
    QString openedPath;
    WebDavUi::openFromWebDav(&parentWidget, baseDir.path(), [&](const QString& path) { openedPath = path; });
    QTRY_VERIFY_WITH_TIMEOUT(!openedPath.isEmpty(), 8000);
    QCOMPARE(WebDavPaths::readFile(openedPath), remote1);
    QVERIFY(openedPath.contains(QStringLiteral("cloud_cache")));
    {
        WebDavStateStore store(baseDir.path());
        QVERIFY(store.load());
        const auto rec = store.recordForPath(openedPath);
        QVERIFY(rec.has_value());
        QVERIFY(rec->isCloud);
        QVERIFY(!rec->pendingUpload);
        QCOMPARE(rec->webDavProfileId, profile.id);
        QCOMPARE(rec->lastSyncedETag, server.etags.value(serverPath));
    }

    // 2. Remote changed and a cache exists -> prompt "Download Latest" and refresh the cache.
    const QByteArray remote2 = remote1 + QByteArrayLiteral("-REMOTE-UPDATE");
    server.addFile(serverPath, remote2);
    openedPath.clear();
    QTimer downloadClicker;
    installConflictClicker(&downloadClicker, QStringLiteral("Download Latest"));
    WebDavUi::openFromWebDav(&parentWidget, baseDir.path(), [&](const QString& path) { openedPath = path; });
    QTRY_VERIFY_WITH_TIMEOUT(!openedPath.isEmpty(), 10000);
    downloadClicker.stop();
    QCOMPARE(WebDavPaths::readFile(openedPath), remote2);
    {
        WebDavStateStore store(baseDir.path());
        QVERIFY(store.load());
        const auto rec = store.recordForPath(openedPath);
        QVERIFY(rec.has_value());
        QVERIFY(!rec->pendingUpload);
        QCOMPARE(rec->lastSyncedETag, server.etags.value(serverPath));
    }

    // 3. Link a local database to a new remote file (does not exist remotely yet).
    WebDavConfig linkProfile = profile;
    linkProfile.remoteFilename = QStringLiteral("linked.kdbx");
    QVERIFY2(settings.saveProfile(linkProfile, &error), qPrintable(error));
    const QString localPath = filesDir.filePath(QStringLiteral("linked-local.kdbx"));
    const QByteArray localBytes = QByteArrayLiteral("LOCAL-DATABASE-FOR-LINKING");
    QVERIFY(WebDavPaths::writeFilePreservingPermissions(localPath, localBytes, &error));

    bool doneCalled = false;
    bool linked = false;
    QString linkError;
    QTimer okClicker;
    installConflictClicker(&okClicker, QStringLiteral("OK"));
    WebDavUi::linkDatabase(
        &parentWidget,
        localPath,
        baseDir.path(),
        [&](bool success, const QString& err) {
            linked = success;
            linkError = err;
            doneCalled = true;
        });
    QTRY_VERIFY_WITH_TIMEOUT(doneCalled, 10000);
    okClicker.stop();
    QVERIFY2(linked, qPrintable(linkError));
    QCOMPARE(server.files.value(QStringLiteral("/dav/Vaults/linked.kdbx")), localBytes);

    WebDavStateStore linkStore(baseDir.path());
    QVERIFY(linkStore.load());
    const auto linkRecord = linkStore.recordForPath(localPath);
    QVERIFY(linkRecord.has_value());
    QVERIFY(linkRecord->isCloud);
    QVERIFY(!linkRecord->pendingUpload);
    QCOMPARE(linkRecord->webDavProfileId, linkProfile.id);
    QCOMPARE(linkRecord->remotePath, linkProfile.remoteFilePath());
    QCOMPARE(linkRecord->lastSyncedETag, server.etags.value(QStringLiteral("/dav/Vaults/linked.kdbx")));
}


void TestWebDavGui::testWebDavSettingsDialogUrlNormalization()
{
    QTemporaryDir baseDir;
    QVERIFY(baseDir.isValid());
    WebDavSettingsDialog dialog(nullptr, baseDir.path());

    auto* urlEdit = dialog.findChild<QLineEdit*>(QStringLiteral("webDavUrlEdit"));
    auto* remotePathEdit = dialog.findChild<QLineEdit*>(QStringLiteral("webDavRemotePathEdit"));
    auto* filenameEdit = dialog.findChild<QLineEdit*>(QStringLiteral("webDavRemoteFilenameEdit"));
    auto* saveButton = dialog.findChild<QPushButton*>(QStringLiteral("webDavSaveButton"));
    QVERIFY(urlEdit);
    QVERIFY(remotePathEdit);
    QVERIFY(filenameEdit);
    QVERIFY(saveButton);
    QVERIFY(!urlEdit->placeholderText().isEmpty());
    QVERIFY(urlEdit->toolTip().contains(QStringLiteral("WebDAV")));

    const QString expectedServer = QString::fromUtf8("https://h.invalid/dav/\u6d4b\u8bd5\u76ee\u5f55/Keepass");
    const QByteArray expectedEncoded(
        "https://h.invalid/dav/%E6%B5%8B%E8%AF%95%E7%9B%AE%E5%BD%95/Keepass/Database.kdbx");

    // editingFinished splits a pasted full file URL and refreshes the form fields.
    urlEdit->setText(QString::fromUtf8("https://h.invalid/dav/\u6d4b\u8bd5\u76ee\u5f55/Keepass/Database.kdbx"));
    QVERIFY(QMetaObject::invokeMethod(urlEdit, "editingFinished", Qt::DirectConnection));
    QCOMPARE(urlEdit->text(), expectedServer);
    QVERIFY(remotePathEdit->text().isEmpty());
    QCOMPARE(filenameEdit->text(), QStringLiteral("Database.kdbx"));

    // Pasting and directly clicking Save (without editingFinished) also normalizes.
    urlEdit->setText(QStringLiteral(
        "https://h.invalid/dav/%E6%B5%8B%E8%AF%95%E7%9B%AE%E5%BD%95/Keepass/Database.kdbx"));
    remotePathEdit->setText(QStringLiteral("/StaleFolder"));
    filenameEdit->setText(QStringLiteral("stale.kdbx"));
    saveButton->click();
    QCOMPARE(urlEdit->text(), expectedServer);
    QVERIFY(remotePathEdit->text().isEmpty());
    QCOMPARE(filenameEdit->text(), QStringLiteral("Database.kdbx"));

    WebDavSettingsService service(baseDir.path());
    QString error;
    QVERIFY2(service.load(&error), qPrintable(error));
    QCOMPARE(service.profiles().size(), 1);
    const auto stored = service.profiles().first();
    QCOMPARE(stored.serverUrl, expectedServer);
    QVERIFY(stored.remotePath.isEmpty());
    QCOMPARE(stored.remoteFilename, QStringLiteral("Database.kdbx"));
    QCOMPARE(WebDavProtocol::buildUrl(stored, stored.remoteFilePath()).toEncoded(), expectedEncoded);
}
