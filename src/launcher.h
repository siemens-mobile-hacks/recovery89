#pragma once

#include <stdint.h>

#define LAUNCHER_ADDRESS	0x00082000
#define LAUNCHER_DATA_SIZE	0x100000
#define LAUNCHER_PATH_MAX	256

enum launcher_drive {
	LAUNCHER_DRIVE_CARD,
	LAUNCHER_DRIVE_FFS,
};

enum launcher_format {
	LAUNCHER_FORMAT_ELF,
	LAUNCHER_FORMAT_BSP_IMAGE,
};

struct launcher_request {
	uint32_t base;
	uint32_t boot_addrsel0;
	uint32_t card_clock_select;
	uint32_t card_clock_hz;
	enum launcher_drive drive;
	enum launcher_format format;
	uint32_t file_size;
	char path[LAUNCHER_PATH_MAX];
};
