#pragma once

#include <stdbool.h>
#include <stdint.h>

#include <nor-block.h>

#define FLASH_BASE				0xA0000000
#define FLASH_MAX_BLOCK_SIZE	0x40000

typedef struct flash_chip_t flash_chip_t;
typedef struct flash_block_t flash_block_t;
typedef struct flash_result_t flash_result_t;

struct flash_chip_t {
	nor_die_t *die;
	uint32_t cs;
	uint32_t address;
	uint32_t size;
};

struct flash_block_t {
	const flash_chip_t *chip;
	uint32_t address;
	uint32_t size;
};

struct flash_result_t {
	nor_status_t status;
	uint32_t address;
};

void flash_mount_chips(void);
uint32_t flash_get_chip_count(void);
const flash_chip_t *flash_get_chip(uint32_t index);
bool flash_get_block(uint32_t address, flash_block_t *block);
flash_result_t flash_block_write(const flash_block_t *block, const uint8_t *data);
