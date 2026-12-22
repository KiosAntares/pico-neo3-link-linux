# pico-edid.nix
#
# Marks the Pico Neo 3 Link as a non-desktop display so compositors stop
# treating it as a monitor and offer it for DRM lease (Monado direct mode).
#
# The headset's stock EDID carries a DisplayID 1.2 extension but no CTA-861
# block, and the kernel's non_desktop detection reads a Microsoft VSDB that
# lives in a CTA block.  So we append a second extension rather than replacing
# the existing one -- the DisplayID block holds the only 1920x3664 timing.
#
# Requires ./pico-original.bin next to this file: the headset's own EDID, read
# before any override is active,
#     sudo cp /sys/class/drm/card1-DP-3/edid ./pico-original.bin
# or edid/pico-hmd-90-72-original.bin from this repo (90 + 72 Hz).
#
# Then in configuration.nix:
#     imports = [ ./pico-edid.nix ];
#
# Adjust connector below if yours is not DP-3 (check /sys/class/drm/).

{ pkgs, ... }:

let
  connector = "DP-3";

  patchScript = pkgs.writeText "patch-edid.py" ''
    import sys

    edid = bytearray(open(sys.argv[1], "rb").read())

    assert edid[:8] == bytes([0, 255, 255, 255, 255, 255, 255, 0]), "not an EDID"
    assert len(edid) >= 256, f"expected base + 1 extension, got {len(edid)} bytes"
    edid = edid[:256]  # base block + DisplayID extension

    # CTA-861 extension block carrying the Microsoft HMD VSDB.
    cta = bytearray(128)
    cta[0] = 0x02  # CTA extension tag
    cta[1] = 0x03  # revision 3
    cta[3] = 0x00  # no native DTDs, no audio/YCbCr flags

    vsdb = bytearray([(0x03 << 5) | 21])      # vendor-specific tag, length 21
    vsdb += bytes([0x5C, 0x12, 0xCA])         # Microsoft IEEE OUI, sequential
    vsdb += bytes([0x01])                     # version 1 = HMD
    vsdb += bytes([0x00])                     # primary use case (ignored at v1)
    vsdb += bytes(16)                         # container ID

    cta[4:4 + len(vsdb)] = vsdb
    cta[2] = 4 + len(vsdb)                    # DTDs would start here; none do
    cta[127] = (-sum(cta[:127])) & 0xFF

    edid[126] = 2                             # DisplayID + CTA
    edid[127] = (-sum(edid[:127])) & 0xFF

    open(sys.argv[2], "wb").write(bytes(edid) + bytes(cta))
  '';

  picoEdid = pkgs.runCommand "pico-neo3-hmd-edid"
    { nativeBuildInputs = [ pkgs.python3 ]; } ''
      mkdir -p $out/lib/firmware/edid
      python3 ${patchScript} ${./pico-original.bin} \
        $out/lib/firmware/edid/pico-hmd.bin
    '';
in
{
  hardware.firmware = [ picoEdid ];

  boot.kernelParams = [
    "drm.edid_firmware=${connector}:edid/pico-hmd.bin"
  ];

  # Convenience: `check-pico-edid` prints the patched EDID as the kernel sees it.
  environment.systemPackages = [
    (pkgs.writeShellScriptBin "check-pico-edid" ''
      set -eu
      c=$(ls -d /sys/class/drm/card*-${connector} | head -n1)
      echo "connector: $c"
      echo "status:      $(cat "$c/status")"
      # The kernel exposes non-desktop as a connector property, not in sysfs.
      nd=$(${pkgs.drm_info}/bin/drm_info 2>/dev/null | grep -A8 'Model: Pico' | grep -o '"non-desktop".*' || true)
      echo "non-desktop: ''${nd:-not found}  <-- want = 1"
      ${pkgs.edid-decode}/bin/edid-decode "$c/edid"
    '')
  ];
}
