/*
 *  KeePassXC WebDAV sync support tests
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef KEEPASSX_TESTWEBDAVGUI_H
#define KEEPASSX_TESTWEBDAVGUI_H

#include <QObject>

class TestWebDavGui : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void testDatabaseWidgetWebDavFlows();
    void testWebDavUiOpenAndLinkFlows();
    void testWebDavSettingsDialogUrlNormalization();
};

#endif // KEEPASSX_TESTWEBDAVGUI_H
