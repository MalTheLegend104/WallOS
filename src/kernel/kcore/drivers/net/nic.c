#include <drivers/net/nic.h>

#include <drivers/serial.h>
#include <stdio.h>
#include <string.h>

// The registry is a singly linked list of registered NICs, in registration order.
// I don't really know why I made this a singly linked list, it's kinda annoying, but I dont feel like changing it
// Everything below is protected by nic_registry_lock
static spinlock_t* nic_registry_lock = NULL;
static nic_t* nic_head = NULL;
static size_t nic_registered = 0;
static uint32_t nic_next_id = 0; // never reused, so a name always refers to the same NIC

// The registry lock can't be statically initialized, so it's created on the first registration
static bool nic_registry_init(void) {
	if (!nic_registry_lock) nic_registry_lock = spinlock_create();
	return nic_registry_lock != NULL;
}

bool nic_register(nic_t* nic) {
	if (!nic || !nic->ops || !nic->ops->send) return false;
	if (!nic_registry_init()) return false;

	// Create the locks before taking the registry lock, so we don't allocate while holding it
	spinlock_t* tx_lock = spinlock_create();
	spinlock_t* rx_lock = spinlock_create();
	if (!tx_lock || !rx_lock) goto fail_unlocked;

	spinlock_lock(nic_registry_lock);

	// Walk to the tail, rejecting duplicates on the way
	nic_t** link = &nic_head;
	for (; *link; link = &(*link)->next) {
		if (*link == nic) {
			spinlock_unlock(nic_registry_lock);
			goto fail_unlocked;
		}
	}

	if (nic->mtu == 0) nic->mtu = NIC_DEFAULT_MTU;

	memset(&nic->stats, 0, sizeof(nic->stats));
	nic->tx_lock = tx_lock;
	nic->rx_lock = rx_lock;
	nic->next = NULL;
	snprintf(nic->name, sizeof(nic->name), "eth%u", (unsigned) nic_next_id++);

	*link = nic;
	nic_registered++;

	spinlock_unlock(nic_registry_lock);

	printf("[NIC] Registered %s " NIC_MAC_FMT " (mtu %u)\r\n", nic->name, NIC_MAC_ARGS(nic->mac), (unsigned) nic->mtu);
	return true;

fail_unlocked:
	if (tx_lock) spinlock_destroy(tx_lock);
	if (rx_lock) spinlock_destroy(rx_lock);
	return false;
}

void nic_unregister(nic_t* nic) {
	if (!nic || !nic_registry_lock) return;

	// Unlink first, so nic_poll_all() and the lookups can no longer reach it
	spinlock_lock(nic_registry_lock);

	nic_t** link = &nic_head;
	while (*link && *link != nic) link = &(*link)->next;

	if (!*link) { // wasn't registered
		spinlock_unlock(nic_registry_lock);
		return;
	}

	*link = nic->next;
	nic->next = NULL;
	nic_registered--;

	spinlock_unlock(nic_registry_lock);

	// Drain anything that was already past the registry lookup
	// Taking each lock waits for the current holder
	// Clearing the handler under rx_lock means it can't be called after this
	spinlock_lock(nic->rx_lock);
	nic->rx_cb = NULL;
	nic->rx_ctx = NULL;
	spinlock_unlock(nic->rx_lock);

	spinlock_lock(nic->tx_lock);
	spinlock_unlock(nic->tx_lock);

	spinlock_destroy(nic->rx_lock);
	spinlock_destroy(nic->tx_lock);
	nic->rx_lock = NULL;
	nic->tx_lock = NULL;
}

void nic_set_rx_handler(nic_t* nic, nic_rx_fn cb, void* ctx) {
	if (!nic) return;

	// Not registered yet means nothing can be polling, so there's nothing to lock against.
	if (!nic->rx_lock) {
		nic->rx_ctx = ctx;
		nic->rx_cb = cb;
		return;
	}

	spinlock_lock(nic->rx_lock);
	nic->rx_ctx = ctx;
	nic->rx_cb = cb;
	spinlock_unlock(nic->rx_lock);
}

// Called from ops->poll, which nic_poll() runs with rx_lock held
void nic_rx(nic_t* nic, const uint8_t* data, uint16_t len) {
	if (!nic || !data) return;

	// Anything shorter than an Ethernet header can't be a valid frame
	if (len < NIC_ETH_HDR_LEN) {
		nic->stats.rx_errors++;
		return;
	}

	nic->stats.rx_packets++;
	nic->stats.rx_bytes += len;

	if (!nic->rx_cb) {
		nic->stats.rx_dropped++;
		return;
	}

	nic->rx_cb(nic, data, len, nic->rx_ctx);
}

// Called from ops->poll, which nic_poll() runs with rx_lock held
void nic_rx_error(nic_t* nic) {
	if (nic) nic->stats.rx_errors++;
}

bool nic_send(nic_t* nic, const void* data, uint16_t len) {
	if (!nic || !nic->ops || !nic->ops->send || !nic->tx_lock) return false;

	spinlock_lock(nic->tx_lock);

	// Data exists, at least the ethernet header, and header length isn't too long (MTU+header)
	bool ok = data
		&& len >= NIC_ETH_HDR_LEN
		&& len <= (uint32_t) nic->mtu + NIC_ETH_HDR_LEN
		&& nic->ops->send(nic, data, len);

	if (ok) {
		nic->stats.tx_packets++;
		nic->stats.tx_bytes += len;
	} else {
		nic->stats.tx_dropped++;
	}

	spinlock_unlock(nic->tx_lock);
	return ok;
}

void nic_poll(nic_t* nic) {
	if (!nic || !nic->ops || !nic->ops->poll || !nic->rx_lock) return;

	spinlock_lock(nic->rx_lock);
	nic->ops->poll(nic);
	spinlock_unlock(nic->rx_lock);
}

// Another day, another thing that should be a task, but I dont want to deal with the scheduler or the IDT right now
void nic_poll_all(void) {
	if (!nic_registry_lock) return;

	// The registry lock is held for the whole walk so a NIC can't be unregistered (and freed) out from under us
	// This is why handlers can't call the registry functions
	spinlock_lock(nic_registry_lock);
	for (nic_t* it = nic_head; it; it = it->next) {
		nic_poll(it);
	}
	spinlock_unlock(nic_registry_lock);
}

bool nic_link_up(nic_t* nic) {
	if (!nic || !nic->ops) return false;
	if (!nic->ops->link_up) return true;
	return nic->ops->link_up(nic);
}

size_t nic_count(void) {
	if (!nic_registry_lock) return 0;

	spinlock_lock(nic_registry_lock);
	size_t count = nic_registered;
	spinlock_unlock(nic_registry_lock);

	return count;
}

nic_t* nic_get_by_index(size_t index) {
	if (!nic_registry_lock) return NULL;

	nic_t* found = NULL;

	spinlock_lock(nic_registry_lock);
	for (nic_t* it = nic_head; it; it = it->next) {
		if (index-- == 0) {
			found = it;
			break;
		}
	}
	spinlock_unlock(nic_registry_lock);

	return found;
}

nic_t* nic_get_by_name(const char* name) {
	if (!name || !nic_registry_lock) return NULL;

	nic_t* found = NULL;

	spinlock_lock(nic_registry_lock);
	for (nic_t* it = nic_head; it; it = it->next) {
		if (strcmp(it->name, name) == 0) {
			found = it;
			break;
		}
	}
	spinlock_unlock(nic_registry_lock);

	return found;
}

void nic_dump(nic_t* nic) {
	if (!nic) return;

	// Copy the counters under their locks, then print without holding anything
	nic_stats_t s = nic->stats;
	if (nic->rx_lock && nic->tx_lock) {
		spinlock_lock(nic->rx_lock);
		s.rx_packets = nic->stats.rx_packets;
		s.rx_bytes = nic->stats.rx_bytes;
		s.rx_errors = nic->stats.rx_errors;
		s.rx_dropped = nic->stats.rx_dropped;
		spinlock_unlock(nic->rx_lock);

		spinlock_lock(nic->tx_lock);
		s.tx_packets = nic->stats.tx_packets;
		s.tx_bytes = nic->stats.tx_bytes;
		s.tx_dropped = nic->stats.tx_dropped;
		spinlock_unlock(nic->tx_lock);
	}

	printf_serial("[NIC] %s " NIC_MAC_FMT " mtu=%u link=%s\r\n", nic->name, NIC_MAC_ARGS(nic->mac), (unsigned) nic->mtu, nic_link_up(nic) ? "up" : "down");
	printf_serial("[NIC]   rx: %llu pkts, %llu bytes, %llu errors, %llu dropped\r\n", (unsigned long long) s.rx_packets, (unsigned long long) s.rx_bytes, (unsigned long long) s.rx_errors, (unsigned long long) s.rx_dropped);
	printf_serial("[NIC]   tx: %llu pkts, %llu bytes, %llu dropped\r\n", (unsigned long long) s.tx_packets, (unsigned long long) s.tx_bytes, (unsigned long long) s.tx_dropped);
}