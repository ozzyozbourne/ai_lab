#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# Hand-built IEEE 1588 (PTPv2, layer 2, EtherType 0x88F7) frames.
# ptp4l is not installed here, so we play both clocks with raw sockets.
#
#   ptp_inject.py send IFACE N        send N Sync frames on IFACE
#   ptp_inject.py relay PHY TAP       test dpdk-ptp_tap_relay_sw:
#       PHY = the veth peer of the relay's af_packet port ("the network"),
#       TAP = the relay's tap interface ("where ptp4l would run").
#       Sends Sync + Follow_Up from the "network" side and a Delay_Req from
#       the tap side, captures what comes out of the relay on the other side
#       and prints the correctionField the relay added (residence time).
import socket, struct, sys, time

PTP_MCAST = b'\x01\x1b\x19\x00\x00\x00'
NAMES = {0: 'Sync', 1: 'Delay_Req', 8: 'Follow_Up', 9: 'Delay_Resp'}

def ptp(msg_type, seq, src_mac, two_step=False, origin_ns=0):
    """Ether header + 34-byte PTP common header + 10-byte timestamp."""
    flags = 0x0200 if two_step else 0          # twoStepFlag
    sec, ns = divmod(origin_ns, 10**9)
    body = struct.pack('!HIi', sec >> 32, sec & 0xffffffff, ns)
    hdr = struct.pack('!BBHBBHqI8sHHBb',
                      msg_type & 0x0f,          # transportSpecific=0 | messageType
                      2,                        # versionPTP = 2
                      34 + len(body),           # messageLength
                      0, 0,                     # domainNumber, minorSdoId
                      flags,
                      0,                        # correctionField (ns << 16)
                      0,                        # messageTypeSpecific
                      src_mac[:3] + b'\xff\xfe' + src_mac[3:],   # clockIdentity (EUI-64)
                      1,                        # portNumber
                      seq,                      # sequenceId
                      {0: 0, 1: 1, 8: 2, 9: 3}.get(msg_type, 5),  # controlField
                      0)                        # logMessageInterval
    return PTP_MCAST + src_mac + b'\x88\xf7' + hdr + body

def parse(f):
    if len(f) < 14 + 34 or f[12:14] != b'\x88\xf7':
        return None
    p = f[14:]
    mtype = p[0] & 0x0f
    corr = struct.unpack('!q', p[8:16])[0]
    seq = struct.unpack('!H', p[30:32])[0]
    return mtype, seq, corr

def sock(iface):
    s = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(0x88f7))
    s.bind((iface, 0))
    s.settimeout(0.2)
    return s

def drain(s, secs, where):
    end = time.time() + secs
    while time.time() < end:
        try:
            f, addr = s.recvfrom(2048)
        except socket.timeout:
            continue
        if addr[2] == socket.PACKET_OUTGOING:
            continue
        r = parse(f)
        if r:
            mtype, seq, corr = r
            print('  %-4s got %-9s seq=%d correctionField=%d (= %.3f us residence)'
                  % (where, NAMES.get(mtype, mtype), seq, corr, (corr >> 16) / 1000.0),
                  flush=True)

if sys.argv[1] == 'send':
    s = sock(sys.argv[2])
    mac = b'\x02\x19\x00\x00\x00\x0d'
    for i in range(int(sys.argv[3])):
        s.send(ptp(0, i, mac, origin_ns=time.time_ns()))
        time.sleep(0.05)
    print('ptp_inject.py: sent %s Sync frames on %s' % (sys.argv[3], sys.argv[2]), flush=True)
elif sys.argv[1] == 'relay':
    phy, tap = sock(sys.argv[2]), sock(sys.argv[3])
    master = b'\x02\x19\x00\x00\x00\x0a'       # "grandmaster" on the network
    slave = b'\x02\x19\x00\x00\x00\x0b'        # "ptp4l" on the tap
    for seq in range(3):
        t1 = time.time_ns()
        phy.send(ptp(0, seq, master, two_step=True))       # Sync (event)
        phy.send(ptp(8, seq, master, origin_ns=t1))        # Follow_Up carries t1
        tap.send(ptp(1, seq, slave))                       # Delay_Req (event)
        time.sleep(0.05)
    print('sent 3 x (Sync + Follow_Up) on %s and 3 x Delay_Req on %s' % (sys.argv[2], sys.argv[3]),
          flush=True)
    print('what came out of the relay:')
    # frames from the network arrive on the tap side, Delay_Req on the network side
    drain(tap, 1.0, 'TAP')
    drain(phy, 0.5, 'PHY')
