#ifndef WALLOS_FAT32_MKFS_H
#define WALLOS_FAT32_MKFS_H

#include <filesystem/wdm.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

	/** Optional settings for fat32_mkfs(). A zeroed struct (or NULL) selects the defaults. */
	typedef struct {
		const char* label;           //< Up to 11 characters, uppercased. NULL or "" for none.
		uint8_t sectors_per_cluster; //< Power of two, 1-128, cluster <= 32 KiB. 0 = by size
		uint32_t volume_id;          //< Serial number. 0 = derive from the wall clock.
		uint32_t hidden_sectors;     //< Start LBA of the partition on its disk, 0 if unknown.
	} fat32_mkfs_opts_t;

	/**
	 * @brief Quick-format a whole WDM drive (or partition) as FAT32.
	 *
	 * Destroys the existing filesystem. The caller must ensure the drive is not mounted.
	 * Data clusters other than the root directory are not erased.
	 *
	 * @param drive Drive or partition to format.
	 * @param opts  Optional settings, may be NULL.
	 *
	 * @retval WDM_OK              on success
	 * @retval WDM_ERR_INVALID     bad handle, label or cluster size
	 * @retval WDM_ERR_UNSUPPORTED sector size unsupported, or no valid FAT32 layout for this size
	 * @retval WDM_ERR_WRITE_PROT  drive is read-only
	 * @retval WDM_ERR_BUSY        out of memory
	 * @retval (other)             propagated from WDM_Write / WDM_Flush
	 */
	WDM_Status fat32_mkfs(WDM_DriveHandle drive, const fat32_mkfs_opts_t* opts);

#ifdef __cplusplus
}
#endif
#endif // WALLOS_FAT32_MKFS_H