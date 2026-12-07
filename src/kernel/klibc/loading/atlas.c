#include <drivers/serial.h>
#include <filesystem/filesystems.h>
#include <filesystem/iso9660/iso9660.h>
#include <filesystem/vfs.h>
#include <klibc/display.h>
#include <memory/kernel_alloc.h>
#include <print_type.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <filesystem/fat/fat32_mkfs.h>
#include <filesystem/partitions/wallos_gpt.h>
#include <filesystem/wdm.h>
#include <terminal/wall_shell.h>

// General config
#define ATLAS_MAX_PARTITIONS     16
#define ATLAS_MAX_CHILDREN       128
#define ATLAS_GPT_ENTRIES        128u
#define ATLAS_ALIGN_BYTES        (1024u * 1024u)
#define ATLAS_SPEC_LEN           64
#define ATLAS_NAME_LEN           36
#define ATLAS_FAT_LABEL_LEN      11
#define ATLAS_FAT32_MIN_CLUSTERS 65525u

// All of this is for the actual installer pass
#define ATLAS_COPY_BUF        (32 * 1024) // 32KiB
#define ATLAS_MAX_COPY_DEPTH  16
#define ATLAS_MAX_DIR_ENTRIES 4096
#define ATLAS_BAR_MAX         100
#define ATLAS_LINE_MAX        256

// WallOS supports booting from MBR and BIOS in general, it doesn't really care
// I technically support writing MBRs (have to for the PMBR for GPT anyway), I just don't really want to deal with it
// I left this as a config option just in case I want to revisit this
#ifndef ATLAS_REQUIRE_EFI
#define ATLAS_REQUIRE_EFI 1
#endif

/* Disclaimer:
 * This command is very much a state machine.
 * I tried to do my best to keep it clean and make sense, but state machines tend to get messy.
 */

// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------
// Types
// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------

/**
 * @brief Overall state of the installer.
 * Any configuration change returns the installer to ATLAS_STATE_CONFIGURING, or to ATLAS_STATE_IDLE if nothing is configured.
 */
typedef enum {
	ATLAS_STATE_IDLE = 0,    //< Nothing configured
	ATLAS_STATE_CONFIGURING, //< Disks or partitions are being set up
	ATLAS_STATE_VERIFIED,    //< Configuration verified, ready to install
	ATLAS_STATE_INSTALLING,  //< Writing to the install disk
	ATLAS_STATE_PARTITIONED, //< Disk partitioned and formatted, but hooks are missing
	ATLAS_STATE_INSTALLED,   //< Every install step succeeded
	ATLAS_STATE_FAILED       //< Install failed. The install disk may be partially written
} atlas_state_t;

typedef enum {
	ATLAS_DISK_SOURCE = 0, //< Disk containing the OS image to install from
	ATLAS_DISK_INSTALL,    //< Disk being installed to. Will be erased.
	ATLAS_DISK_COUNT       //< Number of disk roles. Not a valid role.
} atlas_disk_role_t;

/**
 * @brief Purpose of a planned partition.
 *
 * Used as an index into the part_roles table, which supplies each role's name and default GPT type.
 */
typedef enum {
	ATLAS_ROLE_EFI = 0, //< EFI system partition, formatted as FAT32.
	ATLAS_ROLE_BIOS,    //< BIOS boot partition, left unformatted.
	ATLAS_ROLE_ROOT,    //< OS root partition, formatted as FAT32.
	ATLAS_ROLE_SWAP,    //< Swap partition, left unformatted.
	ATLAS_ROLE_DATA,    //< General data partition, formatted as FAT32.
	ATLAS_ROLE_COUNT    //< Number of partition roles. Not a valid role.
} atlas_part_role_t;

/**
 * @brief A disk selected by the user.
 */
typedef struct {
	bool set;                  //< True if this disk has been selected. Other fields are only valid if so.
	char spec[ATLAS_SPEC_LEN]; //< Drive name or WDM address, as typed by the user.
	WDM_DriveHandle handle;    //< WDM handle resolved from spec.
	WDM_DriveInfo info;        //< Drive info captured at selection
} atlas_disk_t;

/**
 * @brief A single entry in the partition plan.
 */
typedef struct {
	atlas_part_role_t role;       //< Purpose of the partition.
	gpt_partition_type_id_t type; //< GPT partition type. Defaults according to role.
	uint64_t size_bytes;          //< Requested size in bytes. Ignored if fill is true.
	bool fill;                    //< Use all remaining space. Only valid on the last entry.
	char name[ATLAS_NAME_LEN];    //< GPT partition name, also used to derive the FAT32 label.

	uint64_t first_lba;           //< First LBA (inclusive). Computed during verification.
	uint64_t last_lba;            //< Last LBA (inclusive). Computed during verification.

	WDM_DriveHandle handle;       //< Partition handle. Valid only while installing, else NULL.
} atlas_partition_t;

/**
 * @brief Complete installer context.
 */
typedef struct {
	atlas_state_t state;                           //< Current installer state
	atlas_disk_t disks[ATLAS_DISK_COUNT];          //< Selected disks, by atlas_disk_role_t
	atlas_partition_t parts[ATLAS_MAX_PARTITIONS]; //< Partition plan, in on-disk order
	size_t part_count;                             //< Number of entries in use within parts
} atlas_context_t;

// TODO: remove
typedef enum {
	ATLAS_HOOK_OK = 0,           /**< Hook succeeded.                                      */
	ATLAS_HOOK_NOT_IMPLEMENTED,  /**< Hook is still a stub. The step is reported as skipped. */
	ATLAS_HOOK_FAILED            /**< Hook failed. Verification or installation is aborted. */
} atlas_hook_result_t;

// zero means idle state
static atlas_context_t atlas;

static const char* const disk_role_names[ATLAS_DISK_COUNT] = {"source", "install"};

// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------
// Default Layout
// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------

/* Default GPT type per role. */
typedef struct {
	const char* name;
	gpt_partition_type_id_t default_type;
} atlas_part_desc_t;

static const atlas_part_desc_t part_roles[ATLAS_ROLE_COUNT] = {
	{"efi", GPT_TYPE_EFI_SYSTEM_PARTITION},
	{"bios", GPT_TYPE_BIOS_BOOT},
	{"root", GPT_TYPE_MICROSOFT_BASIC_DATA},
	{"swap", GPT_TYPE_LINUX_SWAP},
	{"data", GPT_TYPE_MICROSOFT_BASIC_DATA},
};

typedef struct {
	atlas_part_role_t role;
	const char* size;
	const char* name;
} atlas_default_layout_entry_t;

static const atlas_default_layout_entry_t default_layout[] = {
	{ATLAS_ROLE_EFI, "512M", "EFI"},
	/* {ATLAS_ROLE_SWAP, "4G", "swap"}, */
	{ATLAS_ROLE_ROOT, "rest", "root"},
};

#define ATLAS_DEFAULT_LAYOUT_COUNT (sizeof(default_layout) / sizeof(default_layout[0]))
_Static_assert(ATLAS_DEFAULT_LAYOUT_COUNT <= ATLAS_MAX_PARTITIONS, "default layout has too many partitions");

// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------
// Verify/Copy files
// I wanted these in their own section so I can easily change what we copy later on
// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------

/* Called during verify. Checks that the source really contains an installable image. */
static bool install_check_source(const atlas_disk_t* source, const atlas_partition_t* parts, size_t count) {
	(void) source;
	(void) parts;
	(void) count;

	// In theory should check that the source is actually the source and has what we need

	return true;
}


/* Join dir + name into out, adding a '/' if needed. */
static bool join_path(char* out, const char* dir, const char* name) {
	size_t dl = strlen(dir);
	int n = snprintf(out, VFS_PATH_MAX, "%s%s%s", dir, (dl > 0 && dir[dl - 1] == '/') ? "" : "/", name);
	return n > 0 && n < VFS_PATH_MAX;
}

static bool progress_bar_active = false; // a bar is on screen (cursor sits at the end of it, no '\n')

static int progress_usable_cols(void) {
	// The -3 is required due to shenanigans with my terminal handling
	// I could go and fix it, but I don't really care enough
	int usable = (int) display_get_chars_per_line() - 3;
	if (usable > ATLAS_LINE_MAX - 1) usable = ATLAS_LINE_MAX - 1;
	return usable;
}

/* Erase the bar and leave the cursor at column 0 of its line. */
static void progress_clear(void) {
	if (!progress_bar_active) return;
	printf("\r%*s\r", progress_usable_cols(), "");
	progress_bar_active = false;
}

/* Error messages clear the bar first so they dont end up in the middle of the bar. */
#define ATLAS_ERR(...) \
	do { \
		progress_clear(); \
		printf(__VA_ARGS__); \
	} while (0)

/* Draw a progress bar on the current line, padded to a constant width. */
static void progress_draw(uint64_t done, uint64_t total, bool sized) {
	int usable = progress_usable_cols();
	if (usable < 12) return;

	char line[ATLAS_LINE_MAX];
	int len = 0;

	if (sized) {
		unsigned pct = (unsigned) (done * 100 / total);
		if (pct > 100) pct = 100;

		char stats[48];
		int sl = snprintf(stats, sizeof stats, " %3u%% (%llu/%llu KiB)", pct, (unsigned long long) (done >> 10), (unsigned long long) (total >> 10));
		if (sl < 0 || sl >= (int) sizeof stats) sl = (int) strlen(stats);

		int bar_w = usable - 4 - sl; // 2 indent + 2 brackets
		if (bar_w > ATLAS_BAR_MAX) bar_w = ATLAS_BAR_MAX;

		if (bar_w < 8) {
			// Too narrow for a useful bar, percentage only
			len = snprintf(line, sizeof line, "  %3u%%", pct);
		} else {
			int filled = (int) (pct * (unsigned) bar_w / 100);
			line[len++] = ' ';
			line[len++] = ' ';
			line[len++] = '[';
			for (int i = 0; i < bar_w; i++) line[len++] = i < filled ? '#' : '.';
			line[len++] = ']';
			len += snprintf(line + len, sizeof line - len, "%s", stats);
		}
	} else {
		len = snprintf(line, sizeof line, "  %llu KiB copied", (unsigned long long) (done >> 10));
	}

	if (len < 0) return;
	if (len > usable) len = usable;
	while (len < usable) line[len++] = ' ';
	line[usable] = '\0';

	printf("\r%s", line);
	progress_bar_active = true;
}

static bool copy_file(const char* src, const char* dst, uint8_t* buf) {
	VFS_FD in = VFS_FD_INVALID, out = VFS_FD_INVALID;
	bool ok = false;
	uint64_t copied = 0;
	unsigned last_pct = 0;
	unsigned chunks = 0;

	// Wipe the previous file's bar; this line takes its place and stays.
	progress_clear();
	printf("  copying %s\n", src);

	if (VFS_Open(src, VFS_O_RDONLY, &in) != VFS_OK) {
		ATLAS_ERR("[ATLAS] cannot open %s\n", src);
		return false;
	}

	if (VFS_Open(dst, VFS_O_WRONLY | VFS_O_CREAT | VFS_O_TRUNC, &out) != VFS_OK) {
		ATLAS_ERR("[ATLAS] cannot create %s\n", dst);
		goto done;
	}

	// If the driver can report a size, never copy more than that
	VFS_FileStat st;
	bool have_size = VFS_Fstat(in, &st) == VFS_OK;
	bool sized = have_size && st.size > 0; // can we show a percentage?

	progress_draw(0, sized ? st.size : 0, sized);

	while (true) {
		size_t got = 0, put = 0;
		if (VFS_Read(in, buf, ATLAS_COPY_BUF, &got) != VFS_OK) {
			ATLAS_ERR("[ATLAS] read failed: %s\n", src);
			goto done;
		}

		if (got == 0) break;

		copied += got;
		if (have_size && copied > st.size) {
			ATLAS_ERR("[ATLAS] read past end of file (%llu > %llu): %s\n", (unsigned long long) copied, (unsigned long long) st.size, src);
			goto done;
		}

		if (VFS_Write(out, buf, got, &put) != VFS_OK || put != got) {
			ATLAS_ERR("[ATLAS] write failed: %s\n", dst);
			goto done;
		}

		// Only redraw when something visibly changes, console output is slow
		if (sized) {
			unsigned pct = (unsigned) (copied * 100 / st.size);
			if (pct != last_pct) {
				last_pct = pct;
				progress_draw(copied, st.size, true);
			}
		} else if ((++chunks & 7) == 0) { // unknown size: every 256KiB
			progress_draw(copied, 0, false);
		}
	}

	// Make sure the final state (100%) is what's on screen
	if (copied > 0) progress_draw(copied, sized ? st.size : 0, sized);

	if (have_size && copied != st.size) {
		ATLAS_ERR("[ATLAS] short copy (%llu of %llu): %s\n", (unsigned long long) copied, (unsigned long long) st.size, src);
		goto done;
	}

	ok = VFS_Flush(out) == VFS_OK;
	if (!ok) ATLAS_ERR("[ATLAS] flush failed: %s\n", dst);

done:
	if (in != VFS_FD_INVALID) VFS_Close(in);
	if (out != VFS_FD_INVALID && VFS_Close(out) != VFS_OK) ok = false;
	return ok;
}

static bool copy_tree_depth(const char* src_dir, const char* dst_dir, uint8_t* buf, int depth) {
	if (depth > ATLAS_MAX_COPY_DEPTH) {
		ATLAS_ERR("[ATLAS] directory nesting too deep at %s\n", src_dir);
		return false;
	}

	VFS_Status ms = VFS_Mkdir(dst_dir);
	if (ms != VFS_OK && ms != VFS_ERR_EXIST) {
		ATLAS_ERR("[ATLAS] cannot create %s (VFS error %d)\n", dst_dir, ms);
		return false;
	}

	VFS_FD dir;
	if (VFS_Opendir(src_dir, &dir) != VFS_OK) {
		ATLAS_ERR("[ATLAS] cannot open directory %s\n", src_dir);
		return false;
	}

	bool ok = true;
	VFS_DirEnt ent;
	char prev[VFS_PATH_MAX] = {0};

	for (int n = 0; ok; n++) {
		if (VFS_Readdir(dir, &ent) != VFS_OK || ent.name[0] == '\0') break;

		if (n >= ATLAS_MAX_DIR_ENTRIES) {
			ATLAS_ERR("[ATLAS] directory never ended: %s\n", src_dir);
			ok = false;
			break;
		}
		// Same name twice in a row means the driver isn't advancing.
		if (strncmp(ent.name, prev, VFS_PATH_MAX) == 0) {
			ATLAS_ERR("[ATLAS] directory listing repeats '%s': %s\n", ent.name, src_dir);
			ok = false;
			break;
		}
		strncpy(prev, ent.name, VFS_PATH_MAX - 1);

		// Skip ".", "..", and unconverted ISO9660 self/parent entries (0x00 / 0x01).
		if (strcmp(ent.name, ".") == 0 || strcmp(ent.name, "..") == 0 || (unsigned char) ent.name[0] < 0x20) continue;

		char src[VFS_PATH_MAX], dst[VFS_PATH_MAX];
		if (!join_path(src, src_dir, ent.name) || !join_path(dst, dst_dir, ent.name)) {
			ATLAS_ERR("[ATLAS] path too long: %s\n", ent.name);
			ok = false;
		} else if (ent.is_directory) {
			ok = copy_tree_depth(src, dst, buf, depth + 1);
		} else {
			ok = copy_file(src, dst, buf);
		}
	}

	VFS_Close(dir);
	return ok;
}

static bool install_copy_files(const atlas_disk_t* source, const atlas_disk_t* target, const atlas_partition_t* parts, size_t count) {
	(void) target; // we don't actually use the target disk directly, only the partitions

	// Mount the source and target
	// in theory, iso9660 is just the entire drive
	// if not, we trust that the user has the correct partition selected
	filesystem_status_t fs_status = filesystem_mount(source->handle, "/installer/source/");
	if (fs_status != FILESYSTEM_SUCCESS) {
		printf("Failed to properly mount source (Filesystem error %d).\n", fs_status);
		return false;
	}

	bool mounted_efi = false, mounted_root = false;
	bool ret = true;

	for (size_t i = 0; i < count; i++) {
		switch (parts[i].role) {
			case ATLAS_ROLE_EFI:
				if (mounted_efi) {
					printf_color(PRINT_COLOR_YELLOW, PRINT_DEFAULT_BG, "[ATLAS][WARN] Several EFI partitions, only writing to first...\n");
					break;
				}
				fs_status = filesystem_mount(parts[i].handle, "/installer/target/boot/");
				if (fs_status != FILESYSTEM_SUCCESS) {
					printf("[ATLAS][ERROR] Failed to properly mount EFI (Filesystem error %d).\n", fs_status);
					ret = false;
					goto cleanup;
				}
				mounted_efi = true;
				printf("  mounted EFI partition\n");
				break;

			case ATLAS_ROLE_ROOT:
				if (mounted_root) {
					printf_color(PRINT_COLOR_YELLOW, PRINT_DEFAULT_BG, "[ATLAS][WARN] Several root partitions, only writing to first...\n");
					break;
				}
				fs_status = filesystem_mount(parts[i].handle, "/installer/target/root/");
				if (fs_status != FILESYSTEM_SUCCESS) {
					printf("[ATLAS][ERROR] Failed to properly mount root (Filesystem error %d).\n", fs_status);
					ret = false;
					goto cleanup;
				}
				mounted_root = true;
				printf("  mounted root partition\n");
				break;

			case ATLAS_ROLE_SWAP:
			case ATLAS_ROLE_DATA:
			case ATLAS_ROLE_BIOS:
			case ATLAS_ROLE_COUNT: break;
		}
	}

	if (!mounted_efi || !mounted_root) {
		// formatter REALLY doesnt like this line (and neither do I)
		// clang-format off
		printf_color(PRINT_COLOR_RED, PRINT_DEFAULT_BG, "[ATLAS][ERROR] Failed to find %s partition(s)\n", !mounted_efi && !mounted_root ? "EFI & root" : !mounted_efi ? "EFI" : "root");
		// clang-format on
		ret = false;
		goto cleanup;
	}

	// We have all of them mounted by this point
	// Files we need:
	// EFI/BOOT/BOOTX64.EFI
	// BOOT/*
	// We copy all of this directly to the EFI partition.
	// We actually don't install anything on the root partition yet....

	uint8_t* buf = kalloc(ATLAS_COPY_BUF);
	if (buf == NULL) {
		printf_color(PRINT_COLOR_RED, PRINT_DEFAULT_BG, "[ATLAS][ERROR] Failed to allocate copy buffer\n");
		ret = false;
		goto cleanup;
	}

	bool ok = true;
	VFS_Status vs = VFS_Mkdir("/installer/target/boot/EFI");
	if (vs != VFS_OK && vs != VFS_ERR_EXIST) {
		printf_color(PRINT_COLOR_RED, PRINT_DEFAULT_BG, "[ATLAS][ERROR] Failed to make /EFI directory (VFS Error %d).\n", vs);
		kfree(buf);
		ret = false;
		goto cleanup;
	}

	vs = VFS_Mkdir("/installer/target/boot/EFI/BOOT");
	if (vs != VFS_OK && vs != VFS_ERR_EXIST) {
		printf_color(PRINT_COLOR_RED, PRINT_DEFAULT_BG, "[ATLAS][ERROR] Failed to make /EFI/BOOT directory (VFS Error %d).\n", vs);
		kfree(buf);
		ret = false;
		goto cleanup;
	}

	ok = copy_file("/installer/source/EFI/BOOT/BOOTX64.EFI", "/installer/target/boot/EFI/BOOT/BOOTX64.EFI", buf)
		&& copy_tree_depth("/installer/source/BOOT", "/installer/target/boot/BOOT", buf, 0);

	kfree(buf);

	progress_clear();

	if (!ok) {
		printf_color(PRINT_COLOR_RED, PRINT_DEFAULT_BG, "[ATLAS][ERROR] Failed to copy from source (see above).\n");
		ret = false;
		goto cleanup;
	}

cleanup:

	// Best effort attempt to flush all the writes
	// Most of the drivers flush immediately on write/close, but better to do this before we unmount
	VFS_SyncAll();

	// Clean up mounts
	if (mounted_efi) filesystem_unmount("/installer/target/boot/");
	if (mounted_root) filesystem_unmount("/installer/target/root/");
	filesystem_unmount("/installer/source/");
	return ret;
}

/* Install boot code/boot entries. Runs after gpt_write().
 * This really doesn't do anything right now, would be needed for regular BIOS/MBR
 */
static bool install_boot(const atlas_disk_t* source, const atlas_disk_t* target, const atlas_partition_t* parts, size_t count) {
	(void) source;
	(void) target;
	(void) parts;
	(void) count;
	return true;
}

// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------
// Helpers
// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------

static const char* state_name(atlas_state_t s) {
	switch (s) {
		case ATLAS_STATE_IDLE:        return "idle";
		case ATLAS_STATE_CONFIGURING: return "configuring";
		case ATLAS_STATE_VERIFIED:    return "verified";
		case ATLAS_STATE_INSTALLING:  return "installing";
		case ATLAS_STATE_PARTITIONED: return "partitioned (install incomplete)";
		case ATLAS_STATE_INSTALLED:   return "installed";
		case ATLAS_STATE_FAILED:      return "failed";
		default:                      return "unknown";
	}
}

/* Any configuration change invalidates a previous verification or result. */
static void config_changed(void) {
	bool any = atlas.part_count > 0 || atlas.disks[ATLAS_DISK_SOURCE].set || atlas.disks[ATLAS_DISK_INSTALL].set;
	atlas.state = any ? ATLAS_STATE_CONFIGURING : ATLAS_STATE_IDLE;
}

static ws_context_t* parse_args(int argc, char** argv) {
	ws_context_t* ctx = ws_getCurrentContext();
	if (ctx == NULL || !ws_parse_args(ctx, argc, argv)) return NULL;

	return ctx;
}

static bool parse_u64(const char* str, uint64_t* out, const char** end) {
	uint64_t value = 0;
	const char* p = str;

	if (*p < '0' || *p > '9') return false;

	while (*p >= '0' && *p <= '9') {
		uint64_t digit = (uint64_t) (*p - '0');
		if (value > (UINT64_MAX - digit) / 10) return false;
		value = value * 10 + digit;
		p++;
	}
	*out = value;
	*end = p;
	return true;
}

/** Accepts "rest" or<n>[K | M | G | T].*/
static bool parse_size(const char* str, uint64_t* bytes, bool* fill) {
	if (strcmp(str, "rest") == 0) {
		*bytes = 0;
		*fill = true;
		return true;
	}

	const char* end;
	uint64_t value;
	if (!parse_u64(str, &value, &end) || value == 0) return false;

	unsigned shift = 0;
	if (*end != '\0') {
		switch (*end) {
			case 'k':
			case 'K': shift = 10; break;
			case 'm':
			case 'M': shift = 20; break;
			case 'g':
			case 'G': shift = 30; break;
			case 't':
			case 'T': shift = 40; break;
			default:  return false;
		}
		if (end[1] != '\0') return false;
	}
	if (value > (UINT64_MAX >> shift)) return false;
	*bytes = value << shift;
	*fill = false;
	return true;
}

static bool parse_part_role(const char* str, atlas_part_role_t* out) {
	for (int i = 0; i < ATLAS_ROLE_COUNT; i++) {
		if (strcmp(str, part_roles[i].name) == 0) {
			*out = (atlas_part_role_t) i;
			return true;
		}
	}
	printf("[ATLAS] unknown role '%s'\n", str);
	return false;
}

/* Type is the numeric id shown by `atlas partition types`. */
static bool parse_part_type(const char* str, gpt_partition_type_id_t* out) {
	const char* end;
	uint64_t value;
	if (parse_u64(str, &value, &end) && *end == '\0') {
		for (size_t i = 0; i < GPT_KNOWN_PARTITION_TYPE_COUNT; i++) {
			if ((uint64_t) gpt_known_partition_types[i].id == value) {
				*out = gpt_known_partition_types[i].id;
				return true;
			}
		}
	}
	printf("[ATLAS] unknown type id '%s' (see `atlas partition types`)\n", str);
	return false;
}

static bool parse_part_index(const char* str, size_t* out) {
	const char* end;
	uint64_t value;
	if (str == NULL || !parse_u64(str, &value, &end) || *end != '\0' || value >= atlas.part_count) {
		printf("[ATLAS] invalid partition index (see `atlas partition list`)\n");
		return false;
	}
	*out = (size_t) value;
	return true;
}

static bool parse_disk_role(const char* str, atlas_disk_role_t* out) {
	for (int i = 0; i < ATLAS_DISK_COUNT; i++) {
		if (str != NULL && strcmp(str, disk_role_names[i]) == 0) {
			*out = (atlas_disk_role_t) i;
			return true;
		}
	}
	printf("[ATLAS] expected 'install' or 'source'\n");
	return false;
}

static WDM_DriveHandle resolve_drive(const char* spec) {
	WDM_DriveHandle handle = WDM_GetDriveFromName(spec);
	if (handle != NULL) return handle;

	if (WDM_ResolveAddress(spec, &handle) == WDM_OK) return handle;

	return NULL;
}

/* True if child is a registered partition of parent, or if that cannot be ruled out. */
static bool is_child_of(WDM_DriveHandle parent, WDM_DriveHandle child) {
	WDM_DriveHandle children[ATLAS_MAX_CHILDREN];
	uint32_t total = 0;

	if (WDM_EnumeratePartitions(parent, children, ATLAS_MAX_CHILDREN, &total) != WDM_OK) return false;
	if (total > ATLAS_MAX_CHILDREN) return true;

	for (uint32_t i = 0; i < total; i++) {
		if (children[i] == child) {
			return true;
		}
	}
	return false;
}

static bool is_partition(WDM_DriveHandle handle) {
	WDM_DriveHandle drives[WDM_MAX_DRIVES];
	uint32_t total = 0;

	WDM_Enumerate(drives, WDM_MAX_DRIVES, &total);
	for (uint32_t i = 0; i < total && i < WDM_MAX_DRIVES; i++) {
		if (drives[i] != handle && is_child_of(drives[i], handle)) return true;
	}
	return false;
}

/* Make sure the stored disk still refers to the same device. */
static bool disk_still_present(const atlas_disk_t* disk) {
	WDM_DriveInfo now;
	WDM_DriveHandle handle = resolve_drive(disk->spec);

	if (handle == NULL || handle != disk->handle || WDM_GetInfo(handle, &now) != WDM_OK) return false;

	// Ignore this god awful return statement...
	return now.sector_count == disk->info.sector_count
		&& now.sector_size == disk->info.sector_size
		&& strncmp(now.model, disk->info.model, sizeof(now.model)) == 0
		&& strncmp(now.serial, disk->info.serial, sizeof(now.serial)) == 0;
}

static bool can_read_first_sector(const atlas_disk_t* disk) {
	size_t ss = disk->info.sector_size;
	if (ss == 0) return false;


	uint8_t* raw = kalloc(ss * 2);
	if (raw == NULL) return false;

	/* WDM_Read requires a sector-aligned buffer. */
	uint8_t* buf = raw + (ss - ((uintptr_t) raw % ss)) % ss;
	bool ok = WDM_Read(disk->handle, 0, 1, buf, WDM_FLAG_NONE) == WDM_OK;
	kfree(raw);
	return ok;
}

static void print_size(uint64_t bytes) {
	if (bytes >= (1ULL << 30)) {
		// This looks awful.
		// Shifts by 30 divide by 2^30, bitwise AND extracts the remainder
		// Multiplying the remainder by 10 before shifting converts the fractional portion into tenths.
		// Truncates rather than rounds.
		printf("%llu.%llu GiB", bytes >> 30, (uint64_t) (((bytes & ((1ULL << 30) - 1)) * 10) >> 30));
	} else {
		printf("%llu MiB", bytes >> 20);
	}
}

static void print_disk(const atlas_disk_t* disk) {
	if (!disk->set) {
		printf("(not set)\n");
		return;
	}
	printf("%s  %.64s  ", disk->spec, disk->info.model);
	print_size(disk->info.sector_count * disk->info.sector_size);
	printf("%s\n", disk->info.read_only ? "  [RO]" : "");
}

static void print_plan(void) {
	if (atlas.part_count == 0) {
		printf("  (no partitions planned)\n");
		return;
	}

	for (size_t i = 0; i < atlas.part_count; i++) {
		const atlas_partition_t* p = &atlas.parts[i];
		printf("  [%zu] %-5s ", i, part_roles[p->role].name);

		if (p->fill) {
			printf("rest");
		} else {
			print_size(p->size_bytes);
		}

		printf("  \"%s\"  %s", p->name, gpt_partition_type_name(p->type));

		if (atlas.state >= ATLAS_STATE_VERIFIED) {
			printf("  LBA %llu-%llu", p->first_lba, p->last_lba);
		}

		printf("\n");
	}
}

// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------
// Layout/Verification
// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------

static uint64_t align_up(uint64_t value, uint64_t alignment) {
	uint64_t rem = value % alignment;
	return rem == 0 ? value : value + (alignment - rem);
}

/* Assign LBA ranges to every planned partition. */
static bool compute_layout(const WDM_DriveInfo* info) {
	uint32_t ss = info->sector_size;
	if (ss < GPT_SECTOR_SIZE || ss > ATLAS_ALIGN_BYTES || (ss & (ss - 1)) != 0) {
		printf("  FAIL: unsupported sector size %u\n", ss);
		return false;
	}

	uint64_t array_sectors = (ATLAS_GPT_ENTRIES * GPT_ON_DISK_ENTRY_SIZE + ss - 1) / ss;
	uint64_t alignment = ATLAS_ALIGN_BYTES / ss;
	if (info->sector_count < 2 * array_sectors + 3 + alignment) {
		printf("  FAIL: install disk is too small for a GPT\n");
		return false;
	}

	/* Ask the for the usable range. No entries are allocated. */
	gpt_partition_table_t gpt;
	memset(&gpt, 0, sizeof(gpt));
	gpt_construct(&gpt, info->sector_count, ss, ATLAS_GPT_ENTRIES, GPT_CONSTRUCT_STANDARD);

	uint64_t last_usable = gpt.header.last_usable_lba;
	uint64_t cursor = align_up(gpt.header.first_usable_lba, alignment);

	for (size_t i = 0; i < atlas.part_count; i++) {
		atlas_partition_t* p = &atlas.parts[i];
		if (p->fill && i + 1 != atlas.part_count) {
			printf("  FAIL: only the last partition may use 'rest' (partition %zu)\n", i);
			return false;
		}
		if (cursor > last_usable) {
			printf("  FAIL: no space left for partition %zu\n", i);
			return false;
		}

		uint64_t available = last_usable - cursor + 1;
		uint64_t sectors = available;
		if (!p->fill) sectors = p->size_bytes / ss + (p->size_bytes % ss != 0);

		if (sectors > available) {
			printf("  FAIL: partition %zu does not fit on the install disk\n", i);
			return false;
		}
		p->first_lba = cursor;
		p->last_lba = cursor + sectors - 1;
		cursor = align_up(p->last_lba + 1, alignment);
	}
	return true;
}

static bool role_uses_fat32(atlas_part_role_t role) {
	/* BIOS boot holds raw boot code, and swap is not a filesystem. */
	return role == ATLAS_ROLE_EFI || role == ATLAS_ROLE_ROOT || role == ATLAS_ROLE_DATA;
}

/* Technically we can force FAT32 on improper sizes, but I don't really want to deal with it.
 * Everything should be able to take FAT32 anyway, and we can split large drives (2TB+) into several data partitions
 */
static unsigned check_fat32_sizes(void) {
	unsigned errors = 0;
	for (size_t i = 0; i < atlas.part_count; i++) {
		const atlas_partition_t* p = &atlas.parts[i];
		uint64_t sectors = p->last_lba - p->first_lba + 1;
		if (!role_uses_fat32(p->role)) continue;

		if (sectors <= ATLAS_FAT32_MIN_CLUSTERS) {
			printf("  FAIL: partition %zu is too small for FAT32\n", i);
			errors++;
		} else if (sectors > UINT32_MAX) {
			printf("  FAIL: partition %zu is too large for FAT32\n", i);
			errors++;
		}
	}
	return errors;
}

static bool run_verification(void) {
	const atlas_disk_t* source = &atlas.disks[ATLAS_DISK_SOURCE];
	const atlas_disk_t* target = &atlas.disks[ATLAS_DISK_INSTALL];
	unsigned errors = 0;

	for (int i = 0; i < ATLAS_DISK_COUNT; i++) {
		const atlas_disk_t* d = &atlas.disks[i];
		if (!d->set) {
			printf("  FAIL: %s disk is not set\n", disk_role_names[i]);
			errors++;
		} else if (!disk_still_present(d)) {
			printf("  FAIL: %s disk is gone or has changed, set it again\n", disk_role_names[i]);
			errors++;
		} else if (!can_read_first_sector(d)) {
			printf("  FAIL: cannot read from %s disk\n", disk_role_names[i]);
			errors++;
		}
	}

	if (errors != 0) return false;

	if (source->handle == target->handle || is_child_of(target->handle, source->handle) || is_child_of(source->handle, target->handle)) {
		printf("  FAIL: source and install overlap on the same device\n");
		errors++;
	}
	if (is_partition(target->handle)) {
		printf("  FAIL: install target must be a whole disk, not a partition\n");
		errors++;
	}
	if (target->info.read_only) {
		printf("  FAIL: install disk is read-only\n");
		errors++;
	}

	unsigned role_count[ATLAS_ROLE_COUNT] = {0};
	for (size_t i = 0; i < atlas.part_count; i++) {
		role_count[atlas.parts[i].role]++;
	}
	if (role_count[ATLAS_ROLE_ROOT] != 1) {
		printf("  FAIL: exactly one root partition is required\n");
		errors++;
	}
	if (role_count[ATLAS_ROLE_EFI] > 1 || (ATLAS_REQUIRE_EFI && role_count[ATLAS_ROLE_EFI] == 0)) {
		printf("  FAIL: %s one efi partition is required\n", ATLAS_REQUIRE_EFI ? "exactly" : "at most");
		errors++;
	}
	if (atlas.part_count > 0) {
		if (!compute_layout(&target->info)) {
			errors++;
		} else {
			errors += check_fat32_sizes();
		}
	}

	if (errors != 0) return false;

	if (!install_check_source(source, atlas.parts, atlas.part_count)) {
		printf("  FAIL: source image check failed\n");
		return false;
	}

	return true;
}

// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------
// Installation
// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------
static bool write_partition_table(const atlas_disk_t* target) {
	gpt_partition_table_t primary;
	gpt_partition_table_t backup;
	gpt_error_t err = GPT_NO_ERROR;
	bool ok = false;

	memset(&primary, 0, sizeof(primary));
	memset(&backup, 0, sizeof(backup));

	gpt_construct(&primary, target->info.sector_count, target->info.sector_size, ATLAS_GPT_ENTRIES, GPT_CONSTRUCT_ALLOCATE_ENTRIES);
	if (primary.entries == NULL) {
		printf("[ATLAS] out of memory building GPT\n");
		return false;
	}

	/* Add all of our partitions to the GPT */
	for (size_t i = 0; i < atlas.part_count; i++) {
		const atlas_partition_t* p = &atlas.parts[i];
		err = gpt_add_partition_entry(&primary, p->type, p->first_lba, p->last_lba, 0, p->name, GPT_PARTITION_CONSTRUCT_RANDOM_GUID, GPT_ADD_ENTRY_STANDARD, (uint32_t) i, NULL);
		if (err != GPT_NO_ERROR) {
			printf("[ATLAS] failed to add partition %zu (gpt error %d)\n", i, (int) err);
			goto done;
		}
	}

	/* Make the backup GPT, validate it, and finalize the table */
	err = gpt_create_backup(&primary, &backup, target->info.sector_size, GPT_BACKUP_ALLOCATE_ENTRIES);
	if (err == GPT_NO_ERROR) err = gpt_finalize(&primary, GPT_FINALIZE_VALIDATE);
	if (err == GPT_NO_ERROR) err = gpt_finalize(&backup, GPT_FINALIZE_STANDARD);
	if (err != GPT_NO_ERROR) {
		printf("[ATLAS] failed to prepare GPT (gpt error %d), nothing written\n", (int) err);
		goto done;
	}

	/* Write the final table. */
	err = gpt_write(target->handle, &primary, &backup, GPT_WRITE_SYNC);
	if (err != GPT_NO_ERROR) {
		printf("[ATLAS] failed to write GPT (gpt error %d)\n", (int) err);
		goto done;
	}
	ok = true;

done:
	kfree(primary.entries);
	kfree(backup.entries);
	return ok;
}

/* Read the table back from disk and compare it against the plan. */
static bool check_written_table(const atlas_disk_t* target) {
	size_t ss = target->info.sector_size;
	uint8_t* raw = kalloc(ss * 2);
	if (raw == NULL) {
		printf("[ATLAS] out of memory\n");
		return false;
	}
	uint8_t* buf = raw + (ss - ((uintptr_t) raw % ss)) % ss;

	gpt_partition_table_t gpt;
	memset(&gpt, 0, sizeof(gpt));
	gpt_error_t err = parse_gpt(target->handle, buf, ss, &gpt, GPT_FLAGS_NONE);
	bool ok = err == GPT_NO_ERROR && gpt.entries != NULL && gpt.num_entries >= atlas.part_count;

	if (ok) {
		uint32_t issues = validate_gpt(&gpt);
		if (issues != GPT_VALID) {
			print_gpt_validation_result(issues);
			ok = false;
		}
	}
	for (size_t i = 0; ok && i < atlas.part_count; i++) {
		const atlas_partition_t* p = &atlas.parts[i];
		ok = gpt.entries[i].first_lba == p->first_lba
			&& gpt.entries[i].last_lba == p->last_lba
			&& gpt_partition_type_from_guid(gpt.entries[i].partition_type_guid) == p->type;
	}

	if (!ok) printf("[ATLAS] GPT read-back check failed (gpt error %d)\n", (int) err);

	kfree(gpt.entries);
	kfree(raw);
	return ok;
}

static bool is_valid_fat_label_char(char c, size_t len) {
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || (c == ' ' && len > 0);
}

/* Build a volume label from the partition name, dropping characters FAT may reject. */
static void make_fat_label(const char* name, char out[ATLAS_FAT_LABEL_LEN + 1]) {
	size_t len = 0;

	while (*name && len < ATLAS_FAT_LABEL_LEN) {
		if (is_valid_fat_label_char(*name, len)) out[len++] = *name;
		name++;
	}

	out[len] = '\0';
}

static bool register_partitions(const atlas_disk_t* target) {
	for (size_t i = 0; i < atlas.part_count; i++) {
		atlas_partition_t* p = &atlas.parts[i];
		p->handle = WDM_AddPartition(target->handle, p->first_lba, p->last_lba - p->first_lba + 1, NULL);
		if (p->handle == NULL) {
			printf("[ATLAS] failed to register partition %zu\n", i);
			return false;
		}
	}
	return true;
}

static bool release_partitions(void) {
	bool ok = true;
	for (size_t i = 0; i < atlas.part_count; i++) {
		atlas_partition_t* p = &atlas.parts[i];
		if (p->handle == NULL) continue;

		if (WDM_Unregister(p->handle) != WDM_OK) {
			printf("[ATLAS] failed to release partition %zu\n", i);
			ok = false;
		}
		p->handle = NULL;
	}
	return ok;
}

static bool format_partition(const atlas_partition_t* p, size_t index) {
	char label[ATLAS_FAT_LABEL_LEN + 1];
	make_fat_label(p->name, label);

	fat32_mkfs_opts_t opts;
	memset(&opts, 0, sizeof(opts));
	opts.label = label;
	opts.hidden_sectors = p->first_lba <= UINT32_MAX ? (uint32_t) p->first_lba : 0;

	WDM_Status status = fat32_mkfs(p->handle, &opts);
	if (status != WDM_OK) {
		printf("[ATLAS] failed to format partition %zu (wdm error %d)\n", index, (int) status);
		return false;
	}
	printf("  formatted partition %zu (%s) as FAT32\n", index, part_roles[p->role].name);
	return true;
}

/* Everything that needs live partition handles. */
static bool populate_partitions(const atlas_disk_t* source, const atlas_disk_t* target) {
	if (!register_partitions(target)) return false;

	for (size_t i = 0; i < atlas.part_count; i++) {
		if (role_uses_fat32(atlas.parts[i].role) && !format_partition(&atlas.parts[i], i)) {
			return false;
		}
	}

	if (!install_copy_files(source, target, atlas.parts, atlas.part_count)) return false;

	return install_boot(source, target, atlas.parts, atlas.part_count);
}

static bool perform_install() {
	const atlas_disk_t* source = &atlas.disks[ATLAS_DISK_SOURCE];
	const atlas_disk_t* target = &atlas.disks[ATLAS_DISK_INSTALL];

	printf("Writing partition table...\n");
	if (!write_partition_table(target) || !check_written_table(target)) return false;

	bool ok = populate_partitions(source, target);
	if (!release_partitions()) ok = false;

	if (WDM_Flush(target->handle) != WDM_OK) {
		printf("[ATLAS] final flush failed\n");
		ok = false;
	}
	return ok;
}

// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------
// CLI
// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------

static int cmd_disk_list(int argc, char** argv) {
	if (parse_args(argc, argv) == NULL) return 1;

	WDM_DriveHandle drives[WDM_MAX_DRIVES];
	uint32_t total = 0;
	WDM_Enumerate(drives, WDM_MAX_DRIVES, &total);

	for (uint32_t i = 0; i < total && i < WDM_MAX_DRIVES; i++) {
		WDM_DriveInfo info;
		char name[33] = {0};
		if (is_partition(drives[i]) || WDM_GetInfo(drives[i], &info) != WDM_OK) continue;
		if (WDM_GetNameFromDrive(drives[i], name, sizeof(name)) != WDM_OK) name[0] = '\0';

		/* WDM addresses follow enumeration order */
		printf("  %u  %-12s %.64s  ", i, name, info.model);
		print_size(info.sector_count * info.sector_size);
		printf("%s%s\n", info.removable ? "  [removable]" : "", info.read_only ? "  [RO]" : "");
	}
	return 0;
}

static int cmd_disk_set(int argc, char** argv) {
	ws_context_t* ctx = parse_args(argc, argv);
	atlas_disk_role_t role;
	if (ctx == NULL || !parse_disk_role(ws_get_generic(ctx, "role"), &role)) return 1;

	const char* spec = ws_get_generic(ctx, "disk");
	if (spec == NULL || strlen(spec) >= ATLAS_SPEC_LEN) {
		printf("[ATLAS] invalid disk\n");
		return 1;
	}

	atlas_disk_t disk;
	memset(&disk, 0, sizeof(disk));
	disk.handle = resolve_drive(spec);
	if (disk.handle == NULL || WDM_GetInfo(disk.handle, &disk.info) != WDM_OK) {
		printf("[ATLAS] no such disk '%s'\n", spec);
		return 1;
	}
	strcpy(disk.spec, spec);
	disk.set = true;

	atlas_disk_role_t other = role == ATLAS_DISK_SOURCE ? ATLAS_DISK_INSTALL : ATLAS_DISK_SOURCE;
	if (atlas.disks[other].set && atlas.disks[other].handle == disk.handle) {
		printf("[ATLAS] that disk is already the %s disk\n", disk_role_names[other]);
		return 1;
	}
	if (role == ATLAS_DISK_INSTALL && (disk.info.read_only || is_partition(disk.handle))) {
		printf("[ATLAS] install target must be a writable whole disk\n");
		return 1;
	}

	atlas.disks[role] = disk;
	config_changed();
	printf("%s: ", disk_role_names[role]);
	print_disk(&atlas.disks[role]);
	return 0;
}

static int cmd_disk_remove(int argc, char** argv) {
	ws_context_t* ctx = parse_args(argc, argv);
	atlas_disk_role_t role;

	if (ctx == NULL || !parse_disk_role(ws_get_generic(ctx, "role"), &role)) return 1;

	memset(&atlas.disks[role], 0, sizeof(atlas.disks[role]));
	config_changed();
	printf("Removed %s disk\n", disk_role_names[role]);

	return 0;
}

/* Apply --role/--type/--size/--name onto a partition */
static bool apply_partition_args(const ws_context_t* ctx, atlas_partition_t* p) {
	if (ws_has_arg(ctx, "role")) {
		if (!parse_part_role(ws_get_string(ctx, "role"), &p->role)) return false;
		p->type = part_roles[p->role].default_type;
	}

	if (ws_has_arg(ctx, "type") && !parse_part_type(ws_get_string(ctx, "type"), &p->type)) return false;

	if (ws_has_arg(ctx, "size") && !parse_size(ws_get_string(ctx, "size"), &p->size_bytes, &p->fill)) {
		printf("[ATLAS] invalid size (e.g. 512M, 20G, rest)\n");
		return false;
	}

	if (ws_has_arg(ctx, "name")) {
		const char* name = ws_get_string(ctx, "name");
		if (strlen(name) >= ATLAS_NAME_LEN) {
			printf("[ATLAS] name is limited to %d characters\n", ATLAS_NAME_LEN - 1);
			return false;
		}
		strcpy(p->name, name);
	}
	return true;
}

static int cmd_part_create(int argc, char** argv) {
	ws_context_t* ctx = parse_args(argc, argv);
	if (ctx == NULL) return 1;

	if (!ws_has_arg(ctx, "role") || !ws_has_arg(ctx, "size")) {
		printf("[ATLAS] --role and --size are required\n");
		return 1;
	}
	if (atlas.part_count >= ATLAS_MAX_PARTITIONS) {
		printf("[ATLAS] partition plan is full\n");
		return 1;
	}

	atlas_partition_t p;
	memset(&p, 0, sizeof(p));
	if (!apply_partition_args(ctx, &p)) return 1;

	if (p.name[0] == '\0') strcpy(p.name, part_roles[p.role].name);

	atlas.parts[atlas.part_count++] = p;
	config_changed();
	print_plan();
	return 0;
}

static int cmd_part_auto(int argc, char** argv) {
	ws_context_t* ctx = parse_args(argc, argv);
	if (ctx == NULL) return 1;

	if (atlas.part_count > 0 && !ws_has_arg(ctx, "force")) {
		printf("[ATLAS] a partition plan already exists (use --force to replace it)\n");
		return 1;
	}

	/* Build the whole plan first so a bad entry leaves the current plan alone */
	atlas_partition_t plan[ATLAS_DEFAULT_LAYOUT_COUNT];
	memset(plan, 0, sizeof(plan));
	for (size_t i = 0; i < ATLAS_DEFAULT_LAYOUT_COUNT; i++) {
		atlas_partition_t* p = &plan[i];
		p->role = default_layout[i].role;
		p->type = part_roles[p->role].default_type;
		if (!parse_size(default_layout[i].size, &p->size_bytes, &p->fill) || strlen(default_layout[i].name) >= ATLAS_NAME_LEN) {
			printf("[ATLAS] default layout entry %zu is invalid\n", i);
			return 1;
		}
		strcpy(p->name, default_layout[i].name);
	}

	memset(atlas.parts, 0, sizeof(atlas.parts));
	memcpy(atlas.parts, plan, sizeof(plan));
	atlas.part_count = ATLAS_DEFAULT_LAYOUT_COUNT;
	config_changed();
	print_plan();
	return 0;
}

static int cmd_part_set(int argc, char** argv) {
	ws_context_t* ctx = parse_args(argc, argv);
	size_t index;
	if (ctx == NULL || !parse_part_index(ws_get_generic(ctx, "index"), &index)) return 1;

	/* Only commit if every argument is valid */
	atlas_partition_t p = atlas.parts[index];
	if (!apply_partition_args(ctx, &p)) return 1;

	atlas.parts[index] = p;
	config_changed();
	print_plan();
	return 0;
}

static int cmd_part_remove(int argc, char** argv) {
	ws_context_t* ctx = parse_args(argc, argv);
	size_t index;

	if (ctx == NULL || !parse_part_index(ws_get_generic(ctx, "index"), &index)) return 1;

	memmove(&atlas.parts[index], &atlas.parts[index + 1], (atlas.part_count - index - 1) * sizeof(atlas.parts[0]));
	atlas.part_count--;
	config_changed();
	print_plan();
	return 0;
}

static int cmd_part_clear(int argc, char** argv) {
	if (parse_args(argc, argv) == NULL) return 1;

	atlas.part_count = 0;
	config_changed();
	printf("Partition plan cleared\n");

	return 0;
}

static int cmd_part_list(int argc, char** argv) {
	if (parse_args(argc, argv) == NULL) return 1;
	print_plan();
	return 0;
}

static int cmd_part_types(int argc, char** argv) {
	if (parse_args(argc, argv) == NULL) return 1;
	for (size_t i = 0; i < GPT_KNOWN_PARTITION_TYPE_COUNT; i++) {
		printf("  %3d  %s\n", (int) gpt_known_partition_types[i].id, gpt_known_partition_types[i].name);
	}
	return 0;
}

static int cmd_status(int argc, char** argv) {
	if (parse_args(argc, argv) == NULL) return 1;
	printf("State:   %s\n", state_name(atlas.state));
	printf("Source:  ");
	print_disk(&atlas.disks[ATLAS_DISK_SOURCE]);
	printf("Install: ");
	print_disk(&atlas.disks[ATLAS_DISK_INSTALL]);
	printf("Partitions:\n");
	print_plan();
	return 0;
}

static int cmd_reset(int argc, char** argv) {
	if (parse_args(argc, argv) == NULL) return 1;
	memset(&atlas, 0, sizeof(atlas));
	printf("atlas reset\n");
	return 0;
}

static int cmd_verify(int argc, char** argv) {
	if (parse_args(argc, argv) == NULL) return 1;

	printf("Verifying...\n");
	if (!run_verification()) {
		config_changed();
		printf("Verification failed\n");
		return 1;
	}
	atlas.state = ATLAS_STATE_VERIFIED;
	print_plan();
	printf("Verification passed\n");
	return 0;
}

static int cmd_install(int argc, char** argv) {
	ws_context_t* ctx = parse_args(argc, argv);
	if (ctx == NULL) return 1;

	if (atlas.state != ATLAS_STATE_VERIFIED) {
		printf("[ATLAS] run `atlas verify` first (state: %s)\n", state_name(atlas.state));
		return 1;
	}

	/* Disks may have changed since we verified it */
	if (!run_verification()) {
		config_changed();
		return 1;
	}

	printf("Install disk: ");
	print_disk(&atlas.disks[ATLAS_DISK_INSTALL]);
	print_plan();
	if (!ws_has_arg(ctx, "yes") && !ws_promptUser("ALL DATA on disk %s will be destroyed. Continue?", atlas.disks[ATLAS_DISK_INSTALL].spec)) {
		printf("Aborted\n");
		return 1;
	}

	bool complete = true;
	atlas.state = ATLAS_STATE_INSTALLING;
	if (!perform_install()) {
		atlas.state = ATLAS_STATE_FAILED;
		printf("Install failed. The target disk may be partially written.\n");
		return 1;
	}
	atlas.state = complete ? ATLAS_STATE_INSTALLED : ATLAS_STATE_PARTITIONED;

	printf("Finished: %s\n", state_name(atlas.state));
	if (complete) printf("You can now safely reboot and load into WallOS on the destination disk.\n");

	return complete ? 0 : 1;
}

// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------
// Command Tree
// This is ugly but way better than a dispatcher
// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------

#define ARRAY_COUNT(a)            (sizeof(a) / sizeof((a)[0]))
#define LEAF(n, fn, desc)         {.command_name = (n), .main_func = (fn), .description = (desc)}
#define LEAF_ARGS(n, fn, desc, a) {.command_name = (n), .main_func = (fn), .description = (desc), .arguments = (a), .arguments_count = ARRAY_COUNT(a)}
#define GROUP(n, subs, desc)      {.command_name = (n), .description = (desc), .subcommands = (subs), .subcommands_count = ARRAY_COUNT(subs)}

static const ws_command_argument_t disk_set_args[] = {
	{.type = WS_ARG_TYPE_GENERIC, .required = true, .name = "role", .description = "install or source"},
	{.type = WS_ARG_TYPE_GENERIC, .required = true, .name = "disk", .description = "Drive name or address"},
};

static const ws_command_argument_t disk_remove_args[] = {
	{.type = WS_ARG_TYPE_GENERIC, .required = true, .name = "role", .description = "install or source"},
};

static const ws_command_argument_t part_create_args[] = {
	{.type = WS_ARG_TYPE_STRING, .required = true, .name = "role", .shortform = "r", .description = "efi, bios, root, swap, data"},
	{.type = WS_ARG_TYPE_STRING, .required = true, .name = "size", .shortform = "s", .description = "e.g. 512M, 20G, rest"},
	{.type = WS_ARG_TYPE_STRING, .name = "type", .shortform = "t", .description = "GPT type id override"},
	{.type = WS_ARG_TYPE_STRING, .name = "name", .shortform = "n", .description = "Partition name"},
};

static const ws_command_argument_t part_auto_args[] = {
	{.type = WS_ARG_TYPE_FLAG, .name = "force", .shortform = "f", .description = "Replace an existing plan"},
};

static const ws_command_argument_t part_set_args[] = {
	{.type = WS_ARG_TYPE_GENERIC, .required = true, .name = "index", .description = "Partition index"},
	{.type = WS_ARG_TYPE_STRING, .name = "role", .shortform = "r", .description = "efi, bios, root, swap, data"},
	{.type = WS_ARG_TYPE_STRING, .name = "size", .shortform = "s", .description = "e.g. 512M, 20G, rest"},
	{.type = WS_ARG_TYPE_STRING, .name = "type", .shortform = "t", .description = "GPT type id override"},
	{.type = WS_ARG_TYPE_STRING, .name = "name", .shortform = "n", .description = "Partition name"},
};

static const ws_command_argument_t part_remove_args[] = {
	{.type = WS_ARG_TYPE_GENERIC, .required = true, .name = "index", .description = "Partition index"},
};

static const ws_command_argument_t install_args[] = {
	{.type = WS_ARG_TYPE_FLAG, .name = "yes", .shortform = "y", .description = "Skip the confirmation prompt"},
};

static const ws_command_t disk_commands[] = {
	LEAF("list", cmd_disk_list, "List disks"),
	LEAF_ARGS("set", cmd_disk_set, "Set the install or source disk", disk_set_args),
	LEAF_ARGS("remove", cmd_disk_remove, "Unset the install or source disk", disk_remove_args),
};

static const ws_command_t part_commands[] = {
	LEAF_ARGS("auto", cmd_part_auto, "Plan a standard EFI install", part_auto_args),
	LEAF_ARGS("create", cmd_part_create, "Add a partition to the plan", part_create_args),
	LEAF_ARGS("set", cmd_part_set, "Modify a planned partition", part_set_args),
	LEAF_ARGS("remove", cmd_part_remove, "Remove a planned partition", part_remove_args),
	LEAF("list", cmd_part_list, "Show the plan"),
	LEAF("clear", cmd_part_clear, "Clear the plan"),
	LEAF("types", cmd_part_types, "List GPT type ids"),
};

static const ws_command_t atlas_commands[] = {
	GROUP("disk", disk_commands, "Select disks"),
	GROUP("partition", part_commands, "Plan the partition layout"),
	LEAF("status", cmd_status, "Show installer state"),
	LEAF("verify", cmd_verify, "Check the configuration"),
	LEAF_ARGS("install", cmd_install, "Write the install disk", install_args),
	LEAF("reset", cmd_reset, "Clear all installer state"),
};

ws_error_t atlas_register(void) {
	static const ws_command_t command = GROUP("atlas", atlas_commands, "WallOS installer");
	return ws_registerCommand(command);
}