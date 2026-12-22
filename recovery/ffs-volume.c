#include "ffs-volume.h"

#include <common/flash/flash.h>
#include <stdlib.h>
#include <string.h>

const char ffs_volume_names[FFS_VOLUMES][8] = { "FFS_0", "FFS_1", "FFS_2" };
static const uint32_t ID_LIMITS[][FFS_VOLUMES] = {
	[SIEFFS_LAYOUT_ELKA] = { 0xC400, 0x3000, 0x2000 },
	[SIEFFS_LAYOUT_SGOLD2] = { 0xFFFA, 0x0C00, 0x1800 },
};
static flash_program_t program_block;
static struct ffs_staged_block {
	uint32_t address;
	uint32_t size;
	uint32_t used;
	uint32_t dirtied;
} staged[FFS_STAGED_BLOCKS];
static uint32_t staged_clock;
static uint8_t (*staged_data)[FLASH_MAX_BLOCK_SIZE];
struct ffs_partition *ffs_partitions;

static struct ffs_staged_block *ffs_find_staged(uint32_t address) {
	for (uint32_t i = 0; i < FFS_STAGED_BLOCKS; i++) {
		if (staged[i].size && staged[i].address == address)
			return &staged[i];
	}
	return NULL;
}

static uint8_t *ffs_get_staged_data(const struct ffs_staged_block *block) {
	return staged_data[block - staged];
}

static int ffs_read(sieffs_flash_t *flash, uint32_t offset, void *data, uint32_t size) {
	struct ffs_partition *part = flash->ctx;
	uint8_t *bytes = data;
	while (size) {
		uint32_t index = offset / flash->block_size;
		if (index >= flash->nblocks)
			return SIEFFS_ERR_IO;
		uint32_t start = offset % flash->block_size;
		uint32_t length = flash->block_size - start;
		if (length > size)
			length = size;
		const struct ffs_staged_block *block = ffs_find_staged(part->addresses[index]);
		if (block) {
			memcpy(bytes, ffs_get_staged_data(block) + start, length);
		} else {
			flash_read(FLASH_SPACE_MAIN, part->addresses[index] + start, bytes, length);
		}
		bytes += length;
		size -= length;
		offset += length;
	}
	return 0;
}

static bool ffs_commit_staged(struct ffs_staged_block *staged_block) {
	const uint8_t *data = ffs_get_staged_data(staged_block);
	for (uint32_t offset = 0; offset < staged_block->size;) {
		flash_block_t block;
		uint32_t address = staged_block->address + offset;
		if (!flash_get_block(FLASH_SPACE_MAIN, address, &block))
			return false;
		if (block.address != address || block.size > staged_block->size - offset)
			return false;
		if (program_block(&block, data + offset).status != FLASH_STATUS_DONE)
			return false;
		offset += block.size;
	}
	staged_block->size = 0;
	return true;
}

bool ffs_volume_commit(void) {
	while (true) {
		struct ffs_staged_block *first = NULL;
		for (uint32_t i = 0; i < FFS_STAGED_BLOCKS; i++) {
			if (staged[i].size && (!first || staged[i].dirtied < first->dirtied))
				first = &staged[i];
		}
		if (!first)
			return true;
		if (!ffs_commit_staged(first))
			return false;
	}
}

static struct ffs_staged_block *ffs_choose_staged_slot(void) {
	struct ffs_staged_block *victim = &staged[0];
	for (uint32_t i = 0; i < FFS_STAGED_BLOCKS; i++) {
		if (!staged[i].size)
			return &staged[i];
		if (staged[i].used < victim->used)
			victim = &staged[i];
	}
	return victim;
}

static int ffs_stage_block(sieffs_flash_t *flash, uint32_t index, uint8_t **data) {
	if (!program_block)
		return SIEFFS_ERR_ROFS;
	if (index >= flash->nblocks)
		return SIEFFS_ERR_IO;
	struct ffs_partition *part = flash->ctx;
	uint32_t address = part->addresses[index];
	struct ffs_staged_block *block = ffs_find_staged(address);
	if (!block) {
		block = ffs_choose_staged_slot();
		if (block->size && !ffs_commit_staged(block))
			return SIEFFS_ERR_IO;
		*block = (struct ffs_staged_block) { .address = address, .size = flash->block_size, .dirtied = ++staged_clock };
		flash_read(FLASH_SPACE_MAIN, address, ffs_get_staged_data(block), block->size);
	}
	block->used = ++staged_clock;
	*data = ffs_get_staged_data(block);
	return 0;
}

static int ffs_program(sieffs_flash_t *flash, uint32_t offset, const void *data, uint32_t size) {
	uint32_t start = offset % flash->block_size;
	if (size > flash->block_size - start)
		return SIEFFS_ERR_IO;
	uint8_t *block;
	int result = ffs_stage_block(flash, offset / flash->block_size, &block);
	if (result)
		return result;
	memcpy(block + start, data, size);
	return 0;
}

static int ffs_erase(sieffs_flash_t *flash, uint32_t index) {
	uint8_t *block;
	int result = ffs_stage_block(flash, index, &block);
	if (result)
		return result;
	memset(block, 0xFF, flash->block_size);
	return 0;
}

static bool ffs_discover(sieffs_layout_t layout) {
	for (uint32_t i = 0; i < FFS_VOLUMES; i++) {
		struct ffs_partition *part = &ffs_partitions[i];
		part->flash = (sieffs_flash_t) {
			.ctx = part, .read = ffs_read, .program = ffs_program, .erase = ffs_erase,
		};
	}
	for (uint32_t i = 0; i < flash_get_chip_count(); i++) {
		const flash_chip_t *chip = flash_get_chip(i);
		for (uint32_t offset = 0; offset < chip->size;) {
			flash_block_t block;
			if (!flash_get_block(FLASH_SPACE_MAIN, chip->address + offset, &block))
				return false;
			uint8_t name[8];
			uint32_t header = layout == SIEFFS_LAYOUT_ELKA ? block.size - 32 : 0;
			flash_read(FLASH_SPACE_MAIN, block.address + header, name, sizeof(name));
			offset += block.size;
			for (uint32_t j = 0; j < FFS_VOLUMES; j++) {
				if (memcmp(name, ffs_volume_names[j], sizeof(name)))
					continue;
				struct ffs_partition *part = &ffs_partitions[j];
				sieffs_flash_t *flash = &part->flash;
				if (flash->nblocks == FFS_MAX_BLOCKS || block.size > FLASH_MAX_BLOCK_SIZE)
					return false;
				if (!flash->nblocks)
					flash->block_size = block.size;
				if (flash->block_size != block.size) {
					if (layout != SIEFFS_LAYOUT_SGOLD2 || block.size > flash->block_size)
						return false;
					if (block.address % flash->block_size)
						return false;
					uint32_t end = block.address + flash->block_size;
					flash_block_t last;
					if (!flash_get_block(FLASH_SPACE_MAIN, end - 1, &last))
						return false;
					if (last.chip != chip || last.address + last.size != end)
						return false;
					offset = end - chip->address;
				}
				part->addresses[flash->nblocks++] = block.address;
				break;
			}
		}
	}
	return true;
}

void ffs_volume_release(void) {
	free(ffs_partitions);
	free(staged_data);
	ffs_partitions = NULL;
	staged_data = NULL;
}

bool ffs_volume_mount(sieffs_layout_t layout, flash_program_t program) {
	ffs_volume_release();
	program_block = program;
	memset(staged, 0, sizeof(staged));
	ffs_partitions = calloc(FFS_VOLUMES, sizeof(ffs_partitions[0]));
	if (program)
		staged_data = malloc(FFS_STAGED_BLOCKS * sizeof(staged_data[0]));
	if (!ffs_partitions || (program && !staged_data) || !ffs_discover(layout)) {
		ffs_volume_release();
		return false;
	}
	for (uint32_t i = 0; i < FFS_VOLUMES; i++) {
		struct ffs_partition *part = &ffs_partitions[i];
		if (!part->flash.nblocks)
			continue;
		sieffs_config_t config = {
			.layout = layout,
			.name = ffs_volume_names[i],
			.chunk_size = i == 2 ? 4096 : 2048,
			.index = { part->keys, part->values, FFS_SLOTS },
			.blocks = part->blocks,
			.scratch = part->scratch,
			.scratch_size = sizeof(part->scratch),
			.id_limit = ID_LIMITS[layout][i],
			.readonly = program == NULL,
		};
		if (sieffs_mount(&part->volume, &part->flash, &config) || !sieffs_formatted(&part->volume)) {
			ffs_volume_release();
			return false;
		}
	}
	return true;
}

bool ffs_volume_unmount(void) {
	if (!ffs_partitions)
		return true;
	bool is_flushed = true;
	for (uint32_t i = 0; i < FFS_VOLUMES; i++) {
		struct ffs_partition *part = &ffs_partitions[i];
		if (part->flash.nblocks && sieffs_unmount(&part->volume))
			is_flushed = false;
	}
	bool is_committed = ffs_volume_commit();
	ffs_volume_release();
	return is_committed && is_flushed;
}

bool ffs_volume_overlaps(uint32_t address, uint32_t size) {
	if (!ffs_partitions)
		return false;
	for (uint32_t i = 0; i < FFS_VOLUMES; i++) {
		const sieffs_flash_t *flash = &ffs_partitions[i].flash;
		for (uint32_t j = 0; j < flash->nblocks; j++) {
			uint32_t block = ffs_partitions[i].addresses[j];
			if (block < address + size && address < block + flash->block_size)
				return true;
		}
	}
	return false;
}
