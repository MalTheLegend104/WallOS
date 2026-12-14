#ifndef WALLOS_NIC_H
#define WALLOS_NIC_H

/* A survey of the NICs I have across various systems, along with associated (linux) driver name:
 * Intel:
 *     - 82574L (discrete PCIe NIC)
 *     - I217-LM (old optiplex)
 *     - I219-LM (x3. 2x LM6, 1x LM7) (laptops & i7 optiplex)
 *     - I350 (x4 technically, one supermicro server board)
 *
 * I350 is the igb driver, all others are e1000e
 *
 * Broadcom:
 *     - BCM5720 (dell emc server) (tg3)
 *     - BCM57766 (mac mini) (tg3)
 *     - BCM2711 (rasp pi) (weird SoC stuff)
 *
 * Realtek:
 *     - RTL8111/8168/8211/8411 (x2, shuttle & apu1d) (r8169)
 *     - RTL8125 (desktop) (r8169)
 */

#include <memory/spinlock.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NIC_NAME_MAX    16
#define NIC_MAC_LEN     6
#define NIC_ETH_HDR_LEN 14   // dst(6) + src(6) + ethertype(2)
#define NIC_DEFAULT_MTU 1500 // payload MTU, so the largest frame is mtu + NIC_ETH_HDR_LEN

// printf helpers for MAC addresses: printf(NIC_MAC_FMT, NIC_MAC_ARGS(nic->mac));
#define NIC_MAC_FMT     "%02X:%02X:%02X:%02X:%02X:%02X"
#define NIC_MAC_ARGS(m) (m)[0], (m)[1], (m)[2], (m)[3], (m)[4], (m)[5]

	/* Locking
	 *
	 * Each NIC has two locks, and there is one registry lock for the list of NICs:
	 *
	 *   tx_lock:       held around ops->send. Protects the driver's TX ring and the tx_* stats.
	 *   rx_lock:       held around ops->poll and nic_set_rx_handler. Protects the driver's RX ring, the rx handler, and the rx_* stats.
	 *   registry lock: held while walking or changing the list of NICs.
	 *
	 * Lock order is registry -> rx -> tx. The locks are not recursive, so:
	 *
	 *   - An rx handler MAY call nic_send() (it takes tx_lock, which poll doesn't hold).
	 *   - An rx handler MUST NOT call:
	 *         - nic_poll(),
	 *         - nic_set_rx_handler(),
	 *         - nic_register(),
	 *         - nic_unregister(),
	 *         - or the nic_get_* / nic_count() lookups (nic_poll_all() holds the registry lock while polling).
	 *   - Driver code reached through ops->send / ops->poll is already serialized, so it needs no
	 *     locking of its own for the rings, as long as it is only reached through the NIC layer.
	 *
	 * The spinlocks do not disable interrupts.
	 * Don't call into the NIC layer from an interrupt handler that can preempt a holder of these locks on the same CPU.
	 */

	typedef struct nic nic_t;

	/**
	 * @brief Called for every good frame the NIC receives.
	 *
	 * @param nic  The NIC the frame arrived on.
	 * @param data Frame starting at the destination MAC. No FCS.
	 * @param len  Frame length in bytes.
	 * @param ctx  Context pointer given to nic_set_rx_handler().
	 *
	 * `data` is only valid for the duration of the callback. Copy it if you need to keep it.
	 * The NIC's rx lock is held during the callback, so keep it short (see the locking notes above).
	 */
	typedef void (*nic_rx_fn)(nic_t* nic, const uint8_t* data, uint16_t len, void* ctx);

	/**
	 * Operations a driver provides
	 */
	typedef struct {
		// Copy the frame into the hardware queue
		// Returns false if it can't take it right now
		bool (*send)(nic_t* nic, const void* data, uint16_t len);

		// Process anything the hardware has received (calls nic_rx() for each frame)
		void (*poll)(nic_t* nic);

		// Current link state. If NULL, the link is assumed to be up.
		// Called without a lock held
		bool (*link_up)(nic_t* nic);
	} nic_ops_t;

	typedef struct {
		uint64_t rx_packets;
		uint64_t rx_bytes;
		uint64_t rx_errors; // frames the hardware or the driver reported as bad
		uint64_t rx_dropped; // good frames nobody was around to receive
		uint64_t tx_packets;
		uint64_t tx_bytes;
		uint64_t tx_dropped; // frames rejected by nic_send() or the driver
	} nic_stats_t;

	struct nic {
		// Filled in by the driver before nic_register()
		uint8_t mac[NIC_MAC_LEN];
		uint16_t mtu; // 0 means NIC_DEFAULT_MTU
		const nic_ops_t* ops;
		void* priv; // driver state, owned by the driver

		// Managed by the NIC layer

		char name[NIC_NAME_MAX]; // "eth0", "eth1", ...
		nic_rx_fn rx_cb;
		void* rx_ctx;
		nic_stats_t stats;
		spinlock_t* tx_lock; // created by nic_register(), destroyed by nic_unregister()
		spinlock_t* rx_lock;
		nic_t* next; // registry list
	};

	// ------------------------------------------------------------------------------------------------
	// ------------------------------------------------------------------------------------------------
	// Driver Calls
	// ------------------------------------------------------------------------------------------------
	// ------------------------------------------------------------------------------------------------

	/**
	 * @brief Adds a NIC to the registry, creates its locks, and assigns it a name.
	 *
	 * The nic_t is owned by the driver (typically embedded in its device struct) and must stay valid until nic_unregister().
	 * Fill in mac, ops, and priv first.
	 * Ensure that registers do not race each other.
	 *
	 * @return false if the NIC is invalid, already registered, or a lock couldn't be created.
	 */
	bool nic_register(nic_t* nic);

	/**
	 * @brief Removes a NIC from the registry, waits for send/poll calls to finish, clears the rx handler, and destroys the NIC's locks.
	 *
	 * After this returns nothing in the NIC layer will touch the nic_t, so the driver may free it.
	 * Callers that kept a nic_t* must stop using it before calling this.
	 */
	void nic_unregister(nic_t* nic);

	/**
	 * @brief Hands a received frame to the registered handler.
	 *
	 * Only call this from inside ops->poll.
	 * It relies on the rx lock that nic_poll() already holds, and does no locking of its own.
	 */
	void nic_rx(nic_t* nic, const uint8_t* data, uint16_t len);

	/** @brief Counts a bad frame the driver chose not to pass up.
	 *
	 * Only call this from inside ops->poll.
	 * It relies on the rx lock that nic_poll() already holds, and does no locking of its own.
	 */
	void nic_rx_error(nic_t* nic);

	// ------------------------------------------------------------------------------------------------
	// ------------------------------------------------------------------------------------------------
	// Network Stack
	// ------------------------------------------------------------------------------------------------
	// ------------------------------------------------------------------------------------------------

	/**
	 * @brief Sets (or with cb == NULL, clears) the handler for received frames.
	 *
	 * Takes the rx lock, so it waits for any poll in progress.
	 * Don't call it from a handler.
	 */
	void nic_set_rx_handler(nic_t* nic, nic_rx_fn cb, void* ctx);

	/**
	 * @brief Sends a complete Ethernet frame (header included, no FCS).
	 *
	 * The frame is copied by the driver, so the caller may reuse its buffer immediately.
	 * @return false if the frame was rejected (too short/long, or the driver had no room).
	 */
	bool nic_send(nic_t* nic, const void* data, uint16_t len);

	/** @brief Polls one NIC for received frames. */
	void nic_poll(nic_t* nic);

	/** @brief Polls every registered NIC. Holds the registry lock while doing so. */
	void nic_poll_all(void);

	/** @brief Returns the link state (true if the driver doesn't report one). */
	bool nic_link_up(nic_t* nic);

	// ---- Lookup ---------------------------------------------------------------

	size_t nic_count(void);

	/**
	 * These return a pointer after dropping the registry lock, so the NIC could be unregistered right after.
	 * It could also technically be freed right after.
	 * The drivers themselves will not currently unload, so this isn't a problem for now, but will be later.
	 */
	nic_t* nic_get_by_index(size_t index);
	nic_t* nic_get_by_name(const char* name);

	/** @brief Prints name, MAC, link state, and counters. */
	void nic_dump(nic_t* nic);

#ifdef __cplusplus
}
#endif

#endif // WALLOS_NIC_H