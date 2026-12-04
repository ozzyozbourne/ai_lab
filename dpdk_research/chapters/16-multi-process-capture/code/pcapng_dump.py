#!/usr/bin/env python3
"""pcapng_dump.py FILE [MAX_EPB] - print the block structure of a pcapng file.

pcapng (https://www.ietf.org/archive/id/draft-ietf-opsawg-pcapng) is a list of
blocks, each: type(4) total_length(4) body... total_length(4).
  SHB 0x0A0D0D0A section header (byte-order magic, version, options)
  IDB 0x00000001 interface description (link type, snaplen, if_name ...)
  EPB 0x00000006 enhanced packet (interface id, timestamp, caplen, origlen, data)
  ISB 0x00000005 interface statistics (ifrecv / ifdrop written at the end)
Only little-endian files are handled (that is what DPDK writes on x86).
"""
import struct
import sys

NAMES = {0x0A0D0D0A: 'SHB', 1: 'IDB', 6: 'EPB', 5: 'ISB', 3: 'SPB'}
OPT = {
    'SHB': {1: 'comment', 2: 'shb_hardware', 3: 'shb_os', 4: 'shb_userappl'},
    'IDB': {1: 'comment', 2: 'if_name', 3: 'if_description', 9: 'if_tsresol',
            11: 'if_filter', 12: 'if_os', 6: 'if_MACaddr', 8: 'if_speed',
            15: 'if_hardware'},
    'EPB': {1: 'comment', 2: 'epb_flags', 3: 'epb_hash', 6: 'epb_queue'},
    'ISB': {1: 'comment', 2: 'isb_starttime', 3: 'isb_endtime',
            4: 'isb_ifrecv', 5: 'isb_ifdrop'},
}


def options(kind, buf):
    out, off = [], 0
    while off + 4 <= len(buf):
        code, ln = struct.unpack_from('<HH', buf, off)
        if code == 0:
            break
        val = buf[off + 4:off + 4 + ln]
        name = OPT.get(kind, {}).get(code, 'opt%d' % code)
        if name in ('isb_ifrecv', 'isb_ifdrop', 'isb_starttime', 'isb_endtime') and ln == 8:
            v = str(struct.unpack('<Q', val)[0])
        elif name == 'epb_flags' and ln == 4:
            f = struct.unpack('<I', val)[0]
            v = {0: 'dir=?', 1: 'dir=in', 2: 'dir=out'}[f & 3]
        elif name in ('if_tsresol',):
            v = str(val[0])
        elif name == 'if_filter':
            v = repr(val[1:].decode(errors='replace'))
        elif name == 'if_MACaddr':
            v = val.hex(':')
        elif name in ('if_speed',) and ln == 8:
            v = str(struct.unpack('<Q', val)[0])
        elif name == 'epb_queue' and ln >= 4:
            v = str(struct.unpack_from('<I', val, 0)[0])
        else:
            v = repr(val.decode(errors='replace').rstrip('\x00\n'))
        out.append('%s=%s' % (name, v))
        off += 4 + ((ln + 3) & ~3)
    return out


def main():
    data = open(sys.argv[1], 'rb').read()
    max_epb = int(sys.argv[2]) if len(sys.argv) > 2 else 3
    off, counts, total_cap = 0, {}, 0
    while off + 12 <= len(data):
        btype, blen = struct.unpack_from('<II', data, off)
        kind = NAMES.get(btype, hex(btype))
        counts[kind] = counts.get(kind, 0) + 1
        body = data[off + 8:off + blen - 4]
        if kind == 'SHB':
            magic, major, minor = struct.unpack_from('<IHH', body, 0)
            print('SHB len=%d magic=0x%08x v%d.%d %s' % (
                blen, magic, major, minor, ' '.join(options(kind, body[16:]))))
        elif kind == 'IDB':
            link, _, snap = struct.unpack_from('<HHI', body, 0)
            print('IDB len=%d id=%d linktype=%d snaplen=%d %s' % (
                blen, counts[kind] - 1, link, snap, ' '.join(options(kind, body[8:]))))
        elif kind == 'EPB':
            ifid, th, tl, cap, orig = struct.unpack_from('<IIIII', body, 0)
            total_cap += cap
            if counts[kind] <= max_epb:
                pkt = body[20:20 + cap]
                desc = ''
                if cap >= 38 and pkt[12:14] == b'\x08\x00' and pkt[23] == 17:
                    desc = 'udp %d->%d' % struct.unpack('!HH', pkt[34:38])
                opts = options(kind, body[20 + ((cap + 3) & ~3):])
                print('EPB len=%d if=%d ts=%d caplen=%d origlen=%d %s %s' % (
                    blen, ifid, (th << 32) | tl, cap, orig, desc, ' '.join(opts)))
            elif counts[kind] == max_epb + 1:
                print('EPB ...')
        elif kind == 'ISB':
            ifid, = struct.unpack_from('<I', body, 0)
            print('ISB len=%d if=%d %s' % (blen, ifid, ' '.join(options(kind, body[12:]))))
        else:
            print('%s len=%d' % (kind, blen))
        off += blen
    print('blocks:', ', '.join('%s=%d' % kv for kv in counts.items()),
          '| file bytes=%d, captured packet bytes=%d' % (len(data), total_cap))


if __name__ == '__main__':
    main()
