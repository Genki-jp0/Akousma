/*
 * Strawberry Music Player
 * Copyright 2012, 2014, John Maguire <john.maguire@gmail.com>
 * Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>
 *
 * Strawberry is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Strawberry is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Strawberry.  If not, see <http://www.gnu.org/licenses/>.
 *
 */

#include <chrono>

#include <QApplication>
#include <QIODevice>
#include <QBuffer>
#include <QFile>
#include <QList>
#include <QByteArray>
#include <QByteArrayList>
#include <QString>
#include <QUrl>
#include <QUrlQuery>
#include <QHash>
#include <QRegularExpression>
#include <QStyle>
#include <QHostAddress>
#include <QTcpServer>
#include <QAbstractSocket>
#include <QTcpSocket>
#include <QDateTime>
#include <QRandomGenerator>
#include <QTimer>

#include "core/logging.h"
#include "oauthcallback.h"
#include "localredirectserver.h"

using namespace Qt::Literals::StringLiterals;

namespace {
// Limits the request received on a connection before the end of the headers, so a connection can't make it grow without limit.
constexpr qsizetype kMaxRequestSize = 64LL * 1024LL;
// Stop waiting for the redirect when the user abandoned the login in the web browser, so the port isn't left open until the application exits.
constexpr int kDefaultTimeoutSecs = 600;
}  // namespace

LocalRedirectServer::LocalRedirectServer(QObject *parent)
    : QTcpServer(parent),
      port_(0),
      use_random_path_(false),
      timeout_secs_(kDefaultTimeoutSecs),
      timer_timeout_(new QTimer(this)),
      success_(false) {

  timer_timeout_->setSingleShot(true);
  QObject::connect(timer_timeout_, &QTimer::timeout, this, &LocalRedirectServer::Timeout);

}

LocalRedirectServer::~LocalRedirectServer() {
  if (isListening()) close();
}

bool LocalRedirectServer::Listen() {

  if (!listen(QHostAddress::LocalHost, static_cast<quint16>(port_))) {
    success_ = false;
    error_ = errorString();
    return false;
  }

  // A new random path for every login, only the web browser the redirect URL was given to knows it.
  path_ = use_random_path_ ? OAuthCallback::RandomRedirectPath() : u"/"_s;

  url_.setScheme(u"http"_s);
  url_.setHost(u"localhost"_s);
  url_.setPort(serverPort());
  url_.setPath(path_);
  port_ = serverPort();
  QObject::connect(this, &QTcpServer::newConnection, this, &LocalRedirectServer::NewConnection);

  if (timeout_secs_ > 0) {
    timer_timeout_->start(std::chrono::seconds(timeout_secs_));
  }

  return true;

}

void LocalRedirectServer::NewConnection() {

  while (hasPendingConnections()) {
    incomingConnection(nextPendingConnection()->socketDescriptor());
  }

}

void LocalRedirectServer::incomingConnection(qintptr socket_descriptor) {

  QTcpSocket *socket = new QTcpSocket(this);
  if (!socket->setSocketDescriptor(socket_descriptor)) {
    // Only this connection failed, keep waiting for the redirect.
    qLog(Error) << "Unable to set socket descriptor:" << socket->errorString();
    delete socket;
    return;
  }

  requests_.insert(socket, QByteArray());
  QObject::connect(socket, &QAbstractSocket::readyRead, this, &LocalRedirectServer::ReadyRead);
  QObject::connect(socket, &QAbstractSocket::disconnected, this, &LocalRedirectServer::Disconnected);

}

void LocalRedirectServer::Disconnected() {

  QTcpSocket *socket = qobject_cast<QTcpSocket*>(sender());
  if (!socket) return;

  requests_.remove(socket);
  socket->deleteLater();

}

void LocalRedirectServer::ReadyRead() {

  QTcpSocket *socket = qobject_cast<QTcpSocket*>(sender());
  if (!socket || !requests_.contains(socket)) return;

  const QByteArray data = socket->readAll();
  QByteArray &request = requests_[socket];
  request.append(data);

  // The request can arrive in several parts, wait for the end of the headers.
  const qsizetype headers_end = request.indexOf("\r\n\r\n");
  if (headers_end < 0) {
    if (request.size() > kMaxRequestSize) {
      requests_.remove(socket);
      socket->abort();
      socket->deleteLater();
    }
    return;
  }

  QByteArray method;
  const QUrl request_url = ParseUrlFromRequest(request.left(headers_end), &method);
  requests_.remove(socket);

  // Only the redirect of the pending login is accepted: a GET request with the random path of this login, or with the OAuth state of this login.
  // Anything else, e.g. the web browser asking for favicon.ico, or another local connection sending a code, token or error of its own, is answered with 404, and the server keeps waiting for the redirect, so it can't end the login.
  if (!OAuthCallback::IsPendingRedirectRequest(method, request_url, use_random_path_ ? path_ : QString(), expected_state_) || !IsRedirect(request_url)) {
    WriteNotFound(socket);
    socket->disconnectFromHost();
    return;
  }

  WriteTemplate(socket);
  socket->disconnectFromHost();

  request_url_ = request_url;
  success_ = true;

  // Stop listening, and close the other connections, the redirect arrived.
  timer_timeout_->stop();
  close();
  CloseConnections();

  Q_EMIT Finished();

}

void LocalRedirectServer::CloseConnections() {

  const QList<QTcpSocket*> other_sockets = requests_.keys();
  requests_.clear();
  for (QTcpSocket *other_socket : other_sockets) {
    QObject::disconnect(other_socket, nullptr, this, nullptr);
    other_socket->abort();
    other_socket->deleteLater();
  }

}

void LocalRedirectServer::Timeout() {

  if (!isListening()) return;

  close();
  CloseConnections();

  success_ = false;
  error_ = tr("Timed out waiting for the login in the web browser.");

  Q_EMIT Finished();

}

bool LocalRedirectServer::IsRedirect(const QUrl &url) const {

  if (!url.isValid()) return false;

  const QUrlQuery url_query(url);

  // The state is also required in the redirect when there is an error (RFC 6749, section 4.1.2.1).

  // OAuth redirects have the code or an error (OAuthenticator), Qobuz redirects have code_autorisation or the code (QobuzService), and Last.fm redirects have the token (LastFMScrobbler).
  // Keep this in line with the parameters the users of this server read.
  return url_query.hasQueryItem(u"code"_s) ||
         url_query.hasQueryItem(u"code_autorisation"_s) ||
         url_query.hasQueryItem(u"token"_s) ||
         url_query.hasQueryItem(u"error"_s) ||
         url_query.hasQueryItem(u"error_description"_s);

}

void LocalRedirectServer::WriteNotFound(QTcpSocket *socket) {

  socket->write("HTTP/1.0 404 Not Found\r\n");
  socket->write("Content-Length: 0\r\n");
  socket->write("\r\n");
  socket->flush();

}

void LocalRedirectServer::WriteTemplate(QTcpSocket *socket) const {

  QFile page_file(u":/html/oauthsuccess.html"_s);
  if (!page_file.open(QIODevice::ReadOnly)) return;
  QString page_data = QString::fromUtf8(page_file.readAll());
  page_file.close();

  static const QRegularExpression tr_regexp(u"tr\\(\"([^\"]+)\"\\)"_s);
  qint64 offset = 0;
  Q_FOREVER {
    QRegularExpressionMatch re_match = tr_regexp.match(page_data, offset);
    if (!re_match.hasMatch()) break;
    offset = re_match.capturedStart();
    if (offset == -1) {
      break;
    }

    const QByteArray captured_data = re_match.captured(1).toUtf8();
    page_data.replace(offset, re_match.capturedLength(), tr(captured_data.constData()));
    offset += re_match.capturedLength();
  }

  QBuffer image_buffer;
  if (image_buffer.open(QIODevice::ReadWrite)) {
    QApplication::style()->standardIcon(QStyle::SP_DialogOkButton).pixmap(16).toImage().save(&image_buffer, "PNG");
    page_data.replace("@IMAGE_DATA@"_L1, QString::fromUtf8(image_buffer.data().toBase64()));
    image_buffer.close();
  }

  socket->write("HTTP/1.0 200 OK\r\n");
  socket->write("Content-type: text/html;charset=UTF-8\r\n");
  socket->write("\r\n\r\n");
  socket->write(page_data.toUtf8());
  socket->flush();

}

QUrl LocalRedirectServer::ParseUrlFromRequest(const QByteArray &request, QByteArray *method) const {

  const QByteArrayList lines = request.split('\r');
  if (lines.isEmpty()) return QUrl();
  const QByteArray &request_line = lines[0];
  const QByteArrayList request_line_parts = request_line.split(' ');
  if (request_line_parts.size() < 2) return QUrl();
  if (method) *method = request_line_parts[0];
  // Only the origin form of the request target, an absolute path with an optional query, as sent by web browsers.
  const QByteArray target = request_line_parts[1];
  if (!target.startsWith('/')) return QUrl();
  QUrl base_url = url_;
  base_url.setPath(QString());
  const QUrl request_url(base_url.toString() + QString::fromLatin1(target), QUrl::StrictMode);

  return request_url;

}
