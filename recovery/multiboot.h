#pragma once

#include <stdint.h>

#include "storage.h"

#define MULTIBOOT_MAX_ENTRIES		8
#define MULTIBOOT_NAME_MAX			40
#define MULTIBOOT_DEFAULT_TIMEOUT_S	5
#define MULTIBOOT_MAX_TIMEOUT_S		3600
#define MULTIBOOT_CARD_INI			"boot/boot.ini"
#define MULTIBOOT_FFS_INI			"System/boot/boot.ini"

typedef struct multiboot_entry_t multiboot_entry_t;
typedef struct multiboot_menu_t multiboot_menu_t;

struct multiboot_entry_t {
	char name[MULTIBOOT_NAME_MAX];
	char path[STORAGE_PATH_MAX];
	enum storage_drive drive;
};

struct multiboot_menu_t {
	multiboot_entry_t entries[MULTIBOOT_MAX_ENTRIES];
	uint32_t count;
	uint32_t timeout_s;
	uint32_t backlight_timeout_s;
	char default_name[MULTIBOOT_NAME_MAX];
};

void multiboot_parse(multiboot_menu_t *menu, const char *text, uint32_t size, enum storage_drive drive);
uint32_t multiboot_get_default(const multiboot_menu_t *menu);
