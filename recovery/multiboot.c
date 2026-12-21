#include "multiboot.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

static const char *multiboot_skip_space(const char *start, const char *end) {
	while (start < end && (*start == ' ' || *start == '\t'))
		start++;
	return start;
}

static const char *multiboot_trim_end(const char *start, const char *end) {
	while (end > start && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r'))
		end--;
	return end;
}

static bool multiboot_is_key(const char *start, const char *end, const char *key) {
	size_t length = strlen(key);
	return (size_t) (end - start) == length && strncasecmp(start, key, length) == 0;
}

static void multiboot_set_seconds(uint32_t *result, const char *start, const char *end) {
	if (start == end)
		return;
	uint32_t seconds = 0;
	for (const char *digit = start; digit < end; digit++) {
		if (*digit < '0' || *digit > '9')
			return;
		seconds = seconds * 10 + (*digit - '0');
		if (seconds > MULTIBOOT_MAX_TIMEOUT_S)
			return;
	}
	*result = seconds;
}

static void multiboot_set_option(
	multiboot_menu_t *menu,
	const char *key,
	const char *key_end,
	const char *value,
	const char *value_end
) {
	if (multiboot_is_key(key, key_end, "default")) {
		snprintf(menu->default_name, sizeof(menu->default_name), "%.*s", (int) (value_end - value), value);
	} else if (multiboot_is_key(key, key_end, "timeout")) {
		multiboot_set_seconds(&menu->timeout_s, value, value_end);
	} else if (multiboot_is_key(key, key_end, "backlight_timeout")) {
		multiboot_set_seconds(&menu->backlight_timeout_s, value, value_end);
	}
}

static void multiboot_set_path(multiboot_menu_t *menu, multiboot_entry_t *entry, const char *path, const char *end) {
	while (path < end && (*path == '/' || *path == '\\'))
		path++;
	if (path == end)
		return;
	snprintf(entry->path, sizeof(entry->path), "%.*s", (int) (end - path), path);
	for (char *character = entry->path; *character != 0; character++) {
		if (*character == '\\')
			*character = '/';
	}
	if (entry == &menu->entries[menu->count])
		menu->count++;
}

void multiboot_parse(multiboot_menu_t *menu, const char *text, uint32_t size, enum storage_drive drive) {
	const char *end = text + size;
	bool is_global = true;
	multiboot_entry_t *entry = NULL;
	for (const char *line = text; line < end;) {
		const char *line_end = memchr(line, '\n', end - line);
		if (!line_end)
			line_end = end;
		const char *start = multiboot_skip_space(line, line_end);
		const char *stop = multiboot_trim_end(start, line_end);
		line = line_end + 1;

		if (start == stop || *start == ';' || *start == '#')
			continue;
		if (*start == '[') {
			const char *close = memchr(start, ']', stop - start);
			bool has_name = close && close > start + 1;
			is_global = false;
			entry = has_name && menu->count < MULTIBOOT_MAX_ENTRIES ? &menu->entries[menu->count] : NULL;
			if (entry) {
				snprintf(entry->name, sizeof(entry->name), "%.*s", (int) (close - start - 1), start + 1);
				entry->path[0] = 0;
				entry->drive = drive;
			}
			continue;
		}

		const char *equals = memchr(start, '=', stop - start);
		if (!equals)
			continue;
		const char *key_end = multiboot_trim_end(start, equals);
		const char *value = multiboot_skip_space(equals + 1, stop);
		bool is_program = multiboot_is_key(start, key_end, "elf") || multiboot_is_key(start, key_end, "img");
		if (is_global) {
			multiboot_set_option(menu, start, key_end, value, stop);
		} else if (entry && is_program) {
			multiboot_set_path(menu, entry, value, stop);
		}
	}
}

uint32_t multiboot_get_default(const multiboot_menu_t *menu) {
	for (uint32_t i = 0; i < menu->count; i++) {
		if (strcasecmp(menu->entries[i].name, menu->default_name) == 0)
			return i;
	}
	return 0;
}
