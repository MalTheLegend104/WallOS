#include <memory/virtual_mem.h>
#include <stdint.h>
#include <syscall/syscall.h>
#include <syscall/syscall_common.h>
#include <syscall/syscall_returns.h>
#include <system/timer.h>

// This is the timespec struct that mlibc will use
// time_t is only ever a 64 bit int
typedef int64_t time_t;
struct timespec {
	time_t tv_sec;
	long tv_nsec;
};

#define CLOCK_REALTIME           0
#define CLOCK_MONOTONIC          1
#define CLOCK_PROCESS_CPUTIME_ID 2
#define CLOCK_THREAD_CPUTIME_ID  3
#define CLOCK_MONOTONIC_RAW      4
#define CLOCK_REALTIME_COARSE    5
#define CLOCK_MONOTONIC_COARSE   6
#define CLOCK_BOOTTIME           7
#define CLOCK_REALTIME_ALARM     8
#define CLOCK_BOOTTIME_ALARM     9
#define CLOCK_TAI                11

SYSCALL(get_clock) {
	// argument 0 is the "clock type"
	// we're going to mostly ignore this for now. see `man clock_gettime`
	// we will follow the linux convention as usual for this
	uint64_t ns;
	struct timespec ts;

	switch (args->arg0) {
		case CLOCK_REALTIME:
			ns = wallclock_unix() * 1000000000ULL;
			break;

		case CLOCK_MONOTONIC:
			ns = timer_uptime_us() * 1000;
			break;

		default: return E_INVALID;
	}

	ts.tv_sec = ns / 1000000000ULL;
	ts.tv_nsec = ns % 1000000000ULL;

	copy_to_user((void*) args->arg1, &ts, sizeof(struct timespec));

	return 0;
}