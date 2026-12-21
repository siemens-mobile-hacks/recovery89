#include "flash-windows.h"

#include <pmb887x.h>

#include <common/flash/flash.h>

#define FLASH_WINDOWS_BASE				0xA0000000
#define FLASH_WINDOWS_MAX_SIZE_LOG2		26
#define FLASH_WINDOWS_MASK0_SIZE_LOG2	27
#define FLASH_WINDOWS_BUSAP_MAX_DELAYS	0xFFFFFFFF

// SG2 phones keep their flash on CS0 and CS2: fw89 doc/hw/ebu-sdram.md facts 18 and 20.
static const uint8_t FLASH_WINDOWS_CHIP_SELECTS[FLASH_WINDOWS_COUNT] = { 0, 2 };

static void flash_windows_mount(uint32_t cs, uint32_t address, uint32_t size_log2) {
	EBU_ADDRSEL(cs) = EBU_ADDRSEL_REGENAB | ((FLASH_WINDOWS_MASK0_SIZE_LOG2 - size_log2) << EBU_ADDRSEL_MASK_SHIFT) |
		((address >> 12) << EBU_ADDRSEL_BASE_SHIFT);
	EBU_BUSCON(cs) = EBU_BUSCON_AALIGN | (1 << EBU_BUSCON_CTYPE_SHIFT) | (1 << EBU_BUSCON_CMULT_SHIFT) |
		EBU_BUSCON_DLOAD | (1 << EBU_BUSCON_BCGEN_SHIFT) | (1 << EBU_BUSCON_PORTW_SHIFT);
	EBU_BUSAP(cs) = FLASH_WINDOWS_BUSAP_MAX_DELAYS;
}

static void flash_windows_unmount(uint32_t cs) {
	EBU_ADDRSEL(cs) = 0;
	EBU_BUSCON(cs) = 0;
}

void flash_windows_restore(const struct flash_windows *bootcore) {
	for (uint32_t i = 0; i < FLASH_WINDOWS_COUNT; i++) {
		uint32_t cs = FLASH_WINDOWS_CHIP_SELECTS[i];
		const struct flash_window *window = &bootcore->windows[i];
		EBU_ADDRSEL(cs) = window->addrsel;
		EBU_BUSCON(cs) = window->buscon;
		EBU_BUSAP(cs) = window->busap;
	}
}

void flash_windows_map(struct flash_windows *bootcore) {
	for (uint32_t i = 0; i < FLASH_WINDOWS_COUNT; i++) {
		uint32_t cs = FLASH_WINDOWS_CHIP_SELECTS[i];
		bootcore->windows[i] = (struct flash_window) {
			.addrsel = EBU_ADDRSEL(cs), .buscon = EBU_BUSCON(cs), .busap = EBU_BUSAP(cs),
		};
		flash_windows_unmount(cs);
	}

	uint32_t max_window_size = 1 << FLASH_WINDOWS_MAX_SIZE_LOG2;
	uint32_t next_address = FLASH_WINDOWS_BASE;
	for (uint32_t i = 0; i < FLASH_WINDOWS_COUNT; i++) {
		flash_chip_t chip;
		chip.cs = FLASH_WINDOWS_CHIP_SELECTS[i];
		chip.address = (next_address + max_window_size - 1) & ~(max_window_size - 1);
		flash_die_t die;

		flash_windows_mount(chip.cs, chip.address, FLASH_WINDOWS_MAX_SIZE_LOG2);
		bool is_flash = flash_chip_probe(&chip, &die);
		if (!is_flash && i == 0) {
			flash_windows_restore(bootcore);
			return;
		}
		if (!is_flash) {
			flash_windows_unmount(chip.cs);
			continue;
		}

		uint32_t window_size_log2 = MIN(die.size_log2, FLASH_WINDOWS_MAX_SIZE_LOG2);
		uint32_t window_size = 1 << window_size_log2;
		uint32_t address = (next_address + window_size - 1) & ~(window_size - 1);
		flash_windows_mount(chip.cs, address, window_size_log2);
		next_address = address + window_size;
	}
}
