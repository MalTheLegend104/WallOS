#ifndef WALLOS_YLOCK_H
#define WALLOS_YLOCK_H

#include <stdbool.h>
#include <stdint.h>

#include <scheduler/scheduler.h>

/**
 * @brief Yield locks are only supposed to be used for things that are LONG or may do I/O
 * They do not replace spinlocks for short waits, should NEVER be used in an interrupt context
 * Meant to be replaced by mutexes eventually.
 */
typedef struct {
	volatile uint32_t held;
} yield_lock_t;

#define YLOCK_INIT {0}

static inline void yield_lock_init(yield_lock_t* l) { __atomic_store_n(&l->held, 0, __ATOMIC_RELAXED); }

static inline bool yield_lock_trylock(yield_lock_t* l) { return __atomic_exchange_n(&l->held, 1, __ATOMIC_ACQUIRE) == 0; }

static inline void yield_lock_lock(yield_lock_t* l) {
	while (!yield_lock_trylock(l)) {
		/* Test-and-test-and-set. We wait for it to look free (yielding), then retry the exchange. */
		while (__atomic_load_n(&l->held, __ATOMIC_RELAXED)) {
			sched_yield();
		}
	}
}

static inline void yield_lock_unlock(yield_lock_t* l) { __atomic_store_n(&l->held, 0, __ATOMIC_RELEASE); }

#endif /* WALLOS_YLOCK_H */
