#!/usr/bin/env python3
"""Decode Pico HID type-3 (0x6x) reports and the HMD IPD byte from a USBPcap file."""
import struct, sys, collections
data = open(sys.argv[1], 'rb').read()
off = 24
seen = collections.OrderedDict()
ipd = collections.Counter()
while off + 16 <= len(data):
    ts, tus, incl, orig = struct.unpack_from('<IIII', data, off)
    rec = data[off + 16: off + 16 + incl]
    off += 16 + incl
    if len(rec) < 27:
        continue
    hlen = struct.unpack_from('<H', rec, 0)[0]
    ep = rec[21]
    pay = rec[hlen:]
    if ep != 0x82 or len(pay) != 64 or pay[0] != 0xAA:
        continue
    if pay[2] == 0x01:
        ipd[pay[63]] += 1
    if pay[2] >> 5 == 3:
        key = bytes(pay)
        if key not in seen:
            seen[key] = ts + tus / 1e6
for p, t in seen.items():
    f = struct.unpack_from('<12f', p, 5)
    print(f'type {p[2]:#04x} first at {t:.3f}: hex {p[:5].hex()} ...')
    print('   floats@5:', ' '.join(f'{x:+.6f}' for x in f))
    print('   bytes 53..63:', p[53:].hex())
print('HMD byte63 histogram:', {k: v for k, v in ipd.items()}, '-> IPD mm', {k: (k + 578) / 10 for k in ipd})
