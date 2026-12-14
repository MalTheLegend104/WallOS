#include <stdint.h>
#include <system/timer.h>
#include <x86_64/tsc.h>

// Cache the frequency in MHz to make the uptime math fast
static uint64_t tsc_freq_mhz = 0;

// Rating relative to your other clocks: must be above io_delay, below HPET
#define TSC_RATING_INVARIANT 300
#define TSC_RATING_VARIANT   150

static uint64_t tsc_counter_read(counter_clock_t* self) {
	(void) self;
	return rdtsc_serialized();
}

static counter_clock_t tsc_counter_clock = {
	.name = "tsc",
	.rating = TSC_RATING_VARIANT,
	.frequency_hz = 0,
	.counter_bits = 64,
	.read = tsc_counter_read,
};

void timer_no_interrupts_init(void) {
	uint64_t tsc_freq_hz = get_tsc_freq();

	if (tsc_freq_hz == 0) {
		// No TSC, or calibration failed. Don't register a bogus clock;
		// busy waits will fall through to whatever else is registered.
		tsc_freq_mhz = 0;
		return;
	}

	tsc_freq_mhz = tsc_freq_hz / 1000000;
	if (tsc_freq_mhz == 0) {
		tsc_freq_mhz = 1; // Fallback to prevent div-by-zero
	}

	tsc_counter_clock.frequency_hz = tsc_freq_hz;
	tsc_counter_clock.rating = check_tsc_support().invariant ? TSC_RATING_INVARIANT : TSC_RATING_VARIANT;
	counter_clock_register(&tsc_counter_clock);
}

uint64_t timer_uptime_no_interrupts(void) {
	if (tsc_freq_mhz == 0) return 0;

	uint64_t ticks = rdtsc_serialized();

	// We want: nanoseconds = (ticks * 1000) / g_tsc_freq_mhz
	// To prevent 64-bit overflow on long uptimes, we split the division:
	// ns = (ticks / MHz) * 1000 + ((ticks % MHz) * 1000) / MHz

	uint64_t base_ns = (ticks / tsc_freq_mhz) * 1000;
	uint64_t remainder_ns = ((ticks % tsc_freq_mhz) * 1000) / tsc_freq_mhz;

	return base_ns + remainder_ns;
}