#include "ffs.h"

#include <pmb887x.h>
#include <string.h>

#define FFS_FLASH_BASE		0xA0000000
#define FFS_FLASH_SIZE		0x4000000
#define FFS_SCAN_STEP		0x10000
#define FFS_HEADER_SIZE		32
#define FFS_CHUNK_SIZE		2048
#define FFS_ID_LIMIT		0xC400

static const char FFS_NAME[8] = "FFS_0";

static int ffs_read(sieffs_flash_t *flash, uint32_t offset, void *data, uint32_t size) {
	const struct ffs_memory *memory = flash->ctx;
	uint8_t *bytes = data;
	while (size) {
		uint32_t index = offset / flash->block_size;
		if (index >= flash->nblocks)
			return SIEFFS_ERR_IO;
		uint32_t start = offset % flash->block_size;
		uint32_t length = MIN(flash->block_size - start, size);
		wdt_serve();
		memcpy(bytes, (const void *) (memory->addresses[index] + start), length);
		bytes += length;
		size -= length;
		offset += length;
	}
	return 0;
}

static int ffs_refuse_program(
	__attribute__((unused)) sieffs_flash_t *_flash,
	__attribute__((unused)) uint32_t _offset,
	__attribute__((unused)) const void *_data,
	__attribute__((unused)) uint32_t _size
) {
	return SIEFFS_ERR_ROFS;
}

static int ffs_refuse_erase(__attribute__((unused)) sieffs_flash_t *_flash, __attribute__((unused)) uint32_t _index) {
	return SIEFFS_ERR_ROFS;
}

static bool ffs_discover(struct ffs_memory *memory) {
	sieffs_flash_t *flash = &memory->flash;
	uint32_t previous = 0;
	*flash = (sieffs_flash_t) {
		.ctx = memory, .read = ffs_read, .program = ffs_refuse_program, .erase = ffs_refuse_erase,
	};
	for (uint32_t end = FFS_FLASH_BASE + FFS_SCAN_STEP; end <= FFS_FLASH_BASE + FFS_FLASH_SIZE; end += FFS_SCAN_STEP) {
		uint32_t header = end - FFS_HEADER_SIZE;
		if (memcmp((const void *) header, FFS_NAME, sizeof(FFS_NAME)) != 0)
			continue;
		if (previous && !flash->block_size)
			flash->block_size = header - previous;
		if (previous && header - previous != flash->block_size)
			return false;
		if (flash->nblocks == FFS_MAX_BLOCKS)
			return false;
		memory->addresses[flash->nblocks++] = end;
		previous = header;
	}
	for (uint32_t i = 0; i < flash->nblocks; i++)
		memory->addresses[i] -= flash->block_size;
	return flash->nblocks > 1;
}

bool ffs_mount(struct ffs_memory *memory) {
	if (!ffs_discover(memory))
		return false;
	sieffs_config_t config = {
		.layout = SIEFFS_LAYOUT_ELKA,
		.name = FFS_NAME,
		.chunk_size = FFS_CHUNK_SIZE,
		.index = { memory->keys, memory->values, FFS_SLOTS },
		.blocks = memory->blocks,
		.scratch = memory->scratch,
		.scratch_size = sizeof(memory->scratch),
		.readonly = 1,
		.id_limit = FFS_ID_LIMIT,
	};
	sieffs_volume_t *volume = &memory->volume;
	return sieffs_mount(volume, &memory->flash, &config) == SIEFFS_OK && sieffs_formatted(volume);
}

bool ffs_read_file(void *file, uint32_t offset, void *buffer, uint32_t size) {
	if (sieffs_seek(file, offset, SIEFFS_SEEK_SET) < 0)
		return false;
	return sieffs_read(file, buffer, size) == (int) size;
}
