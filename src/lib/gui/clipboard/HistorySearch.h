/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// fork: clipboard history search, the same four modes as Maccy (exact,
// fuzzy, regexp, mixed). Fuzzy is the Bitap search of Fuse (fuse-swift, as
// Maccy uses it): threshold 0.7, location 0, distance 100, case-insensitive,
// results by score. Checked against Maccy's own SearchTests.

#pragma once

#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>

#include <optional>

namespace deskflow::gui::clipboard {

class HistorySearch
{
public:
  enum class Mode
  {
    Exact,
    Fuzzy,
    Regexp,
    Mixed
  };

  //! [first, last] character ranges that matched, for highlighting
  using Ranges = QList<QPair<int, int>>;

  struct Result
  {
    int index = 0;               //!< into the titles searched
    std::optional<double> score; //!< fuzzy only; lower is better
    Ranges ranges;
  };

  static Mode modeFromString(const QString &mode);

  //! Every title that matches \p query, in result order
  static QList<Result> search(const QStringList &titles, const QString &query, Mode mode);

  struct FuzzyMatch
  {
    double score = 1.0;
    Ranges ranges;
  };
  //! Fuse's Bitap match of \p pattern in \p text; nullopt when it does not match
  static std::optional<FuzzyMatch> fuzzy(const QString &text, const QString &pattern);

private:
  static QList<Result> exact(const QStringList &titles, const QString &query);
  static QList<Result> regexp(const QStringList &titles, const QString &query);
  static QList<Result> fuzzyAll(const QStringList &titles, const QString &query);
};

} // namespace deskflow::gui::clipboard
