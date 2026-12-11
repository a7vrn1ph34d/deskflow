/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow fork contributors
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/OSXKeyRemap.h"

#include "base/Log.h"

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/hidsystem/IOHIDEventSystemClient.h>

#include <cstdint>

namespace deskflow {

namespace {
// HID usages with the page in the upper 32 bits, as UserKeyMapping wants them
constexpr std::int64_t kCapsLock = 0x700000039;
constexpr std::int64_t kF18 = 0x70000006D;
const CFStringRef kMapKey = CFSTR("UserKeyMapping");
const CFStringRef kSrcKey = CFSTR("HIDKeyboardModifierMappingSrc");
const CFStringRef kDstKey = CFSTR("HIDKeyboardModifierMappingDst");

std::int64_t number(CFDictionaryRef entry, CFStringRef key)
{
  std::int64_t value = 0;
  if (auto n = static_cast<CFNumberRef>(CFDictionaryGetValue(entry, key));
      n && CFGetTypeID(n) == CFNumberGetTypeID()) {
    CFNumberGetValue(n, kCFNumberSInt64Type, &value);
  }
  return value;
}

bool isOurs(CFDictionaryRef entry)
{
  return number(entry, kSrcKey) == kCapsLock && number(entry, kDstKey) == kF18;
}

CFDictionaryRef makeEntry()
{
  CFNumberRef src = CFNumberCreate(nullptr, kCFNumberSInt64Type, &kCapsLock);
  CFNumberRef dst = CFNumberCreate(nullptr, kCFNumberSInt64Type, &kF18);
  const void *keys[] = {kSrcKey, kDstKey};
  const void *values[] = {src, dst};
  CFDictionaryRef entry = CFDictionaryCreate(
      nullptr, keys, values, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks
  );
  CFRelease(src);
  CFRelease(dst);
  return entry;
}
} // namespace

void setCapsLockAsF18(bool on)
{
  IOHIDEventSystemClientRef client = IOHIDEventSystemClientCreateSimpleClient(kCFAllocatorDefault);
  if (!client) {
    LOG_WARN("caps lock as F18: no HID event system client");
    return;
  }
  CFMutableArrayRef mapping = CFArrayCreateMutable(nullptr, 0, &kCFTypeArrayCallBacks);
  bool hadOurs = false;
  if (CFTypeRef current = IOHIDEventSystemClientCopyProperty(client, kMapKey)) {
    if (CFGetTypeID(current) == CFArrayGetTypeID()) {
      auto array = static_cast<CFArrayRef>(current);
      for (CFIndex i = 0; i < CFArrayGetCount(array); i++) {
        auto entry = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(array, i));
        if (CFGetTypeID(entry) == CFDictionaryGetTypeID() && isOurs(entry))
          hadOurs = true;
        else
          CFArrayAppendValue(mapping, entry);
      }
    }
    CFRelease(current);
  }
  if (hadOurs != on) {
    if (on) {
      CFDictionaryRef entry = makeEntry();
      CFArrayAppendValue(mapping, entry);
      CFRelease(entry);
    }
    if (IOHIDEventSystemClientSetProperty(client, kMapKey, mapping))
      LOG_DEBUG("caps lock as F18: %s", on ? "on" : "off");
    else
      LOG_WARN("caps lock as F18: could not %s the key mapping", on ? "set" : "clear");
  }
  CFRelease(mapping);
  CFRelease(client);
}

} // namespace deskflow
