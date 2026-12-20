#pragma once

#include <sieffs.h>
#include <stddef.h>

#include "flash-disk.h"
#include "vkp.h"

#define FFS_VOLUMES 3
#define FFS_MAX_BLOCKS 256
#define FFS_SLOTS 32768
#define FFS_MAX_SECTORS 131072
#define FFS_CACHE_SECTORS 4864
#define FFS_CLUSTER_SECTORS 4
#define FFS_MAX_FILES 4096
#define FFS_STAGED_BLOCKS 2

struct ffs_partition {
	sieffs_volume_t volume;
	sieffs_flash_t flash;
	uint32_t addresses[FFS_MAX_BLOCKS];
	sieffs_block_t blocks[FFS_MAX_BLOCKS];
	uint32_t keys[FFS_SLOTS];
	uint32_t values[FFS_SLOTS];
	uint8_t scratch[8192];
};

struct ffs_cluster {
	uint16_t file;
	uint16_t offset;
};

struct ffs_map {
	uint32_t count;
	uint16_t files[FFS_MAX_FILES];
	struct ffs_cluster clusters[FFS_MAX_SECTORS / FFS_CLUSTER_SECTORS];
};

struct patching_workspace {
	uint32_t order[VKP_MAX_WRITES];
	bool is_changed[VKP_MAX_WRITES];
	uint8_t block[FLASH_MAX_BLOCK_SIZE] __attribute__((aligned(4)));
};

union recovery_workspace {
	struct patching_workspace patching;
	struct flash_writer flash;
	struct ffs_workspace {
		struct ffs_partition partitions[FFS_VOLUMES];
		union {
			struct {
				uint8_t staged_blocks[FFS_STAGED_BLOCKS][FLASH_MAX_BLOCK_SIZE];
				struct ffs_map maps[2];
				sieffs_file_t handles[FFS_MAX_FILES];
				uint16_t free_handles[FFS_MAX_FILES];
				bool used_handles[FFS_MAX_FILES];
				bool directories[FFS_MAX_SECTORS / FFS_CLUSTER_SECTORS];
				bool changed[FFS_MAX_FILES];
				bool overwritten[FFS_MAX_FILES];
				uint32_t saved_sectors[FFS_CACHE_SECTORS];
				uint16_t sector_map[FFS_MAX_SECTORS];
				uint16_t free_slots[FFS_CACHE_SECTORS];
				uint8_t cache[FFS_CACHE_SECTORS][MSC_SECTOR_SIZE];
			};
			vkp_patch_t patch;
		};
	} ffs;
};

_Static_assert(sizeof(struct patching_workspace) <= offsetof(struct ffs_workspace, patch),
	"A VKP file on the FFS is parsed while its volumes are mounted, and patched after they are unmounted");

extern union recovery_workspace workspace;
