#ifndef WALLOS_FD_TABLES_H
#define WALLOS_FD_TABLES_H

/**
 * Per-task file descriptor tables. Maps integers -> file_t*.
 *
 * The table is opaque on purpose.
 *
 * General things:
 *   - Lookups take a reference under the table lock, then drop the lock. I/O happens outside it.
 *   - A file_t is NEVER released while the table lock is held.
 *     close/dup2 swap the pointer out under the lock, unlock, then file_put() the old one.
 *   - fd allocation always returns the lowest free number >= min_fd, which some POSIX apps abuse by closing fd 0.
 */

#include <filesystem/file.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

	typedef struct task task_t; // circular include, we need this here
	typedef struct fd_table fd_table_t;

// should probably be in config....
#define FD_MAX 1024

#define FD_STDIN  0
#define FD_STDOUT 1
#define FD_STDERR 2

	/** Per-descriptor flag (lives in the table slot, NOT in the file_t). */
#define FD_CLOEXEC (1u << 0)

	// ------------------------------------------------------------------------------------------------
	// Table lifetime
	// ------------------------------------------------------------------------------------------------

	/** Empty table. Returns NULL on out-of-memory. Refcount 1. */
	fd_table_t* fd_table_new(void);

	/** Table with fd 0, 1 and 2 all referring to the console (one shared RDWR description). Refcount 1. */
	fd_table_t* fd_table_new_console(void);

	/** Fork semantics. New table, every file_t ref'd, per-fd flags (CLOEXEC) preserved. */
	fd_table_t* fd_table_clone(fd_table_t* src);

	/** Share the table itself between tasks (thread semantics). Both tasks see each other's open/close. */
	fd_table_t* fd_table_ref(fd_table_t* t);

	/** Drop a table reference. At zero every file is file_put() and the table is freed. Safe on NULL. */
	void fd_table_put(fd_table_t* t);

	/**
	 * Same as fd_table_put(), but every file's last reference goes through file_put_deferred().
	 * Safe from the scheduler.
	 */
	void fd_table_put_deferred(fd_table_t* t);

	/** Exec semantics. Close every descriptor marked FD_CLOEXEC. */
	void fd_table_close_on_exec(fd_table_t* t);

	typedef enum {
		FD_INHERIT_CLONE = 0, //< DEFAULT (zero-init). Copy the parent's table, minus FD_CLOEXEC fds. If the parent has no table, behaves as CONSOLE.
		FD_INHERIT_CONSOLE,   //< Fresh table with 0/1/2 = console. Nothing else inherited.
		FD_INHERIT_EMPTY,     //< Fresh empty table.
		FD_INHERIT_SHARE,     //< Share the parent's table object. `map` must be empty and `parent` non-NULL.
	} fd_inherit_t;

	// In the child, make the fd number refer to the file
	// file == NULL means "make sure fd is closed in the child"
	typedef struct fd_map {
		int fd;
		file_t* file;
	} fd_map_t;

	/**
	 * Build the table for a new task.
	 *
	 * The base table is chosen by `mode`, then `map` entries are applied in order, overriding whatever was inherited.
	 * The child takes its OWN reference to each mapped file. The caller keeps (and must still drop) its own.
	 * Nothing is leaked on failure.
	 * Mapped descriptors are installed without FD_CLOEXEC.
	 *
	 * @param parent Creator's table (may be NULL).
	 * @param out    Receives the new table (refcount 1, owned by the caller / new task).
	 * @retval E_NOERROR on success
	 * @retval E_NOMEM if alloc fails
	 * @retval E_BADF if an fd is outside 0..FD_MAX-1
	 * @retval E_INVALID if SHARE was passed with a map or no parent
	 */
	int fd_table_spawn(fd_table_t* parent, fd_inherit_t mode, const fd_map_t* map, size_t nmap, fd_table_t** out);

	// ------------------------------------------------------------------------------------------------
	// Descriptor operations (thread safe)
	// I was lazy when making these docs, I wanted them done with, excuse the crappy doxygen comments
	// ------------------------------------------------------------------------------------------------

	/**
	 * Install `f` at the lowest free fd >= min_fd. Takes its OWN reference. Caller keeps theirs.
	 * @return 0, E_MFILE (table is full), E_BADF (min_fd out of range), E_NOMEM.
	 */
	int fd_install(fd_table_t* t, file_t* f, uint32_t fd_flags, int min_fd, int* out_fd);

	/** Lookup. Returns a NEW reference (caller must file_put) or NULL if fd is not open. */
	file_t* fd_get(fd_table_t* t, int fd);

	/** Close one descriptor. The file_t is released only if this was its last reference. E_BADF if not open. */
	int fd_close(fd_table_t* t, int fd);

	/** dup() / fcntl(F_DUPFD). New fd >= min_fd sharing the same file_t. The new fd's flags are `fd_flags`. */
	int fd_dup(fd_table_t* t, int oldfd, int min_fd, uint32_t fd_flags, int* out_fd);

	/**
	 * dup2()/dup3(). Make `newfd` refer to oldfd's file_t, closing newfd first if it was open.
	 * oldfd == newfd is a no-op that returns 0 if the fd is open.
	 */
	int fd_dup2(fd_table_t* t, int oldfd, int newfd, uint32_t fd_flags);

	/** fcntl(F_GETFD / F_SETFD). */
	int fd_get_flags(fd_table_t* t, int fd, uint32_t* out);
	int fd_set_flags(fd_table_t* t, int fd, uint32_t fd_flags);

	/**
	 * pipe()/pipe2(). Create a pipe and install both ends (lowest free fds).
	 * `file_flags` may contain FILE_NONBLOCK.
	 * `fd_flags` may contain FD_CLOEXEC and applies to both.
	 * On failure nothing is installed.
	 *
	 * We actually don't have pipes (yet) but will. I made this so I didn't have to come back to it later.
	 * Returns NO_IMPL for now.
	 */
	int fd_pipe(fd_table_t* t, uint32_t file_flags, uint32_t fd_flags, int out_fds[2]);

	// fd_get() hands the caller a reference that lives on the callers stack.
	// if the task is destroyed while asleep, file_put() never happens
	// fd_pin() should be called whenever a task may be killed and is using a file from fd_get()

	/** Like fd_get(), but the reference is recorded in t->pinned_file. Must not be nested. */
	file_t* fd_pin(task_t* t, int fd);

	/** Drop the pinned reference, if any. Idempotent. */
	void fd_unpin(task_t* t);

	void fd_task_teardown(task_t* t);
	void fd_task_teardown_deferred(task_t* t);

#ifdef __cplusplus
}
#endif
#endif /* WALLOS_FD_TABLES_H */