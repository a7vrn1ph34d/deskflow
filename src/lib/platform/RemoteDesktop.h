/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

namespace deskflow {

/*!
fork: the session a secondary (client) computer on Wayland gets its input
devices (libei) and the clipboard from. Two implementations:
PortalRemoteDesktop (xdg-desktop-portal, asks the user once and keeps a restore
token) and MutterRemoteDesktop (GNOME's own org.gnome.Mutter.RemoteDesktop, no
dialog). Both post EIConnected / EISessionClosed to the computer.
*/
class IRemoteDesktop
{
public:
  virtual ~IRemoteDesktop() = default;

  //! Offer the computer's clipboard cache as the system clipboard (any thread)
  virtual void claimClipboard() const = 0;
};

} // namespace deskflow
