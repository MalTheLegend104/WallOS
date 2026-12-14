#ifndef WALLOS_DRIVER_MANAGER_H
#define WALLOS_DRIVER_MANAGER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

	struct wallos_device;

	typedef struct {
		int (*probe)(struct wallos_device* dev);
		void (*attach)(struct wallos_device* dev);
		void (*detach)(struct wallos_device* dev);
	} wallos_driver_ops_t;

	/** A single vendor/device pair. 0 in either field is a wildcard. */
	typedef struct {
		uint16_t vendor_id;
		uint16_t device_id;
	} wallos_device_id_t;

/** Number of entries in a static wallos_device_id_t array. */
#define DM_ID_COUNT(tbl) (sizeof(tbl) / sizeof((tbl)[0]))

	typedef struct wallos_driver {
		const char* name;

		// Matching
		uint64_t match_flags;
		uint64_t match_mask;

		// Optional single-ID matching. Ignored if id_table is set.
		uint16_t vendor_id;
		uint16_t device_id;

		// Callbacks
		wallos_driver_ops_t ops;

		// Internal linkage
		struct wallos_driver* next;

		// Optional ID list.
		// If id_table is non-NULL (and count > 0) it replaces vendor_id/device_id.
		const wallos_device_id_t* id_table;
		size_t id_table_count;

		// DM_DRIVER_* flags
		uint32_t flags;
	} wallos_driver_t;

/** Max number of candidate drivers a dispatcher can return from select(). */
#define DM_MAX_DISPATCH_CANDIDATES 8

	/**
	 * @brief A dispatcher decides *which* driver should handle a device.
	 *
	 * A dispatcher never binds anything itself.
	 * It inspects the device and recommends drivers, in the order they should be tried.
	 * The driver manager runs the normal probe/attach sequence on each candidate until one succeeds.
	 */
	typedef struct wallos_dispatcher {
		const char* name;

		// Matching (same semantics as drivers)
		uint64_t match_flags;
		uint64_t match_mask;

		// If every device this dispatcher handles has the same vendor, set it here.
		// 0 = any vendor.
		uint16_t vendor_id;

		/**
		 * @param dev Device being bound.
		 * @param out Array provided by the DM to write candidates into, in order of preference.
		 * @param max Capacity of out (DM_MAX_DISPATCH_CANDIDATES).
		 * @return Number of candidates written to out. 0 means "no recommendation".
		 */
		size_t (*select)(struct wallos_device* dev, wallos_driver_t** out, size_t max);

		// Internal linkage
		struct wallos_dispatcher* next;
	} wallos_dispatcher_t;

	typedef enum {
		DM_ERROR_NONE = 0,          // No Error
		DM_ERROR_ALREADY_BOUND = 1, // Device has already been bound
		DM_ERROR_INVALID_DEV,       // Device is invalid for some reason
		DM_ERROR_DEV_NOT_FOUND,     // Device was not found / no driver found for it
		DM_ERROR_NOSUCH_DRIVER,     // Driver was not found
		DM_ERROR_PROBE_FAILED,      // Driver rejected the device
		DM_ERROR_NULL_PARAM,        // Parameter passed was NULL
		DM_ERROR_ALREADY_REGISTERED // Driver/dispatcher is already registered
	} device_manager_error_t;

	typedef device_manager_error_t dm_error_t;

	// ---------------------------------------------------------------------------------------------
	// Flags
	// ---------------------------------------------------------------------------------------------

/**
 * The driver is skipped by normal matching (specific and generic tiers).
 * It can only be bound when a dispatcher returns it from select(), or explicitly.
 * It is still registered and visible like any other driver.
 */
#define DM_DRIVER_DISPATCHED_ONLY (1u << 0)

/**
 * A driver with no probe() can only be automatically bound by vendor/device ID.
 * Without a probe it has no way to verify hardware it doesn't recognize.
 * As a general rule, something without probe() is NOT allowed to act as a generic catch-all.
 * Set this flag to let a probe-less driver bind in the generic tier anyway.
 * Has no effect on drivers that define probe(), or on ID-matched binding.
 * This flag is ignored on explicit binds and dispatcher candidates.
 */
#define DM_DRIVER_ALLOW_BIND_GENERIC (1u << 1)

	// ---------------------------------------------------------------------------------------------
	// Drivers
	// ---------------------------------------------------------------------------------------------

	/**
	 * @brief Register a driver. Newest registered drivers are checked first.
	 * @return DM_ERROR_ALREADY_REGISTERED if the driver is already in the list.
	 */
	dm_error_t dm_register_driver(wallos_driver_t* driver);

	/**
	 * @brief Remove a driver from the registry.
	 */
	dm_error_t dm_remove_driver(wallos_driver_t* driver);

	/**
	 * @brief Find a registered driver by name.
	 * @return The driver, or NULL if not found.
	 */
	wallos_driver_t* dm_find_driver(const char* name);

	// ---------------------------------------------------------------------------------------------
	// Dispatchers
	// ---------------------------------------------------------------------------------------------

	/**
	 * @brief Register a dispatcher.
	 * @return DM_ERROR_ALREADY_REGISTERED if the dispatcher is already in the list.
	 */
	dm_error_t dm_register_dispatcher(wallos_dispatcher_t* dispatcher);

	/**
	 * @brief Remove a dispatcher from the registry.
	 */
	dm_error_t dm_remove_dispatcher(wallos_dispatcher_t* dispatcher);

	// ---------------------------------------------------------------------------------------------
	// Binding
	// ---------------------------------------------------------------------------------------------

	/**
	 * @brief Automatically bind a driver to a device.
	 *
	 * Order:
	 *  1. Specific drivers (have an id_table or vendor/device ID), flags + ID must match.
	 *  2. Dispatchers whose flags/vendor match. Candidates are probed in the order returned.
	 *     A vendor-specific dispatcher that matches but fails to bind ends the search.
	 *  3. Generic drivers (flag match only, no ID constraint).
	 *
	 * Drivers marked DM_DRIVER_DISPATCHED_ONLY are skipped in tiers 1 and 3.
	 *
	 * @return DM_ERROR_NONE on success. DM_ERROR_PROBE_FAILED if a vendor-specific dispatcher
	 *         recommended drivers that all rejected the device. DM_ERROR_DEV_NOT_FOUND otherwise.
	 */
	dm_error_t dm_bind_device(struct wallos_device* dev);

	/**
	 * @brief Explicitly bind a specific driver to a device.
	 * Skips flag/ID matching and dispatchers. The driver's probe() may still refuse.
	 */
	dm_error_t dm_bind_device_with(struct wallos_device* dev, wallos_driver_t* driver);

	/**
	 * @brief Same as dm_bind_device_with(), looking the driver up by name.
	 */
	dm_error_t dm_bind_device_by_name(struct wallos_device* dev, const char* driver_name);

	/**
	 * @brief Cleanly detaches a driver from a device.
	 */
	dm_error_t dm_unbind_device(struct wallos_device* dev);

	/**
	 * @brief Iterates through all registered devices and attempts to bind drivers to any device that is not currently bound.
	 */
	void dm_bind_all_registered(void);

	int driver_cli(int argc, char** argv);

#ifdef __cplusplus
}
#endif
#endif // WALLOS_DRIVER_MANAGER_H