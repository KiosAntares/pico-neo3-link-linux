#!/usr/bin/env bash
# Decompile Pico's Windows binaries with Ghidra (from nixpkgs) into one C file each.
#
#   re/tools/decompile.sh <binary>...      e.g. re/private/bin/driver_pico_win64.dll
#
# Output: re/private/decompiled/<name>.c and <name>.log. The output is derived
# from Pico's proprietary code: it stays in re/private (gitignored) and is never
# published. Only facts read from it (protocol, constants) go into the notes.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT="$HERE/../private/decompiled"; PROJ="$(mktemp -d)"; mkdir -p "$OUT"
G=$(nix build nixpkgs#ghidra --no-link --print-out-paths | tail -1)
for b in "$@"; do
	n=$(basename "${b%.*}")
	echo "=== $n"
	"$G/bin/ghidra-analyzeHeadless" "$PROJ" "p_$n" -import "$b" -overwrite \
		-scriptPath "$HERE" -postScript DecompileAll.java "$OUT/$n.c" -deleteProject > "$OUT/$n.log" 2>&1
	grep -E 'decompiled|ERROR' "$OUT/$n.log" | head -3
done
rm -rf "$PROJ"
