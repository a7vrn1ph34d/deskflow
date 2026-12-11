/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork (a7vrn1ph34d)
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// fork (clipboard v2): one clipboard snapshot, described by MIME type.
//
// A copy produces one ClipboardItem holding one or more representations
// ("reps"): a MIME type and the bytes exactly as the program offered them.
// Platform code maps its own type names (UTIs on macOS, MIME on Wayland/X11)
// to the MIME types below; the protocol, the hub and the history only ever
// see MIME types, so a new format is one line in a platform table.
//
// The bytes are stored once, in the wire format sent between computers
// (see serialize()); the reps are views into it. Items are immutable and
// shared as ClipboardItemPtr.

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

class IClipboard;

namespace deskflow::mime {
inline constexpr std::string_view kText = "text/plain;charset=utf-8"; //!< UTF-8, newline LF
inline constexpr std::string_view kHtml = "text/html";                 //!< UTF-8 fragment
inline constexpr std::string_view kRtf = "text/rtf";
inline constexpr std::string_view kPng = "image/png";
inline constexpr std::string_view kJpeg = "image/jpeg";
inline constexpr std::string_view kBmp = "image/bmp"; //!< BMP file (legacy Bitmap format)

//! text/... : never dropped to fit the size limit
bool isText(std::string_view mime);
//! image/...
bool isImage(std::string_view mime);
} // namespace deskflow::mime

class ClipboardItem;
using ClipboardItemPtr = std::shared_ptr<const ClipboardItem>;

class ClipboardItem
{
public:
  enum Flags : uint32_t
  {
    kTransient = 1u << 0, //!< org.nspasteboard.TransientType etc.: stays on this computer, keep out of history
    kConcealed = 1u << 1, //!< passwords (ConcealedType, x-kde-passwordManagerHint=secret): same
    kPaste = 1u << 2,     //!< sent right before a forwarded paste key (Handy)
    //! wire only: the sender's current item, sent as the connection came up;
    //! the receiver keeps whichever of the two was copied last
    kOnConnect = 1u << 3,
  };

  struct Rep
  {
    std::string_view mime;
    std::string_view data;
  };

  //! Collects reps, richest first, then builds an item
  class Builder
  {
  public:
    Builder &add(std::string_view mime, std::string_view data);
    bool empty() const
    {
      return m_count == 0;
    }
    size_t bytes() const
    {
      return m_wire.size();
    }
    //! nullptr when no rep was added
    ClipboardItemPtr build(uint32_t flags);

  private:
    std::string m_wire = std::string(4, '\0');
    uint32_t m_count = 0;
  };

  //! Item from serialize() bytes; nullptr if malformed
  static ClipboardItemPtr parse(std::string wire, uint32_t flags);

  ClipboardItem(const ClipboardItem &) = delete;
  ClipboardItem &operator=(const ClipboardItem &) = delete;

  const std::vector<Rep> &reps() const
  {
    return m_reps;
  }
  //! The rep for \p mime, or nullptr
  const Rep *find(std::string_view mime) const;
  bool has(std::string_view mime) const
  {
    return find(mime) != nullptr;
  }

  uint32_t flags() const
  {
    return m_flags;
  }
  //! SHA-256 (32 raw bytes) of serialize(); flags are not part of it
  const std::string &hash() const
  {
    return m_hash;
  }
  //! Wire format: u32 count, then per rep u32 mime length, mime, u32 data length, data (big-endian)
  const std::string &serialize() const
  {
    return m_wire;
  }
  size_t size() const
  {
    return m_wire.size();
  }

  //! Same content with other flags
  ClipboardItemPtr withFlags(uint32_t flags) const;

  //! When it was copied, in ms since the Unix epoch: the build time for an
  //! item built here, the sender's value for one received. 0 = unknown
  //! (counts as older than any other).
  int64_t copiedAtMs() const
  {
    return m_copiedAtMs;
  }
  //! Same content and flags, copied at \p ms
  ClipboardItemPtr withCopiedAt(int64_t ms) const;

  //! \p item if it fits \p maxBytes (0 = no limit); otherwise a copy without
  //! the largest non-text reps until it fits; nullptr if even the text does
  //! not. \p dropped receives a description of what was left out.
  static ClipboardItemPtr fitWithin(ClipboardItemPtr item, size_t maxBytes, std::string *dropped = nullptr);

  //! "text/plain;charset=utf-8 12 B, image/png 2.4 MB [transient]" for diagnostics
  std::string describe() const;

  //! Conversions for the old protocol and for platforms that only speak
  //! IClipboard: Text <-> text/plain, HTML <-> text/html, Bitmap (DIB) <->
  //! image/bmp. Other reps are left out of toLegacy.
  static ClipboardItemPtr fromLegacy(const IClipboard &clipboard, uint32_t flags = 0);
  void toLegacy(IClipboard &clipboard) const;

  static std::string dibToBmp(std::string_view dib);
  static std::string bmpToDib(std::string_view bmp);

private:
  ClipboardItem() = default;
  bool index(); // fills m_reps from m_wire

  std::string m_wire;
  std::vector<Rep> m_reps;
  uint32_t m_flags = 0;
  int64_t m_copiedAtMs = 0;
  std::string m_hash;
};
