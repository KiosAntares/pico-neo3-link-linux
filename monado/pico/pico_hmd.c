// Copyright 2026, Kios Antares.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Pico Neo 3 Link HMD, tracked over its USB HID pipe.
 * @author Kios Antares <23299592+KiosAntares@users.noreply.github.com>
 * @ingroup drv_pico
 */

#include "xrt/xrt_device.h"

#include "os/os_hid.h"
#include "os/os_threading.h"
#include "os/os_time.h"

#include "math/m_api.h"
#include "math/m_mathinclude.h"
#include "math/m_relation_history.h"

#include "util/u_debug.h"
#include "util/u_device.h"
#include "util/u_distortion_mesh.h"
#include "util/u_logging.h"
#include "util/u_misc.h"
#include "util/u_trace_marker.h"
#include "util/u_var.h"

#include "pico_interface.h"

DEBUG_GET_ONCE_LOG_OPTION(pico_log, "PICO_LOG", U_LOGGING_INFO)

/*
 * The headset's own lens polynomial, from
 * /system/etc/pxrconfig/config/SDK_Lens_ConfigFile.txt (the base set, which is
 * the one that applies to this product -- see the notes on A7L/FalconCV3).
 *
 * The service logs these as 20 coefficients and 4 chromatic terms, and the SDK
 * exports them as fDistortionC10K0..K10, so the model is an order-10 polynomial
 *
 *     factor(r) = sum_i K_i * r^i,  i = 0..10
 *
 * with r in normalised eye UV units, i.e. r = 0.5 at the edge and 0.707 at the
 * corner. That normalisation is what makes the numbers physical: the factor
 * comes out 1.39 at the edge and 1.97 at the corner.
 */
#define PICO_DIST_N 11
static const float pico_distortion_k[PICO_DIST_N] = {
    1.000000f, 0.346444f, 0.548571f, 0.012183f, 0.321964f, 0.808450f,
    1.781837f, 0.000025f, 0.725699f, 0.739226f, 0.752608f,
};

/*
 * chromaticAberration0..5 from SDK_Lens_ConfigFile.txt, applied exactly the way
 * Pico's Windows DP driver does (driver_pico.dll, decompiled 2026-12-22: the
 * per-channel scale returned beside the lens polynomial), with t the panel
 * point's tan-angle radius:
 *   red  *= 1 + ca0 + ca4*t + ca1*t^2   = 0.997106 - 0.007586 t - 0.007057 t^2
 *   blue *= 1 + ca2 + ca5*t + ca3*t^2   = 1.006197 + 0.01529 t  + 0.01459 t^2
 * The scale multiplies the tan-angle, so the channels still coincide on the
 * axis. The earlier guess here (ca0/ca1 and ca2/ca3 as t^2/t^4 terms, ca4/ca5
 * unused) was about three times too weak at the panel edge: red -0.4% / blue
 * +0.8% instead of -1.3% / +2.6%, roughly a degree of uncorrected colour split.
 * The legacy UV path still uses the first four in its own old form.
 */
static const float pico_chromatic_ca[6] = {-0.002894f, -0.007057f, 0.006197f, 0.01459f, -0.007586f, 0.01529f};

static inline float
pico_ca_red(float t)
{
	return 1.0f + pico_chromatic_ca[0] + pico_chromatic_ca[4] * t + pico_chromatic_ca[1] * t * t;
}

static inline float
pico_ca_blue(float t)
{
	return 1.0f + pico_chromatic_ca[2] + pico_chromatic_ca[5] * t + pico_chromatic_ca[3] * t * t;
}

/*
 * Physical geometry, from SDK_Display_ConfigFile.txt and SDK_Lens_ConfigFile.txt.
 * Cross-checks: 1832 px / 773 dpi = 0.0602 m and 1920 px / 773 dpi = 0.0631 m,
 * and the per-eye width equals lensSeparation (0.060182) to five decimals.
 */
#define PICO_MPTA 0.040326f          //!< metersPerTanAngleAtCenter
#define PICO_EYE_W_M 0.0601812f      //!< per-eye panel width, metres
#define PICO_EYE_H_M 0.06307f        //!< per-eye panel height, metres

/*
 * The polynomial diverges past tan ~0.9 (factor 7 at 1.0, 18 at the panel
 * corner at 1.081), so it is only valid inside the lens circle. That is not a
 * problem to solve but a fact about the optics: the round Fresnel does not show
 * the panel corners at all, which is what stencilMeshRadius masks. Clamp rather
 * than extrapolate into the divergence.
 */
#define PICO_TAN_MAX 0.9f

/*
 * Knobs for experimenting on top of the recovered model. The polynomial above
 * is used by default; PICO_DIST_OFF=1 restores the plain no-distortion path
 * that was verified working in the headset.
 */
DEBUG_GET_ONCE_BOOL_OPTION(dist_off, "PICO_DIST_OFF", false)
DEBUG_GET_ONCE_BOOL_OPTION(dist_solve, "PICO_DIST_SOLVE", false)
DEBUG_GET_ONCE_BOOL_OPTION(dist_nofit, "PICO_DIST_NOFIT", false)
DEBUG_GET_ONCE_BOOL_OPTION(dist_no_ca, "PICO_DIST_NO_CA", false)
/*
 * Plain powers r^i is the default because it is what actually looks right in
 * the headset. Even powers r^(2i) is the theoretically correct form for a
 * radial model and is much weaker (1.12 vs 1.39 at the edge) -- tried, and it
 * under-corrects badly enough that the middle of the view swims during head
 * motion. So the r normalisation must differ from what is assumed here;
 * see the notes. PICO_DIST_EVEN=1 selects it for comparison.
 */
DEBUG_GET_ONCE_BOOL_OPTION(dist_even, "PICO_DIST_EVEN", false)
DEBUG_GET_ONCE_BOOL_OPTION(dist_legacy, "PICO_DIST_LEGACY", false)
DEBUG_GET_ONCE_BOOL_OPTION(dist_clamp, "PICO_DIST_CLAMP", false)

//! Corner radius in centred eye UV units: sqrt(0.5^2 + 0.5^2).
#define PICO_R_CORNER 0.70710678f

/*
 * Legacy panotools knobs, kept for comparison:
 * r_mag = 1 + k1*r + k2*r^2 + k3*r^3 + k4*r^4. All zero means unused.
 */
DEBUG_GET_ONCE_FLOAT_OPTION(dist_k1, "PICO_DIST_K1", 0.0f)
DEBUG_GET_ONCE_FLOAT_OPTION(dist_k2, "PICO_DIST_K2", 0.0f)
DEBUG_GET_ONCE_FLOAT_OPTION(dist_k3, "PICO_DIST_K3", 0.0f)
DEBUG_GET_ONCE_FLOAT_OPTION(dist_k4, "PICO_DIST_K4", 0.0f)
DEBUG_GET_ONCE_FLOAT_OPTION(dist_scale, "PICO_DIST_SCALE", 1.0f)
//! Chromatic aberration, per channel post-scale. 1.0 = none.
DEBUG_GET_ONCE_FLOAT_OPTION(dist_ca_r, "PICO_DIST_CA_R", 1.0f)
DEBUG_GET_ONCE_FLOAT_OPTION(dist_ca_b, "PICO_DIST_CA_B", 1.0f)

#include <dirent.h>
#include <stdio.h>
#include <string.h>


/*
 *
 * Defines and structs.
 *
 */

/*
 * The panels are mounted rotated 90 degrees. The headset's native resolution is
 * 3664x1920 (1832x1920 per eye), but DisplayPort presents a 1920x3664 portrait
 * surface holding two stacked 1920x1832 strips. So each eye *renders* 1832 wide
 * by 1920 tall and is then rotated onto its strip. Same shape as the HDK driver.
 */
#define PICO_PANEL_W 1920                    //!< DP surface width
#define PICO_PANEL_H 3664                    //!< DP surface height
#define PICO_HALF_H (PICO_PANEL_H / 2)       //!< one eye's strip on the surface
#define PICO_EYE_W PICO_HALF_H               //!< rendered width per eye, 1832
#define PICO_EYE_H PICO_PANEL_W              //!< rendered height per eye, 1920

//! Only 72Hz is advertised in the EDID. The link can be commanded to 90 but
//! nothing here knows how to do that yet.
#define PICO_FRAME_INTERVAL_NS (13888888)

/*
 * 95 degrees, symmetric, from the headset's own
 * /system/etc/pxrconfig/config/SDK_Lens_ConfigFile.txt:
 *   leftFrustumLeft/Right/Top/Bottom = +-0.05543847, Near = 0.0508
 *   -> tan(half) = 0.05543847 / 0.0508 = 1.0913 -> half = 47.5 deg
 * The frustum is square, so both axes get the same value. This supersedes the
 * 101 from RVRPlugin.ini, which was a guess and is not what the device says.
 */
#define PICO_FOV_DEG 95.0f

//! Report layout on EP 0x82. Byte [1] is not an identity, ignore it.
#define PICO_REPORT_SIZE 64
#define PICO_REPORT_ID 0xAA
#define PICO_DEV_HMD 0x01
#define PICO_OFF_QUAT 3
#define PICO_OFF_POS 19

//! A stream that stops changing is a sleeping device, not a valid pose.
#define PICO_STALE_NS (500 * 1000 * 1000ULL)

/*
 * Pose prediction. HMD reports carry a 40-bit big-endian nanosecond device
 * clock at bytes 58..62 (measured 2026-12-22: 5.000 ms steps, +-18 us jitter,
 * 60 ppm from the host clock, wraps every 18.3 min). Mapped onto the host clock
 * it timestamps each sample without the +-1 ms USB arrival jitter, so the pose
 * can be interpolated or predicted to the exact time the app or the compositor
 * asks for. Without this the driver returned the newest sample whatever the
 * time asked: 0..5 ms of pose age varying frame to frame, which beats against
 * a 90 Hz refresh (200/90 = 2.2 samples a frame) and reads as uneven motion.
 */
#define PICO_OFF_TIME 58
/*
 * Bytes 31..48 of an HMD report: nine int16 big-endian, read the same way by
 * Pico's Windows driver, which hands them to SteamVR as
 * vecVelocity (/1000, m/s), vecAcceleration (/100, m/s^2) and
 * vecAngularVelocity (/100, rad/s). Checked against the pose itself
 * (captures/pass-c-steamvr.pcap, 4221 samples): the angular velocity is the
 * gyro in the HEAD frame (corr 0.999, scale 1.01, no lag); the linear velocity
 * is world-frame but of the IMU, ~(-56, -12, -56) mm from the tracked point,
 * so it reads high under rotation and is not used.
 */
#define PICO_OFF_GYRO 43
#define PICO_GYRO_SCALE 0.01f
#define PICO_TIME_BITS 40
#define PICO_PREDICT_MAX_NS (60 * 1000 * 1000LL)
#define PICO_VEL_RING 8
DEBUG_GET_ONCE_BOOL_OPTION(predict, "PICO_PREDICT", true)
//! Angular velocity from the headset's gyro (default) or from pose differences.
DEBUG_GET_ONCE_BOOL_OPTION(gyro, "PICO_GYRO", true)
//! Velocity baseline in samples (5 ms each): longer is smoother but lags turns.
DEBUG_GET_ONCE_NUM_OPTION(vel_samples, "PICO_VEL_SAMPLES", 2)

//! Override the FOV for comparison; default is what the headset itself reports.
DEBUG_GET_ONCE_FLOAT_OPTION(fov_deg, "PICO_FOV_DEG", PICO_FOV_DEG)

/*
 * IPD. The lenses move with the 3-stop slider, which the headset reports as
 * 57.4 / 63.4 / 69.4 mm. Pico's own compositor logs, on every change (logcat,
 * PxrCompositor, 2026-12-22):
 *   hard ipd 0.057400 -> Distortion_used: lensSeparation 0.054182
 *   hard ipd 0.063400 -> Distortion_used: lensSeparation 0.060182
 *   hard ipd 0.069400 -> Distortion_used: lensSeparation 0.066182
 * so lens separation on the panel = IPD - screenGap, with screenGap 0.0032176
 * from SDK_Display_ConfigFile.txt. At the middle stop that equals the per-eye
 * panel width, i.e. each lens axis sits on its half-panel centre; at the outer
 * stops it is 3 mm off per eye. It also re-derives the eye matrices
 * ("ipdMat4Left Change"), so the render eye separation follows the slider too.
 * pico-vr.sh reads the stop over adb and passes it in PICO_IPD_MM.
 */
DEBUG_GET_ONCE_BOOL_OPTION(eyes_left_top, "PICO_EYES_LEFT_TOP", false)

#define PICO_SCREEN_GAP_M 0.0032176f
#define PICO_IPD_DEFAULT_MM 63.4f
DEBUG_GET_ONCE_FLOAT_OPTION(ipd_mm, "PICO_IPD_MM", PICO_IPD_DEFAULT_MM)

/*
 * Lens centring and per-eye calibration exactly as Pico's Windows DP driver does
 * it (driver_pico.dll ComputeDistortion + its HID handlers, decompiled
 * 2026-12-22). The IPD is the headset's own: HMD report byte 63, (b + 578) / 10000
 * metres. It picks one of three zones (<= 60 mm narrow, >= 65 mm wide, else
 * middle), and each zone has
 *  - a fixed lens-axis shift: 2.5 mm towards the nose, none, 3 mm away from it
 *    (2.54 / 3.05 mm on the panel once the driver's scale is applied), and
 *  - four calibration offsets in mm (left x, left y, right x, right y), which the
 *    headset sends in its 0x61 (idle) / 0x62 (awake) heartbeat as 12 floats at
 *    report byte 5, zones in narrow/middle/wide order. If the last eight are all
 *    zero the first four apply to every zone.
 * The millimetres become panel tan-angle as fractions of the eye's width (x) or
 * height (y), times the eye's height in tan-angle units (K), times a factor G of
 * unknown meaning.
 */
#define PICO_PC_SHIFT_NARROW_MM 2.5f
#define PICO_PC_SHIFT_WIDE_MM (-3.0f)
#define PICO_PC_G 0.969858f
#define PICO_PC_EYE_W_MM (PICO_EYE_W_M * 1000.0f)
#define PICO_PC_EYE_H_MM (PICO_EYE_H_M * 1000.0f)
//! Half the eye's height (1920 px at the pitch of the panel's 3664 px) in tan-angle units.
#define PICO_PC_K (PICO_EYE_H * 0.5f * (2.0f * PICO_EYE_W_M / PICO_PANEL_H) / PICO_MPTA)
#define PICO_HB_OFFSETS 5
#define PICO_OFF_IPD 63

DEBUG_GET_ONCE_BOOL_OPTION(optical_offsets, "PICO_OPTICAL_OFFSETS", true)

static inline float
pico_ipd_from_byte(uint8_t b)
{
	return ((float)b + 578.0f) / 10000.0f;
}

#define PICO_TRACE(p, ...) U_LOG_XDEV_IFL_T(&p->base, p->log_level, __VA_ARGS__)
#define PICO_DEBUG(p, ...) U_LOG_XDEV_IFL_D(&p->base, p->log_level, __VA_ARGS__)
#define PICO_INFO(p, ...) U_LOG_XDEV_IFL_I(&p->base, p->log_level, __VA_ARGS__)
#define PICO_ERROR(p, ...) U_LOG_XDEV_IFL_E(&p->base, p->log_level, __VA_ARGS__)

/*!
 * Pico Neo 3 Link HMD.
 *
 * @implements xrt_device
 */
struct pico_hmd
{
	struct xrt_device base;

	struct os_hid_device *hid;
	struct os_thread_helper oth;

	//! Guarded by oth's mutex.
	struct xrt_pose pose;
	//! When the pose last actually changed, guarded by oth's mutex.
	uint64_t last_change_ns;
	//! Reports seen, for the debug UI.
	uint64_t report_count;

	//! Timestamped poses with estimated velocity; has its own lock.
	struct m_relation_history *history;
	bool predict;

	//! Only used when a legacy panotools knob is non-default.
	struct u_panotools_values pano;
	bool use_panotools;
	//! Solve the polynomial backwards instead of applying it forwards.
	bool solve;
	bool no_ca;
	//! Fit factor so the display corner lands on the texture corner (legacy only).
	float fit;
	//! Previous UV-space model, kept for A/B against the tan-angle one.
	bool legacy;
	//! tan of the half FOV per axis, which the render frustum is built from.
	float tan_half_x, tan_half_y;
	//! Slider IPD in metres; also the render eye separation.
	float ipd_m;
	//! Lens axis per view in eye UV (0.5 = half-panel centre, the middle stop).
	float lens_u[2];
	//! tan of each view's left and right half-angle; asymmetric off the middle stop.
	float tan_l[2], tan_r[2];
	//! tan of each view's up and down half-angle; the calibration makes them differ slightly.
	float tan_u[2], tan_d[2];
	//! Panel tan-angle of the half-panel centre, per view: tx = (u - 0.5) * scale + bx.
	float bx[2], by[2];
	//! IPD the headset reports (HMD byte 63), metres; 0 until seen. Guarded by oth's mutex.
	float hw_ipd_m;
	//! The heartbeat's 12 calibration floats, normalised to three zones of four.
	float offsets[12];
	bool have_offsets;
	/*!
	 * Clamp corner samples onto the texture edge instead of letting them run
	 * outside it. The patched mesh.frag paints out-of-range samples black,
	 * which is what the corners should be, so clamping is off by default --
	 * it is what produced the visible corner smear.
	 */
	bool clamp_corners;

	enum u_logging_level log_level;
};

static inline struct pico_hmd *
pico_hmd(struct xrt_device *xdev)
{
	return (struct pico_hmd *)xdev;
}

/*!
 * The three vendor reports SteamVR writes to EP 0x02 to start the pose stream.
 * Byte 4 onward of the third is `eo3` followed by 0.1f, 1.0f, 0.16f and int 1.
 * Sending all three is what was captured; which are strictly required is not
 * established.
 */
static const uint8_t pico_wake_reports[3][PICO_REPORT_SIZE] = {
    {0xAA, 0x00, 0x00, 0x00, 0x00},
    {0xAA, 0x00, 0x01, 0x00, 0x00},
    {0xAA, 0x01, 0x65, 0x6F, 0x33, 0xCD, 0xCC, 0xCC, 0x3D, 0x00, 0x00, 0x80, 0x3F, 0x0A, 0xD7, 0x23, 0x3E, 0x01},
};


/*
 *
 * Device discovery.
 *
 */

/*!
 * Find the hidraw node belonging to the headset.
 *
 * The device has one HID interface among three audio-class ones, so matching on
 * vendor and product is enough.
 */
static bool
pico_find_hidraw(char *out_path, size_t out_size)
{
	DIR *dir = opendir("/sys/class/hidraw");
	if (dir == NULL) {
		return false;
	}

	bool found = false;
	struct dirent *ent = NULL;
	while (!found && (ent = readdir(dir)) != NULL) {
		if (strncmp(ent->d_name, "hidraw", 6) != 0) {
			continue;
		}

		char uevent[512];
		snprintf(uevent, sizeof(uevent), "/sys/class/hidraw/%.64s/device/uevent", ent->d_name);

		FILE *f = fopen(uevent, "r");
		if (f == NULL) {
			continue;
		}

		char want[64];
		snprintf(want, sizeof(want), "HID_ID=0003:%08X:%08X", PICO_VID, PICO_PID);

		char line[256];
		while (fgets(line, sizeof(line), f) != NULL) {
			if (strncmp(line, want, strlen(want)) == 0) {
				snprintf(out_path, out_size, "/dev/%.32s", ent->d_name);
				found = true;
				break;
			}
		}
		fclose(f);
	}

	closedir(dir);
	return found;
}


bool
pico_hmd_present(void)
{
	char path[64];
	return pico_find_hidraw(path, sizeof(path));
}


/*
 *
 * Reading thread.
 *
 */

/*!
 * Before the lens mesh is built: wait (up to 2.5 s) for one HMD report, whose
 * byte 63 is the IPD, and one heartbeat, which carries the per-eye calibration.
 * The heartbeat comes at ~1 Hz, so this normally takes about a second. Runs
 * before the read thread starts, so nothing else touches the device yet.
 */
static void
pico_read_calibration(struct pico_hmd *p)
{
	uint8_t buf[PICO_REPORT_SIZE];
	const int64_t deadline = os_monotonic_get_ns() + (int64_t)2500 * 1000 * 1000;
	bool have_ipd = false;

	while (!(have_ipd && p->have_offsets) && os_monotonic_get_ns() < deadline) {
		int ret = os_hid_read(p->hid, buf, sizeof(buf), 100);
		if (ret < 0) {
			PICO_ERROR(p, "os_hid_read during calibration: %i", ret);
			break;
		}
		if (ret < PICO_REPORT_SIZE || buf[0] != PICO_REPORT_ID) {
			continue;
		}
		if (buf[2] == PICO_DEV_HMD && !have_ipd) {
			p->hw_ipd_m = pico_ipd_from_byte(buf[PICO_OFF_IPD]);
			have_ipd = true;
		} else if ((buf[2] >> 5) == 3 && !p->have_offsets) {
			float f[12];
			memcpy(f, buf + PICO_HB_OFFSETS, sizeof(f));
			bool sane = true;
			for (int i = 0; i < 12; i++) {
				sane = sane && isfinite(f[i]) && fabsf(f[i]) < 2.0f;
			}
			if (sane) {
				memcpy(p->offsets, f, sizeof(f));
				p->have_offsets = true;
			}
		}
	}

	if (have_ipd) {
		PICO_INFO(p, "headset reports IPD %.1f mm", p->hw_ipd_m * 1000.0f);
	} else {
		PICO_ERROR(p, "no HMD report within 2.5 s; lens model falls back to PICO_IPD_FALLBACK_MM (adb) or %.1f mm",
		           PICO_IPD_DEFAULT_MM);
	}
	if (!p->have_offsets) {
		// The calibration is per unit (factory data), so there is nothing sensible
		// to fall back to: centred lens axes are the least wrong guess.
		PICO_ERROR(p, "no calibration heartbeat within 2.5 s; lens axes uncalibrated (zero offsets)");
		memset(p->offsets, 0, sizeof(p->offsets));
	}

	// As the Windows driver: an all-zero middle zone means one set for all zones.
	bool zero_rest = true;
	for (int i = 4; i < 8; i++) {
		zero_rest = zero_rest && fabsf(p->offsets[i]) < 1e-4f;
	}
	if (zero_rest) {
		memcpy(p->offsets + 4, p->offsets, 4 * sizeof(float));
		memcpy(p->offsets + 8, p->offsets, 4 * sizeof(float));
	}
	PICO_INFO(p, "per-eye calibration (mm, Lx Ly Rx Ry) narrow %+.3f %+.3f %+.3f %+.3f, middle %+.3f %+.3f "
	             "%+.3f %+.3f, wide %+.3f %+.3f %+.3f %+.3f%s",
	          p->offsets[0], p->offsets[1], p->offsets[2], p->offsets[3], p->offsets[4], p->offsets[5],
	          p->offsets[6], p->offsets[7], p->offsets[8], p->offsets[9], p->offsets[10], p->offsets[11],
	          p->have_offsets ? "" : " (none received)");
}

static void *
pico_read_thread(void *ptr)
{
	struct pico_hmd *p = (struct pico_hmd *)ptr;
	U_TRACE_SET_THREAD_NAME("Pico");

	uint8_t buf[PICO_REPORT_SIZE];
	struct xrt_pose previous = XRT_POSE_IDENTITY;

	// Device clock -> host clock. Only this thread touches these.
	uint64_t last_raw = 0, wrap = 0;
	int64_t cur_min = INT64_MAX, prev_min = INT64_MAX, bucket_start = 0, last_pushed = 0;
	// Recent samples for the velocity baseline.
	struct
	{
		int64_t t;
		struct xrt_pose pose;
	} ring[PICO_VEL_RING];
	uint32_t ring_n = 0;
	int64_t vs = debug_get_num_option_vel_samples();
	const uint32_t vel_back = vs < 1 ? 1 : (vs > PICO_VEL_RING - 1 ? PICO_VEL_RING - 1 : (uint32_t)vs);
	const bool use_gyro = debug_get_bool_option_gyro();

	os_thread_helper_lock(&p->oth);
	while (os_thread_helper_is_running_locked(&p->oth)) {
		os_thread_helper_unlock(&p->oth);

		int ret = os_hid_read(p->hid, buf, sizeof(buf), 100);
		if (ret < 0) {
			PICO_ERROR(p, "os_hid_read: %i", ret);
			os_thread_helper_lock(&p->oth);
			break;
		}

		// Timeout, or a report too short to hold a pose.
		if (ret < PICO_OFF_POS + 12) {
			os_thread_helper_lock(&p->oth);
			continue;
		}

		// Byte [2] is the device index; [1] is not an identity.
		if (buf[0] != PICO_REPORT_ID || buf[2] != PICO_DEV_HMD) {
			os_thread_helper_lock(&p->oth);
			continue;
		}

		/*
		 * The wire format is already OpenXR's: quaternion (x,y,z,w)
		 * then position in metres, right-handed, +Y up, -Z forward.
		 * No conversion, and xrt_quat has the same field order.
		 */
		struct xrt_pose pose;
		memcpy(&pose.orientation, buf + PICO_OFF_QUAT, sizeof(struct xrt_quat));
		memcpy(&pose.position, buf + PICO_OFF_POS, sizeof(struct xrt_vec3));

		const uint64_t now_ns = os_monotonic_get_ns();
		const bool changed = memcmp(&pose, &previous, sizeof(pose)) != 0;
		previous = pose;
		const float ipd = ret > PICO_OFF_IPD ? pico_ipd_from_byte(buf[PICO_OFF_IPD]) : 0.0f;

		if (ret >= PICO_REPORT_SIZE) {
			// Unwrap the 40-bit device clock.
			uint64_t raw = 0;
			for (int i = 0; i < 5; i++) {
				raw = (raw << 8) | buf[PICO_OFF_TIME + i];
			}
			if (last_raw != 0 && raw + (1ULL << (PICO_TIME_BITS - 1)) < last_raw) {
				wrap += 1ULL << PICO_TIME_BITS;
			}
			last_raw = raw;
			const int64_t dev_ns = (int64_t)(raw + wrap);

			/*
			 * Offset = smallest (arrival - device) over the last 1-2 s:
			 * the minimum strips USB and scheduling delay, and the window
			 * follows the 60 ppm clock drift.
			 */
			const int64_t d = (int64_t)now_ns - dev_ns;
			if (d < cur_min) {
				cur_min = d;
			}
			if ((int64_t)now_ns - bucket_start > 1000000000LL) {
				prev_min = cur_min;
				cur_min = d;
				bucket_start = (int64_t)now_ns;
			}
			int64_t t = dev_ns + (prev_min < cur_min ? prev_min : cur_min);
			if (t <= last_pushed) {
				t = last_pushed + 1;
			}
			last_pushed = t;

			ring[ring_n % PICO_VEL_RING].t = t;
			ring[ring_n % PICO_VEL_RING].pose = pose;
			ring_n++;

			struct xrt_space_relation rel = XRT_SPACE_RELATION_ZERO;
			rel.pose = pose;
			rel.relation_flags = (enum xrt_space_relation_flags)(
			    XRT_SPACE_RELATION_ORIENTATION_VALID_BIT | XRT_SPACE_RELATION_POSITION_VALID_BIT |
			    XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT | XRT_SPACE_RELATION_POSITION_TRACKED_BIT);
			if (use_gyro) {
				// Head-frame gyro -> world frame, which is what Monado's prediction expects.
				struct xrt_vec3 w_head;
				w_head.x = (float)(int16_t)(buf[PICO_OFF_GYRO + 0] << 8 | buf[PICO_OFF_GYRO + 1]) *
				           PICO_GYRO_SCALE;
				w_head.y = (float)(int16_t)(buf[PICO_OFF_GYRO + 2] << 8 | buf[PICO_OFF_GYRO + 3]) *
				           PICO_GYRO_SCALE;
				w_head.z = (float)(int16_t)(buf[PICO_OFF_GYRO + 4] << 8 | buf[PICO_OFF_GYRO + 5]) *
				           PICO_GYRO_SCALE;
				math_quat_rotate_vec3(&pose.orientation, &w_head, &rel.angular_velocity);
				rel.relation_flags = (enum xrt_space_relation_flags)(
				    rel.relation_flags | XRT_SPACE_RELATION_ANGULAR_VELOCITY_VALID_BIT);
			}
			if (ring_n > vel_back) {
				const uint32_t o = (ring_n - 1 - vel_back) % PICO_VEL_RING;
				const float dt = (float)((t - ring[o].t) / 1e9);
				if (dt > 1e-4f && dt < 0.1f) {
					const struct xrt_pose *old = &ring[o].pose;
					if (!use_gyro) {
						math_quat_finite_difference(&old->orientation, &pose.orientation, dt,
						                            &rel.angular_velocity);
						rel.relation_flags = (enum xrt_space_relation_flags)(
						    rel.relation_flags | XRT_SPACE_RELATION_ANGULAR_VELOCITY_VALID_BIT);
					}
					rel.linear_velocity.x = (pose.position.x - old->position.x) / dt;
					rel.linear_velocity.y = (pose.position.y - old->position.y) / dt;
					rel.linear_velocity.z = (pose.position.z - old->position.z) / dt;
					rel.relation_flags = (enum xrt_space_relation_flags)(
					    rel.relation_flags | XRT_SPACE_RELATION_LINEAR_VELOCITY_VALID_BIT);
				}
			}
			m_relation_history_push(p->history, &rel, t);
		}

		os_thread_helper_lock(&p->oth);
		p->pose = pose;
		p->report_count++;
		if (changed) {
			p->last_change_ns = now_ns;
		}
		// The render eye separation follows the slider live, as on Windows.
		if (ipd > 0.0f && fabsf(ipd - p->hw_ipd_m) > 1e-6f) {
			PICO_INFO(p, "headset IPD %.1f -> %.1f mm (eye separation follows; the lens model "
			             "keeps its startup zone until restart)",
			          p->hw_ipd_m * 1000.0f, ipd * 1000.0f);
			p->hw_ipd_m = ipd;
		}
	}
	os_thread_helper_unlock(&p->oth);

	return NULL;
}


/*
 *
 * Device functions.
 *
 */

static xrt_result_t
pico_hmd_get_tracked_pose(struct xrt_device *xdev,
                          enum xrt_input_name name,
                          int64_t at_timestamp_ns,
                          struct xrt_space_relation *out_relation)
{
	struct pico_hmd *p = pico_hmd(xdev);

	if (name != XRT_INPUT_GENERIC_HEAD_POSE) {
		U_LOG_XDEV_UNSUPPORTED_INPUT(&p->base, p->log_level, name);
		return XRT_ERROR_INPUT_UNSUPPORTED;
	}

	os_thread_helper_lock(&p->oth);
	const struct xrt_pose pose = p->pose;
	const uint64_t last_change_ns = p->last_change_ns;
	os_thread_helper_unlock(&p->oth);

	/*
	 * A frozen stream means the device is asleep and is repeating its last
	 * known pose, so report it as untracked rather than as a valid pose.
	 */
	const uint64_t now_ns = os_monotonic_get_ns();
	const bool live = last_change_ns != 0 && (now_ns - last_change_ns) < PICO_STALE_NS;

	if (live && p->predict) {
		int64_t latest_ns = 0;
		struct xrt_space_relation latest;
		if (m_relation_history_get_latest(p->history, &latest_ns, &latest)) {
			// Never extrapolate further than a few frames ahead.
			int64_t at = at_timestamp_ns;
			if (at > latest_ns + PICO_PREDICT_MAX_NS) {
				at = latest_ns + PICO_PREDICT_MAX_NS;
			}
			if (m_relation_history_get(p->history, at, out_relation) != M_RELATION_HISTORY_RESULT_INVALID) {
				return XRT_SUCCESS;
			}
		}
	}

	out_relation->pose = pose;
	if (live) {
		out_relation->relation_flags =
		    (enum xrt_space_relation_flags)(XRT_SPACE_RELATION_ORIENTATION_VALID_BIT |
		                                    XRT_SPACE_RELATION_POSITION_VALID_BIT |
		                                    XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT |
		                                    XRT_SPACE_RELATION_POSITION_TRACKED_BIT);
	} else {
		out_relation->relation_flags = XRT_SPACE_RELATION_BITMASK_NONE;
	}

	return XRT_SUCCESS;
}

/*!
 * factor(r) = sum_i K_i * r^(2i), i = 0..10.
 *
 * Even powers, which is what a radial lens model must use: any odd term makes
 * the factor non-smooth at r = 0, and that shows up in the headset as straight
 * lines looking slightly round near the centre of view. Cardboard/GVR, which
 * this model descends from, is likewise 1 + k1*r^2 + k2*r^4.
 *
 * PICO_DIST_ODD=1 evaluates plain powers instead, which is what this was
 * before the centre artifact was spotted -- kept only for comparison.
 */
static bool pico_dist_odd = false;

static float
pico_poly(float r)
{
	const float step = pico_dist_odd ? r : r * r;
	float acc = 0.0f;
	float pow_r = 1.0f;
	for (int i = 0; i < PICO_DIST_N; i++) {
		acc += pico_distortion_k[i] * pow_r;
		pow_r *= step;
	}
	return acc;
}

//! Even powers, evaluated in tan-angle. The model as the headset means it.
static float
pico_poly_even(float t)
{
	const float t2 = t * t;
	float acc = 0.0f;
	float pow_t = 1.0f;
	for (int i = 0; i < PICO_DIST_N; i++) {
		acc += pico_distortion_k[i] * pow_t;
		pow_t *= t2;
	}
	return acc;
}

//! Undistorted tan-angle that a given panel tan-angle shows.
static float
pico_texture_tan(float panel_tan)
{
	const float t = panel_tan > PICO_TAN_MAX ? PICO_TAN_MAX : panel_tan;
	return panel_tan * pico_poly_even(t);
}

/*!
 * The polynomial maps undistorted radius to distorted radius, so rendering
 * needs the other direction. Invert it numerically; this runs once per mesh
 * vertex at startup, so bisection is plenty fast and cannot diverge the way
 * Newton can near the flat part of the curve.
 */
static float
pico_poly_inverse(float target)
{
	float lo = 0.0f, hi = 1.5f;
	for (int i = 0; i < 40; i++) {
		const float mid = (lo + hi) * 0.5f;
		if (mid * pico_poly(mid) < target) {
			lo = mid;
		} else {
			hi = mid;
		}
	}
	return (lo + hi) * 0.5f;
}

static xrt_result_t
pico_hmd_compute_distortion(
    struct xrt_device *xdev, uint32_t view, float u, float v, struct xrt_uv_triplet *result)
{
	struct pico_hmd *p = pico_hmd(xdev);

	if (p->use_panotools) {
		u_compute_distortion_panotools(&p->pano, u, v, result);
		return XRT_SUCCESS;
	}

	const float dx = u - 0.5f;
	const float dy = v - 0.5f;

	if (!p->legacy) {
		/*
		 * Work in tan-angle, which is the space the coefficients are
		 * actually in. Panel position -> tan-angle -> polynomial ->
		 * texture tan-angle -> texture UV. No fit factor is needed:
		 * the FOV is derived from this same mapping, so the edges land
		 * on the texture edges by construction.
		 */
		/*
		 * Measured from this eye's lens axis, which the IPD zone and the
		 * headset's calibration move off the half-panel centre (bx, by).
		 * Same arithmetic as Pico's Windows driver, in our eye space: its
		 * viewport (u, v) is our (v, 1 - u) because of the rotation.
		 */
		const float tx = dx * PICO_EYE_W_M / PICO_MPTA + p->bx[view];
		const float ty = dy * PICO_EYE_H_M / PICO_MPTA + p->by[view];
		const float t = sqrtf(tx * tx + ty * ty);
		const float tc = t > PICO_TAN_MAX ? PICO_TAN_MAX : t;
		const float f = pico_poly_even(tc);

		float fr = f, fb = f;
		if (!p->no_ca) {
			fr *= pico_ca_red(tc);
			fb *= pico_ca_blue(tc);
		}

		/*
		 * The texture spans [-tan_l, +tan_r] x [-tan_u, +tan_d] around the
		 * lens axis, so texture u = (tan_l + T) / (tan_l + tan_r), and the
		 * axis itself lands at (cu, cv).
		 */
		const float tl = p->tan_l[view];
		const float tu = p->tan_u[view];
		const float sx = 1.0f / (tl + p->tan_r[view]);
		const float sy = 1.0f / (tu + p->tan_d[view]);
		const float cu = tl * sx;
		const float cv = tu * sy;
		float k = 1.0f;

		/*
		 * The frustum is derived from the panel *edge*, so the panel
		 * corners land outside the texture -- the model says the round
		 * lens cannot show them at all, which is what the SDK's stencil
		 * mesh masks off. Clamp them radially onto the texture boundary
		 * rather than sampling past it. One scale for all three
		 * channels, so the clamp cannot split colours at the boundary.
		 */
		if (p->clamp_corners) {
			// Test the widest channel, not the radial curve, or blue overruns.
			const float fw = fb > fr ? (fb > f ? fb : f) : (fr > f ? fr : f);
			const float ox = tx * fw * sx;
			const float oy = ty * fw * sy;
			const float rad = sqrtf(ox * ox + oy * oy);
			if (rad > 0.5f) {
				// Scale the offset only, so the axis stays put.
				k = 0.5f / rad;
			}
		}

		result->r.x = cu + tx * fr * sx * k;
		result->r.y = cv + ty * fr * sy * k;
		result->g.x = cu + tx * f * sx * k;
		result->g.y = cv + ty * f * sy * k;
		result->b.x = cu + tx * fb * sx * k;
		result->b.y = cv + ty * fb * sy * k;
		return XRT_SUCCESS;
	}

	// Legacy: UV space, r = 0.5 at the edge and ~0.707 at the corner.
	const float r = sqrtf(dx * dx + dy * dy);

	/*
	 * The polynomial maps display radius to texture radius, and at the
	 * corner it asks for 1.46 where the texture only reaches 0.707. Fitting
	 * by the corner value keeps every sample in bounds while preserving the
	 * shape of the curve; without it the periphery clamps and the scene
	 * shows up as an inset rectangle.
	 */
	float scale;
	if (p->solve) {
		scale = r < 1e-6f ? 1.0f : pico_poly_inverse(r) / r;
	} else {
		scale = pico_poly(r) * p->fit;
	}

	// Fresnel colour separation: red pulled in, blue pushed out.
	const float r2 = r * r;
	float sr = scale, sb = scale;
	if (!p->no_ca) {
		sr *= 1.0f + pico_chromatic_ca[0] + pico_chromatic_ca[1] * r2;
		sb *= 1.0f + pico_chromatic_ca[2] + pico_chromatic_ca[3] * r2;
	}

	result->r.x = 0.5f + dx * sr;
	result->r.y = 0.5f + dy * sr;
	result->g.x = 0.5f + dx * scale;
	result->g.y = 0.5f + dy * scale;
	result->b.x = 0.5f + dx * sb;
	result->b.y = 0.5f + dy * sb;

	return XRT_SUCCESS;
}

/*!
 * Install the distortion function, but only if a knob was actually turned.
 *
 * With every coefficient at its default this would compute the identity anyway;
 * taking the u_distortion_mesh_set_none() path when untouched keeps the default
 * build bit-for-bit the behaviour that is known to work.
 *
 * @return true if a tuned distortion was installed.
 */
static bool
pico_setup_distortion(struct pico_hmd *p)
{
	const float k1 = debug_get_float_option_dist_k1();
	const float k2 = debug_get_float_option_dist_k2();
	const float k3 = debug_get_float_option_dist_k3();
	const float k4 = debug_get_float_option_dist_k4();
	const float sc = debug_get_float_option_dist_scale();
	const float ca_r = debug_get_float_option_dist_ca_r();
	const float ca_b = debug_get_float_option_dist_ca_b();

	if (debug_get_bool_option_dist_off()) {
		PICO_INFO(p, "distortion disabled (PICO_DIST_OFF), rendering flat");
		u_distortion_mesh_set_none(&p->base);
		return false;
	}

	const bool tuned = k1 != 0.0f || k2 != 0.0f || k3 != 0.0f || k4 != 0.0f || sc != 1.0f ||
	                   ca_r != 1.0f || ca_b != 1.0f;
	if (!tuned) {
		// The headset's own lens polynomial.
		p->use_panotools = false;
		// Must be set before any pico_poly() call, including the fit below.
		pico_dist_odd = !debug_get_bool_option_dist_even();
		p->solve = debug_get_bool_option_dist_solve();
		p->no_ca = debug_get_bool_option_dist_no_ca();
		p->clamp_corners = debug_get_bool_option_dist_clamp();
		// The radial clamp assumes the lens axis is the texture centre.
		const bool centred = fabsf(p->bx[0]) < 1e-6f && fabsf(p->bx[1]) < 1e-6f &&
		                     fabsf(p->by[0]) < 1e-6f && fabsf(p->by[1]) < 1e-6f;
		if (p->clamp_corners && !centred) {
			PICO_INFO(p, "PICO_DIST_CLAMP ignored: it needs the middle zone and "
			             "PICO_OPTICAL_OFFSETS=0");
			p->clamp_corners = false;
		}
		/*
		 * Fit against the widest channel, not just the radial curve.
		 * Blue is scaled outwards by the chromatic terms, so fitting on
		 * the radial part alone leaves blue clamping at the corners.
		 */
		const float r2 = PICO_R_CORNER * PICO_R_CORNER;
		const float ca_blue = p->no_ca ? 1.0f : 1.0f + pico_chromatic_ca[2] + pico_chromatic_ca[3] * r2;
		const float widest = pico_poly(PICO_R_CORNER) * (ca_blue > 1.0f ? ca_blue : 1.0f);
		p->fit = debug_get_bool_option_dist_nofit() ? 1.0f : 1.0f / widest;

		p->base.compute_distortion = pico_hmd_compute_distortion;
		u_distortion_mesh_fill_in_compute(&p->base);

		if (p->legacy) {
			PICO_INFO(p,
			          "lens polynomial (legacy UV): %s powers, factor %.3f at edge / "
			          "%.3f at corner, %s, fit %.4f, chromatic %s",
			          pico_dist_odd ? "plain" : "even", pico_poly(0.5f),
			          pico_poly(PICO_R_CORNER), p->solve ? "solved" : "direct", p->fit,
			          p->no_ca ? "off" : "on");
		} else {
			const float ex = (PICO_EYE_W_M / 2.0f) / PICO_MPTA;
			PICO_INFO(p,
			          "lens polynomial: even powers in tan-angle, no fit; "
			          "panel edge tan %.3f -> factor %.3f -> texture tan %.3f; "
			          "chromatic %s",
			          ex, pico_poly_even(ex), p->tan_half_x, p->no_ca ? "off" : "on");
		}
		return true;
	}
	p->use_panotools = true;

	// |r| == 1 at the horizontal edge of the eye, so the knobs stay O(1).
	p->pano.distortion_k[0] = 1.0f;
	p->pano.distortion_k[1] = k1;
	p->pano.distortion_k[2] = k2;
	p->pano.distortion_k[3] = k3;
	p->pano.distortion_k[4] = k4;
	p->pano.aberration_k[0] = ca_r;
	p->pano.aberration_k[1] = 1.0f;
	p->pano.aberration_k[2] = ca_b;
	p->pano.scale = (PICO_EYE_W / 2.0f) * sc;
	p->pano.lens_center.x = PICO_EYE_W / 2.0f;
	p->pano.lens_center.y = PICO_EYE_H / 2.0f;
	p->pano.viewport_size.x = PICO_EYE_W;
	p->pano.viewport_size.y = PICO_EYE_H;

	p->base.compute_distortion = pico_hmd_compute_distortion;
	u_distortion_mesh_fill_in_compute(&p->base);

	PICO_INFO(p, "distortion k=(%.4f, %.4f, %.4f, %.4f) scale=%.4f ca=(%.4f, %.4f)", k1, k2, k3, k4,
	          sc, ca_r, ca_b);
	return true;
}

/*!
 * Render with the slider's IPD rather than the app's default (Monado's is
 * OXR_DEBUG_IPD_MM, 63 mm), the way Pico's own compositor does.
 */
static xrt_result_t
pico_hmd_get_view_poses(struct xrt_device *xdev,
                        const struct xrt_vec3 *default_eye_relation,
                        int64_t at_timestamp_ns,
                        enum xrt_view_type view_type,
                        uint32_t view_count,
                        struct xrt_space_relation *out_head_relation,
                        struct xrt_fov *out_fovs,
                        struct xrt_pose *out_poses)
{
	struct pico_hmd *p = pico_hmd(xdev);
	(void)default_eye_relation;

	// The headset's live IPD, as the Windows driver's eye-to-head transforms.
	os_thread_helper_lock(&p->oth);
	const float hw_ipd = p->hw_ipd_m;
	os_thread_helper_unlock(&p->oth);

	const struct xrt_vec3 eye_relation = {hw_ipd > 0.0f ? hw_ipd : p->ipd_m, 0.0f, 0.0f};
	return u_device_get_view_poses(xdev, &eye_relation, at_timestamp_ns, view_type, view_count,
	                               out_head_relation, out_fovs, out_poses);
}

static void
pico_hmd_destroy(struct xrt_device *xdev)
{
	struct pico_hmd *p = pico_hmd(xdev);

	// Stop the thread before tearing down what it touches.
	os_thread_helper_destroy(&p->oth);
	m_relation_history_destroy(&p->history);

	if (p->hid != NULL) {
		os_hid_destroy(p->hid);
		p->hid = NULL;
	}

	u_var_remove_root(p);
	u_device_free(&p->base);
}


/*
 *
 * Display setup.
 *
 */

/*!
 * Set up a vertically stacked panel.
 *
 * u_device_setup_split_side_by_side() splits horizontally, which is wrong here:
 * the Neo 3 Link presents one 1920x3664 mode holding two 1920x1832 eyes, the
 * left eye in the bottom strip.
 */
static void
pico_setup_stacked_views(struct pico_hmd *p)
{
	struct xrt_hmd_parts *hmd = p->base.hmd;

	hmd->view_count = 2;
	hmd->blend_modes[0] = XRT_BLEND_MODE_OPAQUE;
	hmd->blend_mode_count = 1;

	hmd->distortion.models = XRT_DISTORTION_MODEL_NONE;
	hmd->distortion.preferred = XRT_DISTORTION_MODEL_NONE;

	hmd->screens[0].w_pixels = PICO_PANEL_W;
	hmd->screens[0].h_pixels = PICO_PANEL_H;
	hmd->screens[0].nominal_frame_interval_ns = PICO_FRAME_INTERVAL_NS;

	/*
	 * Which strip is which eye. Pico's own Windows driver logs (vrserver.txt,
	 * HmdDeviceDriver::GetEyeOutputViewport): eye=0 x=0 y=1832 w=1920 h=1832,
	 * eye=1 x=0 y=0 -- the LEFT eye is the BOTTOM strip. The first version of
	 * this driver had it the other way round, which swaps the stereo pair:
	 * distant things look fine, anything near cannot be fused (double images).
	 * PICO_EYES_LEFT_TOP=1 restores the old layout for comparison.
	 */
	const bool left_top = debug_get_bool_option_eyes_left_top();
	PICO_INFO(p, "eye layout: left eye on the %s strip%s", left_top ? "top" : "bottom",
	          left_top ? " (PICO_EYES_LEFT_TOP, old layout)" : " (as Pico's Windows driver)");

	for (uint32_t i = 0; i < hmd->view_count; i++) {
		// Rendered image is portrait-per-eye and gets rotated onto the strip.
		hmd->views[i].display.w_pixels = PICO_EYE_W;
		hmd->views[i].display.h_pixels = PICO_EYE_H;
		hmd->views[i].viewport.x_pixels = 0;
		hmd->views[i].viewport.y_pixels = PICO_HALF_H * (left_top ? i : 1 - i); // stacked
		hmd->views[i].viewport.w_pixels = PICO_PANEL_W;
		hmd->views[i].viewport.h_pixels = PICO_HALF_H;
		hmd->views[i].rot = u_device_rotation_left;
	}

	/*
	 * The device's frustum is square, so both axes get the same half angle.
	 * Note the rendered eye is 1832x1920, not square, so this is anisotropic
	 * by about 5% until a real distortion mesh maps the render onto the panel.
	 * p->ipd_m is set by the caller.
	 */
	double half_h, half_v;
	if (p->legacy) {
		half_h = (debug_get_float_option_fov_deg() / 2.0) * (M_PI / 180.0);
		half_v = half_h;
		p->tan_half_x = (float)tan(half_h);
		p->tan_half_y = (float)tan(half_v);
		for (uint32_t i = 0; i < 2; i++) {
			p->lens_u[i] = 0.5f;
			p->tan_l[i] = p->tan_r[i] = p->tan_half_x;
			p->tan_u[i] = p->tan_d[i] = p->tan_half_y;
			p->bx[i] = p->by[i] = 0.0f;
		}
	} else {
		/*
		 * Derive the render FOV from the lens model itself: the panel
		 * edge, pushed through the polynomial, is exactly how much
		 * undistorted image the eye can see. Doing it this way is what
		 * removes the arbitrary fit factor -- the mapping fills the
		 * texture by construction, in both axes independently.
		 */
		const float edge_x = (PICO_EYE_W_M / 2.0f) / PICO_MPTA;
		const float edge_y = (PICO_EYE_H_M / 2.0f) / PICO_MPTA;
		p->tan_half_x = pico_texture_tan(edge_x);
		p->tan_half_y = pico_texture_tan(edge_y);
		half_h = atan(p->tan_half_x);
		half_v = atan(p->tan_half_y);
		PICO_INFO(p, "FOV from lens model: %.1f x %.1f deg (panel tan %.3f x %.3f)",
		          2 * half_h * (180.0 / M_PI), 2 * half_v * (180.0 / M_PI), edge_x, edge_y);

		/*
		 * Move each lens axis off its half-panel centre exactly as Pico's
		 * Windows driver does: a fixed shift per IPD zone (outwards, towards
		 * the temple, when wide; view 0 is the left eye, temple at u = 0),
		 * plus the headset's per-eye calibration in mm. In the driver's
		 * terms fx = (Ox -/+ shift) / eye width and the panel tan-angle
		 * gains 2*G*K*fx horizontally and 2*G*K*Oy / eye height vertically
		 * (all in mm).
		 *
		 * The panel then reaches further on one side of the axis than the
		 * other, so each side's render half-angle comes from its own panel
		 * edge -- the same derivation as the symmetric FOV above.
		 */
		const char *zone_name = "middle";
		float shift_mm = 0.0f;
		int zone = 1;
		if (p->ipd_m <= 0.060f) {
			zone_name = "narrow";
			shift_mm = PICO_PC_SHIFT_NARROW_MM;
			zone = 0;
		} else if (p->ipd_m >= 0.065f) {
			zone_name = "wide";
			shift_mm = PICO_PC_SHIFT_WIDE_MM;
			zone = 2;
		}
		const bool use_off = debug_get_bool_option_optical_offsets();
		const float *o = p->offsets + 4 * zone;
		const float ox[2] = {use_off ? o[0] : 0.0f, use_off ? o[2] : 0.0f};
		const float oy[2] = {use_off ? o[1] : 0.0f, use_off ? o[3] : 0.0f};
		const float fx[2] = {(ox[0] - shift_mm) / PICO_PC_EYE_W_MM, (ox[1] + shift_mm) / PICO_PC_EYE_W_MM};

		for (uint32_t i = 0; i < 2; i++) {
			p->bx[i] = 2.0f * PICO_PC_G * PICO_PC_K * fx[i];
			p->by[i] = 2.0f * PICO_PC_G * PICO_PC_K * oy[i] / PICO_PC_EYE_H_MM;
			p->lens_u[i] = 0.5f - p->bx[i] / (PICO_EYE_W_M / PICO_MPTA);
			p->tan_l[i] = pico_texture_tan(edge_x - p->bx[i]);
			p->tan_r[i] = pico_texture_tan(edge_x + p->bx[i]);
			p->tan_u[i] = pico_texture_tan(edge_y - p->by[i]);
			p->tan_d[i] = pico_texture_tan(edge_y + p->by[i]);
		}
		// Panel tan-angle back to millimetres on the panel.
		const float mm_x = PICO_MPTA * 1000.0f, mm_y = PICO_MPTA * 1000.0f;
		PICO_INFO(p,
		          "IPD %.1f mm -> %s zone; lens axis from half-panel centre: left %+.3f, %+.3f mm, "
		          "right %+.3f, %+.3f mm (x towards the nose positive, y down)%s",
		          p->ipd_m * 1000.0f, zone_name, -p->bx[0] * mm_x, -p->by[0] * mm_y, p->bx[1] * mm_x,
		          -p->by[1] * mm_y, use_off ? "" : "; calibration off (PICO_OPTICAL_OFFSETS=0)");
		PICO_INFO(p, "FOV left eye %.1f + %.1f x %.1f + %.1f, right eye %.1f + %.1f x %.1f + %.1f deg",
		          atan(p->tan_l[0]) * (180.0 / M_PI), atan(p->tan_r[0]) * (180.0 / M_PI),
		          atan(p->tan_u[0]) * (180.0 / M_PI), atan(p->tan_d[0]) * (180.0 / M_PI),
		          atan(p->tan_l[1]) * (180.0 / M_PI), atan(p->tan_r[1]) * (180.0 / M_PI),
		          atan(p->tan_u[1]) * (180.0 / M_PI), atan(p->tan_d[1]) * (180.0 / M_PI));
	}

	for (uint32_t i = 0; i < hmd->view_count; i++) {
		hmd->distortion.fov[i].angle_left = (float)-atan(p->tan_l[i]);
		hmd->distortion.fov[i].angle_right = (float)atan(p->tan_r[i]);
		hmd->distortion.fov[i].angle_up = (float)atan(p->tan_u[i]);
		hmd->distortion.fov[i].angle_down = (float)-atan(p->tan_d[i]);
	}
}


/*
 *
 * 'Exported' functions.
 *
 */

struct xrt_device *
pico_hmd_create(void)
{
	char path[64];
	if (!pico_find_hidraw(path, sizeof(path))) {
		U_LOG_D("No Pico HID interface found (looked for %04X:%04X)", PICO_VID, PICO_PID);
		return NULL;
	}

	struct os_hid_device *hid = NULL;
	int ret = os_hid_open_hidraw(path, &hid);
	if (ret != 0) {
		U_LOG_E("Found Pico at %s but could not open it: %i", path, ret);
		return NULL;
	}

	enum u_device_alloc_flags flags =
	    (enum u_device_alloc_flags)(U_DEVICE_ALLOC_HMD | U_DEVICE_ALLOC_TRACKING_NONE);
	struct pico_hmd *p = U_DEVICE_ALLOCATE(struct pico_hmd, flags, 1, 0);

	p->base.update_inputs = u_device_noop_update_inputs;
	p->base.get_tracked_pose = pico_hmd_get_tracked_pose;
	p->base.get_view_poses = pico_hmd_get_view_poses;
	p->base.get_visibility_mask = u_device_get_visibility_mask;
	p->base.destroy = pico_hmd_destroy;
	p->base.name = XRT_DEVICE_GENERIC_HMD;
	p->base.device_type = XRT_DEVICE_TYPE_HMD;
	p->base.inputs[0].name = XRT_INPUT_GENERIC_HEAD_POSE;

	p->hid = hid;
	p->log_level = debug_get_log_option_pico_log();
	p->pose = (struct xrt_pose)XRT_POSE_IDENTITY;

	snprintf(p->base.str, XRT_DEVICE_NAME_LEN, "Pico Neo 3 Link");
	snprintf(p->base.serial, XRT_DEVICE_NAME_LEN, "Pico Neo 3 Link");

	// Must precede the view setup: it decides how the FOV is derived.
	p->legacy = debug_get_bool_option_dist_legacy();

	// Start the pose stream. Idle, the pipe carries only silent audio.
	for (size_t i = 0; i < ARRAY_SIZE(pico_wake_reports); i++) {
		ret = os_hid_write(p->hid, pico_wake_reports[i], PICO_REPORT_SIZE);
		if (ret != PICO_REPORT_SIZE) {
			PICO_ERROR(p, "Failed to write wake report %zu: %i", i, ret);
			pico_hmd_destroy(&p->base);
			return NULL;
		}
	}

	// IPD and per-eye calibration come off the pipe; both shape the lens mesh.
	pico_read_calibration(p);

	// Lens model IPD: an explicit PICO_IPD_MM wins, then the headset's own report.
	const char *ipd_env = getenv("PICO_IPD_MM");
	if (ipd_env != NULL && ipd_env[0] != '\0') {
		p->ipd_m = debug_get_float_option_ipd_mm() / 1000.0f;
		PICO_INFO(p, "lens model IPD %.1f mm from PICO_IPD_MM", p->ipd_m * 1000.0f);
	} else if (p->hw_ipd_m > 0.0f) {
		p->ipd_m = p->hw_ipd_m;
	} else if (getenv("PICO_IPD_FALLBACK_MM") != NULL && atof(getenv("PICO_IPD_FALLBACK_MM")) > 40.0) {
		// pico-vr.sh's adb reading, for when the pose stream was late.
		p->ipd_m = (float)atof(getenv("PICO_IPD_FALLBACK_MM")) / 1000.0f;
		PICO_INFO(p, "lens model IPD %.1f mm from PICO_IPD_FALLBACK_MM (adb)", p->ipd_m * 1000.0f);
	} else {
		p->ipd_m = PICO_IPD_DEFAULT_MM / 1000.0f;
	}

	pico_setup_stacked_views(p);
	pico_setup_distortion(p);

	m_relation_history_create(&p->history);
	p->predict = debug_get_bool_option_predict();
	PICO_INFO(p, "pose prediction %s (device clock; rotation from %s, position velocity over %d samples)",
	          p->predict ? "on" : "off (PICO_PREDICT=0)",
	          debug_get_bool_option_gyro() ? "the headset gyro" : "pose differences (PICO_GYRO=0)",
	          (int)debug_get_num_option_vel_samples());

	ret = os_thread_helper_init(&p->oth);
	if (ret != 0) {
		PICO_ERROR(p, "Failed to init thread helper: %i", ret);
		pico_hmd_destroy(&p->base);
		return NULL;
	}

	ret = os_thread_helper_start(&p->oth, pico_read_thread, p);
	if (ret != 0) {
		PICO_ERROR(p, "Failed to start read thread: %i", ret);
		pico_hmd_destroy(&p->base);
		return NULL;
	}

	u_var_add_root(p, "Pico Neo 3 Link", true);
	u_var_add_pose(p, &p->pose, "pose");
	u_var_add_u64(p, &p->report_count, "reports");
	u_var_add_log_level(p, &p->log_level, "log_level");

	PICO_INFO(p, "Opened Pico Neo 3 Link on %s", path);

	return &p->base;
}
