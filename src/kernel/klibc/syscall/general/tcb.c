#include <drivers/serial.h>
#include <memory/kernel_alloc.h>
#include <scheduler/scheduler.h>
#include <stdint.h>
#include <syscall/syscall.h>
#include <syscall/syscall_common.h>
#include <syscall/syscall_returns.h>

#include <memory/virtual_mem.h>

// I copied this from sched_arch.c
// I REALLY need this in a header........
static inline void wrmsr64(uint32_t msr, uint64_t v) {
	__asm__ volatile("wrmsr" ::"c"(msr), "a"((uint32_t) v), "d"((uint32_t) (v >> 32)) : "memory");
}

int sys_fs_base(arguments_t* args) {
	uint64_t base = args->arg0;
	task_t* t = cpu_current()->current;

	// wrmsr to FS_BASE needs to be a canonical value, otherwise it would raise a #GP
	// 0 is fine. FS base doesn't have to point at anything mapped.
	if (!t->arch.user_mode || base >= USER_VIRTUAL_END) {
		return E_INVALID;
	}

	// Write the MSR first, then the saved copy.
	// arch_task_switch stores rdmsr(FS_BASE) into user_fs when we're switched out, so a preemption between these two lines saves the new value and the second line just rewrites it
	// The other order could lose the update
	wrmsr64(0xC0000100u, base);
	t->arch.user_fs = base;

	// printf_serial("tcb_set return\r\n");
	return 0;
}