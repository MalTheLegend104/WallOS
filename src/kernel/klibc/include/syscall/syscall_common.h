#ifndef WALLOS_SYSCALL_COMMON_H
#define WALLOS_SYSCALL_COMMON_H

// This file is for all the sys_* entries that are in the common range.
// This is for both the syscall signatures, and the table created from them that is registered in syscall_init()

#include <syscall/syscall.h>
#include <syscall/syscall_nums.h>

#ifdef __cplusplus
extern "C" {
#endif

	// Add the syscall function names here. Try to keep them in order of their numbers.
	// SYSCALL(<name>) expects the signature of `int sys_<name>(arguments_t* args)`
	SYSCALL(exit);
	SYSCALL(yield);
	SYSCALL(debug_log);
	SYSCALL(write);
	SYSCALL(read);
	SYSCALL(open);
	SYSCALL(close);
	SYSCALL(seek);
	SYSCALL(mmap);
	SYSCALL(munmap);
	SYSCALL(mprotect);
	SYSCALL(fs_base);
	SYSCALL(get_clock);
	// SYSCALL(futex_wait);
	// SYSCALL(futex_wake);
	SYSCALL(isatty);


	// Every common syscall. Number and name are written out here, one row each.
	// Only use SYSCALL_DEF when adding to this table.
	// SYSCALL_DEF(<number>, <name>, <arg_count>)
	static const syscall_def_t common_syscalls[] = {
		SYSCALL_DEF(SYS_EXIT, exit, 1),
		SYSCALL_DEF(SYS_YIELD, yield, 0),
		SYSCALL_DEF(SYS_DEBUG_LOG, debug_log, 2),
		SYSCALL_DEF(SYS_WRITE, write, 4),
		SYSCALL_DEF(SYS_READ, read, 4),
		SYSCALL_DEF(SYS_OPEN, open, 4),
		SYSCALL_DEF(SYS_CLOSE, close, 1),
		SYSCALL_DEF(SYS_SEEK, seek, 4),
		SYSCALL_DEF(SYS_MMAP, mmap, 1),
		SYSCALL_DEF(SYS_MUNMAP, munmap, 2),
		SYSCALL_DEF(SYS_MPROTECT, mprotect, 3),
		SYSCALL_DEF(SYS_SET_FS_BASE, fs_base, 1),
		SYSCALL_DEF(SYS_CLOCK_GET, get_clock, 2),
		// 13..14 not implemented yet
		SYSCALL_DEF(SYS_ISATTY, isatty, 1),
	};

#ifdef __cplusplus
}
#endif
#endif // WALLOS_SYSCALL_COMMON_H