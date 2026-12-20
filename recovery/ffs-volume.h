#pragma once

#include <sieffs.h>
#include <stdbool.h>
#include <stdint.h>

#include "flash-disk.h"

extern const char ffs_volume_names[][8];

bool ffs_volume_mount(sieffs_layout_t layout, flash_program_t program);
bool ffs_volume_unmount(void);
bool ffs_volume_commit(void);
bool ffs_volume_overlaps(uint32_t address, uint32_t size);
