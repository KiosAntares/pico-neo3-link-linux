// Copyright 2026, Kios Antares.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Interface to the Pico Neo 3 Link driver.
 * @author Kios Antares <23299592+KiosAntares@users.noreply.github.com>
 * @ingroup drv_pico
 */

#pragma once

#include "xrt/xrt_device.h"

#ifdef __cplusplus
extern "C" {
#endif

/*!
 * @defgroup drv_pico Pico Neo 3 Link driver
 * @ingroup drv
 *
 * @brief Driver for the Pico Neo 3 Link over its USB HID pipe.
 *
 * Poses arrive on the HID interface of USB 2d40:0016 at 250Hz per device once
 * three vendor reports are written to it. Display is plain DisplayPort; the
 * headset needs an EDID override to be marked non-desktop so it can be leased.
 *
 * HMD only. Controller input does not cross this pipe -- see the project notes.
 */

#define PICO_VID 0x2d40
#define PICO_PID 0x0016

/*!
 * Is a Pico headset plugged in? Cheap enough for a builder estimate.
 *
 * @ingroup drv_pico
 */
bool
pico_hmd_present(void);

/*!
 * Create the Pico HMD, opening the hidraw node itself.
 *
 * @return the device, or NULL if no headset was found.
 * @ingroup drv_pico
 */
struct xrt_device *
pico_hmd_create(void);

#ifdef __cplusplus
}
#endif
