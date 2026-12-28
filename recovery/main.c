#include <pmb887x.h>
#include <pmic/D1094XX.h>
#include <usb-cdc-acm.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "backlight.h"
#include "board.h"
#include "boot.h"
#include "cache.h"
#include "chaos.h"
#include "bsp-image.h"
#include "bt-hci.h"
#include "bt-rfcomm.h"
#include "bt-sdp.h"
#include "elf.h"
#include "ffs-disk.h"
#include "ffs-volume.h"
#include "flash-disk.h"
#include "flashing.h"
#include "fullflash.h"
#include "keypad.h"
#include "launcher.h"
#include "lcd.h"
#include "multiboot.h"
#include "obex-files.h"
#include "obex-link.h"
#include "obex-server.h"
#include "pasic.h"
#include "patching.h"
#include "regions.h"
#include "reset.h"
#include "rtc.h"
#include "sd.h"
#include "sdram.h"
#include "serial-link.h"
#include "storage.h"
#include "ui.h"
#include "usb-link.h"
#include "vkp.h"
#include "watchdog.h"

#define EMERGENCY_MAX_FILES		128
#define EMERGENCY_PARENT_DIR	".."
#define EMERGENCY_MAX_LINES		16
#define EMERGENCY_POWER_OFF_MS	1000
#define EMERGENCY_PHASE4_SETTLE_MS	1
#define EMERGENCY_PHASE4_CONFIG		0x11
#define EMERGENCY_MAX_HEX_BYTES	16
#define EMERGENCY_MB			(1024 * 1024)
#define EMERGENCY_FAT_EPOCH_YEAR	1980
#define EMERGENCY_SDRAM_BASE	0xA8000000
#define EMERGENCY_EXTRAM_BASE	0xB0000000
#define EMERGENCY_DMAC_CHANNELS	8
#define EMERGENCY_BOOT_INI_MAX	4096
#define EMERGENCY_KEY_SCAN_MS	20
#define EMERGENCY_OBEX_CHUNK		256

enum emergency_menu_item {
	EMERGENCY_MENU_REBOOT,
	EMERGENCY_MENU_APPLY,
	EMERGENCY_MENU_BACKUP,
	EMERGENCY_MENU_PATCH,
	EMERGENCY_MENU_RUN_ELF,
	EMERGENCY_MENU_CHAOS,
	EMERGENCY_MENU_SERIAL_CHAOS,
	EMERGENCY_MENU_BLUETOOTH_CHAOS,
	EMERGENCY_MENU_FULLFLASH,
	EMERGENCY_MENU_STORAGE,
	EMERGENCY_MENU_OBEX,
	EMERGENCY_MENU_INFO,
	EMERGENCY_MENU_POWER_OFF,
};

typedef struct emergency_lines_t emergency_lines_t;

struct emergency_lines_t {
	char text[EMERGENCY_MAX_LINES][UI_LINE_SIZE];
	const char *pointers[EMERGENCY_MAX_LINES];
	uint32_t count;
};

static const char *const EMERGENCY_MENU_ITEMS[] = {
	[EMERGENCY_MENU_REBOOT] = "Reboot system now",
	[EMERGENCY_MENU_APPLY] = "Restore flash",
	[EMERGENCY_MENU_BACKUP] = "Backup flash",
	[EMERGENCY_MENU_PATCH] = "Apply patch (VKP)",
	[EMERGENCY_MENU_RUN_ELF] = "Run ELF",
	[EMERGENCY_MENU_CHAOS] = "Start V-Klay via USB",
	[EMERGENCY_MENU_SERIAL_CHAOS] = "Start V-Klay via serial",
	[EMERGENCY_MENU_BLUETOOTH_CHAOS] = "Start V-Klay via Bluetooth",
	[EMERGENCY_MENU_FULLFLASH] = "Mount Fullflash via USB",
	[EMERGENCY_MENU_STORAGE] = "Mount SD & FFS via USB",
	[EMERGENCY_MENU_OBEX] = "Share files via Bluetooth",
	[EMERGENCY_MENU_INFO] = "Phone info",
	[EMERGENCY_MENU_POWER_OFF] = "Power off",
};

static uint8_t emergency_hwid;
static pasic_t emergency_pasic;
static bool emergency_has_pasic;
static uint32_t emergency_boot_addrsel0;
static const struct chaos_link *emergency_chaos_link;
static storage_entry_t emergency_entries[EMERGENCY_MAX_FILES];
static storage_file_t emergency_file;
static region_t emergency_regions[REGION_MAX_COUNT];
static uint32_t emergency_region_count;
static region_t emergency_image_regions[REGION_MAX_COUNT];
static uint32_t emergency_image_region_count;
static multiboot_menu_t emergency_boot_menu = {
	.timeout_s = MULTIBOOT_DEFAULT_TIMEOUT_S,
	.backlight_timeout_s = BACKLIGHT_DEFAULT_TIMEOUT_S,
};

_Static_assert(STORAGE_PATH_MAX + 1 <= LAUNCHER_PATH_MAX,
	"A storage path and its FFS slash fit into a launcher request");

extern const uint8_t launcher_image_start[];
extern const uint8_t launcher_image_end[];

static void emergency_add_line(emergency_lines_t *lines, const char *format, ...) {
	if (lines->count == EMERGENCY_MAX_LINES)
		return;

	va_list arguments;
	va_start(arguments, format);
	vsnprintf(lines->text[lines->count], UI_LINE_SIZE, format, arguments);
	va_end(arguments);
	lines->pointers[lines->count] = lines->text[lines->count];
	lines->count++;
}

static void emergency_show_message(const char *title, const char *line1, const char *line2) {
	const char *lines[] = { line1, line2 };
	ui_show_text(title, lines, line2 ? 2 : 1);
}

static const char *emergency_get_model(void) {
	const char *model = board_get_model_name(emergency_hwid);
	return model ? model : "Phone";
}

static void emergency_update_header(void) {
	rtc_time_t time;
	char date[UI_LINE_SIZE];
	if (rtc_read_time(&time)) {
		snprintf(date, sizeof(date), "%04u-%02u-%02u %02u:%02u", time.year, time.month, time.day, time.hour,
			time.minute);
	} else {
		snprintf(date, sizeof(date), "No date");
	}
	ui_set_status(emergency_get_model(), date);
}

static bool emergency_read_phone(__attribute__((unused)) void *_context, uint32_t offset, void *buffer, uint32_t size) {
	const flashing_flash_t *flash = flashing_mount();
	if (!flash || offset > flash->size || size > flash->size - offset)
		return false;
	ui_animate_spinner();
	memcpy(buffer, (const void *) (flash->address + offset), size);
	return true;
}

static bool emergency_read_file(void *context, uint32_t offset, void *buffer, uint32_t size) {
	ui_animate_spinner();
	return storage_read(context, offset, buffer, size);
}

static void emergency_read_phone_info(bool with_keys, fullflash_info_t *info) {
	const flashing_flash_t *flash = flashing_mount();
	fullflash_reader_t reader = { .read = emergency_read_phone, .size = flash ? flash->size : 0 };
	fullflash_read_info(&reader, with_keys, info);

	uint8_t otp[FULLFLASH_OTP_IMEI_SIZE];
	if (flashing_read_otp(FLASHING_OTP_IMEI, otp, sizeof(otp)))
		fullflash_decode_otp_imei(otp, info->imei);
}

static void emergency_add_hex_line(emergency_lines_t *lines, const char *label, const uint8_t *data, uint32_t size) {
	char hex[2 * EMERGENCY_MAX_HEX_BYTES + 1];
	for (uint32_t i = 0; i < size && i < EMERGENCY_MAX_HEX_BYTES; i++)
		snprintf(hex + 2 * i, 3, "%02X", data[i]);
	emergency_add_line(lines, "%s\t%s", label, hex);
}

static void emergency_shutdown(void) {
	if (emergency_has_pasic) {
		pasic_restore_registers();
		pasic_extend_watchdog_timeout();
	}
	sd_power_off();
	watchdog_stop();
	cpu_enable_fiq(false);
	for (uint32_t irq = 0; irq < VIC_IRQ_COUNT; irq++)
		VIC_CON(irq) = 0;
	for (uint32_t channel = 0; channel < EMERGENCY_DMAC_CHANNELS; channel++)
		DMAC_CH_CONFIG(channel) = 0;
	DMAC_CONFIG = 0;
	DIF_CLC = MOD_CLC_DISR;
	MMCI_CLC = MOD_CLC_DISR;
	GPTU_CLC(GPTU0) = MOD_CLC_DISR;
	I2C_CLC = MOD_CLC_DISR;
	cache_disable();
	watchdog_stop_pmic();
}

static void __attribute__((noreturn)) emergency_reboot(void) {
	reset_request_normal_mode();
	emergency_shutdown();
	reset_execute_from_sram(emergency_boot_addrsel0);
}

static void emergency_enable_card_clock(void) {
	CGU_CON0 = (CGU_CON0 & ~CGU_CON0_PHASE4_CONFIG) | (EMERGENCY_PHASE4_CONFIG << CGU_CON0_PHASE4_CONFIG_SHIFT);
	CGU_OSC |= CGU_OSC_PHASE4_POWER_UP | CGU_OSC_PHASE4_BYPASS_N;
	stopwatch_msleep_wd(EMERGENCY_PHASE4_SETTLE_MS);
	uint32_t phase4_hz = cpu_get_phase_freq(4);
	if (phase4_hz != 0)
		sd_set_module_clock(CGU_CON3_MMCI_CLKSEL_PHASE4, phase4_hz);
}

static const char *emergency_get_card_type_name(enum sd_card_type type) {
	switch (type) {
		case SD_CARD_SDSC:
			return "SDSC";
		case SD_CARD_SDHC:
			return "SDHC/SDXC";
		case SD_CARD_MMC:
			return "MMC";
	}
	return "-";
}

static void emergency_add_card_info(emergency_lines_t *lines) {
	emergency_enable_card_clock();
	if (sd_init() != SD_STATUS_OK) {
		emergency_add_line(lines, "Card\tnot found");
		return;
	}
	emergency_add_line(lines, "Card\t%s, %lu MHz", emergency_get_card_type_name(sd_get_card_type()),
		sd_get_bus_clock() / 1000000);

	storage_info_t info;
	if (storage_mount(STORAGE_DRIVE_CARD, false) && storage_get_info(&info)) {
		emergency_add_line(lines, "FS\t%s, %lu MB, %lu MB free", info.is_exfat ? "exFAT" : "FAT",
			info.total_mb, info.free_mb);
	} else {
		emergency_add_line(lines, "FS\tnot found");
	}
	sd_power_off();
}

static void emergency_show_info(void) {
	emergency_lines_t lines = { .count = 0 };
	const flashing_flash_t *flash = flashing_mount();
	fullflash_info_t info;

	ui_show_spinner();
	emergency_read_phone_info(true, &info);
	emergency_add_line(&lines, "Board\t%s (HWID %02X)", emergency_get_model(), emergency_hwid);
	emergency_add_line(&lines, "LCD\t%s", lcd_get_panel_name());
	if (emergency_has_pasic) {
		emergency_add_line(&lines, "PMIC\tfamily %u rev %u", emergency_pasic.family, emergency_pasic.revision);
	} else {
		emergency_add_line(&lines, "PMIC\tnot found");
	}
	emergency_add_line(&lines, "RAM\t%lu MB", sdram_get_size() >> 20);
	for (uint32_t i = 0; i < flash_get_chip_count(); i++) {
		const flash_chip_t *chip = flash_get_chip(i);
		emergency_add_line(&lines, "Flash\tCS%lu, %04X:%04X, %lu MB", chip->cs, chip->die->vid, chip->die->pid[0],
			chip->size >> 20);
	}
	if (!flash)
		emergency_add_line(&lines, "Flash\tnot found");
	emergency_add_card_info(&lines);
	emergency_add_line(&lines, "Model\t%s", info.model[0] != 0 ? info.model : "-");
	emergency_add_line(&lines, "IMEI\t%s", info.imei[0] != 0 ? info.imei : "-");

	uint8_t otp_esn[FULLFLASH_OTP_ESN_SIZE];
	char esn[FULLFLASH_ESN_LENGTH + 1] = "-";
	if (flashing_read_otp(FLASHING_OTP_ESN, otp_esn, sizeof(otp_esn)))
		fullflash_decode_otp_esn(otp_esn, esn);
	emergency_add_line(&lines, "ESN\t%s", esn);
	if (info.has_skey) {
		uint32_t skey = info.skey[0] | (info.skey[1] << 8) | (info.skey[2] << 16) | ((uint32_t) info.skey[3] << 24);
		emergency_add_line(&lines, "SKEY\t%08lu", skey);
	} else {
		emergency_add_line(&lines, "SKEY\t-");
	}
	if (info.has_hash) {
		emergency_add_hex_line(&lines, "HASH", info.hash, sizeof(info.hash));
	} else {
		emergency_add_line(&lines, "HASH\t-");
	}
	if (info.has_bkey) {
		emergency_add_hex_line(&lines, "BKEY", info.bkey, sizeof(info.bkey));
	} else {
		emergency_add_line(&lines, "BKEY\t-");
	}
	emergency_add_line(&lines, "Boot\tbootcore %u.%u, firmware %s", info.bootcore_major, info.bootcore_minor,
		boot_find_firmware() ? "ok" : "missing");
	ui_show_text("Phone info", lines.pointers, lines.count);
}

static bool emergency_open_card(enum sd_status status, bool is_writable) {
	switch (status) {
		case SD_STATUS_OK:
			break;
		case SD_STATUS_NO_CARD:
			emergency_show_message("SD card", "No card found.", NULL);
			return false;
		case SD_STATUS_UNSUPPORTED:
			emergency_show_message("SD card", "Unsupported card.", NULL);
			return false;
		case SD_STATUS_IO_ERROR:
			emergency_show_message("SD card", "Card I/O error.", NULL);
			return false;
	}
	if (!storage_mount(STORAGE_DRIVE_CARD, is_writable)) {
		sd_power_off();
		emergency_show_message("SD card", "No FAT or exFAT partition.", NULL);
		return false;
	}
	return true;
}

static bool emergency_open_ffs(bool is_writable) {
	ui_show_spinner();
	if (storage_mount(STORAGE_DRIVE_FFS, is_writable))
		return true;
	emergency_show_message("Phone memory", "Cannot mount the FFS.", NULL);
	return false;
}

static bool emergency_open_storage(const char *title, bool is_writable) {
	static const char *const DRIVES[] = {
		[STORAGE_DRIVE_CARD] = "Memory card",
		[STORAGE_DRIVE_FFS] = "Phone memory",
	};
	ui_show_spinner();
	emergency_enable_card_clock();
	enum sd_status status = sd_init();
	if (status == SD_STATUS_NO_CARD) {
		sd_power_off();
		return emergency_open_ffs(is_writable);
	}
	switch (ui_menu(title, DRIVES, ARRAY_SIZE(DRIVES), STORAGE_DRIVE_CARD)) {
		case STORAGE_DRIVE_CARD:
			return emergency_open_card(status, is_writable);
		case STORAGE_DRIVE_FFS:
			sd_power_off();
			return emergency_open_ffs(is_writable);
	}
	sd_power_off();
	return false;
}

static const flashing_flash_t *emergency_prepare_storage(const char *title, bool is_writable) {
	const flashing_flash_t *flash = flashing_mount();
	if (!flash) {
		emergency_show_message("Flash", "Flash chip not detected.", NULL);
		return NULL;
	}
	if (!emergency_open_storage(title, is_writable))
		return NULL;
	fullflash_reader_t reader = { .read = emergency_read_phone, .size = flash->size };
	emergency_region_count = regions_scan(flash, &reader, emergency_regions);
	return flash;
}

static void emergency_format_region(char *line, const region_t *region) {
	if ((region->size & (EMERGENCY_MB - 1)) == 0) {
		snprintf(line, UI_LINE_SIZE, "%s\t%lu MB", region->name, region->size >> 20);
	} else {
		snprintf(line, UI_LINE_SIZE, "%s\t%lu KB", region->name, region->size >> 10);
	}
}

static bool emergency_show_progress(uint32_t address, uint32_t done, uint32_t total) {
	if (ui_is_cancel_pressed())
		return false;
	ui_progress_update(address, done, total);
	return true;
}

static void emergency_leave_dir(char *path) {
	char *slash = strrchr(path, '/');
	if (slash) {
		*slash = 0;
	} else {
		path[0] = 0;
	}
}

static storage_file_t *emergency_select_file(const char *extensions) {
	static char labels[EMERGENCY_MAX_FILES + 1][UI_LINE_SIZE];
	const char *items[EMERGENCY_MAX_FILES + 1];
	char path[STORAGE_PATH_MAX] = "";

	while (true) {
		ui_show_spinner();
		uint32_t count = storage_list(path, extensions, emergency_entries, EMERGENCY_MAX_FILES);
		bool is_root = path[0] == 0;
		uint32_t first = is_root ? 0 : 1;
		if (!is_root) {
			snprintf(labels[0], sizeof(labels[0]), "%s", EMERGENCY_PARENT_DIR);
			items[0] = labels[0];
		}
		for (uint32_t i = 0; i < count; i++) {
			const storage_entry_t *entry = &emergency_entries[i];
			snprintf(labels[first + i], sizeof(labels[0]), "%s%s", entry->name, entry->is_directory ? "/" : "");
			items[first + i] = labels[first + i];
		}

		char title[UI_LINE_SIZE];
		snprintf(title, sizeof(title), "/%s", path);
		uint32_t item_count = first + count;
		if (item_count == 0) {
			char line[UI_LINE_SIZE];
			snprintf(line, sizeof(line), "No %s files or folders.", extensions);
			emergency_show_message(title, line, NULL);
			return NULL;
		}
		uint32_t selected = ui_menu(title, items, item_count, 0);

		bool is_parent = selected == UI_MENU_CANCELLED || selected < first;
		if (is_parent && is_root)
			return NULL;
		if (is_parent) {
			emergency_leave_dir(path);
			continue;
		}

		const storage_entry_t *entry = &emergency_entries[selected - first];
		if (entry->is_directory) {
			snprintf(path, sizeof(path), "%s", entry->path);
			continue;
		}
		if (!storage_open(entry, &emergency_file)) {
			emergency_show_message(title, "Cannot open the file.", NULL);
			return NULL;
		}
		return &emergency_file;
	}
}

static bool emergency_check_full_image(storage_file_t *file, bool *has_bootcore) {
	emergency_lines_t lines = { .count = 0 };
	fullflash_info_t image;
	fullflash_info_t phone;
	fullflash_reader_t image_reader = { .read = emergency_read_file, .context = file, .size = storage_get_size(file) };

	ui_progress_start("Restore", "Reading image info...", false);
	fullflash_read_info(&image_reader, false, &image);
	emergency_read_phone_info(false, &phone);

	const char *board_model = board_get_model_name(emergency_hwid);
	emergency_add_line(&lines, "Image\t%s, IMEI %s", image.model[0] != 0 ? image.model : "-",
		image.imei[0] != 0 ? image.imei : "-");
	emergency_add_line(&lines, "Phone\t%s, IMEI %s", board_model ? board_model : phone.model,
		phone.imei[0] != 0 ? phone.imei : "-");
	if (board_model && strcmp(image.model, board_model) != 0)
		emergency_add_line(&lines, "WARNING: other phone model!");
	if (image.imei[0] != 0 && phone.imei[0] != 0 && strcmp(image.imei, phone.imei) != 0)
		emergency_add_line(&lines, "WARNING: other phone's IMEI!");
	if (!image.has_bootcore)
		emergency_add_line(&lines, "No bootcore in the image.");
	*has_bootcore = image.has_bootcore;
	return ui_confirm(file->name, lines.pointers, lines.count, "Continue");
}

static const region_t *emergency_find_region_by_name(const region_t *regions, uint32_t count, const char *name) {
	for (uint32_t i = 0; i < count; i++) {
		if (strcmp(regions[i].name, name) == 0)
			return &regions[i];
	}
	return NULL;
}

static bool emergency_check_image_region(const region_t *region) {
	if (regions_find(emergency_image_regions, emergency_image_region_count, region))
		return true;

	emergency_lines_t lines = { .count = 0 };
	const region_t *image_region =
		emergency_find_region_by_name(emergency_image_regions, emergency_image_region_count, region->name);
	emergency_add_line(&lines, "The image has another layout.");
	emergency_add_line(&lines, "Phone\t%s at %08lX, %lu KB", region->name, FLASH_BASE + region->start,
		region->size >> 10);
	if (image_region) {
		emergency_add_line(&lines, "Image\t%s at %08lX, %lu KB", image_region->name,
			FLASH_BASE + image_region->start, image_region->size >> 10);
	} else {
		emergency_add_line(&lines, "Image\tno %s", region->name);
	}
	ui_show_text("Cannot write region", lines.pointers, lines.count);
	return false;
}

static bool emergency_confirm_image_layout(void) {
	bool is_same = regions_is_same_layout(emergency_regions, emergency_region_count, emergency_image_regions,
		emergency_image_region_count);
	if (is_same)
		return true;

	const char *lines[] = { "The image has another region layout than the phone. The image layout replaces it." };
	return ui_confirm("Layout differs", lines, ARRAY_SIZE(lines), "Write");
}

static uint32_t emergency_plan_full_image(
	storage_file_t *file,
	const flashing_flash_t *flash,
	flashing_range_t *ranges
) {
	bool has_bootcore;
	if (!emergency_check_full_image(file, &has_bootcore))
		return 0;

	char labels[REGION_MAX_COUNT + 2][UI_LINE_SIZE];
	const char *pointers[REGION_MAX_COUNT + 2];
	const region_t *choices[REGION_MAX_COUNT + 2];
	uint32_t count = 0;

	strcpy(labels[count], "All except bootcore");
	choices[count++] = NULL;
	if (has_bootcore) {
		strcpy(labels[count], "Everything");
		choices[count++] = NULL;
	}
	for (uint32_t i = 0; i < emergency_region_count; i++) {
		if (i == REGION_INDEX_FULL || (i == REGION_INDEX_BOOTCORE && !has_bootcore))
			continue;
		emergency_format_region(labels[count], &emergency_regions[i]);
		choices[count++] = &emergency_regions[i];
	}
	for (uint32_t i = 0; i < count; i++)
		pointers[i] = labels[i];

	uint32_t selected = ui_menu("What to write", pointers, count, 0);
	if (selected == UI_MENU_CANCELLED)
		return 0;

	fullflash_reader_t image_reader = { .read = emergency_read_file, .context = file, .size = storage_get_size(file) };
	emergency_image_region_count = regions_scan(flash, &image_reader, emergency_image_regions);

	const region_t *bootcore = &emergency_regions[REGION_INDEX_BOOTCORE];
	if (choices[selected]) {
		if (!emergency_check_image_region(choices[selected]))
			return 0;
		ranges[0] = (flashing_range_t) {
			.flash_offset = choices[selected]->start,
			.file_offset = choices[selected]->start,
			.size = choices[selected]->size,
		};
		return 1;
	}
	if (!emergency_confirm_image_layout())
		return 0;
	ranges[0] = (flashing_range_t) {
		.flash_offset = bootcore->size,
		.file_offset = bootcore->size,
		.size = flash->size - bootcore->size,
	};
	if (selected == 0)
		return 1;
	ranges[1] = (flashing_range_t) { .flash_offset = 0, .file_offset = 0, .size = bootcore->size };
	return 2;
}

static bool emergency_is_named_after(const storage_file_t *file, const region_t *region) {
	uint32_t length = strlen(region->name);
	for (const char *start = file->name; *start != 0; start++) {
		if (start != file->name && start[-1] != '_')
			continue;
		if (strncmp(start, region->name, length) == 0 && (start[length] == '_' || start[length] == '.'))
			return true;
	}
	return false;
}

static bool emergency_is_region_file(storage_file_t *file, const region_t *region) {
	const flashing_flash_t *flash = flashing_mount();
	fullflash_reader_t reader = { .read = emergency_read_file, .context = file, .size = storage_get_size(file) };
	return storage_get_size(file) == region->size && regions_is_region_image(flash, &reader, region);
}

static const region_t *emergency_find_file_region(storage_file_t *file) {
	for (uint32_t i = REGION_INDEX_BOOTCORE; i < emergency_region_count; i++) {
		const region_t *region = &emergency_regions[i];
		if (emergency_is_named_after(file, region) && emergency_is_region_file(file, region))
			return region;
	}
	for (uint32_t i = REGION_INDEX_BOOTCORE; i < emergency_region_count; i++) {
		if (emergency_is_region_file(file, &emergency_regions[i]))
			return &emergency_regions[i];
	}
	return NULL;
}

static bool emergency_parse_address(const char *text, uint32_t *offset) {
	char *end;
	uint32_t address = strtoul(text, &end, 16);
	if (end == text || *end != 0)
		return false;
	*offset = address >= FLASH_BASE ? address - FLASH_BASE : address;
	return true;
}

static bool emergency_edit_address(
	storage_file_t *file,
	const flashing_flash_t *flash,
	const region_t *region,
	flashing_range_t *ranges
) {
	uint32_t size = storage_get_size(file);
	char text[sizeof("A0000000")];
	snprintf(text, sizeof(text), "%08lX", FLASH_BASE + region->start);
	char prompt[UI_LINE_SIZE];
	snprintf(prompt, sizeof(prompt), "Address for %lu bytes:", size);
	const char *prompt_lines[] = { prompt };

	while (ui_edit_text(file->name, prompt_lines, ARRAY_SIZE(prompt_lines), text, sizeof(text), UI_TEXT_HEX, NULL)) {
		uint32_t offset;
		if (!emergency_parse_address(text, &offset)) {
			emergency_show_message(file->name, "Enter a hex address.", NULL);
			continue;
		}
		if (offset >= flash->size || size > flash->size - offset) {
			emergency_show_message(file->name, "The file does not fit into the flash at this address.", NULL);
			continue;
		}

		emergency_lines_t lines = { .count = 0 };
		emergency_add_line(&lines, "Writes %08lX-%08lX, %lu bytes.", FLASH_BASE + offset,
			FLASH_BASE + offset + size - 1, size);
		bool is_inside_region = offset >= region->start && offset - region->start + size <= region->size;
		if (!is_inside_region)
			emergency_add_line(&lines, "This goes beyond %s!", region->name);
		if (offset < emergency_regions[REGION_INDEX_BOOTCORE].size)
			emergency_add_line(&lines, "This overwrites the bootcore!");
		if (ui_confirm(file->name, lines.pointers, lines.count, "Continue")) {
			ranges[0] = (flashing_range_t) { .flash_offset = offset, .file_offset = 0, .size = size };
			return true;
		}
	}
	return false;
}

static uint32_t emergency_plan_address(
	storage_file_t *file,
	const flashing_flash_t *flash,
	const region_t *preferred,
	flashing_range_t *ranges
) {
	if (storage_get_size(file) == 0) {
		emergency_show_message(file->name, "The file is empty.", NULL);
		return 0;
	}

	char labels[REGION_MAX_COUNT][UI_LINE_SIZE];
	const char *pointers[REGION_MAX_COUNT];
	const region_t *choices[REGION_MAX_COUNT];
	uint32_t count = 0;
	uint32_t selected = 0;
	for (uint32_t i = REGION_INDEX_BOOTCORE; i < emergency_region_count; i++) {
		const region_t *region = &emergency_regions[i];
		if (!preferred && region->start == REGION_FIRMWARE_START)
			preferred = region;
		if (region == preferred)
			selected = count;
		snprintf(labels[count], UI_LINE_SIZE, "%s\t%08lX", region->name, FLASH_BASE + region->start);
		pointers[count] = labels[count];
		choices[count++] = region;
	}

	while (true) {
		selected = ui_menu("Write to", pointers, count, selected);
		if (selected == UI_MENU_CANCELLED)
			return 0;
		if (emergency_edit_address(file, flash, choices[selected], ranges))
			return 1;
	}
}

static uint32_t emergency_plan_region_file(
	storage_file_t *file,
	const flashing_flash_t *flash,
	flashing_range_t *ranges
) {
	const region_t *region = emergency_find_file_region(file);
	if (!region)
		return emergency_plan_address(file, flash, NULL, ranges);

	emergency_lines_t lines = { .count = 0 };
	emergency_add_line(&lines, "Region file for %s at %08lX, %lu KB.", region->name, FLASH_BASE + region->start,
		region->size >> 10);
	if (region == &emergency_regions[REGION_INDEX_BOOTCORE])
		emergency_add_line(&lines, "This overwrites the bootcore!");
	switch (ui_choose(file->name, lines.pointers, lines.count, "Continue", "Address")) {
		case UI_CHOICE_LEFT:
			ranges[0] = (flashing_range_t) { .flash_offset = region->start, .file_offset = 0, .size = region->size };
			return 1;
		case UI_CHOICE_OK:
			return emergency_plan_address(file, flash, region, ranges);
		case UI_CHOICE_BACK:
			break;
	}
	return 0;
}

static const char *emergency_get_flash_status_name(nor_status_t status) {
	switch (status) {
		case NOR_STATUS_LOCKED:
			return "block is locked";
		case NOR_STATUS_VPP_LOW:
			return "programming voltage is low";
		case NOR_STATUS_PROGRAM_FAILED:
			return "program failed";
		case NOR_STATUS_ERASE_FAILED:
			return "erase failed";
		case NOR_STATUS_TIMEOUT:
			return "timeout";
		case NOR_STATUS_NOT_BLANK:
			return "not blank";
		case NOR_STATUS_MISMATCH:
			return "verify mismatch";
		default:
			return "failed";
	}
}

static void emergency_start_flash_verification(void) {
	ui_progress_start("Verify", "Checking flash MD5", false);
}

static void emergency_show_flashing_result(const char *title, const flashing_result_t *result) {
	char line[UI_LINE_SIZE];
	switch (result->outcome) {
		case FLASHING_DONE:
			emergency_show_message(title, "Done.", "MD5 verified.");
			break;
		case FLASHING_CANCELLED:
			snprintf(line, sizeof(line), "Stopped before %08lX.", result->flash.address);
			emergency_show_message("Cancelled", line, "The flash is written partly.");
			break;
		case FLASHING_MD5_MISMATCH:
			emergency_show_message("Verification failed", "Flash MD5 mismatch.", NULL);
			break;
		case FLASHING_VERIFY_FAILED:
			emergency_show_message("Verification failed", "Cannot read back the flash.", NULL);
			break;
		case FLASHING_VERIFY_CANCELLED:
			emergency_show_message("Cancelled", "Writing finished. MD5 verification was cancelled.", NULL);
			break;
		case FLASHING_FAILED:
			snprintf(line, sizeof(line), "Error at %08lX:", result->flash.address);
			emergency_show_message("Writing failed", line, emergency_get_flash_status_name(result->flash.status));
			break;
	}
}

static bool emergency_refuse_ffs_overwrite(const flashing_range_t *ranges, uint32_t count) {
	if (storage_get_drive() != STORAGE_DRIVE_FFS)
		return false;
	for (uint32_t i = 0; i < count; i++) {
		if (ffs_volume_overlaps(FLASH_BASE + ranges[i].flash_offset, ranges[i].size)) {
			emergency_show_message("Phone memory", "The image would overwrite the FFS it is stored on.", NULL);
			return true;
		}
	}
	return false;
}

static void emergency_apply_image(void) {
	const flashing_flash_t *flash = emergency_prepare_storage(EMERGENCY_MENU_ITEMS[EMERGENCY_MENU_APPLY], false);
	if (!flash)
		return;

	storage_file_t *file = emergency_select_file(".bin");
	flashing_range_t ranges[2];
	uint32_t range_count = 0;
	if (file && storage_get_size(file) == flash->size) {
		range_count = emergency_plan_full_image(file, flash, ranges);
	} else if (file) {
		range_count = emergency_plan_region_file(file, flash, ranges);
	}
	if (emergency_refuse_ffs_overwrite(ranges, range_count))
		range_count = 0;

	bool is_card = storage_get_drive() == STORAGE_DRIVE_CARD;
	const char *warning[] = {
		is_card ? "Do not remove the battery or the card while writing." : "Do not remove the battery while writing.",
	};
	if (range_count == 0 || !ui_confirm(file->name, warning, ARRAY_SIZE(warning), "Write")) {
		if (file)
			storage_close(file);
		storage_unmount();
		return;
	}

	char operation[UI_LINE_SIZE];
	snprintf(operation, sizeof(operation), "Writing %s", file->name);
	ui_progress_start("Restore", operation, true);
	flashing_result_t result = flashing_write(file, ranges, range_count, emergency_show_progress);
	storage_close(file);
	storage_unmount();
	fullflash_reader_t reader = { .read = emergency_read_phone, .size = flash->size };
	for (uint32_t i = 0; i < range_count && result.outcome == FLASHING_DONE; i++) {
		emergency_start_flash_verification();
		result.outcome = flashing_verify_md5(&reader, ranges[i].flash_offset, &ranges[i], emergency_show_progress);
	}
	emergency_show_flashing_result("Restore", &result);
}

static void emergency_make_backup_name(const region_t *region, const char *imei, char *name) {
	rtc_time_t now;
	if (!rtc_read_time(&now))
		now = (rtc_time_t) { .year = EMERGENCY_FAT_EPOCH_YEAR, .month = 1, .day = 1 };
	snprintf(name, STORAGE_NAME_MAX, "%s_%s_%s_%04u%02u%02u_%02u%02u%02u.bin", emergency_get_model(), region->name, imei,
		now.year, now.month, now.day, now.hour, now.minute, now.second);
}

static enum flashing_outcome emergency_backup_region(
	const region_t *region,
	const char *imei,
	uint32_t index,
	uint32_t count
) {
	char name[STORAGE_NAME_MAX];
	char operation[UI_LINE_SIZE];

	emergency_make_backup_name(region, imei, name);
	snprintf(operation, sizeof(operation), "(%lu/%lu) %s/%s", index + 1, count, STORAGE_BACKUP_DIR, name);
	ui_progress_start("Backup", operation, false);
	if (!storage_create(STORAGE_BACKUP_DIR, name, &emergency_file))
		return FLASHING_FAILED;

	flashing_range_t range = { .flash_offset = region->start, .size = region->size };
	enum flashing_outcome outcome = flashing_backup(&emergency_file, &range, emergency_show_progress);
	if (outcome != FLASHING_DONE) {
		storage_close(&emergency_file);
	} else if (!storage_reopen_read(&emergency_file)) {
		outcome = FLASHING_VERIFY_FAILED;
	} else {
		ui_progress_start("Verify backup MD5", name, false);
		fullflash_reader_t reader = {
			.read = emergency_read_file,
			.context = &emergency_file,
			.size = storage_get_size(&emergency_file),
		};
		if (reader.size == range.size) {
			outcome = flashing_verify_md5(&reader, 0, &range, emergency_show_progress);
		} else {
			outcome = FLASHING_MD5_MISMATCH;
		}
		if (!storage_close(&emergency_file) && outcome == FLASHING_DONE)
			outcome = FLASHING_FAILED;
	}
	if (outcome != FLASHING_DONE && !storage_remove(&emergency_file))
		return FLASHING_FAILED;
	return outcome;
}

static bool emergency_refuse_ffs_backup(const bool *checked) {
	if (storage_get_drive() != STORAGE_DRIVE_FFS)
		return false;
	for (uint32_t i = 0; i < emergency_region_count; i++) {
		const region_t *region = &emergency_regions[i];
		if (checked[i] && ffs_volume_overlaps(FLASH_BASE + region->start, region->size)) {
			emergency_show_message("Phone memory", "Regions with the FFS cannot be backed up to the FFS.", NULL);
			return true;
		}
	}
	return false;
}

static void emergency_backup_flash(void) {
	const char *title = EMERGENCY_MENU_ITEMS[EMERGENCY_MENU_BACKUP];
	if (!emergency_prepare_storage(title, true))
		return;

	char labels[REGION_MAX_COUNT][UI_LINE_SIZE];
	const char *pointers[REGION_MAX_COUNT];
	bool checked[REGION_MAX_COUNT] = { false };
	for (uint32_t i = 0; i < emergency_region_count; i++) {
		emergency_format_region(labels[i], &emergency_regions[i]);
		pointers[i] = labels[i];
	}
	bool is_selected = ui_checklist(title, pointers, checked, emergency_region_count);
	if (!is_selected || emergency_refuse_ffs_backup(checked)) {
		storage_unmount();
		return;
	}

	uint32_t count = 0;
	for (uint32_t i = 0; i < emergency_region_count; i++)
		count += checked[i] ? 1 : 0;

	fullflash_info_t phone = { 0 };
	if (count != 0)
		emergency_read_phone_info(false, &phone);
	const char *imei = phone.imei[0] ? phone.imei : "UNKNOWN";

	emergency_lines_t lines = { .count = 0 };
	enum flashing_outcome outcome = FLASHING_DONE;
	for (uint32_t i = 0, index = 0; i < emergency_region_count && outcome == FLASHING_DONE; i++) {
		if (!checked[i])
			continue;
		outcome = emergency_backup_region(&emergency_regions[i], imei, index++, count);
		if (outcome == FLASHING_DONE)
			emergency_add_line(&lines, "%s saved (MD5 OK)", emergency_regions[i].name);
	}
	bool is_card = storage_get_drive() == STORAGE_DRIVE_CARD;
	storage_unmount();

	if (count == 0) {
		emergency_add_line(&lines, "No region selected.");
	} else if (outcome == FLASHING_CANCELLED || outcome == FLASHING_VERIFY_CANCELLED) {
		emergency_add_line(&lines, "Cancelled. Unverified backup removed.");
	} else if (outcome == FLASHING_MD5_MISMATCH) {
		emergency_add_line(&lines, "Backup MD5 mismatch. File removed.");
	} else if (outcome == FLASHING_VERIFY_FAILED) {
		emergency_add_line(&lines, "Cannot read back the backup.");
	} else if (outcome == FLASHING_FAILED) {
		emergency_add_line(&lines, "%s Check the backup file.", is_card ? "Card I/O error." : "FFS write error.");
	}
	ui_show_text("Backup", lines.pointers, lines.count);
}

static bool emergency_load_patch(storage_file_t *file, vkp_patch_t *patch) {
	vkp_reader_t reader = { .read = emergency_read_file, .context = file, .length = storage_get_size(file) };
	ui_show_spinner();
	if (vkp_parse(&reader, patch))
		return true;

	char line[UI_LINE_SIZE];
	snprintf(line, sizeof(line), "Line %lu: %s.", patch->error_line, vkp_get_error_name(patch->error));
	emergency_show_message(file->name, line, NULL);
	return false;
}

static bool emergency_choose_patch_direction(
	const char *name,
	const vkp_patch_t *patch,
	const patching_check_t *apply,
	const patching_check_t *revert,
	enum patching_direction *direction
) {
	emergency_lines_t lines = { .count = 0 };
	const char *action = NULL;
	if (apply->conflicts == 0 && apply->changes != 0) {
		emergency_add_line(&lines, UI_MARK_GOOD "The patch can be applied.");
		action = "Apply";
		*direction = PATCHING_APPLY;
	} else if (revert->conflicts == 0) {
		emergency_add_line(&lines, UI_MARK_GOOD "The patch is applied.");
		action = "Revert";
		*direction = PATCHING_REVERT;
	} else {
		emergency_add_line(&lines, UI_MARK_BAD "The patch cannot be applied.");
		emergency_add_line(&lines, UI_MARK_BAD "%lu writes do not match the flash, first at %08lX, line %lu.",
			apply->conflicts, apply->conflict_address, apply->conflict_line);
	}

	uint32_t bytes = 0;
	for (uint32_t i = 0; i < patch->count; i++)
		bytes += patch->writes[i].size;
	emergency_add_line(&lines, "");
	emergency_add_line(&lines, "Writes\t%lu, %lu bytes", patch->count, bytes);
	if (apply->is_bootcore_changed || revert->is_bootcore_changed)
		emergency_add_line(&lines, UI_MARK_BAD "The patch changes the bootcore!");
	return ui_choose(name, lines.pointers, lines.count, action, NULL) == UI_CHOICE_LEFT;
}

static bool emergency_confirm_patch(const char *name, const patching_check_t *check, enum patching_direction direction) {
	char line[UI_LINE_SIZE];
	bool is_apply = direction == PATCHING_APPLY;
	snprintf(line, sizeof(line), "%s changes %lu writes.", is_apply ? "Applying" : "Reverting", check->changes);
	const char *lines[] = { line, "Do not remove the battery while writing." };
	return ui_confirm(name, lines, ARRAY_SIZE(lines), is_apply ? "Apply" : "Revert");
}

static void emergency_run_patch(const char *name, const vkp_patch_t *patch) {
	patching_check_t apply;
	patching_check_t revert;
	patching_check(patch, PATCHING_APPLY, &apply);
	patching_check(patch, PATCHING_REVERT, &revert);

	enum patching_direction direction;
	if (!emergency_choose_patch_direction(name, patch, &apply, &revert, &direction))
		return;
	const patching_check_t *check = direction == PATCHING_APPLY ? &apply : &revert;
	if (!emergency_confirm_patch(name, check, direction))
		return;

	ui_progress_start(direction == PATCHING_APPLY ? "Apply patch" : "Revert patch", name, true);
	flashing_result_t result = patching_execute(patch, direction, emergency_show_progress,
		emergency_start_flash_verification);
	emergency_show_flashing_result(direction == PATCHING_APPLY ? "Apply patch" : "Revert patch", &result);
}

static void emergency_apply_patch(void) {
	if (!emergency_prepare_storage(EMERGENCY_MENU_ITEMS[EMERGENCY_MENU_PATCH], false))
		return;

	storage_file_t *file = emergency_select_file(".vkp");
	vkp_patch_t patch = { .count = 0 };
	bool is_loaded = file && emergency_load_patch(file, &patch);
	if (file)
		storage_close(file);
	storage_unmount();
	if (is_loaded && patching_prepare(&patch))
		emergency_run_patch(file->name, &patch);
	else if (is_loaded)
		emergency_show_message(file->name, "Not enough memory.", NULL);
	patching_release();
	vkp_free(&patch);
}

static bool emergency_get_program_span(
	const elf_reader_t *reader,
	uint32_t size,
	enum launcher_format *format,
	elf_span_t *span
) {
	struct bsp_image_header header;
	if (bsp_image_read_header(reader, size, &header)) {
		*format = LAUNCHER_FORMAT_BSP_IMAGE;
		*span = (elf_span_t) { .start = header.load_address, .end = header.load_address + size };
		return true;
	}
	*format = LAUNCHER_FORMAT_ELF;
	return elf_get_span(reader, span);
}

static uint32_t emergency_get_program_base(const elf_span_t *span) {
	if (!span->is_relocatable && span->start >= EMERGENCY_EXTRAM_BASE)
		return EMERGENCY_EXTRAM_BASE;
	return EMERGENCY_SDRAM_BASE;
}

static bool emergency_is_program_placeable(const elf_span_t *span, uint32_t base) {
	uint32_t limit = base + sdram_get_size() - LAUNCHER_DATA_SIZE;
	if (span->is_relocatable)
		return span->end - span->start <= limit - base;
	return span->start >= base && span->end <= limit;
}

static void emergency_start_program(storage_file_t *file) {
	ui_show_spinner();
	elf_reader_t reader = { .read = emergency_read_file, .context = file };
	uint32_t size = storage_get_size(file);
	enum launcher_format format;
	elf_span_t span;
	bool is_program = emergency_get_program_span(&reader, size, &format, &span);
	storage_close(file);
	enum storage_drive drive = storage_get_drive();
	storage_unmount();
	if (!is_program) {
		emergency_show_message(file->name, "Not an ARM ELF or a PMB8876 image.", NULL);
		return;
	}
	uint32_t base = emergency_get_program_base(&span);
	if (!emergency_is_program_placeable(&span, base)) {
		emergency_show_message(file->name, "The program does not fit into SDRAM.", NULL);
		return;
	}

	struct launcher_request request = {
		.base = base,
		.boot_addrsel0 = emergency_boot_addrsel0,
		.card_clock_select = CGU_CON3_MMCI_CLKSEL_PHASE4,
		.card_clock_hz = cpu_get_phase_freq(4),
		.drive = drive == STORAGE_DRIVE_FFS ? LAUNCHER_DRIVE_FFS : LAUNCHER_DRIVE_CARD,
		.format = format,
		.file_size = size,
	};
	snprintf(request.path, sizeof(request.path), "%s%s", drive == STORAGE_DRIVE_FFS ? "/" : "", file->path);
	emergency_shutdown();
	memcpy((void *) LAUNCHER_ADDRESS, launcher_image_start, launcher_image_end - launcher_image_start);
	((void (*)(const struct launcher_request *)) LAUNCHER_ADDRESS)(&request);
}

static void emergency_run_elf(void) {
	if (!emergency_open_storage(EMERGENCY_MENU_ITEMS[EMERGENCY_MENU_RUN_ELF], false))
		return;
	storage_file_t *file = emergency_select_file(".elf/.img");
	if (!file) {
		storage_unmount();
		return;
	}
	emergency_start_program(file);
}

static bool emergency_mount_drive(enum storage_drive drive) {
	if (drive == STORAGE_DRIVE_FFS)
		return storage_mount(STORAGE_DRIVE_FFS, false);

	emergency_enable_card_clock();
	if (sd_init() == SD_STATUS_OK && storage_mount(STORAGE_DRIVE_CARD, false))
		return true;
	sd_power_off();
	return false;
}

static void emergency_run_boot_entry(const multiboot_entry_t *entry) {
	ui_show_spinner();
	if (!emergency_mount_drive(entry->drive)) {
		emergency_show_message(entry->name, "Cannot open the disk.", NULL);
		return;
	}
	if (!storage_open_path(entry->path, &emergency_file)) {
		storage_unmount();
		emergency_show_message(entry->name, "Cannot open the file:", entry->path);
		return;
	}
	emergency_start_program(&emergency_file);
}

static void emergency_read_boot_ini(enum storage_drive drive, const char *path) {
	static char text[EMERGENCY_BOOT_INI_MAX];
	if (!emergency_mount_drive(drive))
		return;
	if (storage_open_path(path, &emergency_file)) {
		uint32_t size = MIN(storage_get_size(&emergency_file), sizeof(text));
		if (storage_read(&emergency_file, 0, text, size))
			multiboot_parse(&emergency_boot_menu, text, size, drive);
		storage_close(&emergency_file);
	}
	storage_unmount();
}

static void emergency_show_boot_menu(void) {
	const char *items[MULTIBOOT_MAX_ENTRIES + 1];
	uint32_t recovery_index = emergency_boot_menu.count;
	for (uint32_t i = 0; i < emergency_boot_menu.count; i++)
		items[i] = emergency_boot_menu.entries[i].name;
	items[recovery_index] = "Emergency Recovery";

	uint32_t selected = multiboot_get_default(&emergency_boot_menu);
	uint32_t timeout_s = emergency_boot_menu.timeout_s;
	while (true) {
		emergency_update_header();
		uint32_t index = ui_menu_countdown("Boot menu", items, recovery_index + 1, selected, timeout_s);
		if (index == UI_MENU_CANCELLED || index == recovery_index)
			return;
		selected = index;
		timeout_s = 0;
		emergency_run_boot_entry(&emergency_boot_menu.entries[index]);
	}
}

static void emergency_power_off(void) {
	if (emergency_has_pasic)
		pasic_power_off();
	stopwatch_msleep_wd(EMERGENCY_POWER_OFF_MS);
	emergency_show_message("Power off", "PMIC did not power off.", NULL);
}


static void emergency_chaos_progress(void) {
	static stopwatch_t updated;
	ui_animate_spinner();
	if (stopwatch_elapsed_ms(updated) < 200)
		return;
	updated = stopwatch_get();
	const char *operation = "Waiting for BSL (AT)";
	switch (chaos_progress.command) {
		case CHAOS_BSL:
			operation = "Receiving BSL loader";
			break;
		case CHAOS_HELLO:
			operation = "Waiting for Chaos";
			break;
		case CHAOS_PING:
			operation = "Connected";
			break;
		case CHAOS_INFO:
			operation = "Phone information";
			break;
		case CHAOS_READ:
			operation = "Reading";
			break;
		case CHAOS_CRC:
			operation = "Calculating CRC";
			break;
		case CHAOS_TEST:
			operation = "Checking empty range";
			break;
		case CHAOS_FLASH:
			operation = "Writing";
			break;
	}
	emergency_lines_t lines = { 0 };
	bool connected = emergency_chaos_link->is_ready();
	emergency_add_line(&lines, "%s", connected ? operation : "Waiting for connection");
	if (emergency_chaos_link == &chaos_serial_link)
		emergency_add_line(&lines, "Port  %lu bps", serial_link_baud_rate);
	if (emergency_chaos_link == &chaos_bluetooth_link && !connected) {
		emergency_add_line(&lines, "Name  %s Recovery", emergency_get_model());
		emergency_add_line(&lines, "PIN  %s", bt_hci_pin);
	}
	if (connected && chaos_progress.length) {
		if (chaos_progress.command != CHAOS_BSL && chaos_progress.command != CHAOS_HELLO)
			emergency_add_line(&lines, "Address  %08lX", chaos_progress.address);
		const char *bytes = lcd_get_width() < UI_LARGE_SCREEN_WIDTH ? "%lu / %lu B" : "Bytes  %lu / %lu";
		emergency_add_line(&lines, bytes, chaos_progress.transferred, chaos_progress.length);
		if (chaos_progress.elapsed_ms) {
			uint32_t rate = (uint64_t) chaos_progress.transferred * 1000 / chaos_progress.elapsed_ms;
			emergency_add_line(&lines, "Speed  %lu KiB/s", rate / 1024);
		}
	}
	ui_activity_update(lines.pointers, lines.count);
}

static struct flash_writer *emergency_create_flash_writer(void) {
	struct flash_writer *writer = malloc(sizeof(*writer));
	if (writer)
		writer->program = flash_block_write;
	return writer;
}

static bool emergency_keep_pin_request(void) {
	bt_hci_poll();
	return bt_hci_pin_requested;
}

static void emergency_enter_bt_pin(const char *title) {
	char pin[BT_HCI_PIN_MAX + 1] = "";
	char hint[UI_LINE_SIZE];
	snprintf(hint, sizeof(hint), "Enter the computer's PIN, or OK for %s.", bt_hci_pin);
	const char *lines[] = { "Pairing request.", hint };
	bool is_entered =
		ui_edit_text(title, lines, ARRAY_SIZE(lines), pin, sizeof(pin), UI_TEXT_DIGITS, emergency_keep_pin_request);
	bt_hci_reply_pin(!is_entered ? NULL : pin[0] ? pin : bt_hci_pin);
	ui_softkeys_t keys = { .right = "Back" };
	ui_activity_start(title, &keys, NULL, 0);
}

static void emergency_run_chaos(const struct chaos_link *link) {
	flashing_mount();
	struct flash_writer *writer = emergency_create_flash_writer();
	emergency_chaos_link = link;
	chaos_start(link, emergency_chaos_progress, writer);
	stopwatch_t scan = stopwatch_get();
	while (chaos_poll()) {
		if (stopwatch_elapsed_ms(scan) < EMERGENCY_KEY_SCAN_MS)
			continue;
		if (bt_hci_pin_requested)
			emergency_enter_bt_pin(EMERGENCY_MENU_ITEMS[EMERGENCY_MENU_BLUETOOTH_CHAOS]);
		if (ui_is_cancel_pressed())
			break;
		emergency_chaos_progress();
		scan = stopwatch_get();
	}
	free(writer);
}

static void emergency_start_serial_chaos(void) {
	ui_softkeys_t keys = { .right = "Back" };
	const char *waiting[] = { "Starting serial port..." };
	ui_activity_start(EMERGENCY_MENU_ITEMS[EMERGENCY_MENU_SERIAL_CHAOS], &keys, waiting, ARRAY_SIZE(waiting));
	serial_link_start();
	emergency_run_chaos(&chaos_serial_link);
	serial_link_stop();
}

static void emergency_start_bluetooth_chaos(void) {
	const char *title = EMERGENCY_MENU_ITEMS[EMERGENCY_MENU_BLUETOOTH_CHAOS];
	ui_softkeys_t keys = { .right = "Back" };
	const char *waiting[] = { "Starting Bluetooth..." };
	ui_activity_start(title, &keys, waiting, ARRAY_SIZE(waiting));
	char name[UI_LINE_SIZE];
	snprintf(name, sizeof(name), "%s Recovery", emergency_get_model());
	bt_sdp_offer_file_transfer(false);
	if (!emergency_has_pasic || !bt_hci_start(name)) {
		emergency_show_message(title, "Bluetooth did not start.", NULL);
		return;
	}
	emergency_run_chaos(&chaos_bluetooth_link);
	bt_hci_stop();
}

static void emergency_obex_progress(void) {
	static const char *const ACTIVITIES[] = {
		[OBEX_SERVER_IDLE] = "Connected",
		[OBEX_SERVER_LISTING] = "Listing",
		[OBEX_SERVER_SENDING] = "Sending",
		[OBEX_SERVER_RECEIVING] = "Receiving",
	};
	ui_animate_spinner();
	emergency_lines_t lines = { 0 };
	const struct obex_server_status *status = &obex_server_status;
	if (!bt_rfcomm_is_connected()) {
		emergency_add_line(&lines, "Waiting for connection");
		emergency_add_line(&lines, "Name  %s Recovery", emergency_get_model());
		emergency_add_line(&lines, "PIN  %s", bt_hci_pin);
		ui_activity_update(lines.pointers, lines.count);
		return;
	}
	emergency_add_line(&lines, "%s", ACTIVITIES[status->activity]);
	if (status->activity != OBEX_SERVER_IDLE) {
		emergency_add_line(&lines, "%s", status->name);
		if (status->total)
			emergency_add_line(&lines, "%lu / %lu B", status->done, status->total);
		else
			emergency_add_line(&lines, "%lu B", status->done);
	}
	ui_activity_update(lines.pointers, lines.count);
}

static void emergency_serve_obex(const char *model) {
	bool is_connected = false;
	stopwatch_t scan = stopwatch_get();
	while (true) {
		uint8_t data[EMERGENCY_OBEX_CHUNK];
		uint32_t length = bt_rfcomm_read(data, sizeof(data));
		if (bt_rfcomm_poll_disconnect())
			is_connected = false;
		if (!is_connected && bt_rfcomm_is_connected()) {
			bool has_commands = bt_rfcomm_get_channel() == BT_SDP_SERIAL_PORT_CHANNEL;
			is_connected = obex_link_start(has_commands, model, bt_rfcomm_write);
		}
		if (is_connected) {
			obex_link_receive(data, length);
			obex_link_poll();
		}
		if (stopwatch_elapsed_ms(scan) < EMERGENCY_KEY_SCAN_MS)
			continue;
		if (bt_hci_pin_requested)
			emergency_enter_bt_pin(EMERGENCY_MENU_ITEMS[EMERGENCY_MENU_OBEX]);
		if (ui_is_cancel_pressed())
			break;
		emergency_obex_progress();
		scan = stopwatch_get();
	}
	obex_link_stop();
}

static void emergency_share_files(void) {
	const char *title = EMERGENCY_MENU_ITEMS[EMERGENCY_MENU_OBEX];
	ui_softkeys_t keys = { .right = "Back" };
	const char *waiting[] = { "Starting Bluetooth..." };
	ui_activity_start(title, &keys, waiting, ARRAY_SIZE(waiting));
	emergency_enable_card_clock();
	bool has_card = sd_init() == SD_STATUS_OK;
	if (!obex_files_mount(has_card)) {
		sd_power_off();
		emergency_show_message(title, "No memory card and no phone memory.", NULL);
		return;
	}
	char name[UI_LINE_SIZE];
	snprintf(name, sizeof(name), "%s Recovery", emergency_get_model());
	bt_sdp_offer_file_transfer(true);
	if (emergency_has_pasic && bt_hci_start(name)) {
		emergency_serve_obex(emergency_get_model());
		bt_hci_stop();
	} else {
		emergency_show_message(title, "Bluetooth did not start.", NULL);
	}
	obex_files_unmount();
	sd_power_off();
}

static void emergency_usb(enum emergency_menu_item item) {
	const char *title = EMERGENCY_MENU_ITEMS[item];
	bool write_bootcore = false;
	if (item == EMERGENCY_MENU_FULLFLASH) {
		const char *options[] = { "Enable write to Bootcore" };
		if (!ui_checklist(title, options, &write_bootcore, ARRAY_SIZE(options)))
			return;
	}
	ui_softkeys_t keys = { .right = "Back" };
	const char *waiting[] = { "Connecting to USB..." };
	ui_activity_start(title, &keys, waiting, ARRAY_SIZE(waiting));
	uint32_t clock_source = CGU_CON2 & CGU_CON2_CLK48M_CLKSEL;
	uint32_t divider = CGU_CON3 & CGU_CON3_CLK48M_CLKDIV;
	emergency_enable_card_clock();
	if (cpu_get_phase_freq(4) != 96000000) {
		emergency_show_message(title, "USB requires a 48 MHz clock.", NULL);
		return;
	}
	struct flash_writer *writer = NULL;
	if (item != EMERGENCY_MENU_STORAGE) {
		writer = emergency_create_flash_writer();
		if (!writer) {
			emergency_show_message(title, "Not enough memory.", NULL);
			return;
		}
	}
	CGU_CON2 = (CGU_CON2 & ~CGU_CON2_CLK48M_CLKSEL) | CGU_CON2_CLK48M_CLKSEL_PHASE4;
	CGU_CON3 = (CGU_CON3 & ~CGU_CON3_CLK48M_CLKDIV) | CGU_CON3_CLK48M_CLKDIV_DIV2;

	const flashing_flash_t *flash = flashing_mount();
	fullflash_info_t phone;
	emergency_read_phone_info(false, &phone);
	const char *model = emergency_get_model();
	const char *function = "V-Klay";
	char product[32];
	char sd_name[17];
	char ffs_name[12];
	struct msc_disk disks[2];
	uint8_t count = 0;
	if (item == EMERGENCY_MENU_STORAGE) {
		function = "SD & FFS";
		f_mount(NULL, "0:", 0);
		uint32_t sectors = sd_init() == SD_STATUS_OK ? sd_get_sector_count() : 0;
		snprintf(sd_name, sizeof(sd_name), "%s SDCARD", model);
		snprintf(ffs_name, sizeof(ffs_name), "%s FFS", model);
		disks[count++] = (struct msc_disk) {
			.name = sd_name, .sectors = sectors, .read = sd_read_blocks, .write = sd_write_blocks,
		};
		disks[count++] = ffs_disk_init(BOARD_FFS_LAYOUT, flash_block_write, ffs_name);
	} else if (item == EMERGENCY_MENU_FULLFLASH) {
		function = "Fullflash";
		fullflash_reader_t reader = { .read = emergency_read_phone, .size = flash ? flash->size : 0 };
		struct flash_disk_config config = {
			.label = model,
			.regions = emergency_regions,
			.region_count = flash ? regions_scan(flash, &reader, emergency_regions) : 0,
			.writer = writer,
			.write_bootcore = write_bootcore,
		};
		disks[count++] = flash_disk_init(&config);
	} else {
		emergency_chaos_link = &chaos_usb_link;
		chaos_start(&chaos_usb_link, emergency_chaos_progress, writer);
		usb_cdc_set_status(&chaos_progress, sizeof(chaos_progress));
	}
	snprintf(product, sizeof(product), "%s %s", model, function);
	struct usb_identity identity = {
		.manufacturer = "BenQ-Siemens",
		.product = product,
		.serial = phone.imei[0] ? phone.imei : NULL,
	};
	usb_set_identity(&identity);
	if (item == EMERGENCY_MENU_FULLFLASH)
		disks[0].name = product;
	if (count)
		msc_start(disks, count);
	uint8_t supply;
	bool saved_supply = i2c_smbus_read_byte(D1094XX_I2C_ADDR, D1094XX_SUPPLY_ENABLE_2, &supply);
	uint32_t serial_pin = GPIO_PIN(GPIO_SERIAL_EN);
	bool started = usb_link_start(count, ui_animate_spinner);
	bool disks_shown = false;
	stopwatch_t scan = stopwatch_get();
	while (started) {
		if (count && !disks_shown && usb_link_configured) {
			emergency_lines_t lines = { 0 };
			for (uint32_t i = 0; i < count; i++) {
				const char *status = disks[i].write ? "Read/write" : "Read only";
				emergency_add_line(&lines, "%s  %s", disks[i].name, disks[i].sectors ? status : "No media");
			}
			if (item == EMERGENCY_MENU_FULLFLASH) {
				const char *bootcore = write_bootcore ? UI_MARK_BAD "Bootcore writable" : "Bootcore protected";
				emergency_add_line(&lines, "%s", bootcore);
			}
			emergency_add_line(&lines, "Eject before leaving.");
			ui_activity_update(lines.pointers, lines.count);
			disks_shown = true;
		}
		if (count) {
			msc_poll();
		} else if (!chaos_poll()) {
			break;
		}
		if (stopwatch_elapsed_ms(scan) >= EMERGENCY_KEY_SCAN_MS) {
			if (ui_is_cancel_pressed()) {
				bool synced = true;
				for (uint32_t i = 0; i < count; i++) {
					if (disks[i].sync && !disks[i].sync())
						synced = false;
				}
				if (synced)
					break;
				const char *error[] = { "Sync failed.", "Discard pending changes?" };
				if (ui_confirm(title, error, ARRAY_SIZE(error), "Discard"))
					break;
				const char *retry[] = { "Check the disk on the host.", "Press Back to retry." };
				ui_activity_start(title, &keys, retry, ARRAY_SIZE(retry));
			}
			if (count) {
				ui_animate_spinner();
			} else {
				emergency_chaos_progress();
			}
			scan = stopwatch_get();
		}
	}
	usb_link_stop();
	usb_set_identity(NULL);
	free(writer);
	GPIO_PIN(GPIO_SERIAL_EN) = serial_pin;
	if (saved_supply)
		i2c_smbus_write_byte(D1094XX_I2C_ADDR, D1094XX_SUPPLY_ENABLE_2, supply);
	CGU_CON2 = (CGU_CON2 & ~CGU_CON2_CLK48M_CLKSEL) | clock_source;
	CGU_CON3 = (CGU_CON3 & ~CGU_CON3_CLK48M_CLKDIV) | divider;
	if (item == EMERGENCY_MENU_STORAGE) {
		ffs_disk_stop();
		sd_power_off();
	}
	if (!started)
		emergency_show_message(title, "USB connection failed.", NULL);
}

int main(void) {
	if ((STM_CLC & MOD_CLC_RMC) == 0)
		STM_CLC = 1 << MOD_CLC_RMC_SHIFT;
	emergency_boot_addrsel0 = EBU_ADDRSEL(0);
	cache_enable();
	watchdog_start();

	gpio_init_output(GPIO_LED_FL_EN, GPIO_OS_NONE, GPIO_PS_MANUAL, false, GPIO_PPEN_PUSHPULL, GPIO_PDPU_NONE,
		GPIO_ENAQ_OFF);
	gpio_init_output(GPIO_LED_FL_TRIG, GPIO_OS_NONE, GPIO_PS_MANUAL, false, GPIO_PPEN_PUSHPULL, GPIO_PDPU_NONE,
		GPIO_ENAQ_OFF);
	emergency_hwid = board_read_hwid();
	emergency_has_pasic = pasic_init(&emergency_pasic, emergency_hwid);
	if (!lcd_init(emergency_hwid))
		emergency_reboot();
	if (emergency_has_pasic)
		backlight_start(&emergency_pasic);
	keypad_configure();
	ui_init();

	ui_show_spinner();
	emergency_read_boot_ini(STORAGE_DRIVE_CARD, MULTIBOOT_CARD_INI);
	emergency_read_boot_ini(STORAGE_DRIVE_FFS, MULTIBOOT_FFS_INI);
	backlight_set_timeout(emergency_boot_menu.backlight_timeout_s);
	if (emergency_boot_menu.count != 0)
		emergency_show_boot_menu();

	const char *items[ARRAY_SIZE(EMERGENCY_MENU_ITEMS) + MULTIBOOT_MAX_ENTRIES];
	uint32_t first_boot_entry = EMERGENCY_MENU_REBOOT + 1;
	uint32_t count = 0;
	items[count++] = EMERGENCY_MENU_ITEMS[EMERGENCY_MENU_REBOOT];
	for (uint32_t i = 0; i < emergency_boot_menu.count; i++)
		items[count++] = emergency_boot_menu.entries[i].name;
	for (uint32_t i = first_boot_entry; i < ARRAY_SIZE(EMERGENCY_MENU_ITEMS); i++)
		items[count++] = EMERGENCY_MENU_ITEMS[i];

	uint32_t selected = EMERGENCY_MENU_APPLY + emergency_boot_menu.count;
	while (true) {
		emergency_update_header();
		uint32_t index = ui_menu("Emergency Recovery", items, count, selected);
		if (index == UI_MENU_CANCELLED)
			continue;
		selected = index;

		if (index >= first_boot_entry && index < first_boot_entry + emergency_boot_menu.count) {
			emergency_run_boot_entry(&emergency_boot_menu.entries[index - first_boot_entry]);
			continue;
		}
		uint32_t item = index < first_boot_entry ? index : index - emergency_boot_menu.count;
		switch ((enum emergency_menu_item) item) {
			case EMERGENCY_MENU_REBOOT:
				emergency_reboot();
				break;
			case EMERGENCY_MENU_APPLY:
				emergency_apply_image();
				break;
			case EMERGENCY_MENU_BACKUP:
				emergency_backup_flash();
				break;
			case EMERGENCY_MENU_PATCH:
				emergency_apply_patch();
				break;
			case EMERGENCY_MENU_RUN_ELF:
				emergency_run_elf();
				break;
			case EMERGENCY_MENU_SERIAL_CHAOS:
				emergency_start_serial_chaos();
				break;
			case EMERGENCY_MENU_BLUETOOTH_CHAOS:
				emergency_start_bluetooth_chaos();
				break;
			case EMERGENCY_MENU_OBEX:
				emergency_share_files();
				break;
			case EMERGENCY_MENU_CHAOS:
			case EMERGENCY_MENU_FULLFLASH:
			case EMERGENCY_MENU_STORAGE:
				emergency_usb(item);
				break;
			case EMERGENCY_MENU_INFO:
				emergency_show_info();
				break;
			case EMERGENCY_MENU_POWER_OFF:
				emergency_power_off();
				break;
		}
	}
}
