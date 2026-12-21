#include <string.h>

#include "test.h"
#include "multiboot.h"

static const char BOOT_INI[] =
	"; comment\r\n"
	"timeout = 12\r\n"
	"backlight_timeout = 45\r\n"
	"default = second\r\n"
	"[Linux]\r\n"
	"elf = /boot/linux.elf\r\n"
	"timeout = 1\r\n"
	"\r\n"
	"[No file]\n"
	"name = ignored\n"
	"[Second]\n"
	"  ELF=System\\boot\\second.elf  \n"
	"elf = boot/override.elf\n"
	"[]\n"
	"elf = orphan.elf\n"
	"[Third]\n"
	"img = third.img";

void run_tests(void) {
	multiboot_menu_t menu = { .timeout_s = MULTIBOOT_DEFAULT_TIMEOUT_S, .backlight_timeout_s = 30 };
	multiboot_parse(&menu, BOOT_INI, strlen(BOOT_INI), STORAGE_DRIVE_FFS);
	test_check("sections with an elf key become entries", menu.count == 3);
	test_check("leading slash and CRLF are dropped",
		!strcmp(menu.entries[0].name, "Linux") && !strcmp(menu.entries[0].path, "boot/linux.elf"));
	test_check("the last elf key of a section wins",
		!strcmp(menu.entries[1].name, "Second") && !strcmp(menu.entries[1].path, "boot/override.elf"));
	test_check("img names a program like elf, and the last line needs no newline",
		!strcmp(menu.entries[2].name, "Third") && !strcmp(menu.entries[2].path, "third.img"));
	test_check("entries keep the drive of their boot.ini", menu.entries[2].drive == STORAGE_DRIVE_FFS);
	test_check("only keys before the first section set the timeout", menu.timeout_s == 12);
	test_check("backlight_timeout sets the backlight timeout", menu.backlight_timeout_s == 45);
	test_check("default names a section regardless of case", multiboot_get_default(&menu) == 1);

	static const char SECOND_INI[] =
		"timeout = 0\nbacklight_timeout = 0\ndefault = Missing\n[A]\nelf=\\System\\boot\\a.elf\n";
	multiboot_parse(&menu, SECOND_INI, strlen(SECOND_INI), STORAGE_DRIVE_CARD);
	test_check("a second boot.ini appends its entries", menu.count == 4 && menu.entries[3].drive == STORAGE_DRIVE_CARD);
	test_check("backslashes become slashes", !strcmp(menu.entries[3].path, "System/boot/a.elf"));
	test_check("a later boot.ini overrides the timeout", menu.timeout_s == 0);
	test_check("a later boot.ini overrides the backlight timeout", menu.backlight_timeout_s == 0);
	test_check("an unknown default selects the first entry", multiboot_get_default(&menu) == 0);

	static const char BAD_TIMEOUT[] = "timeout = 5s\ntimeout = 3601\ntimeout =\nbacklight_timeout = 1m\n";
	multiboot_parse(&menu, BAD_TIMEOUT, strlen(BAD_TIMEOUT), STORAGE_DRIVE_CARD);
	test_check("an invalid timeout is ignored", menu.timeout_s == 0 && menu.backlight_timeout_s == 0);

	menu.count = MULTIBOOT_MAX_ENTRIES - 1;
	multiboot_parse(&menu, BOOT_INI, strlen(BOOT_INI), STORAGE_DRIVE_CARD);
	test_check("parsing stops at the entry limit",
		menu.count == MULTIBOOT_MAX_ENTRIES && !strcmp(menu.entries[MULTIBOOT_MAX_ENTRIES - 1].name, "Linux"));
}
