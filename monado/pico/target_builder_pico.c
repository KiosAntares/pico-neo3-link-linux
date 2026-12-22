// Copyright 2026, Kios Antares.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Pico Neo 3 Link builder.
 * @author Kios Antares <23299592+KiosAntares@users.noreply.github.com>
 * @ingroup xrt_iface
 */

#include "xrt/xrt_config_drivers.h"
#include "xrt/xrt_prober.h"

#include "util/u_builders.h"
#include "util/u_debug.h"
#include "util/u_misc.h"
#include "util/u_system_helpers.h"

#include "target_builder_interface.h"

#include "pico/pico_interface.h"

#include <assert.h>

#ifndef XRT_BUILD_DRIVER_PICO
#error "Must only be built with XRT_BUILD_DRIVER_PICO set"
#endif

static const char *driver_list[] = {
    "pico",
};


/*
 *
 * Member functions.
 *
 */

static xrt_result_t
pico_estimate_system(struct xrt_builder *xb,
                     cJSON *config,
                     struct xrt_prober *xp,
                     struct xrt_builder_estimate *estimate)
{
	if (!pico_hmd_present()) {
		return XRT_SUCCESS;
	}

	estimate->certain.head = true;

	// Controller input does not cross the HID pipe, so we never claim hands.
	estimate->certain.left = false;
	estimate->certain.right = false;

	// Beat the simulated builder (-50); a real headset is here.
	estimate->priority = 20;

	return XRT_SUCCESS;
}

static xrt_result_t
pico_open_system_impl(struct xrt_builder *xb,
                      cJSON *config,
                      struct xrt_prober *xp,
                      struct xrt_tracking_origin *origin,
                      struct xrt_system_devices *xsysd,
                      struct xrt_frame_context *xfctx,
                      struct u_builder_roles_helper *ubrh)
{
	struct xrt_device *head = pico_hmd_create();
	if (head == NULL) {
		return XRT_ERROR_DEVICE_CREATION_FAILED;
	}

	head->supported.orientation_tracking = true;
	head->supported.position_tracking = true;
	head->tracking_origin->type = XRT_TRACKING_TYPE_OTHER;

	xsysd->xdevs[xsysd->xdev_count++] = head;
	ubrh->head = head;

	return XRT_SUCCESS;
}

static void
pico_destroy(struct xrt_builder *xb)
{
	free(xb);
}


/*
 *
 * 'Exported' functions.
 *
 */

struct xrt_builder *
t_builder_pico_create(void)
{
	struct u_builder *ub = U_TYPED_CALLOC(struct u_builder);

	ub->base.estimate_system = pico_estimate_system;
	ub->base.open_system = u_builder_open_system_static_roles;
	ub->base.destroy = pico_destroy;
	ub->base.identifier = "pico";
	ub->base.name = "Pico Neo 3 Link builder";
	ub->base.driver_identifiers = driver_list;
	ub->base.driver_identifier_count = ARRAY_SIZE(driver_list);

	ub->open_system_static_roles = pico_open_system_impl;

	return &ub->base;
}
