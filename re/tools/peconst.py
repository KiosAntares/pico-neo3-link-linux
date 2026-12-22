#!/usr/bin/env python3
"""Print float/double values at virtual addresses of a PE file (no external libs)."""
import struct, sys

def sections(data):
    pe = struct.unpack_from('<I', data, 0x3c)[0]
    nsec = struct.unpack_from('<H', data, pe + 6)[0]
    optsz = struct.unpack_from('<H', data, pe + 20)[0]
    base = struct.unpack_from('<Q', data, pe + 24 + 24)[0]
    off = pe + 24 + optsz
    out = []
    for i in range(nsec):
        name, vsize, va, rawsz, rawptr = struct.unpack_from('<8sIIII', data, off + 40 * i)
        out.append((name.rstrip(b'\0').decode(), va, vsize, rawptr, rawsz))
    return base, out

def read(data, base, secs, va, n):
    rva = va - base
    for name, sva, vsz, rp, rs in secs:
        if sva <= rva < sva + max(vsz, rs):
            o = rp + (rva - sva)
            return data[o:o + n]
    return None

data = open(sys.argv[1], 'rb').read()
base, secs = sections(data)
for a in sys.argv[2:]:
    va = int(a, 16)
    b = read(data, base, secs, va, 8)
    if b is None:
        print(a, 'unmapped'); continue
    f = struct.unpack('<f', b[:4])[0]
    d = struct.unpack('<d', b)[0]
    print(f'{a}: float {f!r:<24} double {d!r}')
