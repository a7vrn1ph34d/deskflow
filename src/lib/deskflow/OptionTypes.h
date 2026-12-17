/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-FileCopyrightText: (C) 2012 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2002 Chris Schoeneman
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <cstdint>
#include <vector>

//! Option ID
/*!
Type to hold an option identifier.
*/
using OptionID = uint32_t;

//! Option Value
/*!
Type to hold an option value.
*/
using OptionValue = int32_t;

// for now, options are just pairs of integers
using OptionsList = std::vector<uint32_t>;

// macro for packing 4 character strings into 4 byte integers
#define OPTION_CODE(_s)                                                                                                \
  (static_cast<uint32_t>(static_cast<unsigned char>(_s[0]) << 24) |                                                    \
   static_cast<uint32_t>(static_cast<unsigned char>(_s[1]) << 16) |                                                    \
   static_cast<uint32_t>(static_cast<unsigned char>(_s[2]) << 8) |                                                     \
   static_cast<uint32_t>(static_cast<unsigned char>(_s[3])))

//! @name Option identifiers
//@{
static const OptionID kOptionHalfDuplexCapsLock = OPTION_CODE("HDCL");
static const OptionID kOptionHalfDuplexNumLock = OPTION_CODE("HDNL");
static const OptionID kOptionHalfDuplexScrollLock = OPTION_CODE("HDSL");
static const OptionID kOptionModifierMapForShift = OPTION_CODE("MMFS");
static const OptionID kOptionModifierMapForControl = OPTION_CODE("MMFC");
static const OptionID kOptionModifierMapForAlt = OPTION_CODE("MMFA");
static const OptionID kOptionModifierMapForAltGr = OPTION_CODE("MMFG");
static const OptionID kOptionModifierMapForMeta = OPTION_CODE("MMFM");
static const OptionID kOptionModifierMapForSuper = OPTION_CODE("MMFR");
static const OptionID kOptionHeartbeat = OPTION_CODE("HART");
static const OptionID kOptionComputerSwitchCorners = OPTION_CODE("SSCM");
static const OptionID kOptionComputerSwitchCornerSize = OPTION_CODE("SSCS");
static const OptionID kOptionComputerSwitchDelay = OPTION_CODE("SSWT");
static const OptionID kOptionComputerSwitchTwoTap = OPTION_CODE("SSTT");
static const OptionID kOptionXTestXineramaUnaware = OPTION_CODE("XTXU");
static const OptionID kOptionComputerX11WeakFocus = OPTION_CODE("SFOC");
static const OptionID kOptionRelativeMouseMoves = OPTION_CODE("MDLT");
static const OptionID kOptionWin32KeepForeground = OPTION_CODE("_KFW");
static const OptionID kOptionDefaultLockToComputerState = OPTION_CODE("LTSS");
static const OptionID kOptionDisableLockToComputer = OPTION_CODE("DLTS");
static const OptionID kOptionClipboardSharing = OPTION_CODE("CLPS");
static const OptionID kOptionClipboardSharingSize = OPTION_CODE("CLSZ");
// fork: the server's system appearance, sent when a client connects and each
// time it changes; not sent while unknown. A client that follows it
// (client/followServerAppearance) writes it to a state file, see
// deskflow/ServerAppearanceFile.h. Clients that do not know the option ignore it.
static const OptionID kOptionServerAppearance = OPTION_CODE("APPR");
// fork: the server's view of the link to this client (see Server::sampleLinkLatency), sent
// with each link status line it writes for that client, so the client's tray can draw the
// same latency card. Clients that do not know the options ignore them.
static const OptionID kOptionLinkDelay = OPTION_CODE("LKDL");   //!< delay in ms
static const OptionID kOptionLinkLevel = OPTION_CODE("LKLV");   //!< LinkLatencyLevel (0 ok, 1 slow, 2 stall)
static const OptionID kOptionLinkStallAt = OPTION_CODE("LKSA"); //!< last stall, seconds since the epoch (0: none)
static const OptionID kOptionLinkStallMs = OPTION_CODE("LKSM"); //!< length of that stall in ms
//@}

//! @name Values of kOptionServerAppearance (fork)
//@{
inline static const uint32_t kServerAppearanceUnknown = 0; //!< never sent
inline static const uint32_t kServerAppearanceLight = 1;
inline static const uint32_t kServerAppearanceDark = 2;
//@}

//! @name Computer switch corner masks
//@{
inline static const auto s_noCornerMask = 0;
inline static const auto s_topLeftCornerMask = 1 << 0;
inline static const auto s_topRightCornerMask = 1 << 1;
inline static const auto s_bottomLeftCornerMask = 1 << 2;
inline static const auto s_bottomRightCornerMask = 1 << 3;
//@}

#undef OPTION_CODE
