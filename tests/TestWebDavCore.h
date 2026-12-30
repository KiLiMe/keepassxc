/*
 *  KeePassXC WebDAV sync support tests
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef KEEPASSX_TESTWEBDAVCORE_H
#define KEEPASSX_TESTWEBDAVCORE_H

#include <QObject>

class TestWebDavCore : public QObject
{
    Q_OBJECT

private slots:
    void testNormalizeETag();
    void testEncodeDavPath();
    void testBuildUrl();
    void testNormalizeFullFileUrl();
    void testConditionalHeaders();
    void testHttpDate();
    void testPropfindParser();
    void testRemoteCurrentAndChanged();
    void testCacheFileName();
    void testCrypto();
    void testSettingsService();
    void testStateStore();
};

#endif // KEEPASSX_TESTWEBDAVCORE_H
