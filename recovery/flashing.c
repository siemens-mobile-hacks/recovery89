#include "flashing.h"

#include <pmb887x.h>
#include <string.h>

#define FLASHING_MAX_WINDOW_SIZE_LOG2	26
#define FLASHING_MASK0_SIZE_LOG2		27
#define FLASHING_PART_SIZE				0x8000
#define FLASHING_BUSAP_MAX_DELAYS		0xFFFFFFFF
#define FLASHING_OTP_UNKNOWN			UINT32_MAX

// SG2 phones keep their flash on CS0 and CS2: fw89 doc/hw/ebu-sdram.md facts 18 and 20.
static const uint8_t FLASHING_CHIP_SELECTS[] = { 0, 2 };

static uint8_t flashing_buffer[FLASH_MAX_BLOCK_SIZE] __attribute__((aligned(4)));
static flashing_flash_t flashing_flash;

static uint32_t flashing_get_time_ms(void) {
	return stopwatch_elapsed_ms(0);
}

static void flashing_mount_window(uint32_t cs, uint32_t address, uint32_t size_log2) {
	EBU_ADDRSEL(cs) = EBU_ADDRSEL_REGENAB | ((FLASHING_MASK0_SIZE_LOG2 - size_log2) << EBU_ADDRSEL_MASK_SHIFT) |
		((address >> 12) << EBU_ADDRSEL_BASE_SHIFT);
	EBU_BUSCON(cs) = EBU_BUSCON_AALIGN | (1 << EBU_BUSCON_CTYPE_SHIFT) | (1 << EBU_BUSCON_CMULT_SHIFT) |
		EBU_BUSCON_DLOAD | (1 << EBU_BUSCON_BCGEN_SHIFT) | (1 << EBU_BUSCON_PORTW_SHIFT);
	EBU_BUSAP(cs) = FLASHING_BUSAP_MAX_DELAYS;
}

static void flashing_unmount_window(uint32_t cs) {
	EBU_ADDRSEL(cs) = 0;
	EBU_BUSCON(cs) = 0;
}

static void flashing_mount_chips(void) {
	for (uint32_t i = 0; i < ARRAY_SIZE(FLASHING_CHIP_SELECTS); i++)
		flashing_unmount_window(FLASHING_CHIP_SELECTS[i]);

	uint32_t max_window_size = 1 << FLASHING_MAX_WINDOW_SIZE_LOG2;
	uint32_t next_address = FLASHING_BASE;
	const flash_chip_t *previous = NULL;
	uint32_t previous_die_offset = 0;
	for (uint32_t i = 0; i < ARRAY_SIZE(FLASHING_CHIP_SELECTS); i++) {
		flash_chip_t chip = {
			.cs = FLASHING_CHIP_SELECTS[i],
			.address = (next_address + max_window_size - 1) & ~(max_window_size - 1),
		};
		flash_die_t die;
		flashing_mount_window(chip.cs, chip.address, FLASHING_MAX_WINDOW_SIZE_LOG2);
		if (!flash_chip_probe(&chip, &die)) {
			flashing_unmount_window(chip.cs);
			return;
		}

		uint32_t window_size_log2 = MIN(die.size_log2, FLASHING_MAX_WINDOW_SIZE_LOG2);
		uint64_t die_size = (uint64_t) 1 << die.size_log2;
		uint32_t die_offset = 0;
		if (previous != NULL) {
			uint64_t previous_end = (uint64_t) previous_die_offset + previous->size;
			if (previous_end < die_size && flash_chip_is_same_die(previous, &chip))
				die_offset = previous_end;
		}

		chip.size = 1 << window_size_log2;
		chip.address = next_address;
		if (chip.address & (chip.size - 1)) {
			flashing_unmount_window(chip.cs);
			return;
		}
		flashing_mount_window(chip.cs, chip.address, window_size_log2);
		flash_chip_set_window_regions(&chip, &die, die_offset);
		next_address = chip.address + chip.size;
		previous = flash_add_chip(&chip);
		previous_die_offset = die_offset;
	}
}

const flashing_flash_t *flashing_mount(void) {
	if (flashing_flash.size != 0)
		return &flashing_flash;

	flash_init((flash_host_t) { .get_time_ms = flashing_get_time_ms, .idle = wdt_serve });
	flashing_mount_chips();
	uint32_t count = flash_get_chip_count();
	if (count == 0)
		return NULL;
	const flash_chip_t *last = flash_get_chip(count - 1);
	flashing_flash = (flashing_flash_t) {
		.address = FLASHING_BASE,
		.size = last->address + last->size - FLASHING_BASE,
	};
	return &flashing_flash;
}

static uint32_t flashing_get_otp_offset(const flash_chip_t *chip, enum flashing_otp_field field) {
	static const uint32_t INTEL_OFFSETS[] = { [FLASHING_OTP_ESN] = 0x02, [FLASHING_OTP_IMEI] = 0x14 };
	static const uint32_t AMD_OFFSETS[] = { [FLASHING_OTP_ESN] = FLASHING_OTP_UNKNOWN, [FLASHING_OTP_IMEI] = 0x100 };
	return chip->command_set == FLASH_COMMAND_SET_AMD ? AMD_OFFSETS[field] : INTEL_OFFSETS[field];
}

bool flashing_read_otp(enum flashing_otp_field field, uint8_t *data, uint32_t size) {
	if (!flashing_mount())
		return false;

	const flash_chip_t *chip = flash_get_chip(0);
	uint32_t offset = flashing_get_otp_offset(chip, field);
	uint32_t address = chip->address + offset;
	if (offset == FLASHING_OTP_UNKNOWN || !flash_is_range_valid(FLASH_SPACE_OTP, address, size))
		return false;
	flash_read(FLASH_SPACE_OTP, address, data, size);
	return true;
}

static flashing_result_t flashing_write_range(
	const flashing_flash_t *flash,
	storage_file_t *file,
	flashing_range_t *range,
	uint32_t done,
	uint32_t total,
	flashing_progress_t progress
) {
	md5_t md5;
	md5_init(&md5);
	for (uint32_t offset = 0; offset < range->size;) {
		uint32_t address = flash->address + range->flash_offset + offset;
		flash_result_t failure = { .status = FLASH_STATUS_FAILED, .address = address };
		flash_block_t block;
		if (!flash_get_block(FLASH_SPACE_MAIN, address, &block))
			return (flashing_result_t) { .outcome = FLASHING_FAILED, .flash = failure };

		uint32_t head = address - block.address;
		uint32_t length = MIN(block.size - head, range->size - offset);
		if (length != block.size)
			memcpy(flashing_buffer, (const void *) block.address, block.size);
		for (uint32_t part = 0; part < length; part += FLASHING_PART_SIZE) {
			uint32_t part_size = MIN(length - part, FLASHING_PART_SIZE);
			if (!progress(address, done + offset + part, total))
				return (flashing_result_t) { .outcome = FLASHING_CANCELLED, .flash = { .address = address } };
			uint8_t *data = flashing_buffer + head + part;
			if (!storage_read(file, range->file_offset + offset + part, data, part_size))
				return (flashing_result_t) { .outcome = FLASHING_FAILED, .flash = failure };
		}

		md5_update(&md5, flashing_buffer + head, length);
		flash_result_t result = flash_block_write(&block, flashing_buffer);
		if (result.status != FLASH_STATUS_DONE)
			return (flashing_result_t) { .outcome = FLASHING_FAILED, .flash = result };
		offset += length;
	}
	md5_finish(&md5, range->md5);
	return (flashing_result_t) { .outcome = FLASHING_DONE };
}

flashing_result_t flashing_write(
	storage_file_t *file,
	flashing_range_t *ranges,
	uint32_t count,
	flashing_progress_t progress
) {
	const flashing_result_t failure = { .outcome = FLASHING_FAILED, .flash = { .status = FLASH_STATUS_FAILED } };
	const flashing_flash_t *flash = flashing_mount();
	if (!flash || count == 0)
		return failure;

	uint32_t file_size = storage_get_size(file);
	uint32_t total = 0;
	for (uint32_t i = 0; i < count; i++) {
		const flashing_range_t *range = &ranges[i];
		if (range->flash_offset >= flash->size || range->size > flash->size - range->flash_offset)
			return failure;
		if (range->file_offset > file_size || range->size > file_size - range->file_offset)
			return failure;
		if (range->size == 0 || range->size > UINT32_MAX - total)
			return failure;
		total += range->size;
	}

	uint32_t done = 0;
	for (uint32_t i = 0; i < count; i++) {
		flashing_result_t result = flashing_write_range(flash, file, &ranges[i], done, total, progress);
		if (result.outcome != FLASHING_DONE)
			return result;
		done += ranges[i].size;
	}
	progress(flash->address + ranges[count - 1].flash_offset + ranges[count - 1].size, total, total);
	return (flashing_result_t) { .outcome = FLASHING_DONE };
}

enum flashing_outcome flashing_backup(storage_file_t *file, flashing_range_t *range, flashing_progress_t progress) {
	const flashing_flash_t *flash = flashing_mount();
	if (!flash || range->flash_offset >= flash->size)
		return FLASHING_FAILED;
	if (range->size == 0 || range->size > flash->size - range->flash_offset)
		return FLASHING_FAILED;

	uint32_t start = flash->address + range->flash_offset;
	md5_t md5;
	md5_init(&md5);
	for (uint32_t done = 0; done < range->size;) {
		uint32_t chunk = MIN(range->size - done, FLASHING_PART_SIZE);
		if (!progress(start + done, done, range->size))
			return FLASHING_CANCELLED;
		memcpy(flashing_buffer, (const void *) (start + done), chunk);
		md5_update(&md5, flashing_buffer, chunk);
		if (!storage_write(file, flashing_buffer, chunk))
			return FLASHING_FAILED;
		done += chunk;
	}
	md5_finish(&md5, range->md5);
	progress(start + range->size, range->size, range->size);
	return FLASHING_DONE;
}

enum flashing_outcome flashing_verify_md5(
	const fullflash_reader_t *reader,
	uint32_t offset,
	const flashing_range_t *range,
	flashing_progress_t progress
) {
	if (offset > reader->size || range->size > reader->size - offset)
		return FLASHING_VERIFY_FAILED;

	uint32_t address = FLASHING_BASE + range->flash_offset;
	md5_t md5;
	md5_init(&md5);
	for (uint32_t done = 0; done < range->size;) {
		uint32_t chunk = MIN(range->size - done, FLASHING_PART_SIZE);
		if (!progress(address + done, done, range->size))
			return FLASHING_VERIFY_CANCELLED;
		if (!reader->read(reader->context, offset + done, flashing_buffer, chunk))
			return FLASHING_VERIFY_FAILED;
		md5_update(&md5, flashing_buffer, chunk);
		done += chunk;
	}

	uint8_t digest[MD5_DIGEST_SIZE];
	md5_finish(&md5, digest);
	progress(address + range->size, range->size, range->size);
	return memcmp(digest, range->md5, sizeof(digest)) == 0 ? FLASHING_DONE : FLASHING_MD5_MISMATCH;
}
