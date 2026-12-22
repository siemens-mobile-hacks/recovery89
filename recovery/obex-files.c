#include "obex-files.h"

#include <pmb887x.h>
#include <stdio.h>
#include <string.h>

#include "board.h"
#include "ffs-volume.h"
#include "flashing.h"

#define OBEX_FILES_CARD_DRIVE	"0:"
#define OBEX_FILES_PIECE_SIZE	4096

struct obex_files_root_name {
	enum obex_files_root root;
	const char *name;
};

static const struct obex_files_root_name OBEX_FILES_ROOTS[] = {
	{ OBEX_FILES_CARD, "SD" },
	{ OBEX_FILES_FFS, "FFS" },
};

static FATFS obex_files_card;
static bool obex_files_has_card;
static bool obex_files_has_ffs;
static uint8_t obex_files_piece[OBEX_FILES_PIECE_SIZE];
static char obex_files_path[OBEX_FILES_PATH_MAX + sizeof(OBEX_FILES_CARD_DRIVE)];

static bool obex_files_is_mounted(enum obex_files_root root) {
	return root == OBEX_FILES_TOP || (root == OBEX_FILES_CARD ? obex_files_has_card : obex_files_has_ffs);
}

static bool obex_files_resolve(const char *path, enum obex_files_root *root, const char **rest) {
	if (path[0] != '/')
		return false;
	if (path[1] == 0) {
		*root = OBEX_FILES_TOP;
		*rest = path;
		return true;
	}
	for (uint32_t i = 0; i < ARRAY_SIZE(OBEX_FILES_ROOTS); i++) {
		uint32_t length = strlen(OBEX_FILES_ROOTS[i].name);
		if (strncmp(&path[1], OBEX_FILES_ROOTS[i].name, length) != 0)
			continue;
		const char *tail = &path[1 + length];
		if (*tail != 0 && *tail != '/')
			continue;
		*root = OBEX_FILES_ROOTS[i].root;
		*rest = *tail == 0 ? "/" : tail;
		return obex_files_is_mounted(*root);
	}
	return false;
}

static const char *obex_files_card_path(const char *rest) {
	snprintf(obex_files_path, sizeof(obex_files_path), "%s%s", OBEX_FILES_CARD_DRIVE, rest);
	return obex_files_path;
}

bool obex_files_mount(bool has_card) {
	obex_files_has_card = has_card && f_mount(&obex_files_card, OBEX_FILES_CARD_DRIVE, 1) == FR_OK;
	obex_files_has_ffs = flashing_mount() && ffs_volume_mount(BOARD_FFS_LAYOUT, flash_block_write) &&
		ffs_partitions[0].flash.nblocks != 0;
	if (!obex_files_has_ffs)
		ffs_volume_release();
	return obex_files_has_card || obex_files_has_ffs;
}

void obex_files_unmount(void) {
	if (obex_files_has_card)
		f_mount(NULL, OBEX_FILES_CARD_DRIVE, 0);
	if (obex_files_has_ffs)
		ffs_volume_unmount();
	obex_files_has_card = false;
	obex_files_has_ffs = false;
}

static bool obex_files_list_top(obex_files_visit_t visit, void *context) {
	for (uint32_t i = 0; i < ARRAY_SIZE(OBEX_FILES_ROOTS); i++) {
		obex_files_entry_t entry = { .name = OBEX_FILES_ROOTS[i].name, .is_directory = true };
		if (obex_files_is_mounted(OBEX_FILES_ROOTS[i].root) && !visit(context, &entry))
			return false;
	}
	return true;
}

static bool obex_files_list_card(const char *rest, obex_files_visit_t visit, void *context) {
	DIR dir;
	static FILINFO info;
	if (f_opendir(&dir, obex_files_card_path(rest)) != FR_OK)
		return false;
	bool is_listed = true;
	while (is_listed && f_readdir(&dir, &info) == FR_OK && info.fname[0] != 0) {
		obex_files_entry_t entry = {
			.name = info.fname,
			.size = info.fsize > UINT32_MAX ? UINT32_MAX : (uint32_t) info.fsize,
			.fat_time = ((uint32_t) info.fdate << 16) | info.ftime,
			.is_directory = (info.fattrib & AM_DIR) != 0,
		};
		is_listed = visit(context, &entry);
	}
	return f_closedir(&dir) == FR_OK && is_listed;
}

static bool obex_files_list_ffs(const char *rest, obex_files_visit_t visit, void *context) {
	static sieffs_dirent_t dirent;
	static sieffs_stat_t stat;
	static char path[OBEX_FILES_PATH_MAX];
	sieffs_dir_t dir;
	if (sieffs_opendir(&ffs_partitions[0].volume, rest, &dir))
		return false;
	bool is_listed = true;
	while (is_listed && sieffs_readdir(&dir, &dirent) == 1) {
		snprintf(path, sizeof(path), "%s%s%s", rest, rest[1] != 0 ? "/" : "", dirent.name);
		obex_files_entry_t entry = { .name = dirent.name, .size = dirent.size, .is_directory = dirent.is_dir };
		if (sieffs_stat(&ffs_partitions[0].volume, path, &stat) == SIEFFS_OK)
			entry.fat_time = stat.time;
		is_listed = visit(context, &entry);
	}
	return sieffs_closedir(&dir) == SIEFFS_OK && is_listed;
}

bool obex_files_list(const char *path, obex_files_visit_t visit, void *context) {
	enum obex_files_root root;
	const char *rest;
	if (!obex_files_resolve(path, &root, &rest))
		return false;
	if (root == OBEX_FILES_TOP)
		return obex_files_list_top(visit, context);
	if (root == OBEX_FILES_CARD)
		return obex_files_list_card(rest, visit, context);
	return obex_files_list_ffs(rest, visit, context);
}

enum obex_files_kind obex_files_stat(const char *path) {
	enum obex_files_root root;
	const char *rest;
	if (!obex_files_resolve(path, &root, &rest))
		return OBEX_FILES_MISSING;
	if (rest[1] == 0)
		return OBEX_FILES_DIRECTORY;
	if (root == OBEX_FILES_CARD) {
		static FILINFO info;
		if (f_stat(obex_files_card_path(rest), &info) != FR_OK)
			return OBEX_FILES_MISSING;
		return (info.fattrib & AM_DIR) ? OBEX_FILES_DIRECTORY : OBEX_FILES_FILE;
	}
	static sieffs_stat_t stat;
	if (sieffs_stat(&ffs_partitions[0].volume, rest, &stat) != SIEFFS_OK)
		return OBEX_FILES_MISSING;
	return (stat.attributes & SIEFFS_ATTR_DIR) ? OBEX_FILES_DIRECTORY : OBEX_FILES_FILE;
}

bool obex_files_mkdir(const char *path) {
	enum obex_files_root root;
	const char *rest;
	if (!obex_files_resolve(path, &root, &rest) || root == OBEX_FILES_TOP)
		return false;
	if (root == OBEX_FILES_CARD)
		return f_mkdir(obex_files_card_path(rest)) == FR_OK;
	return sieffs_mkdir(&ffs_partitions[0].volume, rest) == SIEFFS_OK && ffs_volume_commit();
}

bool obex_files_remove(const char *path) {
	enum obex_files_root root;
	const char *rest;
	if (!obex_files_resolve(path, &root, &rest) || rest[1] == 0)
		return false;
	if (root == OBEX_FILES_CARD)
		return f_unlink(obex_files_card_path(rest)) == FR_OK;
	sieffs_volume_t *volume = &ffs_partitions[0].volume;
	bool is_directory = obex_files_stat(path) == OBEX_FILES_DIRECTORY;
	int result = is_directory ? sieffs_rmdir(volume, rest) : sieffs_unlink(volume, rest);
	return result == SIEFFS_OK && ffs_volume_commit();
}

bool obex_files_rename(const char *from, const char *to) {
	enum obex_files_root from_root;
	enum obex_files_root to_root;
	const char *from_rest;
	const char *to_rest;
	if (!obex_files_resolve(from, &from_root, &from_rest) || !obex_files_resolve(to, &to_root, &to_rest))
		return false;
	if (from_root != to_root || from_root == OBEX_FILES_TOP || from_rest[1] == 0 || to_rest[1] == 0)
		return false;
	if (from_root == OBEX_FILES_CARD)
		return f_rename(obex_files_card_path(from_rest), to_rest) == FR_OK;
	return sieffs_rename(&ffs_partitions[0].volume, from_rest, to_rest) == SIEFFS_OK && ffs_volume_commit();
}

bool obex_files_get_space(const char *path, uint32_t *total, uint32_t *available) {
	enum obex_files_root root;
	const char *rest;
	if (!obex_files_resolve(path, &root, &rest) || root == OBEX_FILES_TOP)
		return false;
	if (root == OBEX_FILES_FFS) {
		sieffs_statvfs(&ffs_partitions[0].volume, total, available);
		return true;
	}
	DWORD free_clusters;
	FATFS *volume;
	if (f_getfree(OBEX_FILES_CARD_DRIVE, &free_clusters, &volume) != FR_OK)
		return false;
	uint64_t cluster_bytes = (uint64_t) volume->csize * FF_MAX_SS;
	*total = MIN((uint64_t) (volume->n_fatent - 2) * cluster_bytes, UINT32_MAX);
	*available = MIN((uint64_t) free_clusters * cluster_bytes, UINT32_MAX);
	return true;
}

bool obex_files_open(const char *path, obex_file_t *file) {
	const char *rest;
	if (!obex_files_resolve(path, &file->root, &rest) || file->root == OBEX_FILES_TOP)
		return false;
	if (file->root == OBEX_FILES_CARD) {
		if (f_open(&file->fil, obex_files_card_path(rest), FA_READ) != FR_OK)
			return false;
		file->size = f_size(&file->fil) > UINT32_MAX ? UINT32_MAX : (uint32_t) f_size(&file->fil);
		return true;
	}
	if (sieffs_open(&ffs_partitions[0].volume, rest, SIEFFS_O_RDONLY, NULL, &file->ffs) != SIEFFS_OK)
		return false;
	file->size = file->ffs.size;
	return true;
}

bool obex_files_create(const char *path, obex_file_t *file) {
	const char *rest;
	if (!obex_files_resolve(path, &file->root, &rest) || file->root == OBEX_FILES_TOP || rest[1] == 0)
		return false;
	file->size = 0;
	if (file->root == OBEX_FILES_CARD)
		return f_open(&file->fil, obex_files_card_path(rest), FA_WRITE | FA_CREATE_ALWAYS) == FR_OK;
	int flags = SIEFFS_O_WRONLY | SIEFFS_O_CREAT | SIEFFS_O_TRUNC;
	return sieffs_open(&ffs_partitions[0].volume, rest, flags, obex_files_piece, &file->ffs) == SIEFFS_OK;
}

bool obex_files_read(obex_file_t *file, void *data, uint32_t size, uint32_t *read) {
	if (file->root == OBEX_FILES_CARD) {
		UINT count;
		bool is_read = f_read(&file->fil, data, size, &count) == FR_OK;
		*read = count;
		return is_read;
	}
	int count = sieffs_read(&file->ffs, data, size);
	*read = count > 0 ? (uint32_t) count : 0;
	return count >= 0;
}

bool obex_files_write(obex_file_t *file, const void *data, uint32_t size) {
	file->size += size;
	if (file->root == OBEX_FILES_CARD) {
		UINT written;
		return f_write(&file->fil, data, size, &written) == FR_OK && written == size;
	}
	return sieffs_write(&file->ffs, data, size) == (int) size;
}

bool obex_files_close(obex_file_t *file) {
	if (file->root == OBEX_FILES_CARD)
		return f_close(&file->fil) == FR_OK;
	bool is_closed = sieffs_close(&file->ffs) == SIEFFS_OK;
	return ffs_volume_commit() && is_closed;
}
