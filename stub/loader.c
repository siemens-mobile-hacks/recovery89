#include "loader.h"

#include "elf.h"
#include "fat.h"
#include "ffs.h"
#include "sd.h"

#define LOADER_CARD_PATH	"BOOT/RECOVERY.ELF"
#define LOADER_FFS_PATH		"/System/boot/recovery.elf"

static bool loader_read_fat(void *file, uint32_t offset, void *buffer, uint32_t size) {
	return fat_read(file, offset, buffer, size);
}

static bool loader_load_from_card(uint32_t base, uint32_t limit, uint32_t *entry) {
	if (sd_init() != SD_STATUS_OK || !fat_mount())
		return false;

	fat_file_t file;
	if (!fat_open(LOADER_CARD_PATH, &file))
		return false;
	elf_reader_t reader = { .read = loader_read_fat, .context = &file };
	return elf_load(&reader, base, limit, entry);
}

static bool loader_load_from_ffs(uint32_t base, uint32_t limit, uint32_t *entry) {
	static struct ffs_memory memory;
	static sieffs_file_t file;
	if (!ffs_mount(&memory))
		return false;
	if (sieffs_open(&memory.volume, LOADER_FFS_PATH, SIEFFS_O_RDONLY, NULL, &file) != SIEFFS_OK)
		return false;
	elf_reader_t reader = { .read = ffs_read_file, .context = &file };
	return elf_load(&reader, base, limit, entry);
}

bool loader_load_recovery(uint32_t base, uint32_t limit, uint32_t *entry) {
	if (loader_load_from_card(base, limit, entry))
		return true;
	sd_power_off();
	return loader_load_from_ffs(base, limit, entry);
}
