#include "patching.h"

#include <pmb887x.h>
#include <stdlib.h>
#include <string.h>

#define PATCHING_BOOTCORE_SIZE	0x40000
#define PATCHING_CHUNK_SIZE		256
#define PATCHING_ALL_WRITES		UINT32_MAX
#define PATCHING_NO_WRITE		UINT32_MAX

struct patching_scratch {
	uint32_t *order;
	bool *is_changed;
	uint8_t *block;
};

static struct patching_scratch patching_scratch;
static const vkp_patch_t *patching_patch;
static uint32_t patching_max_size;
static bool patching_has_overlaps;

static int patching_compare_address(const void *a, const void *b) {
	uint32_t first_index = *(const uint32_t *) a;
	uint32_t second_index = *(const uint32_t *) b;
	const vkp_write_t *first = &patching_patch->writes[first_index];
	const vkp_write_t *second = &patching_patch->writes[second_index];
	if (first->address != second->address)
		return first->address < second->address ? -1 : 1;
	return (first_index > second_index) - (first_index < second_index);
}

static void patching_sort(const vkp_patch_t *patch) {
	patching_patch = patch;
	patching_max_size = 0;
	for (uint32_t i = 0; i < patch->count; i++) {
		patching_scratch.order[i] = i;
		patching_max_size = MAX(patching_max_size, patch->writes[i].size);
	}
	qsort(patching_scratch.order, patch->count, sizeof(patching_scratch.order[0]), patching_compare_address);

	patching_has_overlaps = false;
	uint32_t end = 0;
	for (uint32_t i = 0; i < patch->count; i++) {
		const vkp_write_t *write = &patch->writes[patching_scratch.order[i]];
		patching_has_overlaps |= write->address < end;
		end = MAX(end, write->address + write->size);
	}
}

static uint32_t patching_find_first(uint32_t address) {
	uint32_t low = 0;
	uint32_t high = patching_patch->count;
	uint32_t start = address > patching_max_size ? address - patching_max_size : 0;
	while (low < high) {
		uint32_t middle = (low + high) / 2;
		if (patching_patch->writes[patching_scratch.order[middle]].address < start) {
			low = middle + 1;
		} else {
			high = middle;
		}
	}
	return low;
}

static bool patching_comes_after(uint32_t index, uint32_t other, enum patching_direction direction) {
	if (other == PATCHING_NO_WRITE)
		return true;
	return direction == PATCHING_APPLY ? index > other : index < other;
}

static bool patching_is_overlay(uint32_t index, uint32_t start, uint32_t current, enum patching_direction direction) {
	const vkp_write_t *write = &patching_patch->writes[index];
	bool is_earlier = current == PATCHING_ALL_WRITES || patching_comes_after(current, index, direction);
	return write->address + write->size > start && is_earlier && patching_scratch.is_changed[index];
}

static const uint8_t *patching_get_replacement(const vkp_write_t *write, enum patching_direction direction) {
	if (direction == PATCHING_APPLY)
		return &patching_patch->data[write->new_offset];
	return write->has_old ? &patching_patch->data[write->old_offset] : NULL;
}

static void patching_overlay_write(
	uint8_t *data,
	uint32_t start,
	uint32_t end,
	uint32_t index,
	enum patching_direction direction
) {
	const vkp_write_t *write = &patching_patch->writes[index];
	const uint8_t *replacement = patching_get_replacement(write, direction);
	uint32_t first = MAX(start, write->address);
	uint32_t last = MIN(end, write->address + write->size);
	memcpy(&data[first - start], &replacement[first - write->address], last - first);
}

static void patching_overlay_disjoint(
	uint8_t *data,
	uint32_t start,
	uint32_t end,
	uint32_t current,
	enum patching_direction direction
) {
	for (uint32_t i = patching_find_first(start); i < patching_patch->count; i++) {
		uint32_t index = patching_scratch.order[i];
		if (patching_patch->writes[index].address >= end)
			break;
		if (patching_is_overlay(index, start, current, direction))
			patching_overlay_write(data, start, end, index, direction);
	}
}

static void patching_overlay_in_order(
	uint8_t *data,
	uint32_t start,
	uint32_t end,
	uint32_t current,
	enum patching_direction direction
) {
	uint32_t first = patching_find_first(start);
	for (uint32_t previous = PATCHING_NO_WRITE;;) {
		uint32_t next = PATCHING_NO_WRITE;
		for (uint32_t i = first; i < patching_patch->count; i++) {
			uint32_t index = patching_scratch.order[i];
			if (patching_patch->writes[index].address >= end)
				break;
			if (!patching_is_overlay(index, start, current, direction))
				continue;
			bool is_before_next = next == PATCHING_NO_WRITE || patching_comes_after(next, index, direction);
			if (patching_comes_after(index, previous, direction) && is_before_next)
				next = index;
		}
		if (next == PATCHING_NO_WRITE)
			return;
		patching_overlay_write(data, start, end, next, direction);
		previous = next;
	}
}

static void patching_overlay(
	uint8_t *data,
	uint32_t start,
	uint32_t end,
	uint32_t current,
	enum patching_direction direction
) {
	if (!patching_has_overlaps) {
		patching_overlay_disjoint(data, start, end, current, direction);
		return;
	}
	for (uint32_t chunk = start; chunk < end; chunk += PATCHING_CHUNK_SIZE) {
		uint32_t chunk_end = MIN(end, chunk + PATCHING_CHUNK_SIZE);
		patching_overlay_in_order(&data[chunk - start], chunk, chunk_end, current, direction);
	}
}

static bool patching_has_changes(uint32_t start, uint32_t end) {
	for (uint32_t i = patching_find_first(start); i < patching_patch->count; i++) {
		uint32_t index = patching_scratch.order[i];
		const vkp_write_t *write = &patching_patch->writes[index];
		if (write->address >= end)
			return false;
		if (write->address + write->size > start && patching_scratch.is_changed[index])
			return true;
	}
	return false;
}

static bool patching_is_current(
	const flashing_flash_t *flash,
	const vkp_write_t *write,
	uint32_t index,
	const uint8_t *expected,
	enum patching_direction direction
) {
	uint8_t current[PATCHING_CHUNK_SIZE];
	for (uint32_t done = 0; done < write->size; done += sizeof(current)) {
		uint32_t start = write->address + done;
		uint32_t size = MIN(write->size - done, sizeof(current));
		memcpy(current, (const void *) (flash->address + start), size);
		patching_overlay(current, start, start + size, index, direction);
		if (memcmp(current, &expected[done], size) != 0)
			return false;
	}
	return true;
}

static void patching_add_conflict(patching_check_t *check, const vkp_write_t *write) {
	if (check->conflicts == 0) {
		check->conflict_address = FLASHING_BASE + write->address;
		check->conflict_line = write->line;
	}
	check->conflicts++;
}

static void patching_check_write(
	const flashing_flash_t *flash,
	uint32_t index,
	enum patching_direction direction,
	patching_check_t *check
) {
	const vkp_write_t *write = &patching_patch->writes[index];
	bool is_apply = direction == PATCHING_APPLY;
	patching_scratch.is_changed[index] = false;
	if (!is_apply && !write->is_undoable)
		return;

	const uint8_t *replacement = patching_get_replacement(write, direction);
	const uint8_t *expected = NULL;
	if (!is_apply)
		expected = &patching_patch->data[write->new_offset];
	else if (write->has_old)
		expected = &patching_patch->data[write->old_offset];

	bool is_in_flash = write->address < flash->size && write->size <= flash->size - write->address;
	if (!replacement || !is_in_flash) {
		patching_add_conflict(check, write);
		return;
	}
	if (patching_is_current(flash, write, index, replacement, direction))
		return;
	if (expected && !patching_is_current(flash, write, index, expected, direction)) {
		patching_add_conflict(check, write);
		return;
	}

	patching_scratch.is_changed[index] = true;
	check->changes++;
	check->is_bootcore_changed |= write->address < PATCHING_BOOTCORE_SIZE;
}

void patching_check(const vkp_patch_t *patch, enum patching_direction direction, patching_check_t *check) {
	*check = (patching_check_t) { .changes = 0 };
	const flashing_flash_t *flash = flashing_mount();
	if (!flash) {
		check->conflicts = patch->count;
		return;
	}

	patching_sort(patch);
	for (uint32_t i = 0; i < patch->count; i++) {
		uint32_t index = direction == PATCHING_APPLY ? i : patch->count - 1 - i;
		patching_check_write(flash, index, direction, check);
	}
}

static bool patching_measure_blocks(const flashing_flash_t *flash, uint32_t *total) {
	*total = 0;
	uint32_t block_end = 0;
	for (uint32_t i = 0; i < patching_patch->count; i++) {
		uint32_t index = patching_scratch.order[i];
		if (!patching_scratch.is_changed[index])
			continue;
		const vkp_write_t *write = &patching_patch->writes[index];
		uint32_t address = MAX(write->address, block_end);
		while (address < write->address + write->size) {
			flash_block_t block;
			if (!flash_get_block(FLASH_SPACE_MAIN, flash->address + address, &block))
				return false;
			*total += block.size;
			block_end = block.address - flash->address + block.size;
			address = block_end;
		}
	}
	return true;
}

static flashing_result_t patching_process_blocks(
	const flashing_flash_t *flash,
	enum patching_direction direction,
	bool verify,
	uint32_t total,
	uint8_t digest[MD5_DIGEST_SIZE],
	flashing_progress_t progress
) {
	uint32_t done = 0;
	uint32_t end_address = 0;
	md5_t md5;
	md5_init(&md5);
	for (uint32_t offset = 0; offset < flash->size;) {
		uint32_t start = offset;
		flash_block_t block;
		if (!flash_get_block(FLASH_SPACE_MAIN, flash->address + start, &block)) {
			return (flashing_result_t) {
				.outcome = verify ? FLASHING_VERIFY_FAILED : FLASHING_FAILED,
				.flash = { .status = FLASH_STATUS_FAILED, .address = flash->address + start },
			};
		}
		offset += block.size;
		if (!patching_has_changes(start, offset))
			continue;

		if (!progress(block.address, done, total)) {
			return (flashing_result_t) {
				.outcome = verify ? FLASHING_VERIFY_CANCELLED : FLASHING_CANCELLED,
				.flash = { .address = block.address },
			};
		}
		memcpy(patching_scratch.block, (const void *) block.address, block.size);
		if (!verify)
			patching_overlay(patching_scratch.block, start, offset, PATCHING_ALL_WRITES, direction);
		md5_update(&md5, patching_scratch.block, block.size);

		if (!verify) {
			flash_result_t result = flash_block_write(&block, patching_scratch.block);
			if (result.status != FLASH_STATUS_DONE)
				return (flashing_result_t) { .outcome = FLASHING_FAILED, .flash = result };
		}
		done += block.size;
		end_address = block.address + block.size;
	}
	md5_finish(&md5, digest);
	progress(end_address, done, total);
	return (flashing_result_t) { .outcome = FLASHING_DONE };
}

bool patching_prepare(const vkp_patch_t *patch) {
	patching_release();
	patching_scratch.order = malloc(patch->count * sizeof(patching_scratch.order[0]));
	patching_scratch.is_changed = malloc(patch->count * sizeof(patching_scratch.is_changed[0]));
	patching_scratch.block = malloc(FLASH_MAX_BLOCK_SIZE);
	if (patching_scratch.order && patching_scratch.is_changed && patching_scratch.block)
		return true;
	patching_release();
	return false;
}

void patching_release(void) {
	free(patching_scratch.order);
	free(patching_scratch.is_changed);
	free(patching_scratch.block);
	patching_scratch = (struct patching_scratch) { NULL };
}

flashing_result_t patching_execute(
	const vkp_patch_t *patch,
	enum patching_direction direction,
	flashing_progress_t progress,
	void (*start_verify)(void)
) {
	patching_check_t check;
	patching_check(patch, direction, &check);
	const flashing_flash_t *flash = flashing_mount();
	if (!flash || check.conflicts != 0)
		return (flashing_result_t) { .outcome = FLASHING_FAILED, .flash = { .status = FLASH_STATUS_FAILED } };

	uint32_t total;
	if (!patching_measure_blocks(flash, &total))
		return (flashing_result_t) { .outcome = FLASHING_FAILED, .flash = { .status = FLASH_STATUS_FAILED } };
	if (total == 0)
		return (flashing_result_t) { .outcome = FLASHING_DONE };

	uint8_t expected[MD5_DIGEST_SIZE];
	flashing_result_t result = patching_process_blocks(flash, direction, false, total, expected, progress);
	if (result.outcome != FLASHING_DONE)
		return result;

	uint8_t actual[MD5_DIGEST_SIZE];
	start_verify();
	result = patching_process_blocks(flash, direction, true, total, actual, progress);
	if (result.outcome == FLASHING_DONE && memcmp(expected, actual, sizeof(actual)) != 0)
		result.outcome = FLASHING_MD5_MISMATCH;
	return result;
}
