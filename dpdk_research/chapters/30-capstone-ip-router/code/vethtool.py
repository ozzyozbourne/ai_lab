#!/usr/bin/env python3
"""vethtool.py - turn TX checksum offload off on a veth (no ethtool binary here).

  python3 -I vethtool.py IFACE [on|off]

Why: a veth with tx-checksumming on hands CHECKSUM_PARTIAL packets to its
peer. An AF_PACKET socket (net_af_packet) then sees a UDP/TCP checksum field
that holds only the pseudo-header sum, the router forwards it unchanged, and
the receiving kernel drops the datagram as corrupt. Real NICs compute the
checksum on the wire, so this is a veth-only trap. This is the same
SIOCETHTOOL/ETHTOOL_STXCSUM request that `ethtool -K IFACE tx off` sends.
"""
import ctypes, fcntl, socket, struct, sys

SIOCETHTOOL, ETHTOOL_GTXCSUM, ETHTOOL_STXCSUM = 0x8946, 0x16, 0x17
iface = sys.argv[1].encode()
want = 1 if len(sys.argv) > 2 and sys.argv[2] == "on" else 0
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)

def ethtool(cmd, data=0):
    ev = ctypes.create_string_buffer(struct.pack("II", cmd, data))
    ifr = struct.pack("16sP", iface, ctypes.addressof(ev)) + bytes(16)
    fcntl.ioctl(s, SIOCETHTOOL, ifr)
    return struct.unpack("II", ev.raw[:8])[1]

before = ethtool(ETHTOOL_GTXCSUM)
ethtool(ETHTOOL_STXCSUM, want)
after = ethtool(ETHTOOL_GTXCSUM)
print(f"{sys.argv[1]}: tx-checksumming {'on' if before else 'off'} -> {'on' if after else 'off'}")
