/*
 *  KeePassXC WebDAV sync support
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef KEEPASSX_WEBDAVSETTINGSDIALOG_H
#define KEEPASSX_WEBDAVSETTINGSDIALOG_H

#include "core/webdav/WebDavConfig.h"
#include "core/webdav/WebDavSettingsService.h"

#include <QDialog>

class QCheckBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class WebDavSyncService;

class WebDavSettingsDialog : public QDialog
{
    Q_OBJECT

public:
    explicit WebDavSettingsDialog(QWidget* parent = nullptr, const QString& baseDir = {});
    ~WebDavSettingsDialog() override = default;

private:
    void buildUi();
    void reloadProfiles(const QString& selectId = {});
    void loadProfile(const WebDavConfig& config);
    void clearForm();
    WebDavConfig collectConfig() const;
    void normalizeUrlEdit();
    void applyUrlFields(const WebDavConfig& config);
    bool prepareConfigForUse(WebDavConfig& config);
    void saveCurrent();
    void deleteCurrent();
    void newProfile();
    void testConnection();
    void createRemoteFolder();
    void setBusy(bool busy);
    void updateInsecureState();
    void showStatus(const QString& message, bool error = false);

    WebDavSettingsService m_service;
    WebDavSyncService* m_sync = nullptr;

    QListWidget* m_profileList = nullptr;
    QLineEdit* m_nameEdit = nullptr;
    QLineEdit* m_urlEdit = nullptr;
    QLineEdit* m_usernameEdit = nullptr;
    QLineEdit* m_passwordEdit = nullptr;
    QLineEdit* m_remotePathEdit = nullptr;
    QLineEdit* m_remoteFilenameEdit = nullptr;
    QCheckBox* m_enabledCheck = nullptr;
    QCheckBox* m_autoUploadCheck = nullptr;
    QCheckBox* m_allowInsecureCheck = nullptr;
    QLabel* m_statusLabel = nullptr;
    QPushButton* m_testButton = nullptr;
    QPushButton* m_mkcolButton = nullptr;
    QPushButton* m_saveButton = nullptr;
    QPushButton* m_deleteButton = nullptr;

    QString m_currentId;
    bool m_loading = false;
    bool m_busy = false;
};

#endif // KEEPASSX_WEBDAVSETTINGSDIALOG_H
