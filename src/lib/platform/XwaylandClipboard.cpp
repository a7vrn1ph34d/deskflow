/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/XwaylandClipboard.h"

#include "base/Log.h"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/extensions/Xfixes.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

namespace deskflow {

namespace {

using Clock = std::chrono::steady_clock;

// a program that pastes waits this long for Deskflow's data, a read waits
// this long for the owner (PortalClipboard gives up on its side first)
const auto kTransferTimeout = std::chrono::seconds(5);
// after Xwayland went away, try again this often (mutter starts it again on
// demand when a client connects)
const auto kReconnectDelay = std::chrono::seconds(5);

// targets that are about the selection itself, not formats of the data
const char *const kMetaTargets[] = {"TARGETS", "TIMESTAMP", "MULTIPLE", "SAVE_TARGETS", "DELETE", "INSERT_SELECTION",
                                    "INSERT_PROPERTY", "INCR"};

// X11 names for plain text, served from the UTF-8 text we hold
const char *const kTextAliases[] = {"UTF8_STRING", "STRING", "TEXT"};
const char *const kUtf8Mime = "text/plain;charset=utf-8";

std::atomic<bool> g_ioError{false};

int onXError(Display *display, XErrorEvent *event)
{
  // a requestor window that went away is normal (BadWindow on reply)
  char text[128] = {};
  XGetErrorText(display, event->error_code, text, sizeof(text));
  LOG_DEBUG("xwayland clipboard: X error %s (request %d)", text, event->request_code);
  return 0;
}

void onXIoErrorExit(Display *, void *)
{
  // Xlib would exit() the whole process; the connection is dead, so stop
  // using it and connect again later
  g_ioError = true;
}

bool setNonBlocking(int fd)
{
  const int flags = fcntl(fd, F_GETFL);
  return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

} // namespace

struct XwaylandClipboard::Impl
{
  //! data going out to a pipe (the result of read())
  struct Outgoing
  {
    int fd;
    std::string data;
    size_t sent = 0;
    bool complete = false; //!< all of the data is here, close after sending
  };

  //! a conversion we asked the owner for (read())
  struct Conversion
  {
    Atom property;
    Atom target;
    int out; //!< index-free: the pipe fd in m_outgoing
    bool incr = false;
    Clock::time_point deadline;
  };

  //! a program pastes our clipboard (SelectionRequest)
  struct Request
  {
    uint32_t serial;
    Window requestor;
    Atom selection;
    Atom target;
    Atom property;
    Time time;
    int in = -1; //!< pipe from write()
    std::string data;
    bool eof = false;
    bool done = false;
    bool ok = true;
    Clock::time_point deadline;
  };

  //! a reply too big for one property, sent in INCR chunks
  struct IncrSend
  {
    Window requestor;
    Atom property;
    Atom target;
    std::string data;
    size_t sent = 0;
    Clock::time_point deadline;
  };

  Display *display = nullptr;
  Window window = None;
  int xfixesEvent = 0;
  Atom clipboard = None;
  Atom targets = None;
  Atom timestamp = None;
  Atom incr = None;
  Atom atomType = XA_ATOM;
  Time ownedSince = CurrentTime;
  size_t chunk = 0;
  uint32_t nextProperty = 0;
  uint32_t nextSerial = 0;

  std::vector<std::string> offered; //!< what we own, as MIME types
  std::map<int, Outgoing> outgoing;
  std::vector<Conversion> conversions;
  std::map<uint32_t, Request> requests;
  std::vector<IncrSend> incrSends;
  Clock::time_point reconnectAt{};

  bool connect()
  {
    g_ioError = false;
    display = XOpenDisplay(nullptr);
    if (!display)
      return false;
    int error = 0;
    if (!XFixesQueryExtension(display, &xfixesEvent, &error)) {
      LOG_WARN("xwayland clipboard: the X server has no XFIXES");
      XCloseDisplay(display);
      display = nullptr;
      return false;
    }
    XSetErrorHandler(onXError);
    XSetIOErrorExitHandler(display, onXIoErrorExit, nullptr);
    window = XCreateSimpleWindow(display, DefaultRootWindow(display), -10, -10, 1, 1, 0, 0, 0);
    XSelectInput(display, window, PropertyChangeMask);
    XStoreName(display, window, "deskflow clipboard");
    clipboard = XInternAtom(display, "CLIPBOARD", False);
    targets = XInternAtom(display, "TARGETS", False);
    timestamp = XInternAtom(display, "TIMESTAMP", False);
    incr = XInternAtom(display, "INCR", False);
    XFixesSelectSelectionInput(
        display, window, clipboard,
        XFixesSetSelectionOwnerNotifyMask | XFixesSelectionWindowDestroyNotifyMask |
            XFixesSelectionClientCloseNotifyMask
    );
    const long maxRequest = XExtendedMaxRequestSize(display) ? XExtendedMaxRequestSize(display) : XMaxRequestSize(display);
    chunk = std::min<size_t>(static_cast<size_t>(maxRequest) * 4 - 1024, 1 << 20);
    XFlush(display);
    LOG_INFO("xwayland clipboard: connected to %s", DisplayString(display));
    return true;
  }

  void disconnect(bool dead)
  {
    if (!display)
      return;
    if (!dead)
      XCloseDisplay(display);
    // a dead connection is left alone: Xlib cannot close it safely
    display = nullptr;
    window = None;
    offered.clear();
    conversions.clear();
    for (auto &[serial, request] : requests)
      if (request.in >= 0)
        close(request.in);
    requests.clear();
    incrSends.clear();
    for (auto &[fd, out] : outgoing)
      close(fd);
    outgoing.clear();
  }

  std::string atomName(Atom atom) const
  {
    char *name = XGetAtomName(display, atom);
    std::string result = name ? name : "";
    if (name)
      XFree(name);
    return result;
  }

  //! the X server's time now (ICCCM: never own a selection at CurrentTime)
  Time serverTime()
  {
    const Atom marker = XInternAtom(display, "DESKFLOW_TIME", False);
    XChangeProperty(display, window, marker, XA_STRING, 8, PropModeAppend, nullptr, 0);
    XEvent event;
    // only this property's event: others (INCR chunks) stay queued
    XIfEvent(
        display, &event,
        [](Display *, XEvent *e, XPointer arg) -> Bool {
          return e->type == PropertyNotify && e->xproperty.atom == *reinterpret_cast<Atom *>(arg);
        },
        reinterpret_cast<XPointer>(const_cast<Atom *>(&marker))
    );
    return event.xproperty.time;
  }

  // --- reading the clipboard ------------------------------------------

  void read(const std::string &mime, int fd)
  {
    outgoing[fd] = Outgoing{fd};
    if (!display) {
      outgoing[fd].complete = true;
      return;
    }
    const Atom property = XInternAtom(display, ("DESKFLOW_SEL_" + std::to_string(nextProperty++ % 16)).c_str(), False);
    // ask under the name the owner listed (ownerTargets passes names as is)
    const Atom asked = XInternAtom(display, mime.c_str(), False);
    XConvertSelection(display, clipboard, asked, property, window, CurrentTime);
    XFlush(display);
    conversions.push_back(Conversion{property, asked, fd, false, Clock::now() + kTransferTimeout});
  }

  void finishConversion(std::vector<Conversion>::iterator it)
  {
    auto out = outgoing.find(it->out);
    if (out != outgoing.end())
      out->second.complete = true;
    XDeleteProperty(display, window, it->property);
    conversions.erase(it);
  }

  //! append the property's value to the conversion's pipe; false if it was empty
  bool takeProperty(Conversion &conversion, Atom *type = nullptr)
  {
    Atom actualType = None;
    int format = 0;
    unsigned long items = 0;
    unsigned long after = 0;
    unsigned char *value = nullptr;
    if (XGetWindowProperty(
            display, window, conversion.property, 0, 0x1fffffff, True, AnyPropertyType, &actualType, &format, &items,
            &after, &value
        ) != Success)
      return false;
    if (type)
      *type = actualType;
    const size_t bytes = items * (format == 32 ? sizeof(long) : format / 8);
    if (value && bytes && actualType != incr) {
      auto out = outgoing.find(conversion.out);
      if (out != outgoing.end())
        out->second.data.append(reinterpret_cast<const char *>(value), bytes);
    }
    if (value)
      XFree(value);
    return bytes > 0;
  }

  void selectionNotify(const XSelectionEvent &event)
  {
    auto it = std::find_if(conversions.begin(), conversions.end(), [&](const Conversion &c) {
      return c.target == event.target && (event.property == None || c.property == event.property) && !c.incr;
    });
    if (it == conversions.end())
      return;
    if (event.property == None) { // not offered
      finishConversion(it);
      return;
    }
    Atom type = None;
    takeProperty(*it, &type);
    if (type == incr) {
      // the owner sends chunks as we delete each one (deleted by takeProperty)
      it->incr = true;
      it->deadline = Clock::now() + kTransferTimeout;
      return;
    }
    finishConversion(it);
  }

  void propertyNewValue(const XPropertyEvent &event)
  {
    auto it = std::find_if(conversions.begin(), conversions.end(), [&](const Conversion &c) {
      return c.incr && c.property == event.atom;
    });
    if (it == conversions.end())
      return;
    it->deadline = Clock::now() + kTransferTimeout;
    if (!takeProperty(*it))
      finishConversion(it); // the empty chunk ends INCR
  }

  //! what the new owner offers, as MIME types (the owner's target names)
  std::vector<std::string> ownerTargets()
  {
    std::vector<std::string> result;
    const Atom property = XInternAtom(display, "DESKFLOW_TARGETS", False);
    XConvertSelection(display, clipboard, targets, property, window, CurrentTime);
    XFlush(display);
    // wait here: owners answer TARGETS at once; other events stay queued
    const auto deadline = Clock::now() + std::chrono::seconds(1);
    XEvent event;
    std::vector<XEvent> others; // answers to reads: handled after this
    bool answered = false;
    while (!answered && Clock::now() < deadline && !g_ioError) {
      while (XCheckTypedWindowEvent(display, window, SelectionNotify, &event)) {
        if (event.xselection.target == targets) {
          answered = true;
          break;
        }
        others.push_back(event);
      }
      if (!answered) {
        pollfd pfd{ConnectionNumber(display), POLLIN, 0};
        poll(&pfd, 1, 20);
      }
    }
    for (auto it = others.rbegin(); it != others.rend(); ++it)
      XPutBackEvent(display, &*it);
    if (!answered)
      return result;
    if (event.xselection.property == None)
      return result;
    Atom type = None;
    int format = 0;
    unsigned long items = 0;
    unsigned long after = 0;
    unsigned char *value = nullptr;
    if (XGetWindowProperty(
            display, window, property, 0, 4096, True, XA_ATOM, &type, &format, &items, &after, &value
        ) == Success &&
        value && format == 32) {
      const auto *atoms = reinterpret_cast<const Atom *>(value);
      std::vector<char *> names(items, nullptr);
      if (items && XGetAtomNames(display, const_cast<Atom *>(atoms), static_cast<int>(items), names.data())) {
        for (char *name : names) {
          if (!name)
            continue;
          const bool meta = std::any_of(std::begin(kMetaTargets), std::end(kMetaTargets), [name](const char *m) {
            return strcmp(m, name) == 0;
          });
          if (!meta)
            result.emplace_back(name);
          XFree(name);
        }
      }
    }
    if (value)
      XFree(value);
    return result;
  }

  // --- owning the clipboard -------------------------------------------

  void set(const std::vector<std::string> &mimeTypes)
  {
    if (!display)
      return;
    offered = mimeTypes;
    ownedSince = serverTime();
    XSetSelectionOwner(display, clipboard, window, ownedSince);
    if (XGetSelectionOwner(display, clipboard) != window)
      LOG_WARN("xwayland clipboard: could not take the clipboard");
    XFlush(display);
  }

  //! the MIME type a requested target is served from, or empty
  std::string mimeFor(const std::string &target) const
  {
    if (std::find(offered.begin(), offered.end(), target) != offered.end())
      return target;
    const bool text = std::any_of(std::begin(kTextAliases), std::end(kTextAliases), [&](const char *a) {
      return target == a;
    });
    if (text && std::find(offered.begin(), offered.end(), kUtf8Mime) != offered.end())
      return kUtf8Mime;
    return {};
  }

  void reply(Window requestor, Atom selection, Atom target, Atom property, Time time)
  {
    XEvent event{};
    event.xselection.type = SelectionNotify;
    event.xselection.requestor = requestor;
    event.xselection.selection = selection;
    event.xselection.target = target;
    event.xselection.property = property;
    event.xselection.time = time;
    XSendEvent(display, requestor, False, NoEventMask, &event);
    XFlush(display);
  }

  //! returns the serial of a transfer to ask the owner of the data for, or 0
  uint32_t selectionRequest(const XSelectionRequestEvent &event, std::string &mime)
  {
    // obsolete clients pass property None: use the target as the property
    const Atom property = event.property == None ? event.target : event.property;
    if (event.selection != clipboard || event.owner != window ||
        (event.time != CurrentTime && event.time < ownedSince)) {
      reply(event.requestor, event.selection, event.target, None, event.time);
      return 0;
    }
    if (event.target == targets) {
      std::vector<Atom> list{targets, timestamp};
      for (const auto &m : offered)
        list.push_back(XInternAtom(display, m.c_str(), False));
      if (std::find(offered.begin(), offered.end(), kUtf8Mime) != offered.end())
        for (const char *alias : kTextAliases)
          list.push_back(XInternAtom(display, alias, False));
      XChangeProperty(
          display, event.requestor, property, XA_ATOM, 32, PropModeReplace,
          reinterpret_cast<const unsigned char *>(list.data()), static_cast<int>(list.size())
      );
      reply(event.requestor, event.selection, event.target, property, event.time);
      return 0;
    }
    if (event.target == timestamp) {
      const long value = static_cast<long>(ownedSince);
      XChangeProperty(
          display, event.requestor, property, XA_INTEGER, 32, PropModeReplace,
          reinterpret_cast<const unsigned char *>(&value), 1
      );
      reply(event.requestor, event.selection, event.target, property, event.time);
      return 0;
    }
    mime = mimeFor(atomName(event.target));
    if (mime.empty()) {
      reply(event.requestor, event.selection, event.target, None, event.time);
      return 0;
    }
    const uint32_t serial = ++nextSerial;
    Request request{serial, event.requestor, event.selection, event.target, property, event.time};
    request.deadline = Clock::now() + kTransferTimeout;
    requests[serial] = std::move(request);
    return serial;
  }

  void write(uint32_t serial, int fd)
  {
    auto it = requests.find(serial);
    if (it == requests.end()) {
      close(fd);
      return;
    }
    it->second.in = fd;
  }

  void writeDone(uint32_t serial, bool ok)
  {
    auto it = requests.find(serial);
    if (it == requests.end())
      return;
    it->second.done = true;
    it->second.ok = ok;
    maybeAnswer(serial);
  }

  void maybeAnswer(uint32_t serial, bool timedOut = false)
  {
    auto it = requests.find(serial);
    if (it == requests.end())
      return;
    auto &request = it->second;
    if (!timedOut && !(request.eof && request.done))
      return;
    if (request.in >= 0)
      close(request.in);
    if (!request.eof || !request.ok) {
      reply(request.requestor, request.selection, request.target, None, request.time);
    } else if (request.data.size() <= chunk) {
      XChangeProperty(
          display, request.requestor, request.property, request.target, 8, PropModeReplace,
          reinterpret_cast<const unsigned char *>(request.data.data()), static_cast<int>(request.data.size())
      );
      reply(request.requestor, request.selection, request.target, request.property, request.time);
    } else {
      // too big for one property: announce INCR, then a chunk per deletion
      XSelectInput(display, request.requestor, PropertyChangeMask);
      const long size = static_cast<long>(request.data.size());
      XChangeProperty(
          display, request.requestor, request.property, incr, 32, PropModeReplace,
          reinterpret_cast<const unsigned char *>(&size), 1
      );
      incrSends.push_back(IncrSend{
          request.requestor, request.property, request.target, std::move(request.data), 0,
          Clock::now() + kTransferTimeout
      });
      reply(request.requestor, request.selection, request.target, request.property, request.time);
    }
    requests.erase(it);
  }

  void propertyDeleted(const XPropertyEvent &event)
  {
    auto it = std::find_if(incrSends.begin(), incrSends.end(), [&](const IncrSend &s) {
      return s.requestor == event.window && s.property == event.atom;
    });
    if (it == incrSends.end())
      return;
    const size_t n = std::min(chunk, it->data.size() - it->sent);
    XChangeProperty(
        display, it->requestor, it->property, it->target, 8, PropModeReplace,
        reinterpret_cast<const unsigned char *>(it->data.data() + it->sent), static_cast<int>(n)
    );
    XFlush(display);
    if (n == 0) { // the empty chunk was the end
      XSelectInput(display, it->requestor, NoEventMask);
      incrSends.erase(it);
      return;
    }
    it->sent += n;
    it->deadline = Clock::now() + kTransferTimeout;
  }

  // --- pipes and time --------------------------------------------------

  void pumpPipes(const std::vector<pollfd> &fds)
  {
    for (const auto &pfd : fds) {
      if (!pfd.revents)
        continue;
      if (auto out = outgoing.find(pfd.fd); out != outgoing.end()) {
        auto &o = out->second;
        while (o.sent < o.data.size()) {
          const ssize_t n = ::write(o.fd, o.data.data() + o.sent, o.data.size() - o.sent);
          if (n <= 0) {
            if (n < 0 && errno == EAGAIN)
              break;
            o.sent = o.data.size(); // reader is gone
            o.complete = true;
            break;
          }
          o.sent += static_cast<size_t>(n);
        }
        continue;
      }
      for (auto &[serial, request] : requests) {
        if (request.in != pfd.fd)
          continue;
        char buf[65536];
        for (;;) {
          const ssize_t n = ::read(request.in, buf, sizeof(buf));
          if (n > 0) {
            request.data.append(buf, static_cast<size_t>(n));
            continue;
          }
          if (n < 0 && errno == EAGAIN)
            break;
          request.eof = true; // end of data, or an error: ok decides
          close(request.in);
          request.in = -1;
          break;
        }
        if (request.eof) {
          maybeAnswer(serial);
          break; // requests changed
        }
      }
    }
    // close pipes whose data is all out
    for (auto it = outgoing.begin(); it != outgoing.end();) {
      if (it->second.complete && it->second.sent >= it->second.data.size()) {
        close(it->first);
        it = outgoing.erase(it);
      } else {
        ++it;
      }
    }
  }

  void expire()
  {
    const auto now = Clock::now();
    for (auto it = conversions.begin(); it != conversions.end();) {
      if (now >= it->deadline) {
        LOG_DEBUG("xwayland clipboard: the owner did not answer for %s", atomName(it->target).c_str());
        finishConversion(it);
        it = conversions.begin();
      } else {
        ++it;
      }
    }
    std::vector<uint32_t> late;
    for (const auto &[serial, request] : requests)
      if (now >= request.deadline)
        late.push_back(serial);
    for (auto serial : late) {
      LOG_DEBUG("xwayland clipboard: transfer %u timed out", serial);
      maybeAnswer(serial, true);
    }
    incrSends.erase(
        std::remove_if(incrSends.begin(), incrSends.end(), [now](const IncrSend &s) { return now >= s.deadline; }),
        incrSends.end()
    );
  }

  int pollTimeoutMs() const
  {
    auto next = Clock::time_point::max();
    for (const auto &c : conversions)
      next = std::min(next, c.deadline);
    for (const auto &[serial, r] : requests)
      next = std::min(next, r.deadline);
    for (const auto &s : incrSends)
      next = std::min(next, s.deadline);
    if (!display)
      next = std::min(next, reconnectAt);
    if (next == Clock::time_point::max())
      return -1;
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(next - Clock::now()).count();
    return static_cast<int>(std::clamp<long long>(ms + 1, 0, 60000));
  }
};

XwaylandClipboard::XwaylandClipboard(OwnerChanged ownerChanged, Transfer transfer)
    : m_ownerChanged{std::move(ownerChanged)},
      m_transfer{std::move(transfer)}
{
  if (pipe2(m_wake, O_CLOEXEC | O_NONBLOCK) != 0)
    m_wake[0] = m_wake[1] = -1;
  m_thread = std::thread([this] { run(); });
}

XwaylandClipboard::~XwaylandClipboard()
{
  m_quit = true;
  post([] {});
  if (m_thread.joinable())
    m_thread.join();
  for (int fd : m_wake)
    if (fd >= 0)
      close(fd);
}

bool XwaylandClipboard::isAvailable()
{
  Display *display = XOpenDisplay(nullptr);
  if (!display)
    return false;
  int event = 0;
  int error = 0;
  const bool ok = XFixesQueryExtension(display, &event, &error);
  XCloseDisplay(display);
  return ok;
}

void XwaylandClipboard::post(std::function<void()> command)
{
  {
    std::lock_guard lock{m_mutex};
    m_commands.push_back(std::move(command));
  }
  const char byte = 1;
  // a full pipe already wakes the thread, so a failed write needs nothing
  if (m_wake[1] >= 0 && ::write(m_wake[1], &byte, 1) < 0) {
  }
}

int XwaylandClipboard::read(const std::string &mimeType)
{
  int fds[2];
  if (pipe2(fds, O_CLOEXEC) != 0)
    return -1;
  setNonBlocking(fds[1]);
  post([this, mimeType, fd = fds[1]] { m_impl->read(mimeType, fd); });
  return fds[0];
}

void XwaylandClipboard::set(const std::vector<std::string> &mimeTypes)
{
  post([this, mimeTypes] { m_impl->set(mimeTypes); });
}

int XwaylandClipboard::write(uint32_t serial)
{
  int fds[2];
  if (pipe2(fds, O_CLOEXEC) != 0)
    return -1;
  setNonBlocking(fds[0]);
  post([this, serial, fd = fds[0]] { m_impl->write(serial, fd); });
  return fds[1];
}

void XwaylandClipboard::writeDone(uint32_t serial, bool ok)
{
  post([this, serial, ok] { m_impl->writeDone(serial, ok); });
}

void XwaylandClipboard::run()
{
  Impl impl;
  m_impl = &impl;
  if (!impl.connect()) {
    LOG_WARN("xwayland clipboard: cannot open the X display, trying again later");
    impl.reconnectAt = Clock::now() + kReconnectDelay;
  }

  while (!m_quit) {
    // commands from other threads
    std::vector<std::function<void()>> commands;
    {
      std::lock_guard lock{m_mutex};
      commands.swap(m_commands);
    }
    for (auto &command : commands)
      command();

    if (impl.display && g_ioError) {
      LOG_WARN("xwayland clipboard: lost the X connection (Xwayland stopped?), reconnecting later");
      impl.disconnect(true);
      impl.reconnectAt = Clock::now() + kReconnectDelay;
    }
    if (!impl.display && Clock::now() >= impl.reconnectAt) {
      if (!impl.connect())
        impl.reconnectAt = Clock::now() + kReconnectDelay;
    }

    // X events
    while (impl.display && !g_ioError && XPending(impl.display)) {
      XEvent event;
      XNextEvent(impl.display, &event);
      if (event.type == impl.xfixesEvent + XFixesSelectionNotify) {
        const auto &notify = reinterpret_cast<const XFixesSelectionNotifyEvent &>(event);
        if (notify.selection != impl.clipboard)
          continue;
        if (notify.owner == impl.window)
          m_ownerChanged(impl.offered, true);
        else if (notify.owner == None)
          m_ownerChanged({}, false);
        else
          m_ownerChanged(impl.ownerTargets(), false);
      } else if (event.type == SelectionRequest) {
        std::string mime;
        if (const uint32_t serial = impl.selectionRequest(event.xselectionrequest, mime))
          m_transfer(mime, serial);
      } else if (event.type == SelectionNotify) {
        impl.selectionNotify(event.xselection);
      } else if (event.type == SelectionClear) {
        impl.offered.clear();
      } else if (event.type == PropertyNotify) {
        if (event.xproperty.state == PropertyNewValue && event.xproperty.window == impl.window)
          impl.propertyNewValue(event.xproperty);
        else if (event.xproperty.state == PropertyDelete)
          impl.propertyDeleted(event.xproperty);
      }
    }
    if (impl.display)
      XFlush(impl.display);

    impl.expire();

    std::vector<pollfd> fds;
    fds.push_back({m_wake[0], POLLIN, 0});
    if (impl.display)
      fds.push_back({ConnectionNumber(impl.display), POLLIN, 0});
    const size_t pipesFrom = fds.size();
    for (const auto &[fd, out] : impl.outgoing)
      if (out.sent < out.data.size())
        fds.push_back({fd, POLLOUT, 0});
    for (const auto &[serial, request] : impl.requests)
      if (request.in >= 0)
        fds.push_back({request.in, POLLIN, 0});
    // data already queued by Xlib counts as ready
    const int timeout = impl.display && XQLength(impl.display) > 0 ? 0 : impl.pollTimeoutMs();
    if (poll(fds.data(), fds.size(), timeout) < 0 && errno != EINTR)
      break;
    if (fds[0].revents) {
      char buf[64];
      while (::read(m_wake[0], buf, sizeof(buf)) > 0) {
      }
    }
    impl.pumpPipes(std::vector<pollfd>(fds.begin() + static_cast<long>(pipesFrom), fds.end()));
    // outgoing pipes that were not polled (just filled): try to write now
    std::vector<pollfd> fresh;
    for (const auto &[fd, out] : impl.outgoing)
      if (out.sent < out.data.size() || out.complete)
        fresh.push_back({fd, POLLOUT, POLLOUT});
    impl.pumpPipes(fresh);
  }
  impl.disconnect(g_ioError);
  m_impl = nullptr;
}

} // namespace deskflow
