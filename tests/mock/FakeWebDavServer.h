/*
 *  KeePassXC WebDAV sync support tests
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef KEEPASSX_FAKEWEBDAVSERVER_H
#define KEEPASSX_FAKEWEBDAVSERVER_H

#include "core/webdav/WebDavProtocol.h"

#include <QDateTime>
#include <QHash>
#include <QHostAddress>
#include <QSet>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimeZone>
#include <QUrl>

namespace FakeWebDav
{
    inline QDateTime baseTime()
    {
        return QDateTime(QDate(2026, 12, 30), QTime(10, 0, 0), QTimeZone::utc());
    }

    inline QByteArray basicAuth(const QString& user, const QString& password)
    {
        return QByteArrayLiteral("Basic ") + (user + QStringLiteral(":") + password).toUtf8().toBase64();
    }

    inline QString normalizePath(QString path)
    {
        while (path.contains(QStringLiteral("//"))) {
            path.replace(QStringLiteral("//"), QStringLiteral("/"));
        }
        if (path.size() > 1 && path.endsWith('/')) {
            path.chop(1);
        }
        return path.isEmpty() ? QStringLiteral("/") : path;
    }

    class FakeWebDavServer : public QObject
    {
    public:
        explicit FakeWebDavServer(QObject* parent = nullptr)
            : QObject(parent)
        {
            connect(&m_server, &QTcpServer::newConnection, this, [this]() { onNewConnection(); });
        }

        bool listen()
        {
            return m_server.listen(QHostAddress::LocalHost, 0);
        }

        quint16 port() const
        {
            return m_server.serverPort();
        }

        QString baseUrl() const
        {
            return QStringLiteral("http://127.0.0.1:%1/dav").arg(port());
        }

        void resetState()
        {
            requireAuth = true;
            username = QStringLiteral("alice");
            password = QStringLiteral("secret");
            collections = {QStringLiteral("/dav")};
            files.clear();
            etags.clear();
            mtimes.clear();
            etagCounter = 0;
            putCount = 0;
            getCount = 0;
            propfindCount = 0;
            mkcolCount = 0;
            omitPutEtag = false;
            failNextGets = 0;
            failNextPropfind = 0;
        }

        void addFile(const QString& path, const QByteArray& data)
        {
            const QString normalized = normalizePath(path);
            files.insert(normalized, data);
            etagCounter += 1;
            etags.insert(normalized, QStringLiteral("\"v%1\"").arg(etagCounter));
            mtimes.insert(normalized, baseTime().addSecs(60 * etagCounter));
        }

        bool requireAuth = true;
        QString username = QStringLiteral("alice");
        QString password = QStringLiteral("secret");
        QSet<QString> collections = {QStringLiteral("/dav")};
        QHash<QString, QByteArray> files;
        QHash<QString, QString> etags;
        QHash<QString, QDateTime> mtimes;
        int etagCounter = 0;
        int putCount = 0;
        int getCount = 0;
        int propfindCount = 0;
        int mkcolCount = 0;
        bool omitPutEtag = false;
        int failNextGets = 0;
        int failNextPropfind = 0;

    private:
        void onNewConnection()
        {
            while (auto* socket = m_server.nextPendingConnection()) {
                m_buffers.insert(socket, {});
                connect(socket, &QTcpSocket::readyRead, this, [this, socket]() { onReadyRead(socket); });
                connect(socket, &QTcpSocket::disconnected, this, [this, socket]() {
                    m_buffers.remove(socket);
                    socket->deleteLater();
                });
            }
        }

    private:
        void onReadyRead(QTcpSocket* socket)
        {
            QByteArray& buffer = m_buffers[socket];
            buffer += socket->readAll();
            const int headerEnd = buffer.indexOf("\r\n\r\n");
            if (headerEnd < 0) {
                return;
            }
            const QByteArray headerBlock = buffer.left(headerEnd);
            const QList<QByteArray> lines = headerBlock.split('\n');
            if (lines.isEmpty()) {
                return;
            }
            const QList<QByteArray> requestLine = lines.first().trimmed().split(' ');
            if (requestLine.size() < 2) {
                return;
            }
            const QByteArray method = requestLine.at(0);
            const QByteArray target = requestLine.at(1);

            QHash<QString, QByteArray> headers;
            for (int i = 1; i < lines.size(); ++i) {
                const QByteArray line = lines.at(i).trimmed();
                const int colon = line.indexOf(':');
                if (colon <= 0) {
                    continue;
                }
                headers.insert(QString::fromLatin1(line.left(colon)).trimmed().toLower(),
                               line.mid(colon + 1).trimmed());
            }

            int contentLength = 0;
            if (headers.contains(QStringLiteral("content-length"))) {
                contentLength = headers.value(QStringLiteral("content-length")).toInt();
            }
            const int bodyStart = headerEnd + 4;
            if (buffer.size() < bodyStart + contentLength) {
                return;
            }
            const QByteArray body = buffer.mid(bodyStart, contentLength);
            buffer.clear();

            QUrl url = target.startsWith("http") ? QUrl::fromEncoded(target)
                                                  : QUrl::fromEncoded(QByteArrayLiteral("http://localhost") + target);
            const QString path = normalizePath(url.path());
            handleRequest(socket, method, path, headers, body);
        }

        void respond(QTcpSocket* socket,
                     int status,
                     const QByteArray& reason,
                     const QList<QPair<QByteArray, QByteArray>>& extraHeaders,
                     const QByteArray& body = {})
        {
            QByteArray response = QByteArrayLiteral("HTTP/1.1 ") + QByteArray::number(status) + QByteArrayLiteral(" ")
                                  + reason + QByteArrayLiteral("\r\n");
            for (const auto& header : extraHeaders) {
                response += header.first + QByteArrayLiteral(": ") + header.second + QByteArrayLiteral("\r\n");
            }
            response += QByteArrayLiteral("Content-Length: ") + QByteArray::number(body.size())
                        + QByteArrayLiteral("\r\nConnection: close\r\n\r\n");
            response += body;
            socket->write(response);
            socket->flush();
            socket->disconnectFromHost();
        }

        void respondError(QTcpSocket* socket, int status, const QByteArray& reason, const QByteArray& extraName = {}, const QByteArray& extraValue = {})
        {
            QList<QPair<QByteArray, QByteArray>> headers;
            if (!extraName.isEmpty()) {
                headers.append({extraName, extraValue});
            }
            respond(socket, status, reason, headers, reason);
        }

        QByteArray propfindXml(const QString& path, bool collection) const
        {
            QByteArray xml = QByteArrayLiteral("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
                                               "<d:multistatus xmlns:d=\"DAV:\"><d:response><d:href>");
            xml += path.toUtf8();
            xml += QByteArrayLiteral("</d:href><d:propstat><d:prop>");
            if (!collection) {
                xml += QByteArrayLiteral("<d:getetag>") + etags.value(path).toUtf8() + QByteArrayLiteral("</d:getetag>");
                xml += QByteArrayLiteral("<d:getlastmodified>")
                       + WebDavProtocol::formatHttpDate(mtimes.value(path)).toUtf8()
                       + QByteArrayLiteral("</d:getlastmodified><d:resourcetype/>");
            } else {
                xml += QByteArrayLiteral("<d:resourcetype><d:collection/></d:resourcetype>");
            }
            xml += QByteArrayLiteral("</d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response></d:multistatus>");
            return xml;
        }

        void handleRequest(QTcpSocket* socket,
                           const QByteArray& method,
                           const QString& path,
                           const QHash<QString, QByteArray>& headers,
                           const QByteArray& body)
        {
            if (requireAuth
                && headers.value(QStringLiteral("authorization")) != basicAuth(username, password)) {
                respondError(socket, 401, "Unauthorized", QByteArrayLiteral("WWW-Authenticate"), QByteArrayLiteral("Basic realm=\"FakeWebDAV\""));
                return;
            }

            if (method == QByteArrayLiteral("PROPFIND")) {
                ++propfindCount;
                if (failNextPropfind > 0) {
                    --failNextPropfind;
                    respondError(socket, 500, "Internal Server Error");
                    return;
                }
                if (files.contains(path)) {
                    respond(socket, 207, "Multi-Status", {}, propfindXml(path, false));
                    return;
                }
                if (collections.contains(path)) {
                    respond(socket, 207, "Multi-Status", {}, propfindXml(path, true));
                    return;
                }
                respondError(socket, 404, "Not Found");
                return;
            }

            if (method == QByteArrayLiteral("MKCOL")) {
                ++mkcolCount;
                if (collections.contains(path) || files.contains(path)) {
                    respondError(socket, 405, "Method Not Allowed");
                    return;
                }
                const int slash = path.lastIndexOf('/');
                const QString parent = slash <= 0 ? QStringLiteral("/") : path.left(slash);
                if (!collections.contains(parent)) {
                    respondError(socket, 409, "Conflict");
                    return;
                }
                collections.insert(path);
                respond(socket, 201, "Created", {});
                return;
            }

            if (method == QByteArrayLiteral("GET")) {
                ++getCount;
                if (failNextGets > 0) {
                    --failNextGets;
                    respondError(socket, 500, "Internal Server Error");
                    return;
                }
                if (!files.contains(path)) {
                    respondError(socket, 404, "Not Found");
                    return;
                }
                QList<QPair<QByteArray, QByteArray>> responseHeaders;
                responseHeaders.append({QByteArrayLiteral("Content-Type"), QByteArrayLiteral("application/octet-stream")});
                responseHeaders.append({QByteArrayLiteral("ETag"), etags.value(path).toUtf8()});
                responseHeaders.append({QByteArrayLiteral("Last-Modified"),
                                        WebDavProtocol::formatHttpDate(mtimes.value(path)).toUtf8()});
                respond(socket, 200, "OK", responseHeaders, files.value(path));
                return;
            }

            if (method == QByteArrayLiteral("PUT")) {
                ++putCount;
                const bool existed = files.contains(path);
                if (headers.contains(QStringLiteral("if-none-match"))) {
                    const QString value = QString::fromLatin1(headers.value(QStringLiteral("if-none-match"))).trimmed();
                    if (value == QStringLiteral("*") && existed) {
                        respondError(socket, 412, "Precondition Failed");
                        return;
                    }
                }
                if (headers.contains(QStringLiteral("if-match"))) {
                    const QString expected =
                        WebDavProtocol::normalizeETag(QString::fromLatin1(headers.value(QStringLiteral("if-match"))));
                    if (!existed || WebDavProtocol::normalizeETag(etags.value(path)) != expected) {
                        respondError(socket, 412, "Precondition Failed");
                        return;
                    }
                }
                if (headers.contains(QStringLiteral("if-unmodified-since"))) {
                    const QDateTime since = WebDavProtocol::parseHttpDate(
                        QString::fromLatin1(headers.value(QStringLiteral("if-unmodified-since"))));
                    if (!since.isValid() || (existed && mtimes.value(path).toUTC() > since.toUTC())) {
                        respondError(socket, 412, "Precondition Failed");
                        return;
                    }
                }

                etagCounter += 1;
                const QString newTag = QStringLiteral("\"v%1\"").arg(etagCounter);
                files.insert(path, body);
                etags.insert(path, newTag);
                mtimes.insert(path, baseTime().addSecs(60 * etagCounter));
                QList<QPair<QByteArray, QByteArray>> responseHeaders;
                if (!omitPutEtag) {
                    responseHeaders.append({QByteArrayLiteral("ETag"), newTag.toUtf8()});
                    responseHeaders.append({QByteArrayLiteral("Last-Modified"),
                                            WebDavProtocol::formatHttpDate(mtimes.value(path)).toUtf8()});
                }
                respond(socket, existed ? 204 : 201, existed ? "No Content" : "Created", responseHeaders);
                return;
            }

            respondError(socket, 405, "Method Not Allowed");
        }

        QTcpServer m_server;
        QHash<QTcpSocket*, QByteArray> m_buffers;
    };
} // namespace FakeWebDav

#endif // KEEPASSX_FAKEWEBDAVSERVER_H
