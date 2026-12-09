Fork build of Deskflow 1.27.0 with low-latency QoS on every connection
(server accept and client connect):

- IPv4 `IP_TOS` 0xB8 / IPv6 `IPV6_TCLASS` 0xB8 (DSCP EF)
- macOS: `SO_NET_SERVICE_TYPE` = `NET_SERVICE_TYPE_RV` (Wi-Fi WMM AC_VI)

Failures are only logged; the connection carries on best effort.

macOS arm64 only, signed ad hoc (no Developer ID, not notarised).
Not an official Deskflow release.
