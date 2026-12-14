#include <arch.h>
#include <memory/kernel_alloc.h>
#include <string.h>
#include <system/timer.h>

static counter_clock_t* counter_list = NULL;
static counter_clock_t* counter_best = NULL;
static interval_clock_t* interval_list = NULL;
static interval_clock_t* interval_best = NULL;
static wallclock_t* wallclock_list = NULL;
static wallclock_t* wallclock_best = NULL;

// In an attempt at having as much information about what we've initialized, we have /dev/timer/
// This lives for the life of the OS
static wallos_device_t* timer_root_dev = NULL;

// Internal storage for the total system uptime, in microseconds
static volatile uint64_t system_uptime_us = 0;

// List of all of our current timer callbacks
static timer_callback_t* callback_list = NULL;

// ------------------------------------------------------------------------------------------------
// Cached clock for us/ns waits
// ------------------------------------------------------------------------------------------------

// This cache holds the pointer to the best clock, the read() function for that clock,
// and computed ticks_per_X so we avoid division on every call.
// This makes time calculations a simple 64x64->128-bit multiply + shift
typedef struct {
	counter_clock_t* clock;
	uint64_t (*read)(counter_clock_t* self);
	uint64_t ticks_per_us_q32; /* (frequency_hz << 32) / 1,000,000 */
	uint64_t ticks_per_ns_q32; /* (frequency_hz << 32) / 1,000,000,000 */
} best_counter_cache_t;

#define TICK_SCALE_SHIFT 32

static best_counter_cache_t best_counter_cache = {0};

static void refresh_best_counter_cache(void) {
	if (!counter_best) {
		// idk how we got here, but if there's no best counter, we need to make sure the cache is zero
		best_counter_cache = (best_counter_cache_t) {0};
		return;
	}

	best_counter_cache.clock = counter_best;
	best_counter_cache.read = counter_best->read;

	best_counter_cache.ticks_per_us_q32 = (uint64_t) (((__uint128_t) counter_best->frequency_hz << TICK_SCALE_SHIFT) / 1000000ULL);
	best_counter_cache.ticks_per_ns_q32 = (uint64_t) (((__uint128_t) counter_best->frequency_hz << TICK_SCALE_SHIFT) / 1000000000ULL);
}


// ------------------------------------------------------------------------------------------------
// Counter Clock
// ------------------------------------------------------------------------------------------------

int counter_clock_register(counter_clock_t* clock) {
	if (!clock || !clock->read) return -1;

	clock->next = counter_list;
	counter_list = clock;

	if (!counter_best || clock->rating > counter_best->rating) {
		counter_best = clock;
		refresh_best_counter_cache();
	}

	return 0;
}

counter_clock_t* counter_clock_get_by_name(const char* name) {
	for (counter_clock_t* c = counter_list; c; c = c->next)
		if (strcmp(c->name, name) == 0) return c;
	return NULL;
}

counter_clock_t* counter_clock_get_best(void) { return counter_best; }
uint64_t counter_clock_read(counter_clock_t* clock) { return clock->read(clock); }
counter_clock_t* counter_clock_get_first(void) { return counter_list; }

// ------------------------------------------------------------------------------------------------
// Interval Clock
// ------------------------------------------------------------------------------------------------

int interval_clock_register(interval_clock_t* clock) {
	if (!clock) return -1;

	clock->next = interval_list;
	interval_list = clock;

	if (!interval_best || clock->rating > interval_best->rating)
		interval_best = clock;

	return 0;
}

interval_clock_t* interval_clock_get_by_name(const char* name) {
	for (interval_clock_t* c = interval_list; c; c = c->next)
		if (strcmp(c->name, name) == 0) return c;
	return NULL;
}

interval_clock_t* interval_clock_get_best(void) { return interval_best; }
interval_clock_t* interval_clock_get_first(void) { return interval_list; }

// ------------------------------------------------------------------------------------------------
// Wall Clock
// ------------------------------------------------------------------------------------------------

int wallclock_register(wallclock_t* clock) {
	if (!clock || !clock->read) return -1;

	clock->next = wallclock_list;
	wallclock_list = clock;

	if (!wallclock_best || clock->rating > wallclock_best->rating)
		wallclock_best = clock;

	return 0;
}

bool wallclock_read(wall_time_t* out) {
	if (!wallclock_best) return false;
	wallclock_best->read(wallclock_best, out);
	return true;
}

wallclock_t* wallclock_get_best(void) { return wallclock_best; }
wallclock_t* wallclock_get_first(void) { return wallclock_list; }

int64_t wallclock_unix(void) {
	wall_time_t now;
	if (!wallclock_read(&now)) return -1; // no wallclock registered
	return wall_time_to_unix(now);
}

// ------------------------------------------------------------------------------------------------
// Wall Time Conversion
//
// Proleptic Gregorian calendar, UTC, no leap seconds
// Based on Howard Hinnant's days_from_civil / civil_from_days algorithms
// ------------------------------------------------------------------------------------------------

int64_t wall_time_to_unix(wall_time_t time) {
	/* Count years from March so the leap day falls at the end of the year */
	int64_t year = (int64_t) time.year - (time.month <= 2);
	int64_t era = (year >= 0 ? year : year - 399) / 400;
	int64_t yoe = year - era * 400;                                    // [0, 399]
	int64_t mp = time.month > 2 ? time.month - 3 : time.month + 9;     // March = 0
	int64_t doy = (153 * mp + 2) / 5 + time.day - 1;                   // [0, 365]
	int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;               // [0, 146096]
	int64_t days = era * 146097 + doe - 719468;                        // 719468 = 0000-03-01 to 1970-01-01

	return days * SECONDS_PER_DAY + time.hour * 3600 + time.minute * 60 + time.second;
}

wall_time_t unix_to_wall_time(int64_t timestamp) {
	// Clamp to what wall_time_t can represent
	if (timestamp < UNIX_MIN_WALL_TIME) timestamp = UNIX_MIN_WALL_TIME;
	if (timestamp > UNIX_MAX_WALL_TIME) timestamp = UNIX_MAX_WALL_TIME;

	// floor for pre-1970 times
	int64_t days = timestamp / SECONDS_PER_DAY;
	int64_t secs = timestamp % SECONDS_PER_DAY;
	if (secs < 0) {
		secs += SECONDS_PER_DAY;
		days--;
	}

	days += 719468;
	int64_t era = (days >= 0 ? days : days - 146096) / 146097;
	int64_t doe = days - era * 146097;                                      // [0, 146096]
	int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;    // [0, 399]
	int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);                  // [0, 365]
	int64_t mp = (5 * doy + 2) / 153;                                       // March = 0
	int64_t month = mp < 10 ? mp + 3 : mp - 9;

	return (wall_time_t) {
		.year = (uint16_t) (yoe + era * 400 + (month <= 2)),
		.month = (uint8_t) month,
		.day = (uint8_t) (doy - (153 * mp + 2) / 5 + 1),
		.hour = (uint8_t) (secs / 3600),
		.minute = (uint8_t) (secs / 60 % 60),
		.second = (uint8_t) (secs % 60),
	};
}

// ------------------------------------------------------------------------------------------------
// Busy Wait & Uptime
// ------------------------------------------------------------------------------------------------

void busy_wait_ns(uint32_t ns) {
	if (!best_counter_cache.clock) return;

	uint64_t ticks_needed = (uint64_t) ((((__uint128_t) ns * best_counter_cache.ticks_per_ns_q32) + ((1ULL << TICK_SCALE_SHIFT) - 1)) >> TICK_SCALE_SHIFT);
	if (ticks_needed == 0) ticks_needed = 1; /* round short waits up to 1 tick */

	uint64_t (*read)(counter_clock_t*) = best_counter_cache.read;
	counter_clock_t* cs = best_counter_cache.clock;

	uint64_t start = read(cs);
	while ((read(cs) - start) < ticks_needed) {}
}

void busy_wait_us(uint32_t us) {
	if (!best_counter_cache.clock) return;

	uint64_t ticks_needed = (uint64_t) ((((__uint128_t) us * best_counter_cache.ticks_per_us_q32) + ((1ULL << TICK_SCALE_SHIFT) - 1)) >> TICK_SCALE_SHIFT);
	if (ticks_needed == 0) ticks_needed = 1;  // round short waits up to 1 tick

	uint64_t (*read)(counter_clock_t*) = best_counter_cache.read;
	counter_clock_t* cs = best_counter_cache.clock;

	// Unsigned subtraction handles single wraparound correctly as long as read() is consistent about masking to counter_bits width
	uint64_t start = read(cs);
	while ((read(cs) - start) < ticks_needed) {}
}


void busy_wait_ms(uint32_t ms) { busy_wait_us(ms * 1000); }

static void insert_callback_sorted(timer_callback_t* cb) {
	if (!callback_list || cb->target_time_us < callback_list->target_time_us) {
		cb->next = callback_list;
		callback_list = cb;
		return;
	}

	timer_callback_t* curr = callback_list;
	while (curr->next && curr->next->target_time_us <= cb->target_time_us) {
		curr = curr->next;
	}

	cb->next = curr->next;
	curr->next = cb;
}

void timer_register_callback(timer_callback_t* cb, uint64_t interval_us, bool periodic) {
	if (!cb || !cb->callback_fn || interval_us == 0) return;

	cpu_disable_interrupts();

	cb->interval_us = periodic ? interval_us : 0;
	cb->target_time_us = system_uptime_us + interval_us;

	insert_callback_sorted(cb);

	cpu_enable_interrupts();
}

void timer_remove_callback(timer_callback_t* cb) {
	if (!callback_list || !cb) return;

	cpu_disable_interrupts();

	if (callback_list == cb) {
		callback_list = cb->next;
	} else {
		timer_callback_t* curr = callback_list;
		while (curr->next) {
			if (curr->next == cb) {
				curr->next = cb->next;
				break;
			}
			curr = curr->next;
		}
	}

	cpu_enable_interrupts();
}

void timer_tick_us(uint32_t us) {
	system_uptime_us += us;

	// Process callbacks
	while (callback_list && callback_list->target_time_us <= system_uptime_us) {

		timer_callback_t* cb = callback_list;
		callback_list = cb->next;

		if (cb->callback_fn) {
			cb->callback_fn(cb, cb->ctx);
		}

		// Periodic timer re-arming
		if (cb->interval_us > 0) {
			// There is a chance that our clock interrupt isn't fired exactly on the same interval every time
			// Re-arm based on when it was *supposed* to fire to prevent drift
			cb->target_time_us += cb->interval_us;

			// We need to make sure this callback doesn't get fired a ton of times if the interrupt system gets backed up
			// The system may fire a ton of interrupts back to back if we disable interrupts for a long time
			// If this is the case, we make sure to bind the interval to the current time
			if (cb->target_time_us <= system_uptime_us) {
				cb->target_time_us = system_uptime_us + cb->interval_us;
			}

			insert_callback_sorted(cb);
		}
	}
}

uint64_t timer_uptime_us(void) { return system_uptime_us; }
uint64_t timer_uptime_ms(void) { return system_uptime_us / 1000ULL; }

wallos_device_t* get_root_timer() {
	if (timer_root_dev == NULL) {
		timer_root_dev = (wallos_device_t*) kcalloc(1, sizeof(wallos_device_t));
		timer_root_dev->interfaces = DEV_INT_TIMER | DEV_INT_INTERFACE_ONLY;
		timer_root_dev->name = "timer";
		register_device(timer_root_dev);
	}
	return timer_root_dev;
}