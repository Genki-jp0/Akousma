/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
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

#ifndef COMMANDLINEOPTIONS_H
#define COMMANDLINEOPTIONS_H

#include "config.h"

#include <vector>

#include <QtGlobal>
#include <QDataStream>
#include <QByteArray>
#include <QList>
#include <QString>
#include <QUrl>

#ifdef Q_OS_WIN32
#  include <windows.h>
#endif

class CommandlineOptions {
  friend QDataStream &operator<<(QDataStream &s, const CommandlineOptions &a);
  friend QDataStream &operator>>(QDataStream &s, CommandlineOptions &a);

 public:
  explicit CommandlineOptions(int argc = 0, char **argv = nullptr);

  // Don't change the values or order, these get serialised and sent to
  // possibly a different version of Strawberry
  enum class UrlListAction {
    Append = 0,
    Load = 1,
    None = 2,
    CreateNew = 3
  };
  enum class PlayerAction {
    None = 0,
    Play = 1,
    PlayPause = 2,
    Pause = 3,
    Stop = 4,
    Previous = 5,
    Next = 6,
    RestartOrPrevious = 7,
    StopAfterCurrent = 8,
    PlayPlaylist = 9,
    ResizeWindow = 10
  };

  enum class ParseResult {
    Run,
    Exit,
    Error,
    CreateFingerprint
  };

  ParseResult Parse();

  bool is_empty() const;
  bool contains_play_options() const;

  UrlListAction url_list_action() const { return url_list_action_; }
  PlayerAction player_action() const { return player_action_; }
  int set_volume() const { return set_volume_; }
  int volume_modifier() const { return volume_modifier_; }
  int seek_to() const { return seek_to_; }
  int seek_by() const { return seek_by_; }
  int play_track_at() const { return play_track_at_; }
  bool show_osd() const { return show_osd_; }
  bool toggle_pretty_osd() const { return toggle_pretty_osd_; }
  const QList<QUrl> &urls() const { return urls_; }
  QString language() const { return language_; }
  QString log_levels() const { return log_levels_; }
  QString log_file() const { return log_file_; }
  QString playlist_name() const { return playlist_name_; }
  QString window_size() const { return window_size_; }
  QString fingerprint_filename() const { return fingerprint_filename_; }

  // Importing from Strawberry or Clementine at startup. These are not sent to a running instance, the import needs Akousma to be closed.
  QString import_from() const { return import_from_; }
  QString import_items() const { return import_items_; }
  bool import_quiet() const { return import_quiet_; }
  bool import_passwords() const { return import_passwords_; }
  // The import was declined in the Windows installer: don't offer it on the first start. Handled before a running instance is looked for, not sent to it.
  bool skip_import_prompt() const { return skip_import_prompt_; }
  // Settings export, import and reset from the command line. Import and reset need Akousma to be closed.
  QString export_settings() const { return export_settings_; }
  QString import_settings() const { return import_settings_; }
  bool reset_settings() const { return reset_settings_; }
  // Started again by Akousma itself: wait for the previous instance to exit.
  bool restarted() const { return restarted_; }

  QByteArray Serialize() const;
  void Load(const QByteArray &serialized);

 private:
  // These are "invalid" characters to pass to getopt_long for options that shouldn't have a short (single character) option.
  enum LongOptions : int {
    VolumeUp = 256,
    VolumeDown,
    SeekTo,
    SeekBy,
    Quiet,
    Verbose,
    LogLevels,
    Version,
    VolumeIncreaseBy,
    VolumeDecreaseBy,
    RestartOrPrevious,
    CreateFingerPrint,
    ImportFrom,
    ImportItems,
    ImportQuiet,
    ImportPasswords,
    ExportSettings,
    ImportSettings,
    ResetSettings,
    Restarted,
    LogFile,
    SkipImportPrompt,
  };

  void RemoveArg(const QString &starts_with, int count);

#ifdef Q_OS_WIN32
  static QString OptArgToString(const wchar_t *opt);
  static QString DecodeName(wchar_t *opt);
#else
  static QString OptArgToString(const char *opt);
  static QString DecodeName(char *opt);
#endif

 private:
  int argc_;
#ifdef Q_OS_WIN32
  LPWSTR *argv_;
#else
  std::vector<char*> argv_;
#endif

  UrlListAction url_list_action_;
  PlayerAction player_action_;

  // Don't change the type of these.
  int set_volume_;
  int volume_modifier_;
  int seek_to_;
  int seek_by_;
  int play_track_at_;
  bool show_osd_;
  bool toggle_pretty_osd_;
  QString language_;
  QString log_levels_;
  QString playlist_name_;
  // Not passed on to a running instance: it's where this process logs to.
  QString log_file_;
  QString window_size_;

  QList<QUrl> urls_;

  QString import_from_;
  QString import_items_;
  bool import_quiet_;
  bool import_passwords_;
  bool skip_import_prompt_;
  QString export_settings_;
  QString import_settings_;
  bool reset_settings_;
  bool restarted_;

  QString fingerprint_filename_;
};

QDataStream &operator<<(QDataStream &s, const CommandlineOptions &a);
QDataStream &operator>>(QDataStream &s, CommandlineOptions &a);

#endif  // COMMANDLINEOPTIONS_H
