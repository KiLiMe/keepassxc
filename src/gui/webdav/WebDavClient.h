/*
 *  KeePassXC WebDAV sync support
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef KEEPASSX_WEBDAVCLIENT_H
#define KEEPASSX_WEBDAVCLIENT_H

#include "core/webdav/WebDavConfig.h"
#include "core/webdav/WebDavTypes.h"

#include <QHash>
#include <QObject>
#include <QString>
#include <QUrl>

#include <functional>

struct WebDavHttpResponse
{
    bool received = false;
    int status = 0;
    QByteArray body;
    QHash<QString, QString> headers; // lower-case header names
    SyncErrorType errorType = SyncErrorType::Unknown;
    QString errorMessage;
};

class WebDavClient : public QObject
{
    Q_OBJECT

public:
    using Callback = std::function<void(const WebDavHttpResponse&)>;

    explicit WebDavClient(QObject* parent = nullptr);
    ~WebDavClient() override = default;

    void propfind(const WebDavConfig& config, const QString& rawPath, int depth, Callback callback);
    void get(const WebDavConfig& config, const QString& rawPath, Callback callback);
    void put(const WebDavConfig& config,
             const QString& rawPath,
             const QByteArray& data,
             const QHash<QString, QString>& extraHeaders,
             Callback callback);
    void mkcol(const WebDavConfig& config, const QString& rawPath, Callback callback);

private:
    void send(const WebDavConfig& config,
              const QUrl& url,
              const QByteArray& method,
              const QHash<QString, QString>& headers,
              const QByteArray& body,
              int redirectsLeft,
              int retriesLeft,
              bool retryable,
              int timeoutMs,
              Callback callback);
    static SyncErrorType classifyNetworkError(int errorCode, bool timedOut);
    static QHash<QString, QString> collectHeaders(const QHash<QByteArray, QByteArray>& rawHeaders);
};

#endif // KEEPASSX_WEBDAVCLIENT_H
