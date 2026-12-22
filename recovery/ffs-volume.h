#pragma once

#include <sieffs.h>
#include <stdbool.h>
#include <stdint.h>

#include "flash-disk.h"

#define FFS_VOLUMES			3
#define FFS_MAX_BLOCKS		256
#define FFS_SLOTS			32768
#define FFS_STAGED_BLOCKS	2

struct ffs_partition {
	sieffs_volume_t volume;
	sieffs_flash_t flash;
	uint32_t addresses[FFS_MAX_BLOCKS];
	sieffs_block_t blocks[FFS_MAX_BLOCKS];
	uint32_t keys[FFS_SLOTS];
	uint32_t values[FFS_SLOTS];
	uint8_t scratch[8192];
};

extern const char ffs_volume_names[][8];
extern struct ffs_partition *ffs_partitions;

bool ffs_volume_mount(sieffs_layout_t layout, flash_program_t program);
bool ffs_volume_unmount(void);
void ffs_volume_release(void);
bool ffs_volume_commit(void);
bool ffs_volume_overlaps(uint32_t address, uint32_t size);
