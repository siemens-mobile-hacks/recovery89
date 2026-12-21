#include "ffs.h"

#include <pmb887x.h>
#include <string.h>

#define FFS_SCAN_STEP				0x10000
#define FFS_ELKA_HEADER_OFFSET		(FFS_SCAN_STEP - 32)
#define FFS_STATE_OFFSET			12
#define FFS_STATE_FORMATTED_MASK	0xFFFFFFC0
#define FFS_EBU_MASK0_SIZE_LOG2		27
#define FFS_CHUNK_SIZE				2048
#define FFS_ELKA_ID_LIMIT			0xC400
#define FFS_SGOLD2_ID_LIMIT			0xFFFA

static const char FFS_NAME[8] = "FFS_0";
static const uint8_t FFS_FLASH_CHIP_SELECTS[] = { 0, 2 };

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

// The block header: sieffs doc/stock-ffs.md F1; ELKA keeps it in the last 32 bytes of a block, SGOLD2 at its start.
static bool ffs_is_block_header(uint32_t address) {
	uint32_t state = *(const uint32_t *) (address + FFS_STATE_OFFSET);
	return memcmp((const void *) address, FFS_NAME, sizeof(FFS_NAME)) == 0 &&
		(state & FFS_STATE_FORMATTED_MASK) == FFS_STATE_FORMATTED_MASK;
}

static bool ffs_add_block_header(struct ffs_memory *memory, uint32_t header) {
	sieffs_flash_t *flash = &memory->flash;
	if (flash->nblocks == FFS_MAX_BLOCKS)
		return false;
	if (flash->nblocks) {
		uint32_t gap = header - memory->addresses[flash->nblocks - 1];
		flash->block_size = flash->block_size ? MIN(flash->block_size, gap) : gap;
	}
	memory->addresses[flash->nblocks++] = header;
	return true;
}

static bool ffs_scan_window(struct ffs_memory *memory, uint32_t start, uint32_t end, sieffs_layout_t *layout) {
	for (uint32_t step = start; step < end; step += FFS_SCAN_STEP) {
		uint32_t header;
		sieffs_layout_t step_layout;
		if (ffs_is_block_header(step)) {
			header = step;
			step_layout = SIEFFS_LAYOUT_SGOLD2;
		} else if (ffs_is_block_header(step + FFS_ELKA_HEADER_OFFSET)) {
			header = step + FFS_SCAN_STEP;
			step_layout = SIEFFS_LAYOUT_ELKA;
		} else {
			continue;
		}
		if (memory->flash.nblocks && step_layout != *layout)
			return false;
		*layout = step_layout;
		if (!ffs_add_block_header(memory, header))
			return false;
	}
	return true;
}

static bool ffs_discover(struct ffs_memory *memory, sieffs_layout_t *layout) {
	sieffs_flash_t *flash = &memory->flash;
	*flash = (sieffs_flash_t) {
		.ctx = memory, .read = ffs_read, .program = ffs_refuse_program, .erase = ffs_refuse_erase,
	};
	for (uint32_t i = 0; i < ARRAY_SIZE(FFS_FLASH_CHIP_SELECTS); i++) {
		uint32_t addrsel = EBU_ADDRSEL(FFS_FLASH_CHIP_SELECTS[i]);
		if (!(addrsel & EBU_ADDRSEL_REGENAB))
			continue;
		uint32_t start = addrsel & EBU_ADDRSEL_BASE;
		uint32_t mask = (addrsel & EBU_ADDRSEL_MASK) >> EBU_ADDRSEL_MASK_SHIFT;
		if (!ffs_scan_window(memory, start, start + (1 << (FFS_EBU_MASK0_SIZE_LOG2 - mask)), layout))
			return false;
	}
	if (flash->nblocks < 2)
		return false;
	if (*layout == SIEFFS_LAYOUT_ELKA) {
		for (uint32_t i = 0; i < flash->nblocks; i++)
			memory->addresses[i] -= flash->block_size;
	}
	return true;
}

bool ffs_mount(struct ffs_memory *memory) {
	sieffs_layout_t layout = SIEFFS_LAYOUT_ELKA;
	if (!ffs_discover(memory, &layout))
		return false;
	sieffs_config_t config = {
		.layout = layout,
		.name = FFS_NAME,
		.chunk_size = FFS_CHUNK_SIZE,
		.index = { memory->keys, memory->values, FFS_SLOTS },
		.blocks = memory->blocks,
		.scratch = memory->scratch,
		.scratch_size = sizeof(memory->scratch),
		.readonly = 1,
		.id_limit = layout == SIEFFS_LAYOUT_ELKA ? FFS_ELKA_ID_LIMIT : FFS_SGOLD2_ID_LIMIT,
	};
	sieffs_volume_t *volume = &memory->volume;
	return sieffs_mount(volume, &memory->flash, &config) == SIEFFS_OK && sieffs_formatted(volume);
}

bool ffs_read_file(void *file, uint32_t offset, void *buffer, uint32_t size) {
	if (sieffs_seek(file, offset, SIEFFS_SEEK_SET) < 0)
		return false;
	return sieffs_read(file, buffer, size) == (int) size;
}
