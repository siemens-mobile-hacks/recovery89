#include <pmb887x.h>
#include <string.h>

#include "bsp-image.h"
#include "elf.h"
#include "fat.h"
#include "ffs.h"
#include "launcher.h"
#include "reset.h"
#include "sd.h"
#include "sdram.h"
#include "watchdog.h"

_Static_assert(sizeof(struct ffs_memory) <= LAUNCHER_DATA_SIZE, "The FFS reader must fit into the data area");

extern uint8_t _launcher_bss_start[];
extern uint8_t _launcher_bss_end[];

static struct launcher_request launcher_request;
static fat_file_t launcher_fat_file;
static sieffs_file_t launcher_ffs_file;

static bool launcher_read_fat(void *file, uint32_t offset, void *buffer, uint32_t size) {
	return fat_read(file, offset, buffer, size);
}

static bool launcher_open(struct ffs_memory *memory, elf_reader_t *reader) {
	const char *path = launcher_request.path;
	if (launcher_request.drive == LAUNCHER_DRIVE_FFS) {
		*reader = (elf_reader_t) { .read = ffs_read_file, .context = &launcher_ffs_file };
		if (!ffs_mount(memory))
			return false;
		return sieffs_open(&memory->volume, path, SIEFFS_O_RDONLY, NULL, &launcher_ffs_file) == SIEFFS_OK;
	}

	sd_set_module_clock(launcher_request.card_clock_select, launcher_request.card_clock_hz);
	*reader = (elf_reader_t) { .read = launcher_read_fat, .context = &launcher_fat_file };
	return sd_init() == SD_STATUS_OK && fat_mount() && fat_open(path, &launcher_fat_file);
}

static bool launcher_load_file(const elf_reader_t *reader, uint32_t base, uint32_t limit, uint32_t *entry) {
	if (launcher_request.format == LAUNCHER_FORMAT_BSP_IMAGE)
		return bsp_image_load(reader, launcher_request.file_size, base, limit, entry);
	return elf_load(reader, base, limit, entry);
}

static bool launcher_load(uint32_t *entry) {
	uint32_t base = launcher_request.base;
	uint32_t sdram_size = sdram_configure(base);
	if (sdram_size <= LAUNCHER_DATA_SIZE)
		return false;

	uint32_t limit = base + sdram_size - LAUNCHER_DATA_SIZE;
	elf_reader_t reader;
	bool is_opened = launcher_open((struct ffs_memory *) limit, &reader);
	bool is_loaded = is_opened && launcher_load_file(&reader, base, limit, entry);
	sd_power_off();
	return is_loaded;
}

void __attribute__((noreturn)) launcher_main(const struct launcher_request *request) {
	memset(_launcher_bss_start, 0, _launcher_bss_end - _launcher_bss_start);
	launcher_request = *request;
	wdt_init();

	uint32_t entry;
	if (!launcher_load(&entry)) {
		watchdog_stop_pmic();
		reset_request_normal_mode();
		reset_execute_from_sram(launcher_request.boot_addrsel0);
	}

	wdt_serve();
	((void (*)(void)) entry)();
	while (true)
		wdt_serve();
}
