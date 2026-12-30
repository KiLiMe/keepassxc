/*
 *  KeePassXC WebDAV sync support tests
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef KEEPASSX_TESTWEBDAVSYNC_H
#define KEEPASSX_TESTWEBDAVSYNC_H

#include <QObject>

class TestWebDavSync : public QObject
{
    Q_OBJECT

private slots:
    void testConnection();
    void testEnsureRemoteDirectory();
    void testRemoteInfoAndDownload();
    void testUploadConditionsAndConflict();
    void testDownloadToLocal();
    void testRetryTransientGet();
    void testAuthFailureOnUpload();
    void testSessionSaveUploadAndConflict();
    void testSessionPendingResume();
    void testResumeAllPending();
};

#endif // KEEPASSX_TESTWEBDAVSYNC_H
