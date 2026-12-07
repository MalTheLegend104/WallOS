#include <drivers/serial.h>
#include <filesystem/fat/fat32_vfs.h>
#include <filesystem/fat/fat_internal.h>
#include <stdlib.h>
#include <string.h>

#include <memory/kernel_alloc.h>

#include <filesystem/vfs.h>

static const char* strip_slash(const char* p) {
	return (p && p[0] == '/') ? p + 1 : p;
}

static VFS_Status map_lookup(fat_lookup_status_t s) {
	switch (s) {
		case FAT_LOOKUP_OK:         return VFS_OK;
		case FAT_LOOKUP_NOT_FOUND:  return VFS_ERR_NOENT;
		case FAT_LOOKUP_WRONG_TYPE: return VFS_ERR_ISDIR;
		case FAT_LOOKUP_IO_ERROR:   return VFS_ERR_IO;
		case FAT_LOOKUP_BAD_PATH:   return VFS_ERR_INVALID;
		default:                    return VFS_ERR_IO;
	}
}

static int alloc_file_slot(vfs_fat32_ctx_t* ctx) {
	for (int i = 0; i < VFS_FAT32_OPEN_MAX; i++)
		if (!ctx->files[i].used) return i;
	return -1;
}

static int alloc_dir_slot(vfs_fat32_ctx_t* ctx) {
	for (int i = 0; i < VFS_FAT32_OPEN_MAX; i++)
		if (!ctx->dirs[i].used) return i;
	return -1;
}

/**
 * Derive the parent directory cluster for a relative path.
 * "FOO/BAR/baz.txt" is cluster of FOO/BAR.
 * "baz.txt" is root cluster.
 */
static uint32_t parent_cluster_of(vfs_fat32_ctx_t* ctx, const char* rel_path) {
	/* Find last '/'. */
	const char* last_sep = strrchr(rel_path, '/');
	if (!last_sep) {
		// File is directly under the mount root.
		return ctx->ebr.root_cluster_number;
	}

	/* Copy the parent portion and resolve it. */
	size_t parent_len = (size_t) (last_sep - rel_path);
	char parent_path[VFS_PATH_MAX];
	if (parent_len >= sizeof(parent_path)) return 0;
	memcpy(parent_path, rel_path, parent_len);
	parent_path[parent_len] = '\0';

	fat_resolved_dirent_t dir_entry;
	fat_lookup_status_t ls = fat32_find_directory(ctx->drive, &ctx->ebr, parent_path, &dir_entry);
	if (ls != FAT_LOOKUP_OK) return 0;
	return dir_entry.first_cluster;
}

/**
 * Build a packed 32-byte dirent from a resolved entry with an updated size.
 * Preserves the original timestamps and attributes.
 */
static void pack_updated_dirent(const fat_resolved_dirent_t* entry, uint32_t new_size, uint8_t out_raw32[32]) {
	// Start from the raw on-disk copy stored in the resolved entry.
	const fat_dirent_t* d = &entry->raw;

	// Repack manually into little-endian layout (per spec).
	memset(out_raw32, 0, 32);
	memcpy(out_raw32, d->name, 11); /* name[0..10] */
	out_raw32[11] = d->attributes; /* attributes */
	out_raw32[12] = d->nt_reserved;
	out_raw32[13] = d->creation_time_tenths;
	fat_internal_write16(out_raw32, 14, d->creation_time);
	fat_internal_write16(out_raw32, 16, d->creation_date);
	fat_internal_write16(out_raw32, 18, d->last_access_date);
	fat_internal_write16(out_raw32, 20, (uint16_t) (entry->first_cluster >> 16));
	fat_internal_write16(out_raw32, 22, d->write_time);
	fat_internal_write16(out_raw32, 24, d->write_date);
	fat_internal_write16(out_raw32, 26, (uint16_t) (entry->first_cluster & 0xFFFF));
	fat_internal_write32(out_raw32, 28, new_size);
}

static VFS_Status commit_file(vfs_fat32_ctx_t* ctx, vfs_fat32_file_t* f) {
	if (!f->dirty) return VFS_OK;

	fat32_fsinfo_t* fsinfo = ctx->fsinfo_valid ? &ctx->fsinfo : NULL;
	uint32_t new_first_cluster = f->entry.first_cluster;
	if (!fat32_write_file_data(ctx->drive, &ctx->ebr, fsinfo, f->entry.first_cluster, f->buf, f->size, &new_first_cluster)) {
		return VFS_ERR_IO;
	}
	f->entry.first_cluster = new_first_cluster;

	uint16_t now_date, now_time;
	if (fat_now_dos(&now_date, &now_time)) {
		f->entry.raw.write_date = now_date;
		f->entry.raw.write_time = now_time;
		f->entry.raw.last_access_date = now_date;
	}

	uint8_t raw32[32];
	pack_updated_dirent(&f->entry, f->size, raw32);
	if (!fat32_patch_dirent(ctx->drive, &ctx->ebr, f->parent_cluster, f->entry.raw.name, raw32)) {
		return VFS_ERR_IO;
	}

	f->dirty = false;
	return VFS_OK;
}

#include <stdio.h>
static VFS_Status fat32_vfs_on_mount(WDM_DriveHandle drive, void* fs_ctx) {
	if (!drive || !fs_ctx) return VFS_ERR_INVALID;
	vfs_fat32_ctx_t* ctx = (vfs_fat32_ctx_t*) fs_ctx;
	ctx->drive = drive;

	WDM_DriveInfo info;
	if (WDM_GetInfo(drive, &info) != WDM_OK) return VFS_ERR_IO;

	// Ideally we shouldn't care about sector size, but I want to make sure it's a sane value
	if (info.sector_size < 512 || info.sector_size > 4096) return VFS_ERR_UNSUPPORTED;

	// One sector is all we need: the boot sector first, then reused for FSInfo
	uint8_t* sector = kalloc(info.sector_size);
	if (sector == NULL) return VFS_ERR_IO;

	// Read the boot sector
	if (WDM_Read(drive, 0, 1, sector, WDM_FLAG_NONE) != WDM_OK) {
		kfree(sector);
		return VFS_ERR_IO;
	}

	// Make sure it's actually FAT32
	fat_type_t fat_type = get_fat_type(sector);
	if (fat_type != FAT_TYPE_FAT32) {
		kfree(sector);
		printf_serial("[FAT32 VFS] Attempted to mount %s as FAT32.\r\n", print_fat_type(fat_type));
		return VFS_ERR_UNSUPPORTED;
	}

	fill_fat32(sector, &ctx->ebr);

	if (ctx->ebr.bpb.bytes_per_sector != info.sector_size) {
		kfree(sector);
		printf_serial("[FAT32 VFS] EBR bytes_per_sector != sector_size.\r\n");
		return VFS_ERR_INVALID;
	}

	// FSInfo is optional
	// A missing or bad one just means we don't use its hints
	ctx->fsinfo_valid = false;
	uint16_t fsi = ctx->ebr.fsinfo_sector;
	if (fsi != 0 && fsi != 0xFFFF) {
		// boot sector is already parsed, so we can reuse the buffer
		if (WDM_Read(drive, fsi, 1, sector, WDM_FLAG_NONE) == WDM_OK) {
			fill_fat32_fsinfo(sector, &ctx->fsinfo);
			if (ctx->fsinfo.signature == 0x41615252 && ctx->fsinfo.signature2 == 0x61417272 && ctx->fsinfo.trail_signature == 0xAA550000) {
				ctx->fsinfo_valid = true;
			}
		}
	}

	kfree(sector);
	return VFS_OK;
}

static void fat32_vfs_on_unmount(void* fs_ctx) {
	if (!fs_ctx) return;
	vfs_fat32_ctx_t* ctx = (vfs_fat32_ctx_t*) fs_ctx;

	for (int i = 0; i < VFS_FAT32_OPEN_MAX; i++) {
		if (ctx->files[i].used) {
			VFS_Status st = commit_file(ctx, &ctx->files[i]);
			if (st != VFS_OK) printf_serial("[FAT32 VFS] Failed to commit a file on unmount (VFS Error %d)\n", st); // just ignore errors, we need to unmount regardless
			kfree(ctx->files[i].buf);
			ctx->files[i].buf = NULL;
			ctx->files[i].used = false;
		}
		if (ctx->dirs[i].used) {
			fat_dirent_list_free(&ctx->dirs[i].listing);
			ctx->dirs[i].used = false;
		}
	}

	vfs_fat32_free(ctx);
}

static VFS_Status fat32_vfs_open_file(void* fs_ctx, const char* path, VFS_OpenFlags flags, VFS_FD* out_fd) {
	if (!fs_ctx || !path || !out_fd) return VFS_ERR_INVALID;
	vfs_fat32_ctx_t* ctx = (vfs_fat32_ctx_t*) fs_ctx;
	const char* rel = strip_slash(path);

	// Mount root is a directory, never a file.
	if (rel[0] == '\0') return VFS_ERR_ISDIR;

	bool writable = (flags & (VFS_O_WRONLY | VFS_O_RDWR)) != 0;
	bool create = (flags & VFS_O_CREAT) != 0;
	bool excl = (flags & VFS_O_EXCL) != 0;
	bool truncate = (flags & VFS_O_TRUNC) != 0;

	int slot = alloc_file_slot(ctx);
	if (slot < 0) return VFS_ERR_FDFULL;

	fat_resolved_dirent_t entry;
	fat_lookup_status_t ls = fat32_find_file(ctx->drive, &ctx->ebr, rel, &entry);

	if (ls == FAT_LOOKUP_WRONG_TYPE) return VFS_ERR_ISDIR;

	if (ls == FAT_LOOKUP_NOT_FOUND) {
		if (!create) return VFS_ERR_NOENT;
		fat_resolved_dirent_t new_entry;
		fat_lookup_status_t ws = fat32_write_file(ctx->drive, &ctx->ebr, ctx->fsinfo_valid ? &ctx->fsinfo : NULL, rel, NULL, 0, &new_entry);
		if (ws != FAT_LOOKUP_OK) return map_lookup(ws);
		entry = new_entry;
	} else if (ls != FAT_LOOKUP_OK) {
		return map_lookup(ls);
	} else if (create && excl) {
		return VFS_ERR_EXIST;
	}

	// The FAT read-only attribute forbids opening for write (this also covers O_TRUNC).
	if (writable && (entry.raw.attributes & FAT_ATTR_READ_ONLY)) return VFS_ERR_PERM;

	/* Determine in-memory content. */
	uint8_t* buf = NULL;
	uint32_t size = 0;
	uint32_t capacity = 0;

	if (truncate && writable) {
		// Zero the file on disk
		fat_resolved_dirent_t updated;
		fat_lookup_status_t ws = fat32_write_file(ctx->drive, &ctx->ebr, ctx->fsinfo_valid ? &ctx->fsinfo : NULL, rel, NULL, 0, &updated);
		if (ws != FAT_LOOKUP_OK) return map_lookup(ws);
		entry = updated;
		buf = (uint8_t*) kalloc(1); /* 1-byte sentinel. Size stays 0 */
		if (!buf) return VFS_ERR_IO;
		capacity = 1;
	} else {
		// Load existing contents.
		buf = fat32_read_file(ctx->drive, &ctx->ebr, &entry, &size);
		if (!buf && size != 0) return VFS_ERR_IO;
		if (buf) {
			capacity = size;
		} else {
			buf = (uint8_t*) kalloc(1);
			if (!buf) return VFS_ERR_IO;
			capacity = 1;
		}
	}

	vfs_fat32_file_t* f = &ctx->files[slot];
	f->entry = entry;
	f->parent_cluster = parent_cluster_of(ctx, rel);
	f->flags = flags;
	f->buf = buf;
	f->capacity = capacity;
	f->size = size;
	f->pos = (flags & VFS_O_APPEND) ? size : 0;
	f->used = true;
	f->dirty = false;

	*out_fd = (VFS_FD) slot;
	return VFS_OK;
}

static VFS_Status fat32_vfs_close_file(void* fs_ctx, VFS_FD fd) {
	if (!fs_ctx) return VFS_ERR_INVALID;
	vfs_fat32_ctx_t* ctx = (vfs_fat32_ctx_t*) fs_ctx;

	/* Directory fd? */
	if (fd >= VFS_FAT32_OPEN_MAX && fd < 2 * VFS_FAT32_OPEN_MAX) {
		int di = fd - VFS_FAT32_OPEN_MAX;
		if (!ctx->dirs[di].used) return VFS_ERR_BADF;
		fat_dirent_list_free(&ctx->dirs[di].listing);
		ctx->dirs[di].used = false;
		return VFS_OK;
	}

	if (fd < 0 || fd >= VFS_FAT32_OPEN_MAX) return VFS_ERR_BADF;
	vfs_fat32_file_t* f = &ctx->files[fd];
	if (!f->used) return VFS_ERR_BADF;

	VFS_Status st = commit_file(ctx, f);
	kfree(f->buf);
	f->buf = NULL;
	f->used = false;
	return st;
}

static VFS_Status fat32_vfs_read_file(void* fs_ctx, VFS_FD fd, void* buf, size_t size, size_t* out_read) {
	// Yes this function looks awful. I wrote it at 3am over a month ago...
	if (!fs_ctx || !buf || !out_read) return VFS_ERR_INVALID;
	if (fd < 0 || fd >= VFS_FAT32_OPEN_MAX) return VFS_ERR_BADF;
	vfs_fat32_ctx_t* ctx = (vfs_fat32_ctx_t*) fs_ctx;
	vfs_fat32_file_t* f = &ctx->files[fd];
	if (!f->used) return VFS_ERR_BADF;
	if (f->flags == VFS_O_WRONLY) return VFS_ERR_BADF;

	if (f->pos >= f->size) {
		*out_read = 0;
		return VFS_OK;
	}

	size_t avail = f->size - f->pos;
	size_t to_copy = size < avail ? size : avail;
	memcpy(buf, f->buf + f->pos, to_copy);
	f->pos += (uint32_t) to_copy;
	*out_read = to_copy;
	return VFS_OK;
}

static VFS_Status fat32_vfs_write_file(void* fs_ctx, VFS_FD fd, const void* buf, size_t size, size_t* out_written) {
	if (!fs_ctx || !buf || !out_written) return VFS_ERR_INVALID;
	if (fd < 0 || fd >= VFS_FAT32_OPEN_MAX) return VFS_ERR_BADF;
	vfs_fat32_ctx_t* ctx = (vfs_fat32_ctx_t*) fs_ctx;
	vfs_fat32_file_t* f = &ctx->files[fd];
	if (!f->used) return VFS_ERR_BADF;
	if (f->flags == VFS_O_RDONLY) return VFS_ERR_BADF;

	if (f->flags & VFS_O_APPEND) f->pos = f->size;

	uint32_t new_end = f->pos + (uint32_t) size;
	if (new_end < f->pos || size > UINT32_MAX) return VFS_ERR_OVERFLOW; // u32 wrap

	// Grow in-memory buffer if the write extends past the current size
	if (new_end > f->size) {
		if (new_end > f->capacity) {
			// Grow geometrically so a long run of small writes doesn't copy the whole file each time
			uint64_t want = (uint64_t) f->capacity * 2;
			if (want < FAT32_VFS_MIN_CAPACITY) want = FAT32_VFS_MIN_CAPACITY;
			if (want < new_end) want = new_end;
			if (want > UINT32_MAX) want = UINT32_MAX;

			uint8_t* nb = (uint8_t*) krealloc(f->buf, (size_t) want);
			if (!nb && want != new_end) {
				// The doubled size may be past what the allocator can give (8MB)
				// Fall back to exactly what we need
				want = new_end;
				nb = (uint8_t*) krealloc(f->buf, (size_t) want);
			}
			if (!nb) return VFS_ERR_NOSPACE; // f->buf is untouched on failure

			f->buf = nb;
			f->capacity = (uint32_t) want;
		}

		// Only the hole between the old end of file and the write position needs zeroing
		// Everything from pos to new_end is overwritten
		if (f->pos > f->size) memset(f->buf + f->size, 0, f->pos - f->size);
		f->size = new_end;
	}

	memcpy(f->buf + f->pos, buf, size);
	f->pos += (uint32_t) size;
	f->dirty = true;

	*out_written = size;
	return VFS_OK;
}

static VFS_Status fat32_vfs_seek_file(void* fs_ctx, VFS_FD fd, int64_t offset, VFS_Whence whence, uint64_t* out_pos) {
	if (!fs_ctx || !out_pos) return VFS_ERR_INVALID;
	/* Directory fds live in [VFS_FAT32_OPEN_MAX, 2*VFS_FAT32_OPEN_MAX) and are not seekable. */
	if (fd < 0 || fd >= VFS_FAT32_OPEN_MAX) return VFS_ERR_BADF;
	vfs_fat32_ctx_t* ctx = (vfs_fat32_ctx_t*) fs_ctx;
	vfs_fat32_file_t* f = &ctx->files[fd];
	if (!f->used) return VFS_ERR_BADF;

	int64_t base;
	switch (whence) {
		case VFS_SEEK_SET: base = 0; break;
		case VFS_SEEK_CUR: base = (int64_t) f->pos; break;
		case VFS_SEEK_END: base = (int64_t) f->size; break;
		default:           return VFS_ERR_INVALID;
	}

	/* Check both bounds before adding so the int64 math can never overflow.
	 * FAT file offsets are 32-bit, so anything past UINT32_MAX is unrepresentable.
	 */
	if (offset < -base) return VFS_ERR_INVALID;
	if (offset > (int64_t) UINT32_MAX - base) return VFS_ERR_OVERFLOW;

	f->pos = (uint32_t) (base + offset);
	*out_pos = f->pos;
	return VFS_OK;
}

static VFS_Status drive_flush(WDM_DriveHandle drive) {
	WDM_Status s = WDM_Flush(drive);
	return (s == WDM_OK || s == WDM_ERR_UNSUPPORTED) ? VFS_OK : VFS_ERR_IO;
}

/** Resolve a relative path to a file *or* a directory. */
static VFS_Status lookup_any(vfs_fat32_ctx_t* ctx, const char* rel, fat_resolved_dirent_t* out) {
	fat_lookup_status_t ls = fat32_find_file(ctx->drive, &ctx->ebr, rel, out);

	if (ls == FAT_LOOKUP_WRONG_TYPE) {
		// Either the target is a directory, or we tried to descend through a file.
		ls = fat32_find_directory(ctx->drive, &ctx->ebr, rel, out);
		if (ls == FAT_LOOKUP_WRONG_TYPE) return VFS_ERR_NOTDIR;
	}

	return map_lookup(ls);
}

/** Cluster of the directory that contains `rel`. Unlike parent_cluster_of this reports *why* it failed. */
static VFS_Status resolve_parent(vfs_fat32_ctx_t* ctx, const char* rel, uint32_t* out_cluster) {
	const char* last_sep = strrchr(rel, '/');

	if (!last_sep) {
		*out_cluster = ctx->ebr.root_cluster_number;
		return VFS_OK;
	}

	size_t parent_len = (size_t) (last_sep - rel);
	if (parent_len == 0) return VFS_ERR_INVALID; // "//name"
	char parent_path[VFS_PATH_MAX];
	if (parent_len >= sizeof(parent_path)) return VFS_ERR_TOOLONG;
	memcpy(parent_path, rel, parent_len);
	parent_path[parent_len] = '\0';

	fat_resolved_dirent_t dir;
	fat_lookup_status_t ls = fat32_find_directory(ctx->drive, &ctx->ebr, parent_path, &dir);
	if (ls == FAT_LOOKUP_WRONG_TYPE) return VFS_ERR_NOTDIR;
	if (ls != FAT_LOOKUP_OK) return map_lookup(ls);

	*out_cluster = dir.first_cluster;
	return VFS_OK;
}

/** True if any open file refers to the directory entry (parent, raw 11-byte name). */
static bool file_is_open(vfs_fat32_ctx_t* ctx, uint32_t parent_cluster, const uint8_t* raw11) {
	for (int i = 0; i < VFS_FAT32_OPEN_MAX; i++) {
		const vfs_fat32_file_t* f = &ctx->files[i];
		if (f->used && f->parent_cluster == parent_cluster && memcmp(f->entry.raw.name, raw11, 11) == 0) {
			return true;
		}
	}
	return false;
}

static VFS_Status dir_is_empty(vfs_fat32_ctx_t* ctx, uint32_t cluster, bool* out_empty) {
	fat_dirent_list_t listing;
	fat_dirent_list_init(&listing);

	if (!fat32_list_directory(ctx->drive, &ctx->ebr, cluster, &listing)) {
		fat_dirent_list_free(&listing);
		return VFS_ERR_IO;
	}

	*out_empty = true;
	for (size_t i = 0; i < listing.count; i++) {
		if (!fat_is_dot_entry(&listing.entries[i])) {
			*out_empty = false;
			break;
		}
	}

	fat_dirent_list_free(&listing);
	return VFS_OK;
}

/** Reads the ".." entry out of a (non-root) directory's own cluster chain. */
static VFS_Status read_dotdot(vfs_fat32_ctx_t* ctx, uint32_t dir_cluster, fat_resolved_dirent_t* out) {
	fat_dirent_list_t listing;
	fat_dirent_list_init(&listing);

	if (!fat32_list_directory(ctx->drive, &ctx->ebr, dir_cluster, &listing)) {
		fat_dirent_list_free(&listing);
		return VFS_ERR_IO;
	}

	VFS_Status st = VFS_ERR_IO; // A directory with no ".." is corrupt
	for (size_t i = 0; i < listing.count; i++) {
		const uint8_t* n = listing.entries[i].raw.name;
		if (n[0] == '.' && n[1] == '.' && n[2] == ' ') {
			*out = listing.entries[i];
			st = VFS_OK;
			break;
		}
	}

	fat_dirent_list_free(&listing);
	return st;
}

/** Parent of a (non-root) directory, via its ".." entry. ".." stores 0 when the parent is the root. */
static VFS_Status dir_parent_cluster(vfs_fat32_ctx_t* ctx, uint32_t dir_cluster, uint32_t* out_parent) {
	fat_resolved_dirent_t dd;
	VFS_Status st = read_dotdot(ctx, dir_cluster, &dd);
	if (st != VFS_OK) return st;

	*out_parent = (dd.first_cluster < 2) ? ctx->ebr.root_cluster_number : dd.first_cluster;
	return VFS_OK;
}

static VFS_Status fat32_vfs_stat_path(void* fs_ctx, const char* path, VFS_FileStat* out) {
	if (!fs_ctx || !path || !out) return VFS_ERR_INVALID;
	vfs_fat32_ctx_t* ctx = (vfs_fat32_ctx_t*) fs_ctx;
	const char* rel = strip_slash(path);

	if (rel[0] == '\0') {
		fat_root_stat(out);
		return VFS_OK;
	}

	fat_resolved_dirent_t entry;
	VFS_Status st = lookup_any(ctx, rel, &entry);
	if (st != VFS_OK) return st;

	fat_entry_to_stat(&entry.raw, out);
	return VFS_OK;
}

static VFS_Status fat32_vfs_stat_file(void* fs_ctx, VFS_FD fd, VFS_FileStat* out) {
	if (!fs_ctx || !out) return VFS_ERR_INVALID;
	vfs_fat32_ctx_t* ctx = (vfs_fat32_ctx_t*) fs_ctx;

	if (fd >= VFS_FAT32_OPEN_MAX && fd < 2 * VFS_FAT32_OPEN_MAX) {
		const vfs_fat32_dir_t* d = &ctx->dirs[fd - VFS_FAT32_OPEN_MAX];
		if (!d->used) return VFS_ERR_BADF;

		if (d->is_root) fat_root_stat(out);
		else fat_entry_to_stat(&d->entry.raw, out);
		return VFS_OK;
	}

	if (fd < 0 || fd >= VFS_FAT32_OPEN_MAX) return VFS_ERR_BADF;
	const vfs_fat32_file_t* f = &ctx->files[fd];
	if (!f->used) return VFS_ERR_BADF;

	fat_entry_to_stat(&f->entry.raw, out);
	out->size = f->size; // The in-memory size is authoritative while open
	return VFS_OK;
}

static VFS_Status fat32_vfs_flush_file(void* fs_ctx, VFS_FD fd) {
	if (!fs_ctx) return VFS_ERR_INVALID;
	vfs_fat32_ctx_t* ctx = (vfs_fat32_ctx_t*) fs_ctx;

	// File and directory fds are both valid here.
	if (fd >= VFS_FAT32_OPEN_MAX && fd < 2 * VFS_FAT32_OPEN_MAX) {
		if (!ctx->dirs[fd - VFS_FAT32_OPEN_MAX].used) return VFS_ERR_BADF;
	} else {
		if (fd < 0 || fd >= VFS_FAT32_OPEN_MAX) return VFS_ERR_BADF;
		if (!ctx->files[fd].used) return VFS_ERR_BADF;
	}

	if (fd >= 0 && fd < VFS_FAT32_OPEN_MAX) {
		VFS_Status st = commit_file(ctx, &ctx->files[fd]);
		if (st != VFS_OK) {
			return st;
		}
	}

	// Every write is already pushed to the device (write-through), so this only has to drain the device's own cache.
	return drive_flush(ctx->drive);
}

static VFS_Status fat32_vfs_sync(void* fs_ctx) {
	if (!fs_ctx) return VFS_ERR_INVALID;
	vfs_fat32_ctx_t* ctx = (vfs_fat32_ctx_t*) fs_ctx;

	for (int i = 0; i < VFS_FAT32_OPEN_MAX; i++) {
		if (ctx->files[i].used) {
			VFS_Status st = commit_file(ctx, &ctx->files[i]);
			if (st != VFS_OK) {
				return st;
			}
		}
	}

	return drive_flush(ctx->drive);
}

static VFS_Status fat32_vfs_unlink_file(void* fs_ctx, const char* path) {
	if (!fs_ctx || !path) return VFS_ERR_INVALID;
	vfs_fat32_ctx_t* ctx = (vfs_fat32_ctx_t*) fs_ctx;
	const char* rel = strip_slash(path);
	if (rel[0] == '\0') return VFS_ERR_ISDIR; // mount root

	fat_resolved_dirent_t entry;
	VFS_Status st = lookup_any(ctx, rel, &entry);
	if (st != VFS_OK) return st;

	if (entry.raw.attributes & FAT_ATTR_DIRECTORY) return VFS_ERR_ISDIR;
	if (entry.raw.attributes & FAT_ATTR_READ_ONLY) return VFS_ERR_PERM;

	uint32_t par_cluster;
	st = resolve_parent(ctx, rel, &par_cluster);
	if (st != VFS_OK) return st;

	if (file_is_open(ctx, par_cluster, entry.raw.name)) return VFS_ERR_BUSY;

	fat32_fsinfo_t* fsinfo = ctx->fsinfo_valid ? &ctx->fsinfo : NULL;

	// Unlink first, then free.
	// If we die in between, we leak clusters rather than leave a live entry pointing at free space.
	if (!fat32_unlink_entry(ctx->drive, &ctx->ebr, par_cluster, entry.raw.name)) return VFS_ERR_IO;
	if (!fat32_free_cluster_chain(ctx->drive, &ctx->ebr, fsinfo, entry.first_cluster)) return VFS_ERR_IO;

	return VFS_OK;
}

static VFS_Status fat32_vfs_rename(void* fs_ctx, const char* old_path, const char* new_path) {
	if (!fs_ctx || !old_path || !new_path) return VFS_ERR_INVALID;
	vfs_fat32_ctx_t* ctx = (vfs_fat32_ctx_t*) fs_ctx;
	const char* old_rel = strip_slash(old_path);
	const char* new_rel = strip_slash(new_path);

	// The mount root can be neither moved nor replaced.
	if (old_rel[0] == '\0' || new_rel[0] == '\0') return VFS_ERR_BUSY;

	const char* old_leaf = strrchr(old_rel, '/');
	old_leaf = old_leaf ? old_leaf + 1 : old_rel;
	const char* new_name = strrchr(new_rel, '/');
	new_name = new_name ? new_name + 1 : new_rel;

	size_t nlen = strlen(new_name);
	if (nlen == 0 || strcmp(new_name, ".") == 0 || strcmp(new_name, "..") == 0) return VFS_ERR_INVALID;
	if (strcmp(old_leaf, ".") == 0 || strcmp(old_leaf, "..") == 0 || old_leaf[0] == '\0') return VFS_ERR_INVALID;
	if (nlen > FAT_LFN_MAX_NAME_CHARS) return VFS_ERR_TOOLONG;

	const uint32_t root = ctx->ebr.root_cluster_number;

	fat_resolved_dirent_t old_e;
	VFS_Status st = lookup_any(ctx, old_rel, &old_e);
	if (st != VFS_OK) return st;
	bool old_is_dir = (old_e.raw.attributes & FAT_ATTR_DIRECTORY) != 0;

	uint32_t old_parent, new_parent;
	st = resolve_parent(ctx, old_rel, &old_parent);
	if (st != VFS_OK) return st;
	st = resolve_parent(ctx, new_rel, &new_parent);
	if (st != VFS_OK) return st;

	if (!old_is_dir && file_is_open(ctx, old_parent, old_e.raw.name)) return VFS_ERR_BUSY;

	fat_resolved_dirent_t new_e;
	bool target_exists = false;
	st = lookup_any(ctx, new_rel, &new_e);
	if (st == VFS_OK) target_exists = true;
	else if (st != VFS_ERR_NOENT) return st;

	// FAT names are case-insensitive, so "foo" -> "FOO" finds the source itself as the "target".
	bool same_entry = false;
	if (target_exists && new_parent == old_parent && memcmp(new_e.raw.name, old_e.raw.name, 11) == 0) {
		same_entry = true;
		const char* old_display = (old_e.long_name[0] != '\0') ? old_e.long_name : old_e.short_name;
		if (strcmp(old_display, new_name) == 0) return VFS_OK; // renaming onto itself: nothing to do
	}

	if (target_exists && !same_entry) {
		bool new_is_dir = (new_e.raw.attributes & FAT_ATTR_DIRECTORY) != 0;

		if (old_is_dir && !new_is_dir) return VFS_ERR_NOTDIR;
		if (!old_is_dir && new_is_dir) return VFS_ERR_ISDIR;
		if (new_e.raw.attributes & FAT_ATTR_READ_ONLY) return VFS_ERR_PERM;

		if (new_is_dir) {
			bool empty = false;
			st = dir_is_empty(ctx, new_e.first_cluster, &empty);
			if (st != VFS_OK) return st;
			if (!empty) return VFS_ERR_NOTEMPTY;
		} else if (file_is_open(ctx, new_parent, new_e.raw.name)) {
			return VFS_ERR_BUSY;
		}
	}

	// A directory may not be moved into itself or a descendant
	if (old_is_dir) {
		uint32_t c = new_parent;
		for (int depth = 0; c != root && depth < 4096; depth++) {
			if (c == old_e.first_cluster) return VFS_ERR_INVALID;

			uint32_t up;
			st = dir_parent_cluster(ctx, c, &up);
			if (st != VFS_OK) return st;
			c = up;
		}
	}

	// Commit
	fat32_fsinfo_t* fsinfo = ctx->fsinfo_valid ? &ctx->fsinfo : NULL;

	// The replaced target has to go first, otherwise the new name would collide with it.
	if (target_exists && !same_entry) {
		if (!fat32_unlink_entry(ctx->drive, &ctx->ebr, new_parent, new_e.raw.name)) return VFS_ERR_IO;
		if (!fat32_free_cluster_chain(ctx->drive, &ctx->ebr, fsinfo, new_e.first_cluster)) return VFS_ERR_IO;
	}

	// Case-only rename
	// the old short entry would collide with the new one, so it goes first
	if (same_entry) {
		if (!fat32_unlink_entry(ctx->drive, &ctx->ebr, old_parent, old_e.raw.name)) return VFS_ERR_IO;
	}

	fat_resolved_dirent_t added;
	if (!fat32_add_dirent_chain_preserve(ctx->drive, &ctx->ebr, fsinfo, new_parent, new_name, &old_e, &added)) {
		if (same_entry) {
			// Best-effort: put the original entry back so the file does not vanish.
			const char* old_display = (old_e.long_name[0] != '\0') ? old_e.long_name : old_e.short_name;
			fat32_add_dirent_chain_preserve(ctx->drive, &ctx->ebr, fsinfo, old_parent, old_display, &old_e, &added);
		}
		return VFS_ERR_IO;
	}

	// A directory that changes parent must have its ".." entry repointed (0 means "root").
	if (old_is_dir && old_parent != new_parent) {
		fat_resolved_dirent_t dd;
		bool ok = (read_dotdot(ctx, old_e.first_cluster, &dd) == VFS_OK);

		if (ok) {
			uint8_t raw32[32];
			dd.first_cluster = (new_parent == root) ? 0 : new_parent;
			pack_updated_dirent(&dd, 0, raw32);
			ok = fat32_patch_dirent(ctx->drive, &ctx->ebr, old_e.first_cluster, dd.raw.name, raw32);
		}

		if (!ok) {
			// Roll back so the directory is not reachable under two names with a wrong "..".
			fat32_unlink_entry(ctx->drive, &ctx->ebr, new_parent, added.raw.name);
			return VFS_ERR_IO;
		}
	}

	if (!same_entry) {
		if (!fat32_unlink_entry(ctx->drive, &ctx->ebr, old_parent, old_e.raw.name)) return VFS_ERR_IO;
	}

	return VFS_OK;
}

static VFS_Status fat32_vfs_make_dir(void* fs_ctx, const char* path) {
	if (!fs_ctx || !path) return VFS_ERR_INVALID;
	vfs_fat32_ctx_t* ctx = (vfs_fat32_ctx_t*) fs_ctx;
	const char* rel = strip_slash(path);
	if (!rel || rel[0] == '\0') return VFS_ERR_INVALID;

	fat32_fsinfo_t* fsinfo = ctx->fsinfo_valid ? &ctx->fsinfo : NULL;

	// Verify the target does not already exist.
	fat_resolved_dirent_t existing;
	fat_lookup_status_t ls = fat32_resolve_path(ctx->drive, &ctx->ebr, rel, false, &existing);
	if (ls == FAT_LOOKUP_OK || ls == FAT_LOOKUP_WRONG_TYPE) return VFS_ERR_EXIST;
	if (ls != FAT_LOOKUP_NOT_FOUND) return map_lookup(ls);

	uint32_t par_cluster = parent_cluster_of(ctx, rel);
	if (par_cluster < 2) return VFS_ERR_NOENT;

	// Validate the final component is a legal 8.3 name.
	const char* name_start = strrchr(rel, '/');
	name_start = name_start ? name_start + 1 : rel;
	if (!name_start || name_start[0] == '\0') return VFS_ERR_INVALID;

	uint32_t dir_cluster = 0;
	if (!fat32_write_directory(ctx->drive, &ctx->ebr, fsinfo, par_cluster, &dir_cluster)) return VFS_ERR_NOSPACE;

	if (!fat32_add_dirent_chain(ctx->drive, &ctx->ebr, fsinfo, par_cluster, name_start, FAT_ATTR_DIRECTORY, dir_cluster, 0, NULL)) {
		fat32_free_cluster_chain(ctx->drive, &ctx->ebr, fsinfo, dir_cluster);
		return VFS_ERR_IO;
	}

	return VFS_OK;
}

static VFS_Status fat32_vfs_remove_dir(void* fs_ctx, const char* path) {
	if (!fs_ctx || !path) return VFS_ERR_INVALID;
	vfs_fat32_ctx_t* ctx = (vfs_fat32_ctx_t*) fs_ctx;
	const char* rel = strip_slash(path);
	if (!rel || rel[0] == '\0') return VFS_ERR_INVALID;

	// Resolve the target
	// must be a directory.
	fat_resolved_dirent_t entry;
	fat_lookup_status_t ls = fat32_find_directory(ctx->drive, &ctx->ebr, rel, &entry);
	if (ls == FAT_LOOKUP_WRONG_TYPE) return VFS_ERR_NOTDIR;
	if (ls != FAT_LOOKUP_OK) return map_lookup(ls);

	// List the directory and check it is empty (ignoring '.' and '..').
	fat_dirent_list_t listing;
	fat_dirent_list_init(&listing);
	if (!fat32_list_directory(ctx->drive, &ctx->ebr, entry.first_cluster, &listing)) return VFS_ERR_IO;

	bool non_empty = false;
	for (size_t i = 0; i < listing.count; i++) {
		if (!fat_is_dot_entry(&listing.entries[i])) {
			non_empty = true;
			break;
		}
	}
	fat_dirent_list_free(&listing);

	if (non_empty) return VFS_ERR_NOTEMPTY;

	fat32_fsinfo_t* fsinfo = ctx->fsinfo_valid ? &ctx->fsinfo : NULL;
	if (!fat32_free_cluster_chain(ctx->drive, &ctx->ebr, fsinfo, entry.first_cluster)) return VFS_ERR_IO;

	// Unlink the directory and its LFN run from the parent.
	uint32_t par_cluster = parent_cluster_of(ctx, rel);
	if (!fat32_unlink_entry(ctx->drive, &ctx->ebr, par_cluster, entry.raw.name)) {
		return VFS_ERR_IO;
	}

	return VFS_OK;
}

static VFS_Status fat32_vfs_open_dir(void* fs_ctx, const char* path, VFS_FD* out_fd) {
	if (!fs_ctx || !path || !out_fd) return VFS_ERR_INVALID;
	vfs_fat32_ctx_t* ctx = (vfs_fat32_ctx_t*) fs_ctx;
	const char* rel = strip_slash(path);

	uint32_t dir_cluster = ctx->ebr.root_cluster_number;
	fat_resolved_dirent_t entry;
	memset(&entry, 0, sizeof(entry));
	bool is_root = true;

	if (rel[0] != '\0') {
		fat_lookup_status_t ls = fat32_find_directory(ctx->drive, &ctx->ebr, rel, &entry);
		if (ls == FAT_LOOKUP_WRONG_TYPE) return VFS_ERR_NOTDIR;
		if (ls != FAT_LOOKUP_OK) return map_lookup(ls);
		dir_cluster = entry.first_cluster;
		is_root = false;
	}

	int di = alloc_dir_slot(ctx);
	if (di < 0) return VFS_ERR_FDFULL;

	vfs_fat32_dir_t* d = &ctx->dirs[di];
	fat_dirent_list_init(&d->listing);

	if (!fat32_list_directory(ctx->drive, &ctx->ebr, dir_cluster, &d->listing)) {
		fat_dirent_list_free(&d->listing);
		return VFS_ERR_IO;
	}

	d->index = 0;
	d->entry = entry;
	d->is_root = is_root;
	d->used = true;
	*out_fd = (VFS_FD) (VFS_FAT32_OPEN_MAX + di);
	return VFS_OK;
}

static VFS_Status fat32_vfs_read_dir(void* fs_ctx, VFS_FD fd, VFS_DirEnt* out_ent) {
	if (!fs_ctx || !out_ent) return VFS_ERR_INVALID;
	if (fd < VFS_FAT32_OPEN_MAX || fd >= 2 * VFS_FAT32_OPEN_MAX) return VFS_ERR_BADF;
	vfs_fat32_ctx_t* ctx = (vfs_fat32_ctx_t*) fs_ctx;
	vfs_fat32_dir_t* d = &ctx->dirs[fd - VFS_FAT32_OPEN_MAX];
	if (!d->used) return VFS_ERR_BADF;

	while (d->index < d->listing.count) {
		const fat_resolved_dirent_t* e = &d->listing.entries[d->index++];
		if (fat_is_dot_entry(e)) continue;

		const char* name = (e->long_name[0] != '\0') ? e->long_name : e->short_name;
		strncpy(out_ent->name, name, VFS_PATH_MAX - 1);
		out_ent->name[VFS_PATH_MAX - 1] = '\0';
		out_ent->is_directory = (e->raw.attributes & FAT_ATTR_DIRECTORY) != 0;
		out_ent->size = out_ent->is_directory ? 0 : e->raw.file_size;
		return VFS_OK;
	}

	out_ent->name[0] = '\0';
	out_ent->is_directory = false;
	out_ent->size = 0;
	return VFS_OK;
}

static bool fat32_vfs_probe(WDM_DriveHandle drive) {
	WDM_DriveInfo info;
	if (WDM_GetInfo(drive, &info) != WDM_OK) return false;
	if (info.sector_size < 512) return false;

	uint8_t* sector = kalloc(info.sector_size);
	if (sector == NULL) return false;

	// Make sure we can read the boot sector, and make sure it's FAT32
	bool ret = WDM_Read(drive, 0, 1, sector, WDM_FLAG_NONE) == WDM_OK && get_fat_type(sector) == FAT_TYPE_FAT32;

	kfree(sector);
	return ret;
}

void* vfs_fat32_alloc(void) {
	return kcalloc(1, sizeof(vfs_fat32_ctx_t));
}

void vfs_fat32_free(void* ctx) {
	kfree(ctx);
}

const VFS_FSOps vfs_fat32_ops = {
	.create_context = vfs_fat32_alloc,
	.destroy_context = vfs_fat32_free,
	.probe = fat32_vfs_probe,
	.on_mount = fat32_vfs_on_mount,
	.on_unmount = fat32_vfs_on_unmount,
	.open_file = fat32_vfs_open_file,
	.close_file = fat32_vfs_close_file,
	.read_file = fat32_vfs_read_file,
	.write_file = fat32_vfs_write_file,
	.seek_file = fat32_vfs_seek_file,
	.stat_path = fat32_vfs_stat_path,
	.stat_file = fat32_vfs_stat_file,
	.flush_file = fat32_vfs_flush_file,
	.sync = fat32_vfs_sync,
	.unlink_file = fat32_vfs_unlink_file,
	.rename = fat32_vfs_rename,
	.make_dir = fat32_vfs_make_dir,
	.remove_dir = fat32_vfs_remove_dir,
	.open_dir = fat32_vfs_open_dir,
	.read_dir = fat32_vfs_read_dir,
};