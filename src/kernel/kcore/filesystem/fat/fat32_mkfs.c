#include <stdbool.h>
#include <string.h>

#include <filesystem/fat/fat.h>
#include <filesystem/fat/fat32_mkfs.h>
#include <filesystem/fat/fat_internal.h>
#include <memory/kernel_alloc.h>
#include <system/timer.h>

// Config stuff, most of this is just sane default values
// I don't really think we need to change any of this, but wanted to make it easy if I did
#define MKFS_RESERVED_SECTORS 32
#define MKFS_NUM_FATS         2
#define MKFS_ROOT_CLUSTER     2
#define MKFS_FSINFO_SECTOR    1
#define MKFS_BACKUP_SECTOR    6
#define MKFS_MEDIA            0xF8
#define MKFS_MIN_CLUSTERS     65525u /* fewer than this is FAT16 by definition */
#define MKFS_MAX_CLUSTERS     0x0FFFFFF5u
#define MKFS_MAX_CLUSTER_SIZE 32768u

/* Cluster count for a given cluster size. Also returns the size of one FAT. */
static uint32_t layout(uint32_t total, uint32_t bps, uint32_t spc, uint32_t* out_spf) {
	if (total <= MKFS_RESERVED_SECTORS) return 0;

	// Smallest spf where one FAT can index every cluster left over after the FATs, plus entries 0 and 1
	// Yes it's ugly and magic, yes it works
	uint64_t num = (uint64_t) total - MKFS_RESERVED_SECTORS + 2u * spc;
	uint64_t den = (uint64_t) spc * (bps / 4) + MKFS_NUM_FATS;
	uint32_t spf = (uint32_t) ((num + den - 1) / den);

	uint64_t overhead = MKFS_RESERVED_SECTORS + (uint64_t) MKFS_NUM_FATS * spf;
	if (overhead >= total) return 0;

	*out_spf = spf;
	return (uint32_t) ((total - overhead) / spc);
}

static uint32_t default_spc(uint32_t total, uint32_t bps) {
	uint64_t bytes = (uint64_t) total * bps;
	const uint64_t MiB = 1024u * 1024u;
	const uint64_t GiB = 1024u * MiB;

	uint32_t cluster;
	if (bytes <= 260 * MiB) cluster = 512;
	else if (bytes <= 8 * GiB) cluster = 4096;
	else if (bytes <= 16 * GiB) cluster = 8192;
	else if (bytes <= 32 * GiB) cluster = 16384;
	else cluster = 32768;

	return (cluster > bps) ? cluster / bps : 1;
}

/* Space-pads and uppercases the label. An empty label yields "NO NAME". */
static bool pack_label(const char* label, uint8_t out[11], bool* out_present) {
	*out_present = label && label[0] != '\0';
	if (!*out_present) {
		memcpy(out, "NO NAME    ", 11);
		return true;
	}

	size_t len = strlen(label);
	if (len > 11 || label[0] == ' ') return false;

	memset(out, ' ', 11);
	for (size_t i = 0; i < len; i++) {
		char c = label[i];
		if (c >= 'a' && c <= 'z') c = (char) (c - 'a' + 'A');
		if (c < 0x20 || c > 0x7E || strchr("\"*+,./:;<=>?[\\]|", c)) return false;
		out[i] = (uint8_t) c;
	}
	return true;
}

static uint32_t make_volume_id(void) {
	wall_time_t t;
	memset(&t, 0, sizeof(t));
	wallclock_read(&t);

	uint32_t hi = ((uint32_t) t.month << 8 | t.day) + ((uint32_t) t.second << 8);
	uint32_t lo = ((uint32_t) t.hour << 8 | t.minute) + t.year;
	return (hi << 16) | (lo & 0xFFFF);
}

static void build_boot_sector(uint8_t* s, uint32_t bps, uint32_t spc, uint32_t total, uint32_t spf, uint32_t hidden, uint32_t volume_id, const uint8_t label[11]) {
	memset(s, 0, bps);

	/* Jump over the BPB to a "hlt; jmp" loop, since this volume is not bootable. */
	s[0] = 0xEB;
	s[1] = 0x58;
	s[2] = 0x90;
	s[90] = 0xF4;
	s[91] = 0xEB;
	s[92] = 0xFD;
	memcpy(s + 3, "WALLOS  ", 8);

	fat_internal_write16(s, 11, (uint16_t) bps);
	s[13] = (uint8_t) spc;
	fat_internal_write16(s, 14, MKFS_RESERVED_SECTORS);
	s[16] = MKFS_NUM_FATS;
	/* 17 (root entries), 19 (16-bit total) and 22 (16-bit FAT size) stay zero on FAT32. */
	s[21] = MKFS_MEDIA;
	fat_internal_write16(s, 24, 63); /* sectors per track, CHS */
	fat_internal_write16(s, 26, 255); /* heads, CHS */
	fat_internal_write32(s, 28, hidden);
	fat_internal_write32(s, 32, total);

	fat_internal_write32(s, 36, spf);
	/* 40 (flags: mirror all FATs) and 42 (version 0.0) stay zero. */
	fat_internal_write32(s, 44, MKFS_ROOT_CLUSTER);
	fat_internal_write16(s, 48, MKFS_FSINFO_SECTOR);
	fat_internal_write16(s, 50, MKFS_BACKUP_SECTOR);

	s[64] = 0x80;
	s[66] = 0x29;
	fat_internal_write32(s, 67, volume_id);
	memcpy(s + 71, label, 11);
	memcpy(s + 82, "FAT32   ", 8);

	fat_internal_write16(s, 510, 0xAA55);
}

static void build_fsinfo(uint8_t* s, uint32_t bps, uint32_t free_clusters) {
	memset(s, 0, bps);
	fat_internal_write32(s, 0, 0x41615252);
	fat_internal_write32(s, 484, 0x61417272);
	fat_internal_write32(s, 488, free_clusters);
	fat_internal_write32(s, 492, MKFS_ROOT_CLUSTER + 1);
	fat_internal_write32(s, 508, 0xAA550000);
}

/* Zeroes [lba, lba + count) using a buffer of zeroed sectors */
static WDM_Status zero_range(WDM_DriveHandle drive, WDM_LBA lba, uint64_t count, const uint8_t* zero, uint32_t buf_sectors) {
	while (count > 0) {
		uint32_t n = (count < buf_sectors) ? (uint32_t) count : buf_sectors;
		WDM_Status st = WDM_Write(drive, lba, n, zero, WDM_FLAG_NONE);
		if (st != WDM_OK) return st;
		lba += n;
		count -= n;
	}
	return WDM_OK;
}

WDM_Status fat32_mkfs(WDM_DriveHandle drive, const fat32_mkfs_opts_t* opts) {
	static const fat32_mkfs_opts_t defaults = {0};
	if (!opts) opts = &defaults;

	WDM_DriveInfo info;
	if (WDM_GetInfo(drive, &info) != WDM_OK) return WDM_ERR_INVALID;
	if (info.read_only) return WDM_ERR_WRITE_PROT;

	uint32_t bps = info.sector_size;
	if (bps != 512 && bps != 1024 && bps != 2048 && bps != 4096) return WDM_ERR_UNSUPPORTED;
	if (info.sector_count > UINT32_MAX) return WDM_ERR_UNSUPPORTED; /* BPB total is 32-bit */
	uint32_t total = (uint32_t) info.sector_count;

	uint8_t label[11];
	bool has_label;
	if (!pack_label(opts->label, label, &has_label)) return WDM_ERR_INVALID;

	/* Pick the layout before touching the disk. */
	uint32_t spc = opts->sectors_per_cluster;
	uint32_t spf = 0;
	uint32_t clusters;

	if (spc != 0) {
		if (spc > 128 || (spc & (spc - 1)) != 0 || spc * bps > MKFS_MAX_CLUSTER_SIZE) return WDM_ERR_INVALID;
		clusters = layout(total, bps, spc, &spf);
	} else {
		spc = default_spc(total, bps);
		clusters = layout(total, bps, spc, &spf);
		/* Small volumes may need smaller clusters to reach the FAT32 minimum. */
		while (clusters < MKFS_MIN_CLUSTERS && spc > 1) {
			spc /= 2;
			clusters = layout(total, bps, spc, &spf);
		}
	}
	if (clusters < MKFS_MIN_CLUSTERS || clusters > MKFS_MAX_CLUSTERS) return WDM_ERR_UNSUPPORTED;

	uint32_t buf_sectors = MKFS_MAX_CLUSTER_SIZE / bps;
	uint8_t* zero = kcalloc(buf_sectors, bps);
	uint8_t* sector = kalloc(bps);
	WDM_Status st = WDM_ERR_BUSY;
	if (!zero || !sector) goto done;

	uint32_t fat_start = MKFS_RESERVED_SECTORS;
	uint32_t data_start = fat_start + MKFS_NUM_FATS * spf;

	/* Wipe the reserved area first */
	st = zero_range(drive, 0, MKFS_RESERVED_SECTORS, zero, buf_sectors);
	if (st != WDM_OK) goto done;
	st = WDM_Flush(drive);
	if (st != WDM_OK) goto done;

	/* Both FATs and the root directory cluster (which directly follows them) */
	st = zero_range(drive, fat_start, (uint64_t) MKFS_NUM_FATS * spf + spc, zero, buf_sectors);
	if (st != WDM_OK) goto done;

	/* FAT entries 0 and 1 are reserved, entry 2 terminates the root directory */
	memset(sector, 0, bps);
	fat_internal_write32(sector, 0, 0x0FFFFF00u | MKFS_MEDIA);
	fat_internal_write32(sector, 4, FAT32_EOC_MAX);
	fat_internal_write32(sector, MKFS_ROOT_CLUSTER * 4, FAT32_EOC_MAX);
	for (uint32_t i = 0; i < MKFS_NUM_FATS; i++) {
		st = WDM_Write(drive, fat_start + i * spf, 1, sector, WDM_FLAG_NONE);
		if (st != WDM_OK) goto done;
	}

	if (has_label) {
		memset(sector, 0, bps);
		fat_pack_dirent_raw(label, FAT_ATTR_VOLUME_ID, 0, 0, sector);
		st = WDM_Write(drive, data_start, 1, sector, WDM_FLAG_NONE);
		if (st != WDM_OK) goto done;
	}

	/* FSInfo and its backup. The root directory already uses one cluster. */
	build_fsinfo(sector, bps, clusters - 1);
	st = WDM_Write(drive, MKFS_FSINFO_SECTOR, 1, sector, WDM_FLAG_NONE);
	if (st != WDM_OK) goto done;
	st = WDM_Write(drive, MKFS_BACKUP_SECTOR + MKFS_FSINFO_SECTOR, 1, sector, WDM_FLAG_NONE);
	if (st != WDM_OK) goto done;

	/* LBA 2 is typically a reserved boot sector.
	 * We're not bootable, and most other formatters write 0xAA55 to this, so we do too.
	 */
	memset(sector, 0, bps);
	fat_internal_write16(sector, 510, 0xAA55);
	st = WDM_Write(drive, 2, 1, sector, WDM_FLAG_NONE);
	if (st != WDM_OK) goto done;
	st = WDM_Write(drive, MKFS_BACKUP_SECTOR + 2, 1, sector, WDM_FLAG_NONE);
	if (st != WDM_OK) goto done;

	/* Boot sectors go last so it's only recognizable once it's done */
	st = WDM_Flush(drive);
	if (st != WDM_OK) goto done;

	uint32_t volume_id = opts->volume_id ? opts->volume_id : make_volume_id();
	build_boot_sector(sector, bps, spc, total, spf, opts->hidden_sectors, volume_id, label);
	st = WDM_Write(drive, MKFS_BACKUP_SECTOR, 1, sector, WDM_FLAG_NONE);
	if (st != WDM_OK) goto done;
	st = WDM_Write(drive, 0, 1, sector, WDM_FLAG_NONE);
	if (st != WDM_OK) goto done;

	st = WDM_Flush(drive);

done:
	kfree(zero);
	kfree(sector);
	return st;
}