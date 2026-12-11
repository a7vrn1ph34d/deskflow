/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "HistorySearch.h"

#include <QHash>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace deskflow::gui::clipboard {

namespace {

constexpr double kThreshold = 0.7;
constexpr int kLocation = 0;
constexpr int kDistance = 100;
constexpr int kMaxPatternLength = 32;
constexpr int kMaxTextLength = 5000; // Maccy cuts longer titles first

double bitapScore(int errors, int currentLocation, int expectedLocation, int distance, int patternLength)
{
  const double accuracy = static_cast<double>(errors) / patternLength;
  const int proximity = std::abs(expectedLocation - currentLocation);
  if (distance == 0)
    return proximity != 0 ? 1.0 : accuracy;
  return accuracy + static_cast<double>(proximity) / distance;
}

HistorySearch::Ranges rangesOf(const std::vector<bool> &matchMask)
{
  HistorySearch::Ranges ranges;
  int start = -1;
  for (int i = 0; i < static_cast<int>(matchMask.size()); ++i) {
    if (matchMask[i] && start == -1) {
      start = i;
    } else if (!matchMask[i] && start != -1) {
      ranges.append({start, i - 1});
      start = -1;
    }
  }
  if (start != -1)
    ranges.append({start, static_cast<int>(matchMask.size()) - 1});
  return ranges;
}

} // namespace

HistorySearch::Mode HistorySearch::modeFromString(const QString &mode)
{
  if (mode == QStringLiteral("exact"))
    return Mode::Exact;
  if (mode == QStringLiteral("regexp"))
    return Mode::Regexp;
  if (mode == QStringLiteral("mixed"))
    return Mode::Mixed;
  return Mode::Fuzzy;
}

std::optional<HistorySearch::FuzzyMatch> HistorySearch::fuzzy(const QString &textIn, const QString &patternIn)
{
  const QString text = textIn.left(kMaxTextLength).toLower();
  const QString pattern = patternIn.left(kMaxPatternLength).toLower();
  const int patternLen = static_cast<int>(pattern.size());
  const int textLen = static_cast<int>(text.size());
  if (patternLen == 0)
    return std::nullopt;

  QHash<QChar, uint64_t> alphabet;
  for (int i = 0; i < patternLen; ++i)
    alphabet[pattern[i]] |= uint64_t{1} << (patternLen - i - 1);

  const int expectedLocation = kLocation;
  // An exact match narrows the part of the title scanned. In fuse-swift the
  // narrowing comes from the last exact occurrence (Maccy's tests pin this
  // down: "z" in "foo bar zaz" highlights both z's); the match ranges are
  // every character of the pattern inside the scanned part.
  double currentThreshold = kThreshold;
  if (const auto lastExact = text.lastIndexOf(pattern); lastExact >= 0) {
    currentThreshold = std::min(
        bitapScore(0, static_cast<int>(lastExact), expectedLocation, kDistance, patternLen), currentThreshold
    );
  }
  std::vector<bool> matchMask(static_cast<size_t>(textLen), false);
  int bestLocation = -1;
  std::vector<uint64_t> lastBitArr;
  double finalScore = 1.0;
  int binMax = patternLen + textLen;
  const uint64_t mask = uint64_t{1} << (patternLen - 1);

  for (int i = 0; i < patternLen; ++i) {
    // how far from the expected location a match with i errors may be
    int binMin = 0;
    int binMid = binMax;
    while (binMin < binMid) {
      if (bitapScore(i, expectedLocation + binMid, expectedLocation, kDistance, patternLen) <= currentThreshold)
        binMin = binMid;
      else
        binMax = binMid;
      binMid = (binMax - binMin) / 2 + binMin;
    }
    binMax = binMid;

    int start = std::max(1, expectedLocation - binMid + 1);
    const int finish = std::min(expectedLocation + binMid, textLen) + patternLen;
    std::vector<uint64_t> bitArr(static_cast<size_t>(finish + 2), 0);
    bitArr[finish + 1] = (uint64_t{1} << i) - 1;
    const auto last = [&lastBitArr](int k) -> uint64_t {
      return k < static_cast<int>(lastBitArr.size()) ? lastBitArr[k] : 0;
    };

    for (int j = finish; j >= start; --j) {
      const int currentLocation = j - 1;
      uint64_t charMatch = 0;
      if (currentLocation < textLen) {
        charMatch = alphabet.value(text[currentLocation], 0);
        if (charMatch != 0)
          matchMask[currentLocation] = true;
      }
      bitArr[j] = ((bitArr[j + 1] << 1) | 1) & charMatch;
      if (i != 0)
        bitArr[j] |= (((last(j + 1) | last(j)) << 1) | 1) | last(j + 1);

      if ((bitArr[j] & mask) != 0) {
        finalScore = bitapScore(i, currentLocation, expectedLocation, kDistance, patternLen);
        if (finalScore <= currentThreshold) {
          currentThreshold = finalScore;
          bestLocation = currentLocation;
          if (bestLocation <= expectedLocation)
            break;
          start = std::max(1, 2 * expectedLocation - bestLocation);
        }
      }
    }

    if (bitapScore(i + 1, expectedLocation, expectedLocation, kDistance, patternLen) > currentThreshold)
      break;
    lastBitArr = std::move(bitArr);
  }

  if (bestLocation < 0)
    return std::nullopt;
  return FuzzyMatch{finalScore, rangesOf(matchMask)};
}

QList<HistorySearch::Result> HistorySearch::search(const QStringList &titles, const QString &query, Mode mode)
{
  if (query.isEmpty()) {
    QList<Result> all;
    for (int i = 0; i < titles.size(); ++i)
      all.append({i, std::nullopt, {}});
    return all;
  }
  switch (mode) {
  case Mode::Exact:
    return exact(titles, query);
  case Mode::Regexp:
    return regexp(titles, query);
  case Mode::Fuzzy:
    return fuzzyAll(titles, query);
  case Mode::Mixed:
    if (auto r = exact(titles, query); !r.isEmpty())
      return r;
    if (auto r = regexp(titles, query); !r.isEmpty())
      return r;
    return fuzzyAll(titles, query);
  }
  return {};
}

QList<HistorySearch::Result> HistorySearch::exact(const QStringList &titles, const QString &query)
{
  QList<Result> results;
  for (int i = 0; i < titles.size(); ++i) {
    if (const auto at = titles[i].indexOf(query, 0, Qt::CaseInsensitive); at >= 0)
      results.append({i, std::nullopt, {{static_cast<int>(at), static_cast<int>(at + query.size() - 1)}}});
  }
  return results;
}

QList<HistorySearch::Result> HistorySearch::regexp(const QStringList &titles, const QString &query)
{
  QList<Result> results;
  const QRegularExpression re(query);
  if (!re.isValid())
    return results;
  for (int i = 0; i < titles.size(); ++i) {
    if (const auto m = re.match(titles[i]); m.hasMatch() && m.capturedLength() > 0) {
      results.append(
          {i, std::nullopt, {{static_cast<int>(m.capturedStart()), static_cast<int>(m.capturedEnd() - 1)}}}
      );
    }
  }
  return results;
}

QList<HistorySearch::Result> HistorySearch::fuzzyAll(const QStringList &titles, const QString &query)
{
  QList<Result> results;
  for (int i = 0; i < titles.size(); ++i) {
    if (auto m = fuzzy(titles[i], query))
      results.append({i, m->score, m->ranges});
  }
  std::stable_sort(results.begin(), results.end(), [](const Result &a, const Result &b) {
    return a.score.value_or(1.0) < b.score.value_or(1.0);
  });
  return results;
}

} // namespace deskflow::gui::clipboard
