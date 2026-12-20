#pragma once

#include <sieffs.h>
#include <stdbool.h>

#define FFS_MAX_BLOCKS		256
#define FFS_SLOTS			32768
#define FFS_SCRATCH_SIZE	8192

struct ffs_memory {
	sieffs_volume_t volume;
	sieffs_flash_t flash;
	uint32_t addresses[FFS_MAX_BLOCKS];
	sieffs_block_t blocks[FFS_MAX_BLOCKS];
	uint32_t keys[FFS_SLOTS];
	uint32_t values[FFS_SLOTS];
	uint8_t scratch[FFS_SCRATCH_SIZE];
};

bool ffs_mount(struct ffs_memory *memory);
bool ffs_read_file(void *file, uint32_t offset, void *buffer, uint32_t size);
