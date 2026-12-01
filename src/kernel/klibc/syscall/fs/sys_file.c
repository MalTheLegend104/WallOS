#include <filesystem/filesystems.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <filesystem/fd_tables.h>
#include <filesystem/file.h>
#include <syscall/syscall.h>

#include <memory/kernel_alloc.h>
#include <memory/virtual_mem.h>
#include <scheduler/cpu.h>
#include <scheduler/task.h>

#include <drivers/serial.h>

#define SYS_IO_CHUNK 16384u /* largest single transfer through the scratch buffer */

/* These are the linux O_* flags.
 * mlibc (and likely any other libc ported) will use these in the syscalls
 * We don't explicitly support all of these, and these are only a subset.
 */
#define ABI_O_ACCMODE   0003
#define ABI_O_CREAT     0100
#define ABI_O_EXCL      0200
#define ABI_O_NOCTTY    0400
#define ABI_O_TRUNC     01000
#define ABI_O_APPEND    02000
#define ABI_O_NONBLOCK  04000
#define ABI_O_LARGEFILE 0100000
#define ABI_O_DIRECTORY 0200000
#define ABI_O_NOFOLLOW  0400000
#define ABI_O_NOATIME   01000000
#define ABI_O_CLOEXEC   02000000
#define ABI_O_SYNC      04010000 /* includes the O_DSYNC bit */

// No controlling terminals, no symlinks, no 32bit offsets, no atime, and writes aren't cached
#define ABI_O_IGNORED (ABI_O_NOCTTY | ABI_O_LARGEFILE | ABI_O_NOFOLLOW | ABI_O_NOATIME | ABI_O_SYNC)
// Most of these are what's used anyway, the above ones are normally special cases for specific things
#define ABI_O_KNOWN (ABI_O_ACCMODE | ABI_O_CREAT | ABI_O_EXCL | ABI_O_TRUNC | ABI_O_APPEND | ABI_O_NONBLOCK | ABI_O_DIRECTORY | ABI_O_CLOEXEC | ABI_O_IGNORED)

// ------------------------------------------------------------------------------------------------
// Helpers
// ------------------------------------------------------------------------------------------------
// All our fd arguments are only 32 bit.
// Instead of casting every single thing we take in, this looks a lot nicer
static inline int fd_arg(uint64_t v) {
	return (int) (int32_t) v;
}

// Get or create the io scratch buffer for this task
// Created lazily so a task that never uses file io doesn't waste space
static void* io_scratch(task_t* t) {
	if (!t->io_buf) {
		t->io_buf = kalloc(SYS_IO_CHUNK); /* never freed here: fd_task_teardown*() owns it */
	}

	return t->io_buf;
}

// The scratch buffer holds both the raw user path and the resolved one
_Static_assert(2 * VFS_PATH_MAX <= SYS_IO_CHUNK, "io scratch buffer too small for path resolution");

// Copy a path in from userspace and resolve it against the task's cwd.
static int user_path(task_t* t, const void* upath, const char** out) {
	char* raw = io_scratch(t);
	if (!raw) return E_NOMEM;

	char* resolved = raw + VFS_PATH_MAX;

	size_t len = strncpy_from_user(raw, upath, VFS_PATH_MAX);

	if (len == (size_t) VMM_EFAULT) return E_FAULT;
	if (len >= VFS_PATH_MAX) return E_INVALID; // too long, raw may not be terminated
	if (len == 0) return E_NOENTRY; // "" must not resolve to the cwd

	// A task without a cwd is treated as being at the root
	const char* cwd = (t->cwd && t->cwd[0] != '\0') ? t->cwd : "/";

	if (!filesystem_resolve_path(cwd, raw, resolved, VFS_PATH_MAX)) return E_INVALID;

	*out = resolved;
	return 0;
}

// ------------------------------------------------------------------------------------------------
// open / close
// ------------------------------------------------------------------------------------------------

SYSCALL(open) {
	task_t* cur = cpu_current()->current;
	const void* upath = (const void*) args->arg0;
	uint32_t flags = (uint32_t) args->arg1;
	// arg2 = mode. The VFS has no permissions, so it is ignored.
	void* uout = (void*) args->arg3;

	// Either not a user task or somehow has a corrupted fd list.
	if (!cur->files) return E_INVALID;

	// Contains a flag we don't support
	if (flags & ~(uint32_t) ABI_O_KNOWN) return E_NOTSUP;

	uint32_t acc = flags & ABI_O_ACCMODE;
	if (acc == 3 || ((flags & ABI_O_DIRECTORY) && (flags & ABI_O_CREAT))) return E_INVALID;

	int32_t probe = -1;
	int rc = copy_to_user(uout, &probe, sizeof probe); /* don't create a file we can't report */
	if (rc != 0) return rc;

	const char* path = NULL;
	rc = user_path(cur, upath, &path);
	if (rc != 0) return rc;

	uint32_t vflags = acc; // VFS_O_RDONLY/WRONLY/RDWR share their numbering with the ABI access mode

	if (flags & ABI_O_CREAT) vflags |= VFS_O_CREAT;
	if (flags & ABI_O_EXCL) vflags |= VFS_O_EXCL;
	if (flags & ABI_O_TRUNC) vflags |= VFS_O_TRUNC;
	if (flags & ABI_O_APPEND) vflags |= VFS_O_APPEND;

	file_t* f = NULL;

	if (flags & ABI_O_DIRECTORY) {
		rc = (acc != 0) ? E_ISDIR : file_opendir_vfs(path, &f);
	} else {
		rc = file_open_vfs(path, vflags, &f);

		if (rc == E_ISDIR && acc == 0) {
			rc = file_opendir_vfs(path, &f); // open(dir, O_RDONLY) is legal POSIX
		}
	}

	if (rc != 0) return rc;

	if (flags & ABI_O_NONBLOCK) __atomic_or_fetch(&f->flags, FILE_NONBLOCK, __ATOMIC_RELAXED); // not visible to anyone else yet

	int fd = -1;

	rc = fd_install(cur->files, f, (flags & ABI_O_CLOEXEC) ? FD_CLOEXEC : 0, 0, &fd);
	file_put(f); // the table holds its own reference now (or this was the last one, on failure)
	if (rc != 0) return rc;

	int32_t out = fd;
	rc = copy_to_user(uout, &out, sizeof out);
	if (rc != 0) {
		fd_close(cur->files, fd); // the caller can never learn about this fd, so don't leak it
		return rc;
	}

	return 0;
}

SYSCALL(close) {
	task_t* cur = cpu_current()->current;
	if (!cur->files) return E_BADF;
	return fd_close(cur->files, fd_arg(args->arg0));
}

// ------------------------------------------------------------------------------------------------
// read / write
// ------------------------------------------------------------------------------------------------

SYSCALL(read) {
	task_t* cur = cpu_current()->current;
	int fd = fd_arg(args->arg0);
	uint8_t* ubuf = (uint8_t*) args->arg1;
	size_t n = (size_t) args->arg2;
	void* uout = (void*) args->arg3;

	size_t zero = 0;
	int rc = copy_to_user(uout, &zero, sizeof zero); // probe before consuming any input

	if (rc != 0) return rc;

	uint8_t* kbuf = io_scratch(cur);

	if (!kbuf) return E_NOMEM;

	file_t* f = fd_pin(cur, fd);

	if (!f) return E_BADF;

	// We only allow one transfer per call.
	// TODO: THIS NEEDS TO BE DOCUMENTED
	if (n > SYS_IO_CHUNK) n = SYS_IO_CHUNK;

	size_t got = 0;

	rc = file_read(f, kbuf, n, &got);
	fd_unpin(cur); // f is not touched again

	if (rc != 0) return rc;

	if (got > 0) {
		rc = copy_to_user(ubuf, kbuf, got);
		if (rc != 0) return rc;
	}

	return copy_to_user(uout, &got, sizeof got);
}

SYSCALL(write) {
	task_t* cur = cpu_current()->current;
	int fd = fd_arg(args->arg0);
	const uint8_t* ubuf = (const uint8_t*) args->arg1;
	size_t n = (size_t) args->arg2;
	void* uout = (void*) args->arg3;

	size_t zero = 0;
	int rc = copy_to_user(uout, &zero, sizeof zero);
	if (rc != 0) return rc;

	uint8_t* kbuf = io_scratch(cur);
	if (!kbuf) return E_NOMEM;

	file_t* f = fd_pin(cur, fd);
	if (!f) return E_BADF;

	// We loop over chunks so one big write doesnt come back short for no reason
	// It's a do/while because zero length writes are technically legal (check access mode)
	size_t total = 0;

	do {
		size_t chunk = n - total;

		if (chunk > SYS_IO_CHUNK) chunk = SYS_IO_CHUNK;

		rc = copy_from_user(kbuf, ubuf + total, chunk);
		if (rc != 0) break;

		size_t put = 0;

		rc = file_write(f, kbuf, chunk, &put);
		if (rc != 0) break;

		total += put;

		// backend took less than offered (full pipe, nonblocking, ...)
		if (put < chunk) break;
	} while (total < n);

	fd_unpin(cur);

	// progress was made, so report it.
	// The error shows up on the next call.
	if (total > 0) rc = 0;
	if (rc != 0) return rc;

	return copy_to_user(uout, &total, sizeof total);
}


// ------------------------------------------------------------------------------------------------
// seek / isatty
// ------------------------------------------------------------------------------------------------

SYSCALL(seek) {
	task_t* cur = cpu_current()->current;
	int fd = fd_arg(args->arg0);
	int64_t off = (int64_t) args->arg1;
	int whence = fd_arg(args->arg2);
	void* uout = (void*) args->arg3;

	int64_t probe = 0;
	int rc = copy_to_user(uout, &probe, sizeof probe);
	if (rc != 0) return rc;

	file_t* f = fd_pin(cur, fd);
	if (!f) return E_BADF;

	int64_t pos = 0;

	rc = file_seek(f, off, whence, &pos); // E_SPIPE for consoles and pipes, since they have no seek op
	fd_unpin(cur);

	if (rc != 0) return rc;

	return copy_to_user(uout, &pos, sizeof pos);
}

SYSCALL(isatty) {
	task_t* cur = cpu_current()->current;
	file_t* f = fd_pin(cur, fd_arg(args->arg0));

	// printf_serial("[sys_isatty] fd=%d files=%p\r\n", fd_arg(args->arg0), (void*) cpu_current()->current->files);
	if (!f) return E_BADF;

	bool tty = file_isatty(f);

	fd_unpin(cur);
	return tty ? E_NOERROR : E_NOTTY;
}