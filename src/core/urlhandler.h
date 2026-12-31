/*
 * Strawberry Music Player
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

#ifndef URLHANDLER_H
#define URLHANDLER_H

#include "config.h"

#include <QtGlobal>
#include <QObject>
#include <QString>
#include <QUrl>

#include "song.h"
#include "streamtlsverification.h"

class UrlHandler : public QObject {
  Q_OBJECT

 public:
  explicit UrlHandler(QObject *parent = nullptr);

  virtual QString scheme() const = 0;

  struct LoadResult {
    enum class Type {
      NoMoreTracks,
      WillLoadAsynchronously,
      TrackAvailable,
      Error,
    };

    explicit LoadResult(const QUrl &media_url = QUrl(), const Type type = Type::NoMoreTracks, const QUrl &stream_url = QUrl(), const Song::FileType filetype = Song::FileType::Stream, const int samplerate = -1, const int bit_depth = -1, const qint64 length_nanosec = -1, const QString &error = QString());
    explicit LoadResult(const QUrl &media_url, const Type type, const QString &error);

    QUrl media_url_;
    Type type_;
    QUrl stream_url_;
    Song::FileType filetype_;
    int samplerate_;
    int bit_depth_;
    qint64 length_nanosec_;
    QString error_;
  };

  virtual LoadResult StartLoading(const QUrl &url) { return LoadResult(url); }

  // How the engine checks the TLS certificate of the stream URLs this handler returns.
  // The player also uses it when it plays or preloads a stream URL it got from this handler earlier, so it must not depend on the URL.
  // Handlers for a server with its own "Verify server certificate" setting return that setting, since their stream URLs carry the credentials.
  virtual StreamTlsVerification tls_verification() const { return StreamTlsVerification::Default; }

  // Called by the Player when a song it loaded failed to play, for example because the credentials in the stream URL are not valid anymore.
  virtual void PlaybackFailed(const QUrl &url) { Q_UNUSED(url) }

 Q_SIGNALS:
  void AsyncLoadComplete(const UrlHandler::LoadResult &result);
};

#endif  // URLHANDLER_H
