/*
 *  KeePassXC WebDAV sync support
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "WebDavSettingsDialog.h"

#include "gui/webdav/WebDavSyncService.h"

#include <QCheckBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

WebDavSettingsDialog::WebDavSettingsDialog(QWidget* parent, const QString& baseDir)
    : QDialog(parent)
    , m_service(baseDir)
    , m_sync(new WebDavSyncService(this))
{
    setWindowTitle(tr("WebDAV Settings"));
    setMinimumSize(720, 460);
    buildUi();
    reloadProfiles();
}

void WebDavSettingsDialog::buildUi()
{
    auto* rootLayout = new QVBoxLayout(this);

    auto* contentLayout = new QHBoxLayout();
    rootLayout->addLayout(contentLayout, 1);

    // Profile list
    auto* listLayout = new QVBoxLayout();
    contentLayout->addLayout(listLayout, 0);
    auto* listLabel = new QLabel(tr("Profiles"), this);
    listLayout->addWidget(listLabel);
    m_profileList = new QListWidget(this);
    m_profileList->setMinimumWidth(180);
    listLayout->addWidget(m_profileList, 1);
    auto* listButtons = new QHBoxLayout();
    auto* newButton = new QPushButton(tr("New"), this);
    m_deleteButton = new QPushButton(tr("Delete"), this);
    listButtons->addWidget(newButton);
    listButtons->addWidget(m_deleteButton);
    listLayout->addLayout(listButtons);

    // Form
    auto* form = new QFormLayout();
    contentLayout->addLayout(form, 1);

    m_nameEdit = new QLineEdit(this);
    form->addRow(tr("Profile name:"), m_nameEdit);

    m_urlEdit = new QLineEdit(this);
    m_urlEdit->setObjectName(QStringLiteral("webDavUrlEdit"));
    m_urlEdit->setPlaceholderText(tr("Server URL or full .kdbx file URL"));
    m_urlEdit->setToolTip(
        tr("Paste a WebDAV server URL or a full database file URL. "
           "A full file URL is split automatically."));
    form->addRow(tr("Server URL:"), m_urlEdit);

    m_usernameEdit = new QLineEdit(this);
    form->addRow(tr("Username:"), m_usernameEdit);

    m_passwordEdit = new QLineEdit(this);
    m_passwordEdit->setEchoMode(QLineEdit::Password);
    form->addRow(tr("Password:"), m_passwordEdit);

    m_remotePathEdit = new QLineEdit(this);
    m_remotePathEdit->setObjectName(QStringLiteral("webDavRemotePathEdit"));
    m_remotePathEdit->setPlaceholderText(QStringLiteral("/Vaults"));
    form->addRow(tr("Remote folder:"), m_remotePathEdit);

    m_remoteFilenameEdit = new QLineEdit(this);
    m_remoteFilenameEdit->setObjectName(QStringLiteral("webDavRemoteFilenameEdit"));
    m_remoteFilenameEdit->setPlaceholderText(QStringLiteral("database.kdbx"));
    form->addRow(tr("Remote file name:"), m_remoteFilenameEdit);

    m_enabledCheck = new QCheckBox(tr("Enabled"), this);
    m_enabledCheck->setChecked(true);
    form->addRow(QString(), m_enabledCheck);

    m_autoUploadCheck = new QCheckBox(tr("Upload automatically after saving"), this);
    m_autoUploadCheck->setChecked(true);
    form->addRow(QString(), m_autoUploadCheck);

    m_allowInsecureCheck = new QCheckBox(tr("Allow insecure HTTP"), this);
    form->addRow(QString(), m_allowInsecureCheck);
    auto* insecureHint = new QLabel(
        tr("Warning: unencrypted HTTP exposes your WebDAV credentials and database to the network. "
           "Use HTTPS unless you fully trust the network."),
        this);
    insecureHint->setWordWrap(true);
    insecureHint->setStyleSheet(QStringLiteral("color: palette(mid);"));
    form->addRow(QString(), insecureHint);

    m_statusLabel = new QLabel(this);
    m_statusLabel->setWordWrap(true);
    m_statusLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(QString(), m_statusLabel);

    // Buttons
    auto* actionButtons = new QHBoxLayout();
    m_testButton = new QPushButton(tr("Test Connection"), this);
    m_mkcolButton = new QPushButton(tr("Create Remote Folder"), this);
    actionButtons->addWidget(m_testButton);
    actionButtons->addWidget(m_mkcolButton);
    actionButtons->addStretch(1);
    rootLayout->addLayout(actionButtons);

    auto* bottomButtons = new QHBoxLayout();
    bottomButtons->addStretch(1);
    m_saveButton = new QPushButton(tr("Save"), this);
    m_saveButton->setObjectName(QStringLiteral("webDavSaveButton"));
    auto* closeButton = new QPushButton(tr("Close"), this);
    m_saveButton->setDefault(true);
    bottomButtons->addWidget(m_saveButton);
    bottomButtons->addWidget(closeButton);
    rootLayout->addLayout(bottomButtons);

    connect(newButton, &QPushButton::clicked, this, &WebDavSettingsDialog::newProfile);
    connect(m_deleteButton, &QPushButton::clicked, this, &WebDavSettingsDialog::deleteCurrent);
    connect(m_saveButton, &QPushButton::clicked, this, &WebDavSettingsDialog::saveCurrent);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::accept);
    connect(m_testButton, &QPushButton::clicked, this, &WebDavSettingsDialog::testConnection);
    connect(m_mkcolButton, &QPushButton::clicked, this, &WebDavSettingsDialog::createRemoteFolder);
    connect(m_urlEdit, &QLineEdit::textChanged, this, &WebDavSettingsDialog::updateInsecureState);
    connect(m_urlEdit, &QLineEdit::editingFinished, this, &WebDavSettingsDialog::normalizeUrlEdit);
    connect(m_profileList, &QListWidget::currentRowChanged, this, [this](int row) {
        if (m_loading || row < 0) {
            return;
        }
        const auto* item = m_profileList->item(row);
        if (!item) {
            return;
        }
        const QString id = item->data(Qt::UserRole).toString();
        const auto config = m_service.profileById(id);
        if (config.has_value()) {
            loadProfile(*config);
        }
    });
}

void WebDavSettingsDialog::reloadProfiles(const QString& selectId)
{
    QString loadError;
    m_service.load(&loadError);

    QSignalBlocker blocker(m_profileList);
    m_profileList->clear();
    int selectRow = -1;
    const auto& profiles = m_service.profiles();
    for (int i = 0; i < profiles.size(); ++i) {
        const auto& profile = profiles.at(i);
        auto* item = new QListWidgetItem(profile.displayName(), m_profileList);
        item->setData(Qt::UserRole, profile.id);
        item->setToolTip(profile.serverUrl);
        if ((!selectId.isEmpty() && profile.id == selectId)
            || (selectId.isEmpty() && profile.id == m_service.activeProfileId())) {
            selectRow = i;
        }
    }
    if (selectRow < 0 && !profiles.isEmpty()) {
        selectRow = 0;
    }
    if (selectRow >= 0) {
        m_profileList->setCurrentRow(selectRow);
        loadProfile(profiles.at(selectRow));
    } else {
        clearForm();
    }
    m_deleteButton->setEnabled(!profiles.isEmpty());
    if (!loadError.isEmpty()) {
        showStatus(loadError, true);
    }
}

void WebDavSettingsDialog::loadProfile(const WebDavConfig& config)
{
    m_loading = true;
    m_currentId = config.id;
    m_nameEdit->setText(config.name);
    m_urlEdit->setText(config.serverUrl);
    m_usernameEdit->setText(config.username);
    m_passwordEdit->setText(config.password);
    m_remotePathEdit->setText(config.remotePath);
    m_remoteFilenameEdit->setText(config.remoteFilename);
    m_enabledCheck->setChecked(config.enabled);
    m_autoUploadCheck->setChecked(config.autoUpload);
    m_allowInsecureCheck->setChecked(config.allowInsecureHttp);
    updateInsecureState();
    m_loading = false;
    showStatus({});
}

void WebDavSettingsDialog::clearForm()
{
    m_loading = true;
    m_currentId.clear();
    m_nameEdit->clear();
    m_urlEdit->clear();
    m_usernameEdit->clear();
    m_passwordEdit->clear();
    m_remotePathEdit->clear();
    m_remoteFilenameEdit->setText(QStringLiteral("database.kdbx"));
    m_enabledCheck->setChecked(true);
    m_autoUploadCheck->setChecked(true);
    m_allowInsecureCheck->setChecked(false);
    updateInsecureState();
    m_loading = false;
    showStatus({});
}

WebDavConfig WebDavSettingsDialog::collectConfig() const
{
    WebDavConfig config;
    config.id = m_currentId;
    config.name = m_nameEdit->text().trimmed();
    config.serverUrl = m_urlEdit->text().trimmed();
    config.username = m_usernameEdit->text();
    config.password = m_passwordEdit->text();
    config.remotePath = m_remotePathEdit->text().trimmed();
    config.remoteFilename = m_remoteFilenameEdit->text().trimmed();
    config.enabled = m_enabledCheck->isChecked();
    config.autoUpload = m_autoUploadCheck->isChecked();
    config.allowInsecureHttp = m_allowInsecureCheck->isChecked();
    return config;
}

void WebDavSettingsDialog::applyUrlFields(const WebDavConfig& config)
{
    const bool wasLoading = m_loading;
    m_loading = true;
    {
        const QSignalBlocker urlBlocker(m_urlEdit);
        const QSignalBlocker pathBlocker(m_remotePathEdit);
        const QSignalBlocker filenameBlocker(m_remoteFilenameEdit);
        m_urlEdit->setText(config.serverUrl);
        m_remotePathEdit->setText(config.remotePath);
        m_remoteFilenameEdit->setText(config.remoteFilename);
    }
    m_loading = wasLoading;
    updateInsecureState();
}

void WebDavSettingsDialog::normalizeUrlEdit()
{
    if (m_loading) {
        return;
    }
    WebDavConfig config = collectConfig();
    if (!config.normalizeFullFileUrl()) {
        return;
    }
    applyUrlFields(config);
    showStatus(tr("Full file URL split automatically."));
}

bool WebDavSettingsDialog::prepareConfigForUse(WebDavConfig& config)
{
    if (config.normalizeFullFileUrl()) {
        applyUrlFields(config);
        showStatus(tr("Full file URL split automatically."));
    }
    QString error;
    if (!config.isValid(&error)) {
        QMessageBox::warning(this, tr("WebDAV Settings"), error);
        showStatus(error, true);
        return false;
    }
    if (config.usesInsecureHttp() && !config.allowInsecureHttp) {
        const auto answer = QMessageBox::warning(
            this,
            tr("Insecure HTTP Connection"),
            tr("This profile uses unencrypted HTTP. Your WebDAV credentials and database will be sent "
               "over the network without encryption.\n\nContinue anyway?"),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
        if (answer != QMessageBox::Yes) {
            return false;
        }
        config.allowInsecureHttp = true;
        m_loading = true;
        m_allowInsecureCheck->setChecked(true);
        m_loading = false;
        updateInsecureState();
    }
    return true;
}

void WebDavSettingsDialog::saveCurrent()
{
    WebDavConfig config = collectConfig();
    if (!prepareConfigForUse(config)) {
        return;
    }
    QString error;
    if (!m_service.saveProfile(config, &error)) {
        QMessageBox::critical(this, tr("WebDAV Settings"), error);
        showStatus(error, true);
        return;
    }
    // Prefer the saved profile as active selection.
    const QString activeId = m_service.activeProfileId();
    reloadProfiles(activeId);
    showStatus(tr("Profile saved."));
}

void WebDavSettingsDialog::deleteCurrent()
{
    if (m_currentId.isEmpty()) {
        return;
    }
    const auto answer = QMessageBox::question(
        this, tr("Delete WebDAV Profile"), tr("Delete this WebDAV profile from this device?"), QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (answer != QMessageBox::Yes) {
        return;
    }
    QString error;
    if (!m_service.deleteProfile(m_currentId, &error)) {
        showStatus(error, true);
        return;
    }
    m_currentId.clear();
    reloadProfiles();
    showStatus(tr("Profile deleted."));
}

void WebDavSettingsDialog::newProfile()
{
    m_loading = true;
    m_profileList->clearSelection();
    m_profileList->setCurrentRow(-1);
    m_loading = false;
    clearForm();
}

void WebDavSettingsDialog::setBusy(bool busy)
{
    m_busy = busy;
    m_testButton->setEnabled(!busy);
    m_mkcolButton->setEnabled(!busy);
    m_deleteButton->setEnabled(!busy && !m_service.profiles().isEmpty());
    m_saveButton->setEnabled(!busy);
}

void WebDavSettingsDialog::updateInsecureState()
{
    const bool isHttp =
        QUrl(m_urlEdit->text().trimmed()).scheme().compare(QStringLiteral("http"), Qt::CaseInsensitive) == 0;
    m_allowInsecureCheck->setEnabled(isHttp);
    if (!isHttp && !m_loading) {
        m_allowInsecureCheck->setChecked(false);
    }
}

void WebDavSettingsDialog::showStatus(const QString& message, bool error)
{
    m_statusLabel->setText(message);
    m_statusLabel->setStyleSheet(error ? QStringLiteral("color: palette(bright-text);") : QString());
}

void WebDavSettingsDialog::testConnection()
{
    if (m_busy) {
        return;
    }
    WebDavConfig config = collectConfig();
    if (!prepareConfigForUse(config)) {
        return;
    }
    setBusy(true);
    showStatus(tr("Testing connection…"));
    m_sync->testConnection(config, [this, config](const WebDavSyncService::TestConnectionResult& result) {
        if (!m_busy) {
            return;
        }
        setBusy(false);
        switch (result.status) {
        case WebDavSyncService::TestConnectionResult::Status::Success:
            showStatus(tr("Connection successful."));
            break;
        case WebDavSyncService::TestConnectionResult::Status::AuthFailed:
            showStatus(tr("Authentication failed. Check the username and password."), true);
            break;
        case WebDavSyncService::TestConnectionResult::Status::NetworkFailed:
            showStatus(tr("Network error: the server could not be reached. %1").arg(result.detail), true);
            break;
        case WebDavSyncService::TestConnectionResult::Status::PathNotAccessible: {
            showStatus(tr("Connected, but the remote folder does not exist: %1").arg(result.detail), true);
            const auto answer = QMessageBox::question(
                this,
                tr("Remote Folder Missing"),
                tr("The remote folder \"%1\" does not exist. Create it now?").arg(result.detail),
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::Yes);
            if (answer == QMessageBox::Yes) {
                createRemoteFolder();
            }
            break;
        }
        case WebDavSyncService::TestConnectionResult::Status::ConnectionFailed:
            showStatus(tr("Connection failed: %1").arg(result.detail), true);
            break;
        }
    });
}

void WebDavSettingsDialog::createRemoteFolder()
{
    if (m_busy) {
        return;
    }
    WebDavConfig config = collectConfig();
    if (!prepareConfigForUse(config)) {
        return;
    }
    if (config.remotePath.trimmed().isEmpty()) {
        showStatus(tr("No remote folder is configured. The server root will be used."));
        return;
    }
    setBusy(true);
    showStatus(tr("Creating remote folder…"));
    m_sync->ensureRemoteDirectory(config, [this](bool ok, const QString& error, SyncErrorType) {
        if (!m_busy) {
            return;
        }
        setBusy(false);
        if (ok) {
            showStatus(tr("Remote folder is ready."));
        } else {
            showStatus(error, true);
        }
    });
}
