#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "elf.h"

#define BSP_IMAGE_CPU_SIZE		7
#define BSP_IMAGE_BOARD_SIZE	20

enum bsp_image_platform {
	BSP_IMAGE_PLATFORM_SIEMENS,
	BSP_IMAGE_PLATFORM_APOXI,
};

struct bsp_image_header {
	char cpu[BSP_IMAGE_CPU_SIZE];
	uint8_t platform;
	uint32_t load_address;
	char board[BSP_IMAGE_BOARD_SIZE];
};

_Static_assert(sizeof(struct bsp_image_header) == 32, "The BSP image header is 32 bytes");

bool bsp_image_read_header(const elf_reader_t *reader, uint32_t size, struct bsp_image_header *header);
bool bsp_image_load(const elf_reader_t *reader, uint32_t size, uint32_t base, uint32_t limit, uint32_t *entry);
