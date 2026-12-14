#include <device/device_manager.h>
#include <drivers/driver_manager.h>

#include <drivers/serial.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

// Internal global lists
static wallos_driver_t* driver_list_head = NULL;
static wallos_dispatcher_t* dispatcher_list_head = NULL;

#define DM_STR(s) ((s) ? (s) : "unnamed")

// ------------------------------------------------------------------------------------------------
// Driver registry
// ------------------------------------------------------------------------------------------------

dm_error_t dm_register_driver(wallos_driver_t* driver) {
	if (!driver) return DM_ERROR_NULL_PARAM;

	for (wallos_driver_t* d = driver_list_head; d; d = d->next) {
		if (d == driver) return DM_ERROR_ALREADY_REGISTERED;
	}

	// Add to the front of the linked list
	driver->next = driver_list_head;
	driver_list_head = driver;

	return DM_ERROR_NONE;
}

dm_error_t dm_remove_driver(wallos_driver_t* driver) {
	if (!driver) return DM_ERROR_NULL_PARAM;

	wallos_driver_t** curr = &driver_list_head;
	while (*curr) {
		if (*curr == driver) {
			*curr = driver->next;
			driver->next = NULL;
			return DM_ERROR_NONE;
		}
		curr = &((*curr)->next);
	}

	return DM_ERROR_NOSUCH_DRIVER;
}

wallos_driver_t* dm_find_driver(const char* name) {
	if (!name) return NULL;
	for (wallos_driver_t* d = driver_list_head; d; d = d->next) {
		if (d->name && strcmp(d->name, name) == 0) return d;
	}
	return NULL;
}

// ------------------------------------------------------------------------------------------------
// Dispatcher registry
// ------------------------------------------------------------------------------------------------

dm_error_t dm_register_dispatcher(wallos_dispatcher_t* dispatcher) {
	if (!dispatcher) return DM_ERROR_NULL_PARAM;

	// Append, so earlier registration = higher priority
	wallos_dispatcher_t** curr = &dispatcher_list_head;
	while (*curr) {
		if (*curr == dispatcher) return DM_ERROR_ALREADY_REGISTERED;
		curr = &((*curr)->next);
	}

	dispatcher->next = NULL;
	*curr = dispatcher;
	return DM_ERROR_NONE;
}

dm_error_t dm_remove_dispatcher(wallos_dispatcher_t* dispatcher) {
	if (!dispatcher) return DM_ERROR_NULL_PARAM;

	wallos_dispatcher_t** curr = &dispatcher_list_head;
	while (*curr) {
		if (*curr == dispatcher) {
			*curr = dispatcher->next;
			dispatcher->next = NULL;
			return DM_ERROR_NONE;
		}
		curr = &((*curr)->next);
	}

	return DM_ERROR_NOSUCH_DRIVER;
}

// ------------------------------------------------------------------------------------------------
// Matching helpers
// ------------------------------------------------------------------------------------------------

static bool driver_has_id_table(const wallos_driver_t* drv) {
	return drv->id_table && drv->id_table_count;
}

// True if the driver constrains which devices it takes by ID (table or legacy vendor/device)
static bool driver_has_id_constraint(const wallos_driver_t* drv) {
	return driver_has_id_table(drv) || drv->vendor_id != 0 || drv->device_id != 0;
}

static bool driver_id_matches(const wallos_driver_t* drv, const wallos_device_t* dev) {
	if (driver_has_id_table(drv)) {
		for (size_t i = 0; i < drv->id_table_count; i++) {
			const wallos_device_id_t* e = &drv->id_table[i];
			if (e->vendor_id && e->vendor_id != dev->vendor_id) continue;
			if (e->device_id && e->device_id != dev->device_id) continue;
			return true;
		}
		return false;
	}

	// Legacy single-ID path
	if (drv->vendor_id && drv->vendor_id != dev->vendor_id) return false;
	if (drv->device_id && drv->device_id != dev->device_id) return false;
	return true;
}

// Does the device provide the interfaces the driver requires, and do the IDs match?
static bool driver_matches(const wallos_driver_t* drv, const wallos_device_t* dev) {
	return (dev->interfaces & drv->match_mask) == drv->match_flags && driver_id_matches(drv, dev);
}

static bool dispatcher_matches(const wallos_dispatcher_t* disp, const wallos_device_t* dev) {
	if ((dev->interfaces & disp->match_mask) != disp->match_flags) return false;
	if (disp->vendor_id != 0 && disp->vendor_id != dev->vendor_id) return false;
	return true;
}

// Shared tail. Probe (if the driver has one), then commit the binding.
static dm_error_t dm_try_bind(wallos_device_t* dev, wallos_driver_t* drv) {
	if (drv->ops.probe && drv->ops.probe(dev) != 0) return DM_ERROR_PROBE_FAILED;

	dev->bound_driver = drv;
	if (drv->ops.attach) drv->ops.attach(dev);

	return DM_ERROR_NONE;
}

// ------------------------------------------------------------------------------------------------
// Binding
// ------------------------------------------------------------------------------------------------

dm_error_t dm_bind_device(struct wallos_device* dev) {
	if (!dev) return DM_ERROR_INVALID_DEV;
	if (dev->bound_driver) return DM_ERROR_ALREADY_BOUND;

	// Tier 1 - Specific drivers (ID constrained)
	for (wallos_driver_t* drv = driver_list_head; drv; drv = drv->next) {
		if (drv->flags & DM_DRIVER_DISPATCHED_ONLY) continue;
		if (!driver_has_id_constraint(drv)) continue;
		if (!driver_matches(drv, dev)) continue;

		if (dm_try_bind(dev, drv) == DM_ERROR_NONE) return DM_ERROR_NONE;
	}

	// Tier 2 - Dispatchers
	for (wallos_dispatcher_t* disp = dispatcher_list_head; disp; disp = disp->next) {
		if (!dispatcher_matches(disp, dev)) continue;

		wallos_driver_t* candidates[DM_MAX_DISPATCH_CANDIDATES];
		size_t count = disp->select ? disp->select(dev, candidates, DM_MAX_DISPATCH_CANDIDATES) : 0;
		if (count > DM_MAX_DISPATCH_CANDIDATES) count = DM_MAX_DISPATCH_CANDIDATES;

		bool tried = false;
		for (size_t i = 0; i < count; i++) {
			wallos_driver_t* drv = candidates[i];
			if (!drv) continue;

			// Candidates are trusted (like an explicit bind), but flag likely bugs.
			if (!driver_matches(drv, dev)) {
				printf_serial(
					"[DEVMGR] WARNING: dispatcher '%s' offered driver '%s' which does not match device '%s'\r\n",
					DM_STR(disp->name),
					DM_STR(drv->name),
					DM_STR(dev->name)
				);
			}

			tried = true;
			if (dm_try_bind(dev, drv) == DM_ERROR_NONE) return DM_ERROR_NONE;
		}

		// A vendor-specific dispatcher claimed this device.
		// It was expected to handle it, so don't fall through to other dispatchers or generic drivers.
		if (disp->vendor_id != 0) {
			printf_serial(
				"[DEVMGR] Dispatcher '%s' (vendor %04x) could not bind device '%s'\r\n",
				DM_STR(disp->name),
				(unsigned) disp->vendor_id,
				DM_STR(dev->name)
			);
			return tried ? DM_ERROR_PROBE_FAILED : DM_ERROR_DEV_NOT_FOUND;
		}
	}

	// Tier 3 - Generic Drivers (flag match only, no ID constraint)
	for (wallos_driver_t* drv = driver_list_head; drv; drv = drv->next) {
		if (drv->flags & DM_DRIVER_DISPATCHED_ONLY) continue;
		if (driver_has_id_constraint(drv)) continue;

		// A driver with no probe can't verify hardware it doesn't know about
		// It may only be a catch-all if it explicitly opts in
		if (!drv->ops.probe && !(drv->flags & DM_DRIVER_ALLOW_BIND_GENERIC)) continue;

		if (!driver_matches(drv, dev)) continue;

		if (dm_try_bind(dev, drv) == DM_ERROR_NONE) return DM_ERROR_NONE;
	}

	return DM_ERROR_DEV_NOT_FOUND; // No matching driver found
}

// Explicit binding. Skips mask/ID matching, but the driver's probe can still refuse.
dm_error_t dm_bind_device_with(struct wallos_device* dev, wallos_driver_t* drv) {
	if (!dev) return DM_ERROR_INVALID_DEV;
	if (!drv) return DM_ERROR_NULL_PARAM;
	if (dev->bound_driver) return DM_ERROR_ALREADY_BOUND;

	return dm_try_bind(dev, drv);
}

dm_error_t dm_bind_device_by_name(struct wallos_device* dev, const char* driver_name) {
	if (!driver_name) return DM_ERROR_NULL_PARAM;

	wallos_driver_t* drv = dm_find_driver(driver_name);
	if (!drv) return DM_ERROR_NOSUCH_DRIVER;

	return dm_bind_device_with(dev, drv);
}

/**
 * @brief Cleanly detaches a driver from a device.
 */
dm_error_t dm_unbind_device(struct wallos_device* dev) {
	if (!dev) return DM_ERROR_INVALID_DEV;
	if (!dev->bound_driver) return DM_ERROR_NONE; // Already unbound

	if (dev->bound_driver->ops.detach) {
		dev->bound_driver->ops.detach(dev);
	}

	dev->bound_driver = NULL;
	// Note: The caller (or the driver) is responsible for cleaning up dev->driver_data during detach.

	return DM_ERROR_NONE;
}

#include <endian_bits.h>
void dm_bind_all_registered(void) {
	printf_serial("[DEVMGR] Starting global driver binding...\r\n");

	size_t bound_count = 0;
	size_t total_count = 0;

	for (device_node_t* node = internal_get_dev_registry(); node; node = node->next) {
		wallos_device_t* dev = node->dev;
		total_count++;

		if (DEV_INT_IS_ALREADY_BOUND(dev->interfaces)) {
			printf_serial("[DEVMGR] Device is already bound: %s\r\n", dev->name);
			bound_count++; // was bound during discovery/registry, doesn't go through this layer
			continue;
		}

		if (DEV_INT_IS_INTERFACE_ONLY(dev->interfaces)) {
			printf_serial("[DEVMGR] Device is interface only: %s\r\n", dev->name);
			bound_count++; // all interfaces are explored by their driver. these are "bound"
			continue;
		}

		// Only attempt to bind if it's a "real" device and doesn't have a driver yet
		if (DEV_INT_IS_REAL(dev->interfaces) && dev->bound_driver == NULL) {
			dm_error_t err = dm_bind_device(dev);
			if (err == DM_ERROR_NONE) {
				bound_count++;
			}
		}
	}

	printf_serial("[DEVMGR] Binding complete. %d/%d devices bound to drivers.\r\n", (int) bound_count, (int) total_count);
	printf_color(PRINT_COLOR_GREEN, PRINT_DEFAULT_BG, "Binding complete. %d/%d devices bound to drivers.\r\n", (int) bound_count, (int) total_count);
}

// ------------------------------------------------------------------------------------------------
// CLI
// ------------------------------------------------------------------------------------------------

#include <terminal/terminal.h>
const ws_command_argument_t driver_cli_args[] = {
	{WS_ARG_TYPE_GENERIC, false, "command", NULL, "One of: list, bind-all, bind, info."},
	{WS_ARG_TYPE_GENERIC, false, "name", NULL, "Driver name (info and bind only)."},
	{WS_ARG_TYPE_GENERIC, false, "device", NULL, "Device name or path (bind only)."},
};
const size_t driver_cli_args_count = sizeof(driver_cli_args) / sizeof(driver_cli_args[0]);

int driver_cli(int argc, char** argv) {
	ws_context_t* ctx = ws_getCurrentContext();

	if (!ws_parse_args(ctx, argc, argv) || !ws_has_arg(ctx, "command")) {
		ws_executeCommand((char*) "help driver");
		return 0;
	}

	const char* cmd = ws_get_generic(ctx, "command");

	if (strcmp(cmd, "list") == 0) {
		printf_color(PRINT_COLOR_LIGHT_CYAN, PRINT_DEFAULT_BG, "Registered Drivers:\n");
		wallos_driver_t* drv = driver_list_head;
		if (!drv) {
			printf("  No drivers registered.\n");
		}

		while (drv) {
			printf_color(PRINT_COLOR_WHITE, PRINT_DEFAULT_BG, "  %-15s ", DM_STR(drv->name));
			printf_color(PRINT_COLOR_DARK_GREY, PRINT_DEFAULT_BG, "[Match: 0x%llx/0x%llx]%s\n", (unsigned long long) drv->match_flags, (unsigned long long) drv->match_mask, (drv->flags & DM_DRIVER_DISPATCHED_ONLY) ? " [dispatched-only]" : "");
			drv = drv->next;
		}

		if (dispatcher_list_head) {
			printf_color(PRINT_COLOR_LIGHT_CYAN, PRINT_DEFAULT_BG, "Registered Dispatchers:\n");
			for (wallos_dispatcher_t* disp = dispatcher_list_head; disp; disp = disp->next) {
				printf_color(PRINT_COLOR_WHITE, PRINT_DEFAULT_BG, "  %-15s ", DM_STR(disp->name));
				printf_color(PRINT_COLOR_DARK_GREY, PRINT_DEFAULT_BG, "[Match: 0x%llx/0x%llx]", (unsigned long long) disp->match_flags, (unsigned long long) disp->match_mask);
				if (disp->vendor_id != 0) {
					printf_color(PRINT_COLOR_DARK_GREY, PRINT_DEFAULT_BG, " [Vendor: %04x]", (unsigned) disp->vendor_id);
				}
				printf("\n");
			}
		}
		return 0;
	}

	if (strcmp(cmd, "bind-all") == 0) {
		printf_color(PRINT_COLOR_YELLOW, PRINT_DEFAULT_BG, "Starting global device binding...\n");
		dm_bind_all_registered();
		return 0;
	}

	if (strcmp(cmd, "bind") == 0) {
		if (!ws_has_arg(ctx, "name") || !ws_has_arg(ctx, "device")) {
			printf_color(PRINT_COLOR_LIGHT_RED, PRINT_DEFAULT_BG, "[ERROR] usage: driver bind <driver> <device>\n");
			return -1;
		}

		wallos_device_t* dev = resolve_device(ws_get_generic(ctx, "device"));
		if (!dev) {
			printf_color(PRINT_COLOR_LIGHT_RED, PRINT_DEFAULT_BG, "[ERROR] no such device\n");
			return -1;
		}

		dm_error_t err = dm_bind_device_by_name(dev, ws_get_generic(ctx, "name"));
		if (err != DM_ERROR_NONE) {
			printf_color(PRINT_COLOR_LIGHT_RED, PRINT_DEFAULT_BG, "[ERROR] bind failed (%d)\n", (int) err);
			return -1;
		}
		return 0;
	}

	if (strcmp(cmd, "info") == 0) {
		if (!ws_has_arg(ctx, "name")) {
			printf_color(PRINT_COLOR_LIGHT_RED, PRINT_DEFAULT_BG, "[ERROR] missing driver name\n");
			return -1;
		}

		const char* name = ws_get_generic(ctx, "name");
		wallos_driver_t* drv = dm_find_driver(name);
		if (drv) {
			printf_color(PRINT_COLOR_LIGHT_CYAN, PRINT_DEFAULT_BG, "Driver: %s\n", drv->name);
			printf("  Match Flags: 0x%llx\n", (unsigned long long) drv->match_flags);
			printf("  Match Mask:  0x%llx\n", (unsigned long long) drv->match_mask);
			if (drv->flags & DM_DRIVER_DISPATCHED_ONLY) {
				printf("  Dispatched only\n");
			}

			if (driver_has_id_table(drv)) {
				printf("  Hardware IDs:\n");
				for (size_t i = 0; i < drv->id_table_count; i++) {
					printf("    %04x:%04x\n", (unsigned) drv->id_table[i].vendor_id, (unsigned) drv->id_table[i].device_id);
				}
			} else if (drv->vendor_id != 0 || drv->device_id != 0) {
				printf("  Hardware ID: %04x:%04x\n", (unsigned) drv->vendor_id, (unsigned) drv->device_id);
			}

			if (!drv->ops.probe) {
				printf("  No probe%s\n", (drv->flags & DM_DRIVER_ALLOW_BIND_GENERIC) ? " (allowed as blind generic)" : "");
			}

			printf("  Active Bindings:\n");
			size_t bound = 0;
			for (device_node_t* node = internal_get_dev_registry(); node; node = node->next) {
				wallos_device_t* dev = node->dev;
				if (dev->bound_driver != drv) continue;
				printf("    %s\n", DM_STR(dev->name));
				bound++;
			}
			if (bound == 0) {
				printf("    (none)\n");
			}
			return 0;
		}
		printf_color(PRINT_COLOR_LIGHT_RED, PRINT_DEFAULT_BG, "[ERROR] driver '%s' not found\n", name);
		return -1;
	}

	printf_color(PRINT_COLOR_LIGHT_RED, PRINT_DEFAULT_BG, "[ERROR] unknown command '%s'\n", cmd);
	return -1;
}