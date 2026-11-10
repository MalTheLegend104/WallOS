#include <filesystem/file.h>
#include <syscall/syscall_returns.h>

void file_init(file_t* f, const file_ops_t* ops, uint32_t flags) {
	f->ops = ops;
	f->refcount = 1;
	f->flags = flags;
	f->defer_next = NULL;
}

void file_put(file_t* f) {
	if (!f) return;

	/* ACQ_REL so the thread that frees sees every write made by earlier holders */
	if (__atomic_fetch_sub(&f->refcount, 1, __ATOMIC_ACQ_REL) == 1) {
		f->ops->release(f);
	}
}

// Files whose last reference was dropped in a context that can't run release
// it's just a push stack, freed occasionally in the sys_poll task
static file_t* deferred_head;

void file_put_deferred(file_t* f) {
	if (!f) {
		return;
	}

	if (__atomic_fetch_sub(&f->refcount, 1, __ATOMIC_ACQ_REL) != 1) {
		return;
	}

	file_t* head = __atomic_load_n(&deferred_head, __ATOMIC_RELAXED);

	do {
		f->defer_next = head;
	} while (!__atomic_compare_exchange_n(&deferred_head, &head, f, true, __ATOMIC_RELEASE, __ATOMIC_RELAXED));
}

bool file_reap_deferred(void) {
	file_t* list = __atomic_exchange_n(&deferred_head, NULL, __ATOMIC_ACQUIRE);
	bool any = list != NULL;

	while (list) {
		file_t* next = list->defer_next; /* read before release, release frees the container */

		list->ops->release(list);
		list = next;
	}

	return any;
}

// ------------------------------------------------------------------------------------------------
// Checked entry points
// ------------------------------------------------------------------------------------------------

int file_read(file_t* f, void* kbuf, size_t n, size_t* got) {
	if (!f || !kbuf || !got) return E_INVALID;

	if (!file_readable(f)) return E_BADF;

	if (f->flags & FILE_DIRECTORY) return E_ISDIR;

	if (!f->ops->read) return E_NOTSUP;

	if (n == 0) {
		*got = 0;
		return 0;
	}

	return f->ops->read(f, kbuf, n, got);
}

int file_write(file_t* f, const void* kbuf, size_t n, size_t* put) {
	if (!f || !kbuf || !put) return E_INVALID;

	if (!file_writable(f)) return E_BADF; /* directories are always opened read-only, so they land here too */

	if (!f->ops->write) return E_NOTSUP;

	if (n == 0) {
		*put = 0;
		return 0;
	}

	return f->ops->write(f, kbuf, n, put);
}

int file_seek(file_t* f, int64_t off, int whence, int64_t* out) {
	if (!f || !out) return E_INVALID;

	if (whence != VFS_SEEK_SET && whence != VFS_SEEK_CUR && whence != VFS_SEEK_END) return E_INVALID;

	if (!f->ops->seek) return E_SPIPE;

	return f->ops->seek(f, off, whence, out);
}

int file_readdir(file_t* f, VFS_DirEnt* out) {
	if (!f || !out) return E_INVALID;

	if (!(f->flags & FILE_DIRECTORY)) return E_NOTDIR;

	if (!f->ops->readdir) return E_NOTSUP;

	return f->ops->readdir(f, out);
}

int file_stat(file_t* f, VFS_FileStat* out) {
	if (!f || !out) return E_INVALID;

	if (!f->ops->stat) return E_NOTSUP;

	return f->ops->stat(f, out);
}

bool file_isatty(file_t* f) {
	return f && f->ops->isatty && f->ops->isatty(f) != 0;
}

// ------------------------------------------------------------------------------------------------
// Errors
// ------------------------------------------------------------------------------------------------

int file_err_from_vfs(VFS_Status st) {
	switch (st) {
		case VFS_OK:              return 0;
		case VFS_ERR_INVALID:     return E_INVALID;
		case VFS_ERR_IO:          return E_IO;
		case VFS_ERR_NOENT:       return E_NOENTRY;
		case VFS_ERR_EXIST:       return E_EXIST;
		case VFS_ERR_NOTDIR:      return E_NOTDIR;
		case VFS_ERR_ISDIR:       return E_ISDIR;
		case VFS_ERR_NOTEMPTY:    return E_NOTEMPTY;
		case VFS_ERR_NOMNT:       return E_NOENTRY; /* no filesystem owns this path. it doesn't exist as far as callers care */
		case VFS_ERR_BADF:        return E_BADF;
		case VFS_ERR_BUSY:        return E_BUSY;
		case VFS_ERR_NOSPACE:     return E_NOSPACE;
		case VFS_ERR_TOOLONG:     return E_NAMETOOLONG;
		case VFS_ERR_OVERFLOW:    return E_OVERFLOW;
		case VFS_ERR_MNTFULL:     return E_NOSPACE;
		case VFS_ERR_FDFULL:      return E_NFILE; /* the VFS's global table, not the per-process one */
		case VFS_ERR_UNSUPPORTED: return E_NOTSUP;
		case VFS_ERR_XDEV:        return E_XDEV;
		case VFS_ERR_PERM:        return E_PERM;
		default:                  return E_IO;
	}
}