#pragma once

#include <stdint.h>

#define FLASH_WINDOWS_COUNT		2

struct flash_window {
	uint32_t addrsel;
	uint32_t buscon;
	uint32_t busap;
};

struct flash_windows {
	struct flash_window windows[FLASH_WINDOWS_COUNT];
};

void flash_windows_map(struct flash_windows *bootcore);
void flash_windows_restore(const struct flash_windows *bootcore);
