#!/usr/bin/env bash
# Steam launch wrapper for Proton VR games. Points the game at whichever OpenXR
# runtime is up -- the Pico Monado build or WiVRn -- so one set of launch
# options works for both:
#
#   /path/to/tools/xr-launch.sh %command%
#
# Proton runs the game inside pressure-vessel, which cannot see a runtime's IPC
# socket unless it is listed in PRESSURE_VESSEL_FILESYSTEMS_RW. The Pico build
# is also not the system's active runtime, so it needs XR_RUNTIME_JSON.

RUN="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"
ROOT="${PICO_MONADO_DIR:-$HOME/.cache/pico-monado}"

# The game must load the client library of the build whose monado-service is
# running (main or legacy, see pico-vr.sh), so take the build from the service.
service_build() {
	local pid exe
	pid=$(pgrep -x monado-service | head -1) || return 1
	exe=$(readlink "/proc/$pid/exe") || return 1
	exe="${exe% (deleted)}"
	case "$exe" in
	*/src/xrt/targets/service/monado-service) echo "${exe%/src/xrt/targets/service/monado-service}" ;;
	*) return 1 ;;
	esac
}
if [ -n "${PICO_MONADO_BUILD:-}" ]; then
	BUILD="$PICO_MONADO_BUILD"
elif ! BUILD=$(service_build); then
	[ "${PICO_MONADO:-main}" = legacy ] && BUILD="$ROOT/monado/build" || BUILD="$ROOT/monado-main/build"
fi

share() {
	export PRESSURE_VESSEL_FILESYSTEMS_RW="$1${PRESSURE_VESSEL_FILESYSTEMS_RW:+:$PRESSURE_VESSEL_FILESYSTEMS_RW}"
}

# Proton 11's winewayland never advertises VK_WINE_openxr_device_extensions
# (winex11 and the null driver do), so once a real headset is present a D3D12
# game cannot create its VR device and dies at startup. Only call this when a
# headset is there: otherwise it just costs a flat session its Wayland/HDR.
drop_wayland() {
	if [ -n "${PROTON_ENABLE_WAYLAND:-}" ]; then
		unset PROTON_ENABLE_WAYLAND
		echo "xr-launch: dropped PROTON_ENABLE_WAYLAND (winewayland breaks OpenXR)" >&2
	fi
}

wivrn_headset_connected() {
	busctl --user get-property io.github.wivrn.Server /io/github/wivrn/Server \
		io.github.wivrn.Server HeadsetConnected 2>/dev/null | grep -q true
}

# A killed monado-service can leave its socket behind, so check the process too.
if [ -S "$RUN/monado_comp_ipc" ] && pgrep -x monado-service >/dev/null; then
	export XR_RUNTIME_JSON="$BUILD/openxr_monado-dev.json"
	share "$RUN/monado_comp_ipc"
	# Tracing wineopenxr is for debugging only: it logs every OpenXR call, which
	# came to 414 MB in four minutes of Assetto Corsa. Ask for it by putting
	# XR_LAUNCH_LOG=1 in the launch options; the log lands beside Monado's.
	if [ -n "${XR_LAUNCH_LOG:-}" ]; then
		export PROTON_LOG="${PROTON_LOG:-+openxr}"
		export PROTON_LOG_DIR="${PROTON_LOG_DIR:-$ROOT/logs}"
		echo "xr-launch: Pico Monado ($XR_RUNTIME_JSON), Proton log in $PROTON_LOG_DIR" >&2
	else
		echo "xr-launch: Pico Monado ($XR_RUNTIME_JSON), no Proton log (XR_LAUNCH_LOG=1 for one)" >&2
	fi
	export XR_LOADER_DEBUG="${XR_LOADER_DEBUG:-warn}"
	drop_wayland
elif [ -S "$RUN/wivrn/comp_ipc" ]; then
	share "$RUN/wivrn/comp_ipc"
	# WiVRn is always running, so only a connected headset means this is a VR session.
	if wivrn_headset_connected; then
		echo "xr-launch: WiVRn, headset connected" >&2
		drop_wayland
	else
		echo "xr-launch: WiVRn, no headset connected (flat)" >&2
	fi
else
	echo "xr-launch: no VR runtime running, launching flat" >&2
fi

exec "$@"
