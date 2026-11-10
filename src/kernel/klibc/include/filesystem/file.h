#ifndef WALLOS_FILE_H
#define WALLOS_FILE_H

/**
 * Open file descriptions, mostly for syscalls and user tasks.
 *
 *   task_t -> fd_table_t -> slot[n] -> file_t -> backend (vfs / console / null / pipe / ...)
 *                 (fd_tables.h)         (this file)
 *
 * Backends MUST embed `file_t` as their FIRST member and recover themselves with container_of().
 *
 * All functions here return 0 or a positive E_* code from syscall_returns.h.
 */

#include <filesystem/vfs.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Cursed macro magic that kinda lets you use structs as inherited classes...
// I hope I never have to use this again, but's very nice for the FD table
#ifndef container_of
#define container_of(ptr, type, member) ((type*) ((char*) (ptr) - offsetof(type, member)))
#endif

	typedef struct file file_t;

	// ------------------------------------------------------------------------------------------------
	// Flags
	// We need abstractions for generic FD use, so things can be backed by things other than the VFS
	// ------------------------------------------------------------------------------------------------

#define FILE_RDONLY    VFS_O_RDONLY //< 0x00
#define FILE_WRONLY    VFS_O_WRONLY //< 0x01
#define FILE_RDWR      VFS_O_RDWR   //< 0x02
#define FILE_ACCMODE   0x03u        //< Mask for R/W/RW
#define FILE_APPEND    VFS_O_APPEND //< 0x20
#define FILE_NONBLOCK  (1u << 8)    //< Never block, return E_AGAIN instead
#define FILE_DIRECTORY (1u << 9)    //< Set by the constructor, drives E_ISDIR/E_NOTDIR

	// ------------------------------------------------------------------------------------------------
	// Backend vtable
	// ------------------------------------------------------------------------------------------------

	/**
	 * Every op is optional except `release`.
	 * A NULL op means "not supported".
	 *
	 * Ops run WITHOUT any fd table lock held and may sleep.
	 * Backends that can block must respect FILE_NONBLOCK and must register with the scheduler
	 *
	 * Access-mode checks are done by the wrappers, ops don't need to deal with them
	 */
	typedef struct file_ops {
		int (*read)(file_t* f, void* kbuf, size_t n, size_t* got); //< *got == 0 means EOF
		int (*write)(file_t* f, const void* kbuf, size_t n, size_t* put);
		int (*seek)(file_t* f, int64_t off, int whence, int64_t* out); //< whence is VFS_Whence-numbered
		int (*readdir)(file_t* f, VFS_DirEnt* out); //< out->name[0] == '\0' at end
		int (*stat)(file_t* f, VFS_FileStat* out);
		int (*isatty)(file_t* f); //< nonzero = is a terminal
		void (*release)(file_t* f); //< REQUIRED. Last ref dropped. Free the container. It owns `f`.
	} file_ops_t;

	/** The open file description. Embed this as the first member of your backend struct. */
	struct file {
		const file_ops_t* ops;
		uint32_t refcount;  //< Atomic. Use file_ref()/file_put()
		uint32_t flags;     //< FILE_*. Status bits (APPEND/NONBLOCK) may change via fcntl, change/check via __atomic_*
		file_t* defer_next; //< link for the deferred-release stack. Only used after the last ref is gone.
	};

	// ------------------------------------------------------------------------------------------------
	// Lifetime
	// ------------------------------------------------------------------------------------------------

	/** Initialise a freshly allocated file_t with refcount 1 (the creator's reference). */
	void file_init(file_t* f, const file_ops_t* ops, uint32_t flags);

	static inline file_t* file_ref(file_t* f) {
		__atomic_fetch_add(&f->refcount, 1, __ATOMIC_RELAXED);
		return f;
	}

	/** Drop a reference. At zero, calls ops->release(f). Safe on NULL. Never call with a spinlock held. */
	void file_put(file_t* f);

	/**
	 * Like file_put(), but NEVER runs ops->release inline.
	 * If this drops the last reference the file is queued instead.
	 *
	 * Meant for the scheduler, IRQ handlers, or anywhere that cannot get preempted.
	 * Lock-free.
	 */
	void file_put_deferred(file_t* f);

	/** Run release for every queued file. Task context only. Returns true if it did any work. */
	bool file_reap_deferred(void);

	static inline bool file_readable(const file_t* f) {
		uint32_t m = f->flags & FILE_ACCMODE;
		return m == FILE_RDONLY || m == FILE_RDWR;
	}

	static inline bool file_writable(const file_t* f) {
		uint32_t m = f->flags & FILE_ACCMODE;
		return m == FILE_WRONLY || m == FILE_RDWR;
	}

	// ------------------------------------------------------------------------------------------------
	// Syscall entry points.
	//
	//   read     : !readable -> E_BADF, directory -> E_ISDIR, no op -> E_NOTSUP, n == 0 -> success, *got = 0
	//   write    : !writable -> E_BADF (directories are read-only, so they land here), no op -> E_NOTSUP, n == 0 -> success, *put = 0
	//   seek     : no op -> E_SPIPE
	//   readdir  : not a directory -> E_NOTDIR
	//   stat     : no op -> E_NOTSUP
	// ------------------------------------------------------------------------------------------------

	int file_read(file_t* f, void* kbuf, size_t n, size_t* got);
	int file_write(file_t* f, const void* kbuf, size_t n, size_t* put);
	int file_seek(file_t* f, int64_t off, int whence, int64_t* out);
	int file_readdir(file_t* f, VFS_DirEnt* out);
	int file_stat(file_t* f, VFS_FileStat* out);
	bool file_isatty(file_t* f);

	// ------------------------------------------------------------------------------------------------
	// Backends
	// ------------------------------------------------------------------------------------------------

	/**
	 * The kernel console as a single RDWR description (reads = keyboard, writes = terminal output)
	 * Immortal reference, file_put() does nothing.
	 * The returned pointer already carries a reference for the caller.
	 */
	file_t* file_console(void);

	/**
	 * /dev/null equivalent
	 * reads return EOF, writes do nothing
	 */
	file_t* file_null(void);

	/**
	 * Open a regular file through the VFS.
	 *`flags` are VFS_OpenFlags
	 *
	 * User fd numbers are fd table indices, not VFS_FDs
	 * The VFS tracks the position per VFS_FD, so descriptors sharing this file_t share the position automatically.
	 */
	int file_open_vfs(const char* path, uint32_t flags, file_t** out);

	/**
	 * Open a directory through the VFS
	 * Result has FILE_DIRECTORY set
	 * Only readdir/stat/seek-less ops are provided
	 */
	int file_opendir_vfs(const char* path, file_t** out);

	// VFS has no lock and we need global locks on it
	// Should I have implemented them differently? Yes. Will I fix it? Eventually.
	void vfs_big_lock(void);
	void vfs_big_unlock(void);

	/* I defined pipes because they were important when making this interface.
	 * I don't actually have any implementation
	 */

	/**
	 * Create a pipe. Both ends are returned with one caller-owned reference each.
	 *
	 * *rd: FILE_RDONLY. Blocks while the pipe is empty and a writer exists. Returns EOF (got == 0) once the pipe is empty and every write end has been released.
	 * *wr: FILE_WRONLY.  Blocks while full and a reader exists. Returns E_PIPE once every read end has been released.
	 *
	 * @param capacity Ring buffer size in bytes. 0 = default (to be defined). Rounded up to a power of two.
	 * @param flags FILE_NONBLOCK applies to both ends (E_AGAIN instead of sleeping). Other bits are ignored.
	 */
	int pipe_create(size_t capacity, uint32_t flags, file_t** rd, file_t** wr);

	// ------------------------------------------------------------------------------------------------
	// Errors
	// ------------------------------------------------------------------------------------------------

	/** Map a VFS_Status to a kernel E_* code. */
	int file_err_from_vfs(VFS_Status st);

#ifdef __cplusplus
}
#endif
#endif /* WALLOS_FILE_H */