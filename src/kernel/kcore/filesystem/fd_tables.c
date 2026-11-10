#include "scheduler/scheduler.h"
#include "wallos_attributes.h"
#include <filesystem/fd_tables.h>
#include <stdbool.h>
#include <string.h>

#include <memory/kernel_alloc.h>
#include <memory/spinlock.h>
#include <scheduler/task.h>
#include <syscall/syscall_returns.h>

/* This is the per-task FD table, only relevant to user tasks.
 * A few things to note so I don't forget if I come back to this:
 *     - if a slot is null that means it's open, fd_flags is only relevant on open slots
 *     - the cap can only grow
 *     - next_hint is the lowest found on a free index, EVERYTHING below it is in use, always
 *     - alloc/free should not be called with the lock
 *     - dont call file_put() with the lock held
 */

// once again, should be in config...
#define FD_INLINE 16 //< tables start with this many slots and never allocate until a task opens more

typedef struct {
	file_t* file;
	uint32_t fd_flags;
} fd_slot_t;

struct fd_table {
	uint32_t refcount; //< tasks sharing this table. Atomic.
	spinlock_t* lock; //< table lock, created with table, destroyed with the table
	uint32_t cap; //< Current cap for amount of open FDs
	uint32_t next_hint; // lowest possible free slot (doesn't mean it's actually free)
	fd_slot_t* slots; // This will be equal to inline_slots unless it's grown
	fd_slot_t inline_slots[FD_INLINE];
};

static inline bool fd_in_range(int fd) {
	return fd >= 0 && fd < FD_MAX;
}

/** Index of the lowest free slot >= min_fd, or -1. Lock held. */
static int find_free_locked(fd_table_t* t, int min_fd) {
	uint32_t start = (uint32_t) min_fd;
	bool from_hint = start <= t->next_hint;

	if (from_hint) start = t->next_hint;

	for (uint32_t i = start; i < t->cap; i++) {
		if (!t->slots[i].file) {
			if (from_hint) {
				t->next_hint = i + 1; // everything below i + 1 is now in use
			}

			return (int) i;
		}
	}

	return -1;
}

/** Empty a slot and return the file it held. Lock held. */
static file_t* take_slot_locked(fd_table_t* t, uint32_t i) {
	file_t* f = t->slots[i].file;

	t->slots[i].file = NULL;
	t->slots[i].fd_flags = 0;

	if (i < t->next_hint) t->next_hint = i;

	return f;
}

/**
 * Make sure cap >= min_cap, growing by doubling.
 * Must be called WITHOUT the lock.
 * Thread safe.
 */
static int table_reserve(fd_table_t* t, uint32_t min_cap) {
	if (min_cap > FD_MAX) return E_BADF;

	while (true) {
		spinlock_lock(t->lock);
		uint32_t cap = t->cap;
		spinlock_unlock(t->lock);

		if (cap >= min_cap) return 0;

		uint32_t newcap = cap;
		while (newcap < min_cap) newcap *= 2;

		if (newcap > FD_MAX) newcap = FD_MAX;

		fd_slot_t* fresh = kalloc(newcap * sizeof(*fresh));
		if (!fresh) return E_NOMEM;

		memset(fresh, 0, newcap * sizeof(*fresh));
		fd_slot_t* old = NULL;

		spinlock_lock(t->lock);
		if (t->cap == cap) {
			/* nobody grew it while we were allocating */
			memcpy(fresh, t->slots, cap * sizeof(*fresh));
			old = t->slots;
			t->slots = fresh;
			t->cap = newcap;
			fresh = NULL;
		}
		spinlock_unlock(t->lock);

		if (old && old != t->inline_slots) kfree(old);
		if (fresh) kfree(fresh); /* lost the race, loop and re-check */
	}
}

/**
 * Put `owned` at exactly `fd`, closing whatever was there.
 * On success the slot owns the caller's reference.
 * On failure the caller keeps it.
 */
static int table_set(fd_table_t* t, int fd, file_t* owned, uint32_t fd_flags) {
	int rc = table_reserve(t, (uint32_t) fd + 1);

	if (rc != 0) return rc;

	spinlock_lock(t->lock);
	file_t* prev = t->slots[fd].file;
	t->slots[fd].file = owned;
	t->slots[fd].fd_flags = fd_flags;
	spinlock_unlock(t->lock);

	file_put(prev);
	return 0;
}

// ------------------------------------------------------------------------------------------------
// Table lifetime
// ------------------------------------------------------------------------------------------------

fd_table_t* fd_table_new(void) {
	fd_table_t* t = kalloc(sizeof(*t));

	if (!t) return NULL;

	memset(t, 0, sizeof(*t));
	t->refcount = 1;
	t->cap = FD_INLINE;
	t->slots = t->inline_slots;
	t->lock = spinlock_create();

	if (!t->lock) {
		kfree(t);
		return NULL;
	}

	return t;
}

fd_table_t* fd_table_new_console(void) {
	fd_table_t* t = fd_table_new();

	if (!t) return NULL;

	file_t* con = file_console(); /* we own one reference */

	for (int i = FD_STDIN; i <= FD_STDERR; i++) {
		int fd;

		if (fd_install(t, con, 0, i, &fd) != 0 || fd != i) {
			file_put(con);
			fd_table_put(t);
			return NULL;
		}
	}

	file_put(con);
	return t;
}

fd_table_t* fd_table_clone(fd_table_t* src) {
	fd_table_t* dst = fd_table_new();

	if (!dst) return NULL;

	while (true) {
		spinlock_lock(src->lock);
		uint32_t cap = src->cap;
		spinlock_unlock(src->lock);

		if (table_reserve(dst, cap) != 0) {
			fd_table_put(dst);
			return NULL;
		}

		spinlock_lock(src->lock);

		if (src->cap > dst->cap) {
			// src grew while we were allocating, go again
			spinlock_unlock(src->lock);
			continue;
		}

		// dst isn't visible to anyone yet, so it needs no lock
		for (uint32_t i = 0; i < src->cap; i++) {
			if (src->slots[i].file) {
				dst->slots[i].file = file_ref(src->slots[i].file);
				dst->slots[i].fd_flags = src->slots[i].fd_flags;
			}
		}

		dst->next_hint = src->next_hint;
		spinlock_unlock(src->lock);
		return dst;
	}
}

fd_table_t* fd_table_ref(fd_table_t* t) {
	__atomic_fetch_add(&t->refcount, 1, __ATOMIC_RELAXED);
	return t;
}

static void table_drop(fd_table_t* t, bool deferred) {
	if (!t) return;
	if (__atomic_fetch_sub(&t->refcount, 1, __ATOMIC_ACQ_REL) != 1) return;

	// Last reference
	// Nobody else can see the table
	for (uint32_t i = 0; i < t->cap; i++) {
		if (deferred) {
			file_put_deferred(t->slots[i].file);
		} else {
			file_put(t->slots[i].file); // releases may sleep
		}
	}

	if (t->slots != t->inline_slots) {
		kfree(t->slots);
	}

	spinlock_destroy(t->lock);
	kfree(t);
}

void fd_table_put(fd_table_t* t) { table_drop(t, false); }
void fd_table_put_deferred(fd_table_t* t) { table_drop(t, true); }

void fd_table_close_on_exec(fd_table_t* t) {
	uint32_t i = 0;

	while (true) {
		file_t* victim = NULL;

		spinlock_lock(t->lock);

		for (; i < t->cap; i++) {
			if (t->slots[i].file && (t->slots[i].fd_flags & FD_CLOEXEC)) {
				victim = take_slot_locked(t, i);
				i++;
				break;
			}
		}

		spinlock_unlock(t->lock);

		if (!victim) return;
		file_put(victim);
	}
}

// ------------------------------------------------------------------------------------------------
// Child construction
// ------------------------------------------------------------------------------------------------

int fd_table_spawn(fd_table_t* parent, fd_inherit_t mode, const fd_map_t* map, size_t nmap, fd_table_t** out) {
	if (!out || (nmap && !map)) return E_INVALID;

	for (size_t i = 0; i < nmap; i++) {
		if (!fd_in_range(map[i].fd)) {
			return E_BADF;
		}
	}

	fd_table_t* t = NULL;

	switch (mode) {
		case FD_INHERIT_SHARE:
			if (nmap != 0 || !parent) return E_INVALID;

			*out = fd_table_ref(parent);
			return 0;

		case FD_INHERIT_CLONE:
			if (parent) {
				t = fd_table_clone(parent);
				if (t) fd_table_close_on_exec(t); // child runs a fresh program
				break;
			}

			// No parent table means we're likely loading a user program from the kernel
			// We set up a "fresh state" so just console stdio
			WALLOS_FALLTHROUGH;
		case FD_INHERIT_CONSOLE:
			t = fd_table_new_console();
			break;

		case FD_INHERIT_EMPTY:
			t = fd_table_new();
			break;

		default: return E_INVALID;
	}

	if (!t) return E_NOMEM;

	for (size_t i = 0; i < nmap; i++) {
		if (!map[i].file) {
			// make sure it's closed, already closed does nothing
			fd_close(t, map[i].fd);
			continue;
		}

		file_t* f = file_ref(map[i].file);
		int rc = table_set(t, map[i].fd, f, 0);

		if (rc != 0) {
			file_put(f);
			fd_table_put(t);
			return rc;
		}
	}

	*out = t;
	return 0;
}

// ------------------------------------------------------------------------------------------------
// Descriptor operations
// ------------------------------------------------------------------------------------------------

int fd_install(fd_table_t* t, file_t* f, uint32_t fd_flags, int min_fd, int* out_fd) {
	if (!t || !f || !out_fd) return E_INVALID;
	if (!fd_in_range(min_fd)) return E_BADF;

	while (true) {
		spinlock_lock(t->lock);
		int idx = find_free_locked(t, min_fd);

		if (idx >= 0) {
			t->slots[idx].file = file_ref(f);
			t->slots[idx].fd_flags = fd_flags;
			spinlock_unlock(t->lock);
			*out_fd = idx;
			return 0;
		}

		uint32_t cap = t->cap;
		spinlock_unlock(t->lock);

		if (cap >= FD_MAX) return E_MFILE;

		/* Grow enough to contain min_fd as well, then retry the search. */
		uint32_t want = cap + 1;
		if ((uint32_t) min_fd + 1 > want) want = (uint32_t) min_fd + 1;
		int rc = table_reserve(t, want);

		if (rc != 0) return rc;
	}
}

file_t* fd_get(fd_table_t* t, int fd) {
	if (!t || fd < 0) return NULL;

	file_t* f = NULL;

	spinlock_lock(t->lock);

	if ((uint32_t) fd < t->cap) {
		f = t->slots[fd].file;
		if (f) file_ref(f);
	}

	spinlock_unlock(t->lock);
	return f;
}

int fd_close(fd_table_t* t, int fd) {
	if (!t || fd < 0) return E_BADF;

	file_t* f = NULL;

	spinlock_lock(t->lock);
	if ((uint32_t) fd < t->cap && t->slots[fd].file) f = take_slot_locked(t, (uint32_t) fd);
	spinlock_unlock(t->lock);

	if (!f) return E_BADF;

	file_put(f); // may be the last reference, we don't want the lock in case it needs to be freed
	return 0;
}

int fd_dup(fd_table_t* t, int oldfd, int min_fd, uint32_t fd_flags, int* out_fd) {
	file_t* f = fd_get(t, oldfd);
	if (!f) return E_BADF;

	int rc = fd_install(t, f, fd_flags, min_fd, out_fd);

	file_put(f);
	return rc;
}

int fd_dup2(fd_table_t* t, int oldfd, int newfd, uint32_t fd_flags) {
	if (!t) return E_INVALID;
	if (!fd_in_range(newfd)) return E_BADF;

	file_t* f = fd_get(t, oldfd); // our reference becomes the slot's reference on success
	if (!f) return E_BADF;

	if (oldfd == newfd) {
		file_put(f);
		return 0;
	}

	int rc = table_set(t, newfd, f, fd_flags);
	if (rc != 0) file_put(f);

	return rc;
}

int fd_get_flags(fd_table_t* t, int fd, uint32_t* out) {
	if (!t || !out) return E_INVALID;

	int rc = E_BADF;

	spinlock_lock(t->lock);
	if (fd >= 0 && (uint32_t) fd < t->cap && t->slots[fd].file) {
		*out = t->slots[fd].fd_flags;
		rc = 0;
	}
	spinlock_unlock(t->lock);
	return rc;
}

int fd_set_flags(fd_table_t* t, int fd, uint32_t fd_flags) {
	if (!t || (fd_flags & ~FD_CLOEXEC)) return E_INVALID;

	int rc = E_BADF;

	spinlock_lock(t->lock);
	if (fd >= 0 && (uint32_t) fd < t->cap && t->slots[fd].file) {
		t->slots[fd].fd_flags = fd_flags;
		rc = 0;
	}
	spinlock_unlock(t->lock);
	return rc;
}

int fd_pipe(fd_table_t* t, uint32_t file_flags, uint32_t fd_flags, int out_fds[2]) {
	(void) t;
	(void) file_flags;
	(void) fd_flags;
	(void) out_fds;
	return E_NOTIMPL;

	// TODO: undo this once we actually have pipes

	// if (!t || !out_fds) return E_INVALID;

	// file_t *rd, *wr;
	// int rc = pipe_create(0, file_flags, &rd, &wr);

	// if (rc != 0) return rc;

	// int rfd = -1, wfd = -1;

	// rc = fd_install(t, rd, fd_flags, 0, &rfd);

	// if (rc == 0) {
	// 	rc = fd_install(t, wr, fd_flags, 0, &wfd);

	// 	if (rc != 0) fd_close(t, rfd);
	// }

	// file_put(rd); /* the table holds its own references now */
	// file_put(wr);

	// if (rc == 0) {
	// 	out_fds[0] = rfd;
	// 	out_fds[1] = wfd;
	// }

	// return rc;
}

// ------------------------------------------------------------------------------------------------
// Pinning (kill-safe references for syscalls that can sleep)
// ------------------------------------------------------------------------------------------------

file_t* fd_pin(task_t* t, int fd) {
	if (!t || !t->files) return NULL;
	// Somehow, we are in a nested syscall...
	if (t->pinned_file != NULL) { task_fail_assert(TASK_ASSERT_NESTED_SYSCALL); }

	file_t* f = fd_get(t->files, fd);

	t->pinned_file = f;
	return f;
}

void fd_unpin(task_t* t) {
	if (!t) return;

	file_t* f = t->pinned_file;

	t->pinned_file = NULL; /* clear first so a re-entrant destroy can't double put */
	file_put(f);
}

void fd_task_teardown(task_t* t) {
	if (!t) return;

	fd_unpin(t);

	void* scratch = t->io_buf; /* per-task syscall bounce buffer, see sys_file.c */
	t->io_buf = NULL;

	if (scratch) kfree(scratch);

	fd_table_t* files = t->files;

	t->files = NULL;
	fd_table_put(files);
}

void fd_task_teardown_deferred(task_t* t) {
	if (!t) return;

	file_t* pinned = t->pinned_file;

	t->pinned_file = NULL;
	file_put_deferred(pinned);

	void* scratch = t->io_buf; /* kfree is fine from the scheduler: the reaper already uses it */

	t->io_buf = NULL;

	if (scratch) kfree(scratch);

	fd_table_t* files = t->files;

	t->files = NULL;
	fd_table_put_deferred(files);
}