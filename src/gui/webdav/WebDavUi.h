/*
 *  KeePassXC WebDAV sync support
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef KEEPASSX_WEBDAVUI_H
#define KEEPASSX_WEBDAVUI_H

#include <QString>

#include <functional>

class QWidget;

namespace WebDavUi
{
    enum class ConflictChoice
    {
        Cancel,
        OverwriteCloud,
        DownloadCloud,
        Merge
    };

    ConflictChoice askConflictChoice(QWidget* parent, const QString& detail, bool allowMerge = true);

    void showSettingsDialog(QWidget* parent, const QString& baseDir = {});

    // Downloads (or opens a current local cache of) a profile's remote database and
    // invokes openLocalFile with the local file path that should be opened.
    void openFromWebDav(QWidget* parent,
                        const QString& baseDir,
                        std::function<void(const QString& localPath)> openLocalFile);

    // Uploads a local database to the selected profile's remote path and records the
    // cloud binding. Never overwrites an existing remote database without confirmation.
    void linkDatabase(QWidget* parent,
                      const QString& localPath,
                      const QString& baseDir,
                      std::function<void(bool linked, const QString& error)> done);
} // namespace WebDavUi

#endif // KEEPASSX_WEBDAVUI_H
