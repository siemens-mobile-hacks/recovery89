#pragma once

#include <stdint.h>

uint32_t boot_find_firmware(void);
uint32_t boot_get_early_init(uint32_t firmware_check_return);
void boot_clean_caches_for_execution(void);
