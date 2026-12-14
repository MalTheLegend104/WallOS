# Driver Manager

The driver manager keeps the list of registered drivers and dispatchers, and decides which driver gets attached to which device. 
Device discovery is the [device manager's](device_name.md) job.

## Drivers

A driver is a `wallos_driver_t`, (typically) statically allocated by the driver and registered with `dm_register_driver()`.

The driver manager never allocates or frees it, so it must outlive its registration.

| Field                        | Meaning                                                                                                                                     |
| ---------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------- |
| `name`                       | Name shown in `driver list` and used for lookup by `dm_find_driver()` / `dm_bind_device_by_name()`. Should be unique.                       |
| `match_flags`, `match_mask`  | Interface matching. A device matches when `(dev->interfaces & match_mask) == match_flags`.                                                  |
| `vendor_id`, `device_id`     | Single-ID match. `0` is a wildcard. Ignored if `id_table` is set.                                                                           |
| `ops.probe`                  | Optional. Return `0` to accept the device, nonzero to reject it.                                                                            |
| `ops.attach`                 | Optional. Called after the driver is bound. Cannot fail (returns `void`), so do any failable setup in `probe` or handle failure internally. |
| `ops.detach`                 | Optional. Called by `dm_unbind_device()`.                                                                                                   |
| `next`                       | Internal linkage. Don't touch.                                                                                                              |
| `id_table`, `id_table_count` | Optional list of vendor/device pairs. Replaces `vendor_id`/`device_id` when set.                                                            |
| `flags`                      | `DM_DRIVER_*` flags, see below.                                                                                                             |

### Interface matching

Matching uses the [device interface flags](device_name.md#device-interface-flags). `match_mask` says which bits the driver cares about and `match_flags` says what those bits must equal. For a driver that needs PCI and a network MAC:

```c
.match_flags = DEV_INT_PCI | DEV_INT_NET_MAC,
.match_mask  = DEV_INT_PCI | DEV_INT_NET_MAC,
```

Keep `match_flags` a subset of `match_mask`. A flag set in `match_flags` but not in `match_mask` can never match.

### ID matching

Each entry in an `id_table` is a `{ vendor_id, device_id }` pair, and `0` in either field is a wildcard. A device matches the table if it matches any one entry.

```c
static const wallos_device_id_t e1000_ids[] = {
	{ 0x8086, 0x100E },
	{ 0x8086, 0x100F },
	{ 0x8086, 0x10D3 },
};

static wallos_driver_t e1000_driver = {
	.name = "e1000",
	.match_flags = DEV_INT_PCI | DEV_INT_NET_MAC,
	.match_mask  = DEV_INT_PCI | DEV_INT_NET_MAC,
	.id_table = e1000_ids,
	.id_table_count = DM_ID_COUNT(e1000_ids),
	.ops = { .probe = e1000_probe, .attach = e1000_attach, .detach = e1000_detach },
};
```

> Note: `DM_ID_COUNT()` only works on real arrays, not on pointers.

A driver is **ID constrained** if it has an `id_table` (with at least one entry) or a nonzero `vendor_id`/`device_id`. Otherwise it is **generic**. This distinction decides which tier of binding a driver participates in.

### Driver flags

- **`DM_DRIVER_DISPATCHED_ONLY`**: skipped by normal (automatic) matching. The driver is still registered and visible, but it only binds when a dispatcher returns it from `select()`, or when someone binds it explicitly. Use this for drivers that should never be guessed at from IDs or flags alone.
- **`DM_DRIVER_ALLOW_BIND_GENERIC`**: see [Drivers without a probe](#drivers-without-a-probe).

### Drivers without a probe

`probe` is optional, but a driver with no probe has no way to check hardware it doesn't recognize. To keep such drivers from attaching to things they know nothing about:

- A probe-less driver may bind automatically **only by vendor/device ID** (tier 1).
- It is skipped in the generic tier, unless it sets `DM_DRIVER_ALLOW_BIND_GENERIC`. This is for deliberate catch-all drivers.
- **Explicit binds and dispatcher candidates are not restricted.** Someone the specified driver on purpose, so it is trusted.

> Note that a partial ID (`vendor_id` only, or a wildcard device in an `id_table` entry) still counts as ID constrained, so a probe-less driver with only a vendor ID will bind to every matching device from that vendor.
> This is *very* powerful, and should only be used if a vendor distributes a single type of device.

## Dispatchers

Sometimes IDs alone can't tell which driver is right. A family of NICs might share one set of PCI IDs while needing different drivers depending on a revision register. A dispatcher is a separate registered object whose only job is to answer "which driver(s) should be tried for this device?"

```c
typedef struct wallos_dispatcher {
	const char* name;
	uint64_t match_flags;
	uint64_t match_mask;
	uint16_t vendor_id;
	size_t (*select)(struct wallos_device* dev, wallos_driver_t** out, size_t max);
	struct wallos_dispatcher* next;
} wallos_dispatcher_t;
```

- **Matching** works like drivers: `(dev->interfaces & match_mask) == match_flags`. In addition, `vendor_id` may be set if every device the dispatcher handles comes from one vendor (`0` means any vendor). A dispatcher whose vendor doesn't match is skipped.
- **`select()`** writes up to `max` candidates into `out` and returns how many it wrote. Candidates are tried in the order given, so the dispatcher can put the best match first. `max` is `DM_MAX_DISPATCH_CANDIDATES` (8). Returning `0` means "no recommendation".
- A dispatcher **never binds anything itself**. The driver manager runs the normal probe/attach sequence on each candidate.

> Dispatchers cannot nest at the moment. This may be revisited if needed.

### Dispatchers and ID Tables

Use an `id_table` when a list of IDs maps cleanly to one driver.

Use a dispatcher when picking the driver requires logic (reading a register, checking a revision, working around a quirk).

Both can exist at the same time for the same hardware.

### Dispatcher Candidates

Candidates skip the usual flag/ID matching and only go through `probe()`.
If a candidate would *not* have matched on flags and IDs, the driver manager logs a `[DEVMGR] WARNING` over serial but still attempts the bind.

This is meant to expose dispatchers or drivers that are misdeclared, without taking the decision away from the dispatcher.

### `select()`

`select()` is intended to be a black box to the driver manager.
It is allowed to read config space, poke registers, and otherwise investigate the device.
**It should return the device to a neutral/default state before it returns**, so the driver that ends up attached sees a device that is indistinguishable from one `select()` never touched.

> This is not enforced, but is a convention. Regular drivers need to assume that all devices handed to them are in a default, unmodified, state.

## How Binding Works

`dm_bind_device(dev)` tries to find a driver in three tiers, stopping at the first success:

1. **Specific drivers.** Registered drivers that are ID constrained, whose flags and IDs match the device. Drivers marked `DM_DRIVER_DISPATCHED_ONLY` are skipped.
2. **Dispatchers.** Each matching dispatcher is asked for candidates, and each candidate is probed in order.
3. **Generic drivers.** Drivers with no ID constraint whose flags match. `DM_DRIVER_DISPATCHED_ONLY` drivers are skipped, and probe-less drivers are skipped unless they set `DM_DRIVER_ALLOW_BIND_GENERIC`.

Within a tier, drivers are checked in list order, and **the most recently registered driver is checked first**.
Dispatchers are the opposite, the **earliest registered dispatcher has priority**.

For each candidate, the manager calls `probe()` (if present).
A nonzero return rejects the driver and the search continues.
On acceptance the manager sets `dev->bound_driver` and then calls `attach()` (if present).

### Dispatcher Binding

If a dispatcher **with a nonzero `vendor_id`** matches a device but none of its candidates bind, binding **stops** and fails.
A dispatcher that claims a whole vendor is expected to handle it.
The return value is `DM_ERROR_PROBE_FAILED` if at least one candidate was probed, or `DM_ERROR_DEV_NOT_FOUND` if `select()` offered nothing.

A dispatcher with `vendor_id == 0` simply falls through to the next dispatcher, and then to tier 3.

### Explicit Binding

```c
dm_error_t dm_bind_device_with(wallos_device_t* dev, wallos_driver_t* driver);
dm_error_t dm_bind_device_by_name(wallos_device_t* dev, const char* driver_name);
```

These bind one specific driver and skip flag/ID matching and dispatchers entirely.
`probe()` still runs and can still refuse, in which case `DM_ERROR_PROBE_FAILED` is returned.
Both fail with `DM_ERROR_ALREADY_BOUND` if the device already has a driver.
`dm_bind_device_by_name()` returns `DM_ERROR_NOSUCH_DRIVER` if no registered driver has that name.
Explicit binds work on `DM_DRIVER_DISPATCHED_ONLY` drivers.

### Bind All

`dm_bind_all_registered()` walks the device registry and calls `dm_bind_device()` on every device that needs it.

It treats two cases as already handled and does not try to bind them:

- devices with `DEV_INT_ALREADY_BOUND` (self-managed during discovery, e.g. timers)
- devices with `DEV_INT_INTERFACE_ONLY` (synthetic parent nodes)

It prints a `bound/total` summary to serial and the terminal. Both of the cases above count toward the "bound" number.

### Unbinding

`dm_unbind_device(dev)` calls the driver's `detach()` (if present) and clears `dev->bound_driver`. Cleaning up `dev->driver_data` is the driver's responsibility, ideally inside `detach()`. Unbinding a device that has no driver is not an error.

`dm_remove_driver()` only removes the driver from the list. It does **not** unbind devices currently using it, so unbind them first.

## Registry Functions

| Function                       | Notes                                                                                      |
| ------------------------------ | ------------------------------------------------------------------------------------------ |
| `dm_register_driver(drv)`      | Pushes to the front of the list. `DM_ERROR_ALREADY_REGISTERED` if it's already registered. |
| `dm_remove_driver(drv)`        | `DM_ERROR_NOSUCH_DRIVER` if it isn't registered.                                           |
| `dm_find_driver(name)`         | Returns the driver or `NULL`.                                                              |
| `dm_register_dispatcher(disp)` | Appends to the list. `DM_ERROR_ALREADY_REGISTERED` if already registered.                  |
| `dm_remove_dispatcher(disp)`   | `DM_ERROR_NOSUCH_DRIVER` if it isn't registered.                                           |

### Error codes

| Code                          | Meaning                                                                                       |
| ----------------------------- | --------------------------------------------------------------------------------------------- |
| `DM_ERROR_NONE`               | Success.                                                                                      |
| `DM_ERROR_ALREADY_BOUND`      | The device already has a driver.                                                              |
| `DM_ERROR_INVALID_DEV`        | The device pointer was `NULL`.                                                                |
| `DM_ERROR_DEV_NOT_FOUND`      | No driver could be found for the device.                                                      |
| `DM_ERROR_NOSUCH_DRIVER`      | The named driver (or dispatcher, when removing) isn't registered.                             |
| `DM_ERROR_PROBE_FAILED`       | The driver's probe rejected the device, or a vendor-specific dispatcher's candidates all did. |
| `DM_ERROR_NULL_PARAM`         | A required parameter was `NULL`.                                                              |
| `DM_ERROR_ALREADY_REGISTERED` | The driver or dispatcher is already registered.                                               |

## The `driver` Command

`driver_cli()` implements the `driver` terminal command:

- **`driver list`**: lists registered drivers with their match flags/mask (and a `[dispatched-only]` marker where it applies), followed by registered dispatchers with their match values and vendor ID if set.
- **`driver info <name>`**: shows a driver's match flags/mask, whether it is dispatched-only, its hardware IDs (the full `id_table`, or the single legacy ID), whether it has no probe, and the devices it is currently bound to.
- **`driver bind <driver> <device>`**: explicitly binds a driver to a device with `dm_bind_device_by_name()`. The device is resolved with `resolve_device()`, so a name or a path both work.
- **`driver bind-all`**: runs `dm_bind_all_registered()`.

`driver info` can only list devices bound through the driver manager. Devices marked `DEV_INT_ALREADY_BOUND` are managed by their own driver during discovery, never get a `bound_driver`, and won't appear.

## Adding a Driver

1. Define a `wallos_driver_t` with a unique `name`, `match_flags`/`match_mask`, and its `ops`.
2. If the driver supports specific hardware, add an `id_table` (or `vendor_id`/`device_id` for a single ID).
3. Write a `probe()` that actually verifies the hardware. If the driver has no probe, it will only ever auto-bind by ID unless you set `DM_DRIVER_ALLOW_BIND_GENERIC`.
4. If a dispatcher chooses the driver, set `DM_DRIVER_DISPATCHED_ONLY`.
5. Register it with `dm_register_driver()` before the device manager runs `dm_bind_all_registered()`.
6. Free anything in `dev->driver_data` in `detach()`, since the driver manager never touches it.