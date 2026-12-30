/*
 *  KeePassXC WebDAV sync support
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "WebDavClient.h"

#include "core/webdav/WebDavProtocol.h"
#include "networking/NetworkManager.h"

#include <QCoreApplication>

#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>

namespace
{
    QString tr(const char* sourceText)
    {
        return QCoreApplication::translate("WebDavClient", sourceText);
    }

    constexpr int kDefaultTimeoutMs = 30000;
    constexpr int kUploadTimeoutMs = 120000;
    constexpr int kMaxRedirects = 5;
    constexpr int kMaxRetries = 2; // 1 initial request + 2 retries (keestone: _maxRetries = 3)

    bool isRedirectStatus(int status)
    {
        return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
    }

    QString httpReasonPhrase(int status)
    {
        return QStringLiteral("HTTP %1").arg(status);
    }
} // namespace

WebDavClient::WebDavClient(QObject* parent)
    : QObject(parent)
{
}

void WebDavClient::propfind(const WebDavConfig& config, const QString& rawPath, int depth, Callback callback)
{
    QHash<QString, QString> headers;
    headers.insert(QStringLiteral("Depth"), QString::number(depth));
    headers.insert(QStringLiteral("Content-Type"), QStringLiteral("application/xml; charset=utf-8"));
    send(config,
         WebDavProtocol::buildUrl(config, rawPath),
         QByteArrayLiteral("PROPFIND"),
         headers,
         WebDavProtocol::defaultPropfindBody(),
         kMaxRedirects,
         kMaxRetries,
         true,
         kDefaultTimeoutMs,
         std::move(callback));
}

void WebDavClient::get(const WebDavConfig& config, const QString& rawPath, Callback callback)
{
    send(config,
         WebDavProtocol::buildUrl(config, rawPath),
         QByteArrayLiteral("GET"),
         {},
         {},
         kMaxRedirects,
         kMaxRetries,
         true,
         kDefaultTimeoutMs,
         std::move(callback));
}

void WebDavClient::put(const WebDavConfig& config,
                       const QString& rawPath,
                       const QByteArray& data,
                       const QHash<QString, QString>& extraHeaders,
                       Callback callback)
{
    QHash<QString, QString> headers = extraHeaders;
    if (!headers.contains(QStringLiteral("Content-Type"))) {
        headers.insert(QStringLiteral("Content-Type"), QStringLiteral("application/octet-stream"));
    }
    // Conditional PUT must never be retried automatically.
    send(config,
         WebDavProtocol::buildUrl(config, rawPath),
         QByteArrayLiteral("PUT"),
         headers,
         data,
         kMaxRedirects,
         0,
         false,
         kUploadTimeoutMs,
         std::move(callback));
}

void WebDavClient::mkcol(const WebDavConfig& config, const QString& rawPath, Callback callback)
{
    send(config,
         WebDavProtocol::buildUrl(config, rawPath),
         QByteArrayLiteral("MKCOL"),
         {},
         {},
         kMaxRedirects,
         0,
         false,
         kDefaultTimeoutMs,
         std::move(callback));
}

void WebDavClient::send(const WebDavConfig& config,
                        const QUrl& url,
                        const QByteArray& method,
                        const QHash<QString, QString>& headers,
                        const QByteArray& body,
                        int redirectsLeft,
                        int retriesLeft,
                        bool retryable,
                        int timeoutMs,
                        Callback callback)
{
    auto fail = [&callback](SyncErrorType type, const QString& message) {
        WebDavHttpResponse response;
        response.received = false;
        response.errorType = type;
        response.errorMessage = message;
        callback(response);
    };

    if (!url.isValid() || url.host().isEmpty()) {
        fail(SyncErrorType::Unknown, tr("Invalid WebDAV URL."));
        return;
    }
    const QString scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https")) {
        fail(SyncErrorType::Unknown, tr("The WebDAV URL must use HTTP or HTTPS."));
        return;
    }
    if (scheme == QStringLiteral("http") && !config.allowInsecureHttp) {
        fail(SyncErrorType::Unknown, tr("Unencrypted HTTP is not allowed for this WebDAV profile."));
        return;
    }

    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setTransferTimeout(timeoutMs);
    request.setRawHeader("User-Agent", "KeePassXC-WebDAV");
    request.setRawHeader("Accept", "*/*");
    for (auto it = headers.cbegin(); it != headers.cend(); ++it) {
        request.setRawHeader(it.key().toLatin1(), it.value().toUtf8());
    }
    if ((!config.username.isEmpty() || !config.password.isEmpty())
        && !headers.contains(QStringLiteral("Authorization"))) {
        const QByteArray credentials =
            QByteArrayLiteral("Basic ")
            + (config.username + QStringLiteral(":") + config.password).toUtf8().toBase64();
        request.setRawHeader("Authorization", credentials);
    }

    auto* manager = getNetMgr();
    QNetworkReply* reply = nullptr;
    if (method == QByteArrayLiteral("GET")) {
        reply = manager->get(request);
    } else if (method == QByteArrayLiteral("PUT")) {
        reply = manager->put(request, body);
    } else {
        reply = manager->sendCustomRequest(request, method, body);
    }
    if (!reply) {
        fail(SyncErrorType::Unknown, tr("Unable to start WebDAV request."));
        return;
    }

    QTimer::singleShot(timeoutMs, reply, [reply]() {
        reply->setProperty("webdavTimedOut", true);
        reply->abort();
    });

    // Always release the reply, even if this client is destroyed before it finishes.
    connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);

    connect(reply, &QNetworkReply::finished, this, [this,
                                                   reply,
                                                   config,
                                                   url,
                                                   method,
                                                   headers,
                                                   body,
                                                   redirectsLeft,
                                                   retriesLeft,
                                                   retryable,
                                                   timeoutMs,
                                                   callback]() {
        const bool timedOut = reply->property("webdavTimedOut").toBool();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto rawHeaders = reply->rawHeaderPairs();
        QHash<QByteArray, QByteArray> rawHeaderMap;
        for (const auto& pair : rawHeaders) {
            rawHeaderMap.insert(pair.first.toLower(), pair.second);
        }
        const QByteArray responseBody = reply->readAll();
        const auto networkError = reply->error();
        const QString networkErrorString = reply->errorString();
        reply->deleteLater();

        WebDavHttpResponse response;
        response.status = status;
        response.body = responseBody;
        response.headers = collectHeaders(rawHeaderMap);

        if (status > 0) {
            response.received = true;
            response.errorType = WebDavProtocol::classifyHttpStatus(status);
            if (networkError != QNetworkReply::NoError && status >= 400) {
                response.errorMessage = QStringLiteral("%1 (%2)").arg(httpReasonPhrase(status), networkErrorString);
            }
        } else {
            response.received = false;
            response.errorType = classifyNetworkError(static_cast<int>(networkError), timedOut);
            response.errorMessage = networkErrorString;
        }

        // Follow redirects manually so PUT keeps its method/body and credentials are not leaked.
        if (isRedirectStatus(status) && redirectsLeft > 0 && response.headers.contains(QStringLiteral("location"))) {
            const QUrl target = url.resolved(QUrl(response.headers.value(QStringLiteral("location"))));
            if (!target.isValid() || target.host().isEmpty()) {
                response.errorType = SyncErrorType::Unknown;
                response.errorMessage = tr("Invalid redirect target from WebDAV server.");
                callback(response);
                return;
            }
            const QString targetScheme = target.scheme().toLower();
            if (targetScheme != QStringLiteral("http") && targetScheme != QStringLiteral("https")) {
                response.errorType = SyncErrorType::Unknown;
                response.errorMessage = tr("WebDAV server redirected to an unsupported URL scheme.");
                callback(response);
                return;
            }
            if (targetScheme == QStringLiteral("http") && !config.allowInsecureHttp) {
                response.errorType = SyncErrorType::Unknown;
                response.errorMessage = tr("WebDAV server redirected to unencrypted HTTP.");
                callback(response);
                return;
            }

            QHash<QString, QString> nextHeaders = headers;
            nextHeaders.remove(QStringLiteral("Host"));
            const bool sameOrigin = target.host().compare(url.host(), Qt::CaseInsensitive) == 0
                                    && target.port(url.port(443)) == url.port(443);
            if (!sameOrigin) {
                nextHeaders.remove(QStringLiteral("Authorization"));
            }

            QByteArray nextMethod = method;
            QByteArray nextBody = body;
            if (status == 303) {
                nextMethod = QByteArrayLiteral("GET");
                nextBody.clear();
                nextHeaders.remove(QStringLiteral("Content-Type"));
            }
            send(config,
                 target,
                 nextMethod,
                 nextHeaders,
                 nextBody,
                 redirectsLeft - 1,
                 retriesLeft,
                 retryable,
                 timeoutMs,
                 callback);
            return;
        }

        // Retry only idempotent requests on transient failures.
        const bool transient = response.errorType == SyncErrorType::Network
                               || response.errorType == SyncErrorType::Timeout
                               || response.errorType == SyncErrorType::ServerError;
        if (retryable && retriesLeft > 0 && transient && (status == 0 || status >= 500)) {
            const int delayMs = retriesLeft == kMaxRetries ? 1000 : 2000;
            QTimer::singleShot(delayMs, this, [this,
                                               config,
                                               url,
                                               method,
                                               headers,
                                               body,
                                               redirectsLeft,
                                               retriesLeft,
                                               retryable,
                                               timeoutMs,
                                               callback]() {
                send(config,
                     url,
                     method,
                     headers,
                     body,
                     redirectsLeft,
                     retriesLeft - 1,
                     retryable,
                     timeoutMs,
                     callback);
            });
            return;
        }

        callback(response);
    });
}

SyncErrorType WebDavClient::classifyNetworkError(int errorCode, bool timedOut)
{
    const auto error = static_cast<QNetworkReply::NetworkError>(errorCode);
    if (timedOut || error == QNetworkReply::TimeoutError) {
        return SyncErrorType::Timeout;
    }
    if (error == QNetworkReply::AuthenticationRequiredError
        || error == QNetworkReply::ProxyAuthenticationRequiredError) {
        return SyncErrorType::Auth;
    }
    if (error == QNetworkReply::NoError) {
        return SyncErrorType::Unknown;
    }
    return SyncErrorType::Network;
}

QHash<QString, QString> WebDavClient::collectHeaders(const QHash<QByteArray, QByteArray>& rawHeaders)
{
    QHash<QString, QString> headers;
    for (auto it = rawHeaders.cbegin(); it != rawHeaders.cend(); ++it) {
        headers.insert(QString::fromLatin1(it.key()).toLower(), QString::fromUtf8(it.value()));
    }
    return headers;
}
