#include "flashing.h"

#include <pmb887x.h>
#include <string.h>

#define FLASHING_PART_SIZE				0x8000
#define FLASHING_OTP_UNKNOWN			UINT32_MAX

static uint8_t flashing_buffer[FLASH_MAX_BLOCK_SIZE] __attribute__((aligned(4)));
static flashing_flash_t flashing_flash;

const flashing_flash_t *flashing_mount(void) {
	if (flashing_flash.size != 0)
		return &flashing_flash;

	flash_mount_chips();
	uint32_t count = flash_get_chip_count();
	if (count == 0)
		return NULL;
	const flash_chip_t *last = flash_get_chip(count - 1);
	flashing_flash = (flashing_flash_t) {
		.address = FLASH_BASE,
		.size = last->address + last->size - FLASH_BASE,
	};
	return &flashing_flash;
}

static uint32_t flashing_get_otp_offset(const nor_die_t *die, enum flashing_otp_field field) {
	static const uint32_t INTEL_OFFSETS[] = { [FLASHING_OTP_ESN] = 0x02, [FLASHING_OTP_IMEI] = 0x14 };
	static const uint32_t AMD_OFFSETS[] = { [FLASHING_OTP_ESN] = FLASHING_OTP_UNKNOWN, [FLASHING_OTP_IMEI] = 0x100 };
	return die->command_set == NOR_COMMAND_SET_AMD ? AMD_OFFSETS[field] : INTEL_OFFSETS[field];
}

bool flashing_read_otp(enum flashing_otp_field field, uint8_t *data, uint32_t size) {
	if (!flashing_mount())
		return false;

	nor_die_t *die = flash_get_chip(0)->die;
	uint32_t offset = flashing_get_otp_offset(die, field);
	return offset != FLASHING_OTP_UNKNOWN && nor_sync_otp_read(die, offset, data, size) == NOR_STATUS_DONE;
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
		flash_result_t failure = { .status = NOR_STATUS_INVALID, .address = address };
		flash_block_t block;
		if (!flash_get_block(address, &block))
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
		if (result.status != NOR_STATUS_DONE)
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
	const flashing_result_t failure = { .outcome = FLASHING_FAILED, .flash = { .status = NOR_STATUS_INVALID } };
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

	uint32_t address = FLASH_BASE + range->flash_offset;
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
