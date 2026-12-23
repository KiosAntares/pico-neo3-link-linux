#!/usr/bin/env bash
# Bring up the Pico Neo 3 Link on Monado, or check why it will not come up.
#
#   ./pico-vr.sh check    what is and is not ready
#   ./pico-vr.sh build    fetch Monado, add the driver, build it
#   ./pico-vr.sh run      full session: image in the headset + live pose readout
#   ./pico-vr.sh serve    runtime up, no app: launch your own game against it
#   ./pico-vr.sh pose     live pose readout only, no Monado
#   ./pico-vr.sh stop     kill a stray monado-service and restore wivrn
#
# `run` stops the wivrn user service (it contends for Monado's IPC socket) and
# restarts it on exit, including on Ctrl-C.
#
# Two builds exist side by side. The default is Monado main with the driver as
# patches (monado/patches/*.patch, applied as git commits).
# PICO_MONADO=legacy selects Monado 25.1.0 with monado/pico/, the older driver
# that still has the experiment switches (PICO_PREDICT, PICO_GYRO, ...).

set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(dirname "$HERE")"
ROOT="${PICO_MONADO_DIR:-$HOME/.cache/pico-monado}"
FLAVOR="${PICO_MONADO:-main}"
case "$FLAVOR" in
	main) SRC="$ROOT/monado-main" ;;
	legacy) SRC="$ROOT/monado" ;;
	*) echo "PICO_MONADO must be 'main' or 'legacy', not '$FLAVOR'" >&2; exit 2 ;;
esac
PATCHES="$REPO/monado/patches"
MONADO_GIT="https://gitlab.freedesktop.org/monado/monado.git"
# PICO_MONADO_BUILD runs any other Monado build for check/run/serve.
BUILD="${PICO_MONADO_BUILD:-$SRC/build}"
LOG="$ROOT/logs"
mkdir -p "$LOG"

red()  { printf '\033[31m%s\033[0m\n' "$*"; }
grn()  { printf '\033[32m%s\033[0m\n' "$*"; }
ylw()  { printf '\033[33m%s\033[0m\n' "$*"; }
bold() { printf '\033[1m%s\033[0m\n' "$*"; }
ok()   { printf '  \033[32m[ok]\033[0m   %s\n' "$*"; }
bad()  { printf '  \033[31m[FAIL]\033[0m %s\n' "$*"; }
warn() { printf '  \033[33m[warn]\033[0m %s\n' "$*"; }

find_hidraw() {
	local d
	for d in /sys/class/hidraw/hidraw*; do
		[ -e "$d/device/uevent" ] || continue
		if grep -q "HID_ID=0003:00002D40:00000016" "$d/device/uevent" 2>/dev/null; then
			echo "/dev/$(basename "$d")"
			return 0
		fi
	done
	return 1
}

# The lens model needs the IPD stop: the lenses move with the slider, and the
# headset reports the stops as 57.4 / 63.4 / 69.4 mm. adb (the headset's second
# USB port, 2d40:00b7) gives the live sensor value.
detect_ipd() {
	# The driver reads the IPD from the headset itself (HMD report byte 63, as
	# Pico's Windows driver). adb is only a fallback for when that report is late,
	# and only the legacy driver takes one.
	[ "$FLAVOR" = legacy ] || return 0
	if [ -n "${PICO_IPD_MM:-}" ]; then
		ok "IPD ${PICO_IPD_MM} mm forced by PICO_IPD_MM (overrides the headset)"
		export PICO_IPD_MM
		return
	fi
	local raw
	local -a adb=(adb)
	command -v adb >/dev/null 2>&1 || adb=(nix shell nixpkgs#android-tools --command adb)
	# Without PICO_ADB_SERIAL adb talks to the only device it sees, if there is one.
	[ -n "${PICO_ADB_SERIAL:-}" ] && adb+=(-s "$PICO_ADB_SERIAL")
	raw=$(timeout 60 "${adb[@]}" shell getprop sys.pxr.ipd.distance.value 2>/dev/null | tr -d '\r')
	if [[ "$raw" =~ ^[0-9]+(\.[0-9]+)?$ ]]; then
		export PICO_IPD_FALLBACK_MM="$raw"
		ok "IPD fallback $raw mm over adb (the headset's own report wins when it arrives)"
	else
		warn "no IPD over adb; the driver relies on the headset's report (63.4 mm if none)"
	fi
}

# The headset's DRM connector (e.g. DP-3): PICO_DP_CONNECTOR if set, else the
# connected DisplayPort connector whose EDID names Pico.
find_connector() {
	if [ -n "${PICO_DP_CONNECTOR:-}" ]; then
		echo "$PICO_DP_CONNECTOR"
		return 0
	fi
	local c
	for c in /sys/class/drm/card*-DP-*; do
		[ "$(cat "$c/status" 2>/dev/null)" = "connected" ] || continue
		# On stdin: given the path, grep reads nothing from a sysfs file of size 0.
		if grep -qai "pico" <"$c/edid" 2>/dev/null; then
			basename "$c" | sed 's/^card[0-9]*-//'
			return 0
		fi
	done
	return 1
}

find_hello_xr() {
	command -v hello_xr 2>/dev/null && return 0
	# From the nixpkgs the build's dev shell uses: an older hello_xr brings an
	# older glibc, and the runtime library then fails to load (GLIBC_2.xx not found).
	local p
	if command -v nix >/dev/null; then
		p=$(nix build --no-link --print-out-paths nixpkgs#openxr-loader 2>/dev/null)
		[ -n "$p" ] && [ -x "$p/bin/hello_xr" ] && { echo "$p/bin/hello_xr"; return 0; }
	fi
	for p in /nix/store/*openxr-loader*/bin/hello_xr; do
		[ -x "$p" ] && { echo "$p"; return 0; }
	done
	return 1
}

# ---------------------------------------------------------------- check ----
do_check() {
	local fail=0
	bold "Pico Neo 3 Link readiness"

	local hid
	if hid=$(find_hidraw); then
		ok "headset HID interface: $hid"
		[ -w "$hid" ] && ok "writable (no root needed)" || { bad "$hid not writable"; fail=1; }
	else
		bad "no Pico headset found (USB 2d40:0016) — plugged in and powered on?"
		fail=1
	fi

	# DisplayPort: must be connected AND not claimed by the desktop.
	local conn=""
	if conn=$(find_connector) &&
		[ "$(cat /sys/class/drm/card*-"$conn"/status 2>/dev/null | head -1)" = "connected" ]; then
		ok "DisplayPort connected: $conn"
	else
		conn=""
		# USB stays up when the headset sleeps; DP does not. Without DP, Monado
		# falls back to a desktop window instead of the headset.
		bad "headset DisplayPort is not connected — asleep or still booting?"
		warn "wake it (power button, or put it on) and wait for its display to come up"
		fail=1
	fi

	if [ -n "$conn" ] && command -v hyprctl >/dev/null 2>&1; then
		if hyprctl monitors 2>/dev/null | grep -q "Monitor $conn "; then
			bad "$conn is still a desktop monitor — the EDID override is not active"
			warn "check the drm.edid_firmware kernel parameter and reboot; see docs/linux-setup.md"
			fail=1
		else
			ok "$conn is not a desktop monitor (EDID override active, leasable)"
		fi
	fi

	if [ -x "$BUILD/src/xrt/targets/service/monado-service" ]; then
		ok "Monado built with the Pico driver (${PICO_MONADO_BUILD:+custom, }$FLAVOR): $BUILD"
		# The build links against store paths from a dev shell, which a
		# nix-collect-garbage can delete out from under it.
		local f missing=0
		for f in "$BUILD/src/xrt/targets/service/monado-service" \
		         "$BUILD/src/xrt/targets/openxr/libopenxr_monado.so"; do
			ldd "$f" 2>/dev/null | grep -q "not found" && missing=1
		done
		if [ $missing -eq 1 ]; then
			bad "the build's libraries are gone (garbage-collected?) — run: ${PICO_MONADO:+PICO_MONADO=$PICO_MONADO }$0 build"
			fail=1
		fi
	else
		bad "no Monado build at $BUILD — run: ${PICO_MONADO:+PICO_MONADO=$PICO_MONADO }$0 build"
		fail=1
	fi

	if find_hello_xr >/dev/null; then
		ok "hello_xr: $(find_hello_xr)"
	else
		warn "hello_xr not found; 'run' needs it (nix shell nixpkgs#openxr-loader)"
	fi

	if [ "$(systemctl --user is-active wivrn 2>/dev/null)" = "active" ]; then
		warn "wivrn is running; 'run' will stop it and restart it afterwards"
	fi

	echo
	[ $fail -eq 0 ] && grn "ready" || red "not ready — fix the FAIL lines above"
	return $fail
}

# ---------------------------------------------------------------- build ----
# Monado 25.1.0 from nixpkgs with monado/pico/ grafted in.
prepare_legacy() {
	if [ ! -d "$SRC" ]; then
		bold "fetching Monado 25.1.0 source"
		nix build nixpkgs#monado.src -o "$ROOT/src-link" || return 1
		mkdir -p "$SRC"
		cp -a "$(readlink -f "$ROOT/src-link")/." "$SRC/" || return 1
		chmod -R u+w "$SRC"
	else
		ok "source already at $SRC"
	fi

	bold "grafting the Pico driver in"
	python3 "$REPO/monado/apply-to-monado.py" "$SRC" || return 1
}

# Monado main at monado/patches/BASE with the patches as commits on branch
# pico-neo3. The patch series last applied is remembered, so a newer series in
# the repo replaces it, but commits or edits made by hand in the checkout are
# never thrown away: then the checkout is built as it is.
prepare_main() {
	command -v git >/dev/null || { red "git not found"; return 1; }
	local base want have="" marker="$SRC/.git/pico-applied"
	base=$(tr -d '[:space:]' <"$PATCHES/BASE") || return 1

	local fresh=0
	if [ ! -d "$SRC/.git" ]; then
		bold "cloning Monado (blobless, a few minutes)"
		git clone -q --filter=blob:none --no-checkout "$MONADO_GIT" "$SRC" || return 1
		fresh=1
	fi
	local -a g=(git -C "$SRC")
	if ! "${g[@]}" cat-file -e "$base^{commit}" 2>/dev/null; then
		bold "fetching Monado (base $base not in the checkout yet)"
		"${g[@]}" fetch -q origin || return 1
	fi
	[ $fresh -eq 1 ] && { "${g[@]}" checkout -q -B pico-neo3 "$base" || return 1; }

	want=$(cat "$PATCHES"/*.patch | "${g[@]}" patch-id --stable | cut -d' ' -f1)
	if "${g[@]}" rev-parse -q --verify refs/heads/pico-neo3 >/dev/null; then
		have=$("${g[@]}" format-patch --stdout "$base..pico-neo3" | "${g[@]}" patch-id --stable | cut -d' ' -f1)
	fi

	if [ -n "$have" ] && [ "$have" = "$want" ]; then
		ok "driver patches already applied (branch pico-neo3)"
	elif [ -n "$have" ] && { [ ! -f "$marker" ] || [ "$have" != "$(cat "$marker")" ]; }; then
		warn "branch pico-neo3 in $SRC differs from monado/patches/*.patch and was changed"
		warn "by hand; building it as it is (re-export: git format-patch $base..pico-neo3)"
		"${g[@]}" checkout -q pico-neo3 || return 1
		return 0
	elif [ -n "$have" ] && [ -n "$("${g[@]}" status --porcelain --untracked-files=no)" ]; then
		warn "uncommitted changes in $SRC; not applying the newer patches, building as it is"
		return 0
	else
		bold "applying the driver patches onto Monado ${base:0:8}"
		local -a id=()
		"${g[@]}" config user.email >/dev/null || id=(-c user.name=pico-vr.sh -c user.email=pico-vr.sh@localhost)
		"${g[@]}" checkout -q -B pico-neo3 "$base" || return 1
		if ! "${g[@]}" "${id[@]}" am -q "$PATCHES"/*.patch; then
			"${g[@]}" am --abort
			red "the patches do not apply onto $base"
			return 1
		fi
	fi
	"${g[@]}" checkout -q pico-neo3 || return 1
	echo "$want" >"$marker"
}

do_build() {
	if [ -n "${PICO_MONADO_BUILD:-}" ]; then
		red "PICO_MONADO_BUILD is set: build that tree yourself; 'build' manages only $SRC"
		return 1
	fi
	command -v nix >/dev/null || { red "nix not found"; return 1; }
	mkdir -p "$ROOT"

	local build_type
	if [ "$FLAVOR" = main ]; then
		prepare_main || return 1
		build_type=RelWithDebInfo
	else
		prepare_legacy || return 1
		build_type=Release
	fi

	# A build whose toolchain was garbage-collected cannot be reconfigured.
	if [ -f "$BUILD/CMakeCache.txt" ]; then
		local cc
		cc=$(sed -n 's/^CMAKE_C_COMPILER:[A-Z]*=//p' "$BUILD/CMakeCache.txt")
		if [ -n "$cc" ] && [ ! -e "$cc" ]; then
			warn "stale build (its toolchain is gone from the store), starting clean"
			rm -rf "$BUILD"
		fi
	fi

	# --profile makes the dev shell a GC root, so garbage collection cannot
	# delete the libraries the build links against.
	bold "building (this takes a few minutes the first time)"
	nix develop nixpkgs#monado --profile "$ROOT/devshell" --command bash -c \
		"cmake -S '$SRC' -B '$BUILD' -DCMAKE_BUILD_TYPE=$build_type && \
		 cmake --build '$BUILD' -j$(nproc)" 2>&1 | tail -20
	[ -x "$BUILD/src/xrt/targets/service/monado-service" ] \
		&& grn "built: $BUILD" || { red "build failed"; return 1; }
}

# The generated runtime json hardcodes absolute paths, so it breaks if the
# build tree is ever moved. Repair it rather than making the user rebuild.
ensure_runtime_json() {
	local j="$BUILD/openxr_monado-dev.json"
	[ -f "$j" ] || return 1
	python3 - "$j" "$BUILD" <<-'PY'
	import glob, json, os, sys
	path, build = sys.argv[1], sys.argv[2]
	d = json.load(open(path))
	rt = d["runtime"]
	want = {"library_path": f"{build}/src/xrt/targets/openxr/libopenxr_monado.so"}
	libmonado = sorted(glob.glob(f"{build}/src/xrt/targets/libmonado/libmonado.so.*.*.*"))
	if libmonado:
	    want["MND_libmonado_path"] = libmonado[-1]
	changed = False
	for k, v in want.items():
	    if k in rt and rt[k] != v and os.path.exists(v):
	        rt[k] = v
	        changed = True
	if changed:
	    json.dump(d, open(path, "w"), indent=4)
	    print("  repaired stale paths in openxr_monado-dev.json")
	PY
}

# ----------------------------------------------------------------- stop ----
WIVRN_WAS_ACTIVE=0
XRPID=""
FIFO=""

# monado-service does not exit promptly on SIGTERM, and starting a second one
# while the first is still dying fails with XRT_ERROR_IPC_SERVICE_ALREADY_RUNNING.
# So always wait for it to actually be gone, escalating if needed.
kill_monado() {
	local i pid
	pgrep -x monado-service >/dev/null || return 0
	pkill -x -TERM monado-service 2>/dev/null
	for i in $(seq 1 20); do
		pgrep -x monado-service >/dev/null || return 0
		sleep 0.25
	done
	pkill -x -KILL monado-service 2>/dev/null
	for i in $(seq 1 20); do
		pgrep -x monado-service >/dev/null || return 0
		sleep 0.25
	done
	return 1
}

cleanup() {
	echo
	bold "cleaning up"
	if [ -n "$XRPID" ] && kill -0 "$XRPID" 2>/dev/null; then
		kill "$XRPID" 2>/dev/null
		wait "$XRPID" 2>/dev/null
		ok "hello_xr stopped"
	fi
	exec 9>&- 2>/dev/null || true
	[ -n "$FIFO" ] && rm -f "$FIFO"
	kill_monado && ok "monado-service stopped" || warn "monado-service would not die"
	if [ "$WIVRN_WAS_ACTIVE" = "1" ]; then
		systemctl --user start wivrn 2>/dev/null
		ok "wivrn restarted ($(systemctl --user is-active wivrn))"
	fi
}

do_stop() { WIVRN_WAS_ACTIVE=1; cleanup; }

# Wait for the driver to claim the headset and the compositor to take DP-3.
# After power-on or entering DP mode the headset connects, drops and re-trains
# its DP link for a while. Starting Monado inside that window gets a desktop
# window instead of the headset, so wait until the link has held for 5 s.
wait_for_dp() {
	local conn i stable=0 said=0
	for i in $(seq 1 240); do
		# find_connector only finds a connected connector unless PICO_DP_CONNECTOR is set.
		if conn=$(find_connector) &&
			[ "$(cat /sys/class/drm/card*-"$conn"/status 2>/dev/null | head -1)" = connected ]; then
			stable=$((stable + 1))
			if [ $stable -ge 10 ]; then
				ok "headset DP link on $conn up and stable"
				return 0
			fi
		else
			stable=0
			if [ $said -eq 0 ]; then
				warn "waiting for the headset's DP link (headset on, DP mode)..."
				said=1
			fi
		fi
		sleep 0.5
	done
	bad "the headset's DP link never came up${PICO_DP_CONNECTOR:+ on $PICO_DP_CONNECTOR}"
	return 1
}

wait_for_headset() {
	local svclog="$1" i opened=0 leased=0 nolease=0
	for i in $(seq 1 60); do
		grep -q "Opened Pico Neo 3 Link" "$svclog" 2>/dev/null && opened=1
		grep -q "_lease_connector_done" "$svclog" 2>/dev/null && leased=1
		# Monado falls back to a desktop window rather than failing.
		grep -q "Found no connectors available for direct mode" "$svclog" 2>/dev/null && nolease=1
		[ $opened -eq 1 ] && [ $leased -eq 1 ] && break
		[ $nolease -eq 1 ] && break
		pgrep -x monado-service >/dev/null || break
		sleep 0.5
	done

	[ $opened -eq 1 ] && ok "driver opened the headset" || bad "driver never opened the headset"
	[ $leased -eq 1 ] && ok "compositor leased the display" || bad "display was never leased"
	if [ $nolease -eq 1 ]; then
		warn "the compositor offered no headset display for lease. After power-on the"
		warn "headset drops and re-trains its DP link for a while; wait ~30s and retry."
	fi
	if [ $opened -ne 1 ] || [ $leased -ne 1 ]; then
		[ $opened -eq 1 ] && [ $nolease -eq 1 ] && return 2
		red "startup failed — last lines of $svclog:"; tail -15 "$svclog"; return 1
	fi
}

# ------------------------------------------------------------------ run ----
do_run() {
	do_check || { red "aborting"; return 1; }
	local hello
	hello=$(find_hello_xr) || { red "hello_xr not found"; return 1; }
	ensure_runtime_json

	if [ "$(systemctl --user is-active wivrn 2>/dev/null)" = "active" ]; then
		WIVRN_WAS_ACTIVE=1
		systemctl --user stop wivrn && ok "stopped wivrn (restored on exit)"
	fi

	# A leftover instance makes the new one fail with ALREADY_RUNNING.
	if pgrep -x monado-service >/dev/null; then
		warn "a monado-service was already running; stopping it first"
		kill_monado || { red "could not stop the existing monado-service"; return 1; }
	fi
	trap cleanup EXIT INT TERM
	detect_ipd

	wait_for_dp || return 1
	local svclog="$LOG/monado-$(date +%H%M%S).log"
	bold "starting monado-service  ($svclog)"
	XRT_NO_STDIN=1 PICO_LOG=debug \
		"$BUILD/src/xrt/targets/service/monado-service" </dev/null >"$svclog" 2>&1 &

	wait_for_headset "$svclog" || { red "startup failed — see $svclog"; return 1; }

	echo
	grn "======================================================="
	grn "  READY — put the headset on now."
	grn "  You should see the hello_xr scene."
	grn "  Move your head: the numbers below must change."
	grn "  Press Ctrl-C when you are done."
	grn "======================================================="
	echo

	# hello_xr shuts down on "any key", so it must not see EOF on stdin.
	# A fifo held open read-write blocks its reads forever without a helper process.
	FIFO="$ROOT/.helloxr-stdin"
	rm -f "$FIFO"; mkfifo "$FIFO" || { red "could not create $FIFO"; return 1; }
	exec 9<>"$FIFO"

	local xrlog="$LOG/helloxr-$(date +%H%M%S).log"
	XR_RUNTIME_JSON="$BUILD/openxr_monado-dev.json" "$hello" -g Vulkan2 <"$FIFO" >"$xrlog" 2>&1 &
	XRPID=$!
	sleep 3
	kill -0 "$XRPID" 2>/dev/null || { red "hello_xr died — see $xrlog"; tail -15 "$xrlog"; return 1; }
	ok "hello_xr running — the scene should be visible in the headset"

	# The driver already sent the wake reports, so do not send them again.
	python3 "$HERE/pico-pose-monitor.py" --no-wake
}

# ---------------------------------------------------------------- serve ----
# Bring the headset up and leave it up, so any OpenXR app can attach.
do_serve() {
	do_check || { red "aborting"; return 1; }
	ensure_runtime_json

	if [ "$(systemctl --user is-active wivrn 2>/dev/null)" = "active" ]; then
		WIVRN_WAS_ACTIVE=1
		systemctl --user stop wivrn && ok "stopped wivrn (restored on exit)"
	fi
	if pgrep -x monado-service >/dev/null; then
		warn "a monado-service was already running; stopping it first"
		kill_monado || { red "could not stop it"; return 1; }
	fi
	trap cleanup EXIT INT TERM
	detect_ipd

	# Monado's default of 140% asks apps for 2565x2688 per eye, which is a lot
	# for something like MSFS at 72Hz. 100% is the panel's own 1832x1920.
	local scale="${XRT_COMPOSITOR_SCALE_PERCENTAGE:-100}"
	local svclog attempt rc
	for attempt in 1 2 3; do
		wait_for_dp || return 1
		svclog="$LOG/monado-$(date +%H%M%S).log"
		bold "starting monado-service at ${scale}% render scale  ($svclog)"
		XRT_NO_STDIN=1 XRT_COMPOSITOR_SCALE_PERCENTAGE="$scale" \
			"$BUILD/src/xrt/targets/service/monado-service" \
			</dev/null >"$svclog" 2>&1 &

		rc=0
		wait_for_headset "$svclog" || rc=$?
		[ $rc -eq 0 ] && break
		if [ $rc -ne 2 ] || [ $attempt -eq 3 ]; then
			red "giving up — last lines of $svclog:"; tail -15 "$svclog"
			return 1
		fi
		warn "retrying (attempt $((attempt + 1)) of 3)"
		kill_monado || { red "could not stop monado-service"; return 1; }
		sleep 3
	done

	echo
	grn "======================================================================"
	grn "  Runtime is up. Launch an OpenXR app with:"
	echo
	echo "    XR_RUNTIME_JSON=$BUILD/openxr_monado-dev.json <your-app>"
	echo
	grn "  Steam launch options, native or Proton (also works with WiVRn):"
	echo
	echo "    $HERE/xr-launch.sh %command%"
	echo
	grn "  Monado log: $svclog"
	grn "  Ctrl-C here when you are done."
	grn "======================================================================"
	echo

	python3 "$HERE/pico-pose-monitor.py" --no-wake
}

case "${1:-run}" in
check) do_check ;;
serve) do_serve ;;
build) do_build ;;
run)   do_run ;;
pose)  python3 "$HERE/pico-pose-monitor.py" ;;
stop)  do_stop ;;
*)     sed -n '2,12p' "$0" | sed 's/^# \?//' ;;
esac
