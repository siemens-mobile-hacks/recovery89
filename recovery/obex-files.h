#pragma once

#include <ff.h>
#include <sieffs.h>
#include <stdbool.h>
#include <stdint.h>

#define OBEX_FILES_PATH_MAX	256

enum obex_files_kind {
	OBEX_FILES_MISSING,
	OBEX_FILES_FILE,
	OBEX_FILES_DIRECTORY,
};

enum obex_files_root {
	OBEX_FILES_TOP,
	OBEX_FILES_CARD,
	OBEX_FILES_FFS,
};

typedef struct obex_files_entry_t obex_files_entry_t;
typedef struct obex_file_t obex_file_t;
typedef bool (*obex_files_visit_t)(void *context, const obex_files_entry_t *entry);

struct obex_files_entry_t {
	const char *name;
	uint32_t size;
	uint32_t fat_time;
	bool is_directory;
};

struct obex_file_t {
	enum obex_files_root root;
	union {
		FIL fil;
		sieffs_file_t ffs;
	};
	uint32_t size;
};

bool obex_files_mount(bool has_card);
void obex_files_unmount(void);
bool obex_files_list(const char *path, obex_files_visit_t visit, void *context);
enum obex_files_kind obex_files_stat(const char *path);
bool obex_files_mkdir(const char *path);
bool obex_files_remove(const char *path);
bool obex_files_rename(const char *from, const char *to);
bool obex_files_get_space(const char *path, uint32_t *total, uint32_t *available);
bool obex_files_open(const char *path, obex_file_t *file);
bool obex_files_create(const char *path, obex_file_t *file);
bool obex_files_read(obex_file_t *file, void *data, uint32_t size, uint32_t *read);
bool obex_files_write(obex_file_t *file, const void *data, uint32_t size);
bool obex_files_close(obex_file_t *file);
