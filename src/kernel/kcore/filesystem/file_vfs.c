#include "scheduler/cpu.h"
#include "scheduler/task.h"
#include <drivers/serial.h>
#include <filesystem/file.h>
#include <stdint.h>

#include <filesystem/vfs.h>
#include <memory/kernel_alloc.h>
#include <memory/yield_lock.h>
#include <syscall/syscall_returns.h>

/* VFS backed file descriptors.
 * Task FD table entries can have different backings.
 * Each file_t owns one VFS_FD and closes it on release.
 * The VFS itself doesn't go through locks, and instead of fixing that like I should've, we just make things here go through locks.
 * Direct VFS calls through anything that may be contested must go through these locks as well.
 * TODO: if a task is destroyed while it is inside a VFS call, the lock is never released
 * We should track some form of "task is in a lock" that can be force released on destruction
 */

/* ACCMODE | CREAT | TRUNC | EXCL | APPEND */
#define VFS_OPEN_MASK 0x3Fu // we do some weird shit with VFS_OpenFlags and syscalls, since we just use linux/posix flags for compat on syscalls.

static yield_lock_t vfs_lock_state = YLOCK_INIT;

void vfs_big_lock(void) { yield_lock_lock(&vfs_lock_state); }
void vfs_big_unlock(void) { yield_lock_unlock(&vfs_lock_state); }

typedef struct {
	file_t base; /* must be first */
	VFS_FD vfs;
} vfs_file_t;

// Convert the file_t to a vfs_file_t
// Cursed macro stuff...
static inline vfs_file_t* to_vfs(file_t* f) {
	return container_of(f, vfs_file_t, base);
}

// ------------------------------------------------------------------------------------------------
// Ops
// ------------------------------------------------------------------------------------------------

static int vfs_op_read(file_t* f, void* buf, size_t n, size_t* got) {
	size_t tmp = 0;

	vfs_big_lock();
	VFS_Status st = VFS_Read(to_vfs(f)->vfs, buf, n, &tmp);
	vfs_big_unlock();

	if (st != VFS_OK) return file_err_from_vfs(st);

	*got = tmp;
	return 0;
}

static int vfs_op_write(file_t* f, const void* buf, size_t n, size_t* put) {
	size_t tmp = 0;

	vfs_big_lock();
	VFS_Status st = VFS_Write(to_vfs(f)->vfs, buf, n, &tmp);
	vfs_big_unlock();

	if (st != VFS_OK) return file_err_from_vfs(st);

	*put = tmp;
	return 0;
}

static int vfs_op_seek(file_t* f, int64_t off, int whence, int64_t* out) {
	uint64_t pos = 0;

	vfs_big_lock();
	VFS_Status st = VFS_Seek(to_vfs(f)->vfs, off, (VFS_Whence) whence, &pos);
	vfs_big_unlock();

	if (st != VFS_OK) return file_err_from_vfs(st);

	if (pos > (uint64_t) INT64_MAX) return E_OVERFLOW;

	*out = (int64_t) pos;
	return 0;
}

static int vfs_op_stat(file_t* f, VFS_FileStat* out) {
	VFS_FileStat tmp;

	vfs_big_lock();
	VFS_Status st = VFS_Fstat(to_vfs(f)->vfs, &tmp);
	vfs_big_unlock();

	if (st != VFS_OK) return file_err_from_vfs(st);

	*out = tmp;
	return 0;
}

static int vfs_op_readdir(file_t* f, VFS_DirEnt* out) {
	VFS_DirEnt tmp;

	vfs_big_lock();
	VFS_Status st = VFS_Readdir(to_vfs(f)->vfs, &tmp);
	vfs_big_unlock();

	if (st != VFS_OK) return file_err_from_vfs(st);

	*out = tmp; // end of directory is signalled by tmp.name[0] == '\0', passed through as-is
	return 0;
}

static void vfs_op_release(file_t* f) {
	vfs_file_t* v = to_vfs(f);

	vfs_big_lock();
	VFS_Status st = VFS_Close(v->vfs);
	vfs_big_unlock();

	if (st != VFS_OK) printf_serial("[FD] VFS_Close failed with %d from task %d (%s)\r\n", st, cpu_current()->current->id, cpu_current()->current->name);

	kfree(v);
}

static const file_ops_t vfs_file_ops = {
	.read = vfs_op_read,
	.write = vfs_op_write,
	.seek = vfs_op_seek,
	.stat = vfs_op_stat,
	.release = vfs_op_release,
};

static const file_ops_t vfs_dir_ops = {
	.readdir = vfs_op_readdir,
	.stat = vfs_op_stat,
	.release = vfs_op_release,
};

// ------------------------------------------------------------------------------------------------
// Constructors
// ------------------------------------------------------------------------------------------------

int file_open_vfs(const char* path, uint32_t flags, file_t** out) {
	if (!path || !out) return E_INVALID;

	if ((flags & ~VFS_OPEN_MASK) != 0 || (flags & FILE_ACCMODE) == FILE_ACCMODE) return E_INVALID; /* unknown bits, or the invalid access mode 3 */

	vfs_file_t* v = kalloc(sizeof(*v));

	if (!v) return E_NOMEM;

	vfs_big_lock();
	VFS_Status st = VFS_Open(path, (VFS_OpenFlags) flags, &v->vfs);
	vfs_big_unlock();

	if (st != VFS_OK) {
		kfree(v);
		return file_err_from_vfs(st);
	}

	// CREAT/TRUNC/EXCL were acted on at open time and are not part of the state
	file_init(&v->base, &vfs_file_ops, flags & (FILE_ACCMODE | FILE_APPEND));
	*out = &v->base;
	return 0;
}

int file_opendir_vfs(const char* path, file_t** out) {
	if (!path || !out) return E_INVALID;

	vfs_file_t* v = kalloc(sizeof(*v));

	if (!v) return E_NOMEM;

	vfs_big_lock();
	VFS_Status st = VFS_Opendir(path, &v->vfs);
	vfs_big_unlock();

	if (st != VFS_OK) {
		kfree(v);
		return file_err_from_vfs(st);
	}

	file_init(&v->base, &vfs_dir_ops, FILE_RDONLY | FILE_DIRECTORY);
	*out = &v->base;
	return 0;
}