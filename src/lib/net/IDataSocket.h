/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2012 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2004 Chris Schoeneman
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "arch/IArchNetwork.h"
#include "io/IStream.h"
#include "net/ISocket.h"

#include <string>

//! Data stream socket interface
/*!
This interface defines the methods common to all network sockets that
represent a full-duplex data stream.
*/
class IDataSocket : public ISocket, public deskflow::IStream
{
public:
  class ConnectionFailedInfo
  {
  public:
    explicit ConnectionFailedInfo(const char *what) : m_what(what)
    {
      // do nothing
    }
    std::string m_what;
  };

  explicit IDataSocket([[maybe_unused]] const IEventQueue *events)
  {
    // do nothing
  }

  //! @name manipulators
  //@{

  //! Connect socket
  /*!
  Attempt to connect to a remote endpoint.  This returns immediately
  and sends a connected event when successful or a connection failed
  event when it fails.  The stream acts as if shutdown for input and
  output until the stream connects.
  */
  virtual void connect(const NetworkAddress &) = 0;

  //! fork: mark the connection for low latency (DSCP EF, the default for
  //! every socket) or best effort (the clipboard data connection)
  virtual void setLowLatency(bool)
  {
    // a socket without QoS support stays as it is
  }

  //@}

  // ISocket overrides
  void close() override;
  void *getEventTarget() const override;

  virtual bool isFatal() const = 0;

  //! @name accessors
  //@{

  //! fork: kernel TCP counters for this socket (macOS only).
  /*!
  False when the platform or the socket does not support the query. For
  SecureSocket this is still the underlying TCP socket, so TLS needs no
  special case.
  */
  virtual bool getTcpConnectionInfo(IArchNetwork::TcpConnectionInfo &) const
  {
    return false;
  }

  //@}
};
