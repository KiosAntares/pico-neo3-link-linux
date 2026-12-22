#!/usr/bin/env python3
"""Build the Pico Neo 3 Link EDID override with both refresh rates.

The headset's own EDID (read over I2C-over-AUX by pico-dp-probe.sh, 2026-12-22)
now advertises a single DisplayID type I timing, 1920x3664 @ 90.04 Hz (723.74
MHz). The August capture that the 72 Hz override was built from had 1920x3664 @
72.00 Hz (566.01 MHz) instead. The headset shows either, so carry both: 90 Hz
first (Monado picks the highest refresh by itself; XRT_COMPOSITOR_DESIRED_MODE
forces one), 72 Hz as the fallback. A CTA DTD cannot hold the 72 Hz mode (its
160-line vertical front porch overflows the DTD's 6-bit field), so the second
timing goes into the DisplayID data block, which has 16-bit fields.

Outputs:
  <out>-original.bin  base + DisplayID with both timings (256 bytes): drop-in
                      replacement for pico-original.bin in pico-edid.nix
  <out>.bin           that plus the CTA block with the Microsoft HMD VSDB, the
                      same patch pico-edid.nix applies (384 bytes): the override

Usage: make-pico-edid.py NEW_90HZ.bin OLD_72HZ.bin OUT_PREFIX
"""
import sys

HEADER = bytes([0, 255, 255, 255, 255, 255, 255, 0])


def type1_timings(edid):
    """(offset, 20-byte descriptor) for every DisplayID type I timing."""
    blk = edid[128:256]
    assert blk[0] == 0x70, "block 1 is not DisplayID"
    out = []
    i, end = 5, 5 + blk[2]
    while i < end and blk[i]:
        tag, ln = blk[i], blk[i + 2]
        if tag == 0x03:
            for t in range(i + 3, i + 3 + ln, 20):
                out.append((128 + t, bytes(blk[t:t + 20])))
        i += 3 + ln
    return out


def describe(d):
    pc = ((d[0] | d[1] << 8 | d[2] << 16) + 1) * 10_000
    ha = (d[4] | d[5] << 8) + 1
    hb = (d[6] | d[7] << 8) + 1
    va = (d[12] | d[13] << 8) + 1
    vb = (d[14] | d[15] << 8) + 1
    return f"{ha}x{va} @ {pc / ((ha + hb) * (va + vb)):.3f} Hz ({pc / 1e6:.2f} MHz)"


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    new = bytearray(open(sys.argv[1], "rb").read()[:256])
    old = bytes(open(sys.argv[2], "rb").read()[:256])
    prefix = sys.argv[3]
    for e in (new, old):
        assert e[:8] == HEADER and len(e) == 256 and e[126] == 1, "expected base + one DisplayID block"

    nt, ot = type1_timings(new), type1_timings(old)
    assert len(nt) == 1 and len(ot) == 1, (nt, ot)
    print("keeping :", describe(nt[0][1]))
    print("adding  :", describe(ot[0][1]))

    # Find the type I data block in the new EDID and grow it by one descriptor.
    blk = new[128:256]
    i = 5
    while blk[i] != 0x03:
        i += 3 + blk[i + 2]
    ln = blk[i + 2]
    end_data = 5 + blk[2]  # section checksum lives here
    insert_at = i + 3 + ln
    used = i + 3 + ln
    # Everything after the type I block up to the checksum must be padding.
    assert all(b == 0 for b in blk[used:end_data]), "unexpected data after the timing block"
    assert used + 20 <= end_data, "no room in the DisplayID section"
    blk[insert_at:insert_at + 20] = ot[0][1]
    blk[i + 2] = ln + 20
    blk[end_data] = (-sum(blk[1:end_data])) & 0xFF  # DisplayID section checksum
    blk[127] = (-sum(blk[:127])) & 0xFF              # EDID block checksum
    new[128:256] = blk
    assert [describe(d) for _, d in type1_timings(new)] == [describe(nt[0][1]), describe(ot[0][1])]
    open(prefix + "-original.bin", "wb").write(bytes(new))

    # Identical to pico-edid.nix's patch: append a CTA block with the HMD VSDB.
    edid = bytearray(new)
    cta = bytearray(128)
    cta[0], cta[1], cta[3] = 0x02, 0x03, 0x00
    vsdb = bytearray([(0x03 << 5) | 21]) + bytes([0x5C, 0x12, 0xCA, 0x01, 0x00]) + bytes(16)
    cta[4:4 + len(vsdb)] = vsdb
    cta[2] = 4 + len(vsdb)
    cta[127] = (-sum(cta[:127])) & 0xFF
    edid[126] = 2
    edid[127] = (-sum(edid[:127])) & 0xFF
    open(prefix + ".bin", "wb").write(bytes(edid) + bytes(cta))
    print(f"wrote {prefix}-original.bin (256 bytes) and {prefix}.bin (384 bytes)")


if __name__ == "__main__":
    main()
