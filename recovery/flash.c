#include "flash.h"

#include <pmb887x.h>
#include <string.h>

#define FLASH_MAX_CHIPS				2
#define FLASH_MAX_WINDOW_SIZE		0x4000000
#define FLASH_MASK0_SIZE_LOG2		27
#define FLASH_BUSAP_MAX_DELAYS		0xFFFFFFFF

// SG2 phones keep their flash on CS0 and CS2: fw89 doc/hw/ebu-sdram.md facts 18 and 20.
static const uint8_t FLASH_CHIP_SELECTS[FLASH_MAX_CHIPS] = { 0, 2 };

static nor_die_t flash_dies[FLASH_MAX_CHIPS];
static flash_chip_t flash_chips[FLASH_MAX_CHIPS];
static uint32_t flash_chip_count;

uint32_t nor_impl_get_time_us(void) {
	return stopwatch_elapsed_us(0);
}

void nor_impl_sleep_us(__attribute__((unused)) uint32_t _us) {
	wdt_serve();
}

bool nor_impl_is_code(
	__attribute__((unused)) const nor_die_t *_die,
	__attribute__((unused)) uint32_t _offset,
	__attribute__((unused)) uint32_t _size
) {
	return false;
}

void nor_impl_lock(__attribute__((unused)) nor_die_t *_die, __attribute__((unused)) bool _mask_irq) {
}

void nor_impl_unlock(__attribute__((unused)) nor_die_t *_die, __attribute__((unused)) bool _mask_irq) {
}

bool nor_impl_wait_irq(__attribute__((unused)) uint32_t _us) {
	return false;
}

static void flash_mount_window(uint32_t cs, uint32_t address, uint32_t size) {
	uint32_t mask = FLASH_MASK0_SIZE_LOG2 - __builtin_ctz(size);
	EBU_ADDRSEL(cs) = EBU_ADDRSEL_REGENAB | (mask << EBU_ADDRSEL_MASK_SHIFT) |
		((address >> 12) << EBU_ADDRSEL_BASE_SHIFT);
	EBU_BUSCON(cs) = EBU_BUSCON_AALIGN | (1 << EBU_BUSCON_CTYPE_SHIFT) | (1 << EBU_BUSCON_CMULT_SHIFT) |
		EBU_BUSCON_DLOAD | (1 << EBU_BUSCON_BCGEN_SHIFT) | (1 << EBU_BUSCON_PORTW_SHIFT);
	EBU_BUSAP(cs) = FLASH_BUSAP_MAX_DELAYS;
}

static void flash_unmount_window(uint32_t cs) {
	EBU_ADDRSEL(cs) = 0;
	EBU_BUSCON(cs) = 0;
}

static bool flash_is_second_half(const nor_die_t *first, const nor_die_t *second) {
	return first->size > FLASH_MAX_WINDOW_SIZE && first->command_set == second->command_set &&
		first->vid == second->vid && memcmp(first->pid, second->pid, sizeof(first->pid)) == 0;
}

void flash_mount_chips(void) {
	for (uint32_t i = 0; i < FLASH_MAX_CHIPS; i++)
		flash_unmount_window(FLASH_CHIP_SELECTS[i]);

	flash_chip_count = 0;
	uint32_t next_address = FLASH_BASE;
	for (uint32_t i = 0; i < FLASH_MAX_CHIPS; i++) {
		uint32_t cs = FLASH_CHIP_SELECTS[i];
		nor_die_t *die = &flash_dies[i];
		uint32_t probe_address = (next_address + FLASH_MAX_WINDOW_SIZE - 1) & ~(FLASH_MAX_WINDOW_SIZE - 1);
		flash_mount_window(cs, probe_address, FLASH_MAX_WINDOW_SIZE);
		bool is_flash = nor_probe(die, (volatile void *) probe_address);
		uint32_t size = MIN(die->size, FLASH_MAX_WINDOW_SIZE);
		if (!is_flash || (next_address & (size - 1)) != 0) {
			flash_unmount_window(cs);
			return;
		}

		flash_mount_window(cs, next_address, size);
		if (i != 0 && flash_is_second_half(&flash_dies[0], die)) {
			die = &flash_dies[0];
		} else {
			die->base = (volatile uint8_t *) next_address;
		}
		flash_chips[flash_chip_count++] = (flash_chip_t) {
			.die = die, .cs = cs, .address = next_address, .size = size,
		};
		next_address += size;
	}
}

uint32_t flash_get_chip_count(void) {
	return flash_chip_count;
}

const flash_chip_t *flash_get_chip(uint32_t index) {
	return &flash_chips[index];
}

bool flash_get_block(uint32_t address, flash_block_t *block) {
	for (uint32_t i = 0; i < flash_chip_count; i++) {
		const flash_chip_t *chip = &flash_chips[i];
		if (address - chip->address >= chip->size)
			continue;

		uint32_t base = (uint32_t) chip->die->base;
		nor_block_t target;
		if (!nor_get_block(chip->die, address - base, &target) || target.size > FLASH_MAX_BLOCK_SIZE)
			return false;
		*block = (flash_block_t) { .chip = chip, .address = base + target.offset, .size = target.size };
		return true;
	}
	return false;
}

flash_result_t flash_block_write(const flash_block_t *block, const uint8_t *data) {
	flash_result_t result = { .status = NOR_STATUS_DONE, .address = block->address };
	if (memcmp((const void *) block->address, data, block->size) == 0)
		return result;

	nor_die_t *die = block->chip->die;
	uint32_t base = (uint32_t) die->base;
	nor_block_t target = { .offset = block->address - base, .size = block->size };
	result.status = nor_sync_set_lock(die, target.offset, target.size, false);
	if (result.status != NOR_STATUS_DONE)
		return result;

	nor_result_t written = nor_block_write(die, &target, data);
	return (flash_result_t) { .status = written.status, .address = base + written.offset };
}
