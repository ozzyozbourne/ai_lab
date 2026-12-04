#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""feature_decode.py - Chapter 24: decode virtio / vhost-user feature masks.

Usage:
  python3 -I feature_decode.py 0x950008000            # virtio feature bits
  python3 -I feature_decode.py 0x950008000 0xd50008000  # decode both + diff
  python3 -I feature_decode.py --proto 0x10009         # vhost-user protocol bits
  python3 -I feature_decode.py --log vhost.log         # find masks in a log

Bit numbers come from the DPDK 26.11 tree:
  drivers/net/virtio/virtio.h, lib/vhost/rte_vhost.h, lib/vhost/vhost.h
and from the virtio 1.2 specification (section 6 "Reserved Feature Bits").
"""
import re
import sys

VIRTIO_BITS = {
    0: ("VIRTIO_NET_F_CSUM", "device handles packets with partial checksum (TX csum offload)"),
    1: ("VIRTIO_NET_F_GUEST_CSUM", "driver handles packets with partial checksum"),
    2: ("VIRTIO_NET_F_CTRL_GUEST_OFFLOADS", "control channel offload reconfiguration"),
    3: ("VIRTIO_NET_F_MTU", "device reports a maximum MTU"),
    5: ("VIRTIO_NET_F_MAC", "device has given a MAC address"),
    6: ("VIRTIO_NET_F_GSO", "legacy: any GSO type"),
    7: ("VIRTIO_NET_F_GUEST_TSO4", "driver can receive TSOv4"),
    8: ("VIRTIO_NET_F_GUEST_TSO6", "driver can receive TSOv6"),
    9: ("VIRTIO_NET_F_GUEST_ECN", "driver can receive TSO with ECN"),
    10: ("VIRTIO_NET_F_GUEST_UFO", "driver can receive UFO"),
    11: ("VIRTIO_NET_F_HOST_TSO4", "device can receive TSOv4 (TX TSO)"),
    12: ("VIRTIO_NET_F_HOST_TSO6", "device can receive TSOv6"),
    13: ("VIRTIO_NET_F_HOST_ECN", "device can receive TSO with ECN"),
    14: ("VIRTIO_NET_F_HOST_UFO", "device can receive UFO"),
    15: ("VIRTIO_NET_F_MRG_RXBUF", "driver can merge receive buffers (big packets span descriptors)"),
    16: ("VIRTIO_NET_F_STATUS", "config space has a link status field"),
    17: ("VIRTIO_NET_F_CTRL_VQ", "control virtqueue present"),
    18: ("VIRTIO_NET_F_CTRL_RX", "control channel RX mode (promisc/allmulti)"),
    19: ("VIRTIO_NET_F_CTRL_VLAN", "control channel VLAN filtering"),
    20: ("VIRTIO_NET_F_CTRL_RX_EXTRA", "extra RX mode control"),
    21: ("VIRTIO_NET_F_GUEST_ANNOUNCE", "driver can send gratuitous packets"),
    22: ("VIRTIO_NET_F_MQ", "multiqueue with automatic receive steering"),
    23: ("VIRTIO_NET_F_CTRL_MAC_ADDR", "set MAC address through control channel"),
    24: ("VIRTIO_F_NOTIFY_ON_EMPTY", "legacy: interrupt when ring empties"),
    26: ("VHOST_F_LOG_ALL", "vhost: log all writes (dirty pages, live migration)"),
    27: ("VIRTIO_F_ANY_LAYOUT", "legacy: header may share a descriptor with data"),
    28: ("VIRTIO_RING_F_INDIRECT_DESC", "indirect descriptor tables"),
    29: ("VIRTIO_RING_F_EVENT_IDX", "used_event/avail_event notification suppression"),
    30: ("VHOST_USER_F_PROTOCOL_FEATURES", "vhost-user: protocol feature negotiation (not a virtio bit)"),
    32: ("VIRTIO_F_VERSION_1", "virtio 1.0+ (modern, little-endian) device"),
    33: ("VIRTIO_F_IOMMU_PLATFORM", "device sits behind an IOMMU (addresses are IOVAs)"),
    34: ("VIRTIO_F_RING_PACKED", "packed virtqueue layout (virtio 1.1)"),
    35: ("VIRTIO_F_IN_ORDER", "buffers are used in the order they were made available"),
    36: ("VIRTIO_F_ORDER_PLATFORM", "platform memory ordering needed (real hardware)"),
    37: ("VIRTIO_F_SR_IOV", "device supports SR-IOV"),
    38: ("VIRTIO_F_NOTIFICATION_DATA", "driver passes extra data in notifications"),
    54: ("VIRTIO_NET_F_GUEST_USO4", "driver can receive USO over IPv4"),
    55: ("VIRTIO_NET_F_GUEST_USO6", "driver can receive USO over IPv6"),
    56: ("VIRTIO_NET_F_HOST_USO", "device can receive USO"),
    57: ("VIRTIO_NET_F_HASH_REPORT", "device reports the RSS hash value"),
    60: ("VIRTIO_NET_F_RSS", "device supports RSS steering"),
    61: ("VIRTIO_NET_F_RSC_EXT", "extended coalescing info"),
    62: ("VIRTIO_NET_F_STANDBY", "failover standby device"),
    63: ("VIRTIO_NET_F_SPEED_DUPLEX", "device reports speed and duplex"),
}

PROTO_BITS = {
    0: ("VHOST_USER_PROTOCOL_F_MQ", "multiple queue pairs"),
    1: ("VHOST_USER_PROTOCOL_F_LOG_SHMFD", "dirty log passed as a shared-memory fd"),
    2: ("VHOST_USER_PROTOCOL_F_RARP", "send RARP after migration"),
    3: ("VHOST_USER_PROTOCOL_F_REPLY_ACK", "back-end acknowledges each message"),
    4: ("VHOST_USER_PROTOCOL_F_NET_MTU", "front-end sets the MTU"),
    5: ("VHOST_USER_PROTOCOL_F_BACKEND_REQ", "back-end can send requests on its own channel"),
    6: ("VHOST_USER_PROTOCOL_F_CROSS_ENDIAN", "cross-endian legacy devices"),
    7: ("VHOST_USER_PROTOCOL_F_CRYPTO_SESSION", "crypto session messages"),
    8: ("VHOST_USER_PROTOCOL_F_PAGEFAULT", "postcopy migration (userfaultfd)"),
    9: ("VHOST_USER_PROTOCOL_F_CONFIG", "device config space access"),
    10: ("VHOST_USER_PROTOCOL_F_BACKEND_SEND_FD", "back-end requests may carry fds"),
    11: ("VHOST_USER_PROTOCOL_F_HOST_NOTIFIER", "host notifier (vDPA doorbell) areas"),
    12: ("VHOST_USER_PROTOCOL_F_INFLIGHT_SHMFD", "in-flight descriptor tracking (reconnect)"),
    13: ("VHOST_USER_PROTOCOL_F_RESET_DEVICE", "device reset message"),
    15: ("VHOST_USER_PROTOCOL_F_CONFIGURE_MEM_SLOTS", "add/remove memory regions one by one"),
    16: ("VHOST_USER_PROTOCOL_F_STATUS", "SET_STATUS / GET_STATUS messages"),
}


def bits(mask):
    return [b for b in range(64) if mask >> b & 1]


def decode(mask, table, title):
    print(f"{title} 0x{mask:x}  ({len(bits(mask))} bits set)")
    for b in bits(mask):
        name, desc = table.get(b, (f"(bit {b}: not in table)", ""))
        print(f"  bit {b:2d}  0x{1 << b:016x}  {name:40s} {desc}")


def main(argv):
    table, title = VIRTIO_BITS, "virtio features"
    if argv and argv[0] == "--proto":
        table, title = PROTO_BITS, "vhost-user protocol features"
        argv = argv[1:]
    if argv and argv[0] == "--log":
        text = open(argv[1], encoding="utf-8", errors="replace").read()
        for m in re.finditer(r"negotiated (Virtio|Vhost-user protocol) features: (0x[0-9a-fA-F]+)", text):
            kind, val = m.group(1), int(m.group(2), 16)
            if kind == "Virtio":
                decode(val, VIRTIO_BITS, "log: virtio features")
            else:
                decode(val, PROTO_BITS, "log: vhost-user protocol features")
        return 0
    if not argv:
        print(__doc__)
        return 1
    masks = [int(a, 16) for a in argv]
    for m in masks:
        decode(m, table, title)
    if len(masks) == 2:
        a, b = masks
        print(f"diff: only in 0x{a:x}: {[table.get(x, ('bit %d' % x,))[0] for x in bits(a & ~b)]}")
        print(f"      only in 0x{b:x}: {[table.get(x, ('bit %d' % x,))[0] for x in bits(b & ~a)]}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
