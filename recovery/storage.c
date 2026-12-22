#include "storage.h"

#include <pmb887x.h>
#include <string.h>
#include <stdlib.h>
#include <strings.h>

#include "board.h"
#include "ffs-volume.h"
#include "flashing.h"
#include "sd.h"

#define STORAGE_FFS_PATH_MAX	(STORAGE_PATH_MAX + 1)
#define STORAGE_HIDDEN_ATTRIBUTES	(SIEFFS_ATTR_HIDDEN | SIEFFS_ATTR_SYSTEM)

_Static_assert(AM_HID == SIEFFS_ATTR_HIDDEN && AM_SYS == SIEFFS_ATTR_SYSTEM && AM_DIR == SIEFFS_ATTR_DIR,
	"FAT and FFS attribute bits");

static FATFS storage_volume;
static enum storage_drive storage_drive;
static uint8_t storage_piece[4096];

bool storage_mount(enum storage_drive drive, bool is_writable) {
	storage_drive = drive;
	if (drive == STORAGE_DRIVE_CARD)
		return f_mount(&storage_volume, "", 1) == FR_OK;
	if (!flashing_mount() || !ffs_volume_mount(BOARD_FFS_LAYOUT, is_writable ? flash_block_write : NULL))
		return false;
	if (ffs_partitions[0].flash.nblocks != 0)
		return true;
	ffs_volume_release();
	return false;
}

bool storage_unmount(void) {
	if (storage_drive == STORAGE_DRIVE_FFS)
		return ffs_volume_unmount();
	f_mount(NULL, "", 0);
	sd_power_off();
	return true;
}

enum storage_drive storage_get_drive(void) {
	return storage_drive;
}

bool storage_get_info(storage_info_t *info) {
	FATFS *volume;
	DWORD free_clusters;
	if (f_getfree("", &free_clusters, &volume) != FR_OK)
		return false;
	uint64_t cluster_bytes = (uint64_t) volume->csize * FF_MAX_SS;
	info->total_mb = (uint32_t) ((uint64_t) (volume->n_fatent - 2) * cluster_bytes >> 20);
	info->free_mb = (uint32_t) ((uint64_t) free_clusters * cluster_bytes >> 20);
	info->is_exfat = volume->fs_type == FS_EXFAT;
	return true;
}

static uint32_t storage_limit_size(FSIZE_t size) {
	return size > UINT32_MAX ? UINT32_MAX : (uint32_t) size;
}

static bool storage_has_extension(const char *name, const char *extensions) {
	uint32_t name_length = strlen(name);
	for (const char *extension = extensions; *extension != 0;) {
		uint32_t length = strcspn(extension, "/");
		if (name_length >= length && strncasecmp(name + name_length - length, extension, length) == 0)
			return true;
		extension += extension[length] == '/' ? length + 1 : length;
	}
	return false;
}

static int storage_compare_entries(const void *a, const void *b) {
	const storage_entry_t *first = a;
	const storage_entry_t *second = b;
	if (first->is_directory != second->is_directory)
		return first->is_directory ? -1 : 1;
	return strcasecmp(first->name, second->name);
}

static bool storage_add_entry(
	storage_entry_t *entry,
	const char *dir,
	const char *name,
	uint32_t attributes,
	uint32_t size,
	const char *extensions
) {
	bool is_hidden = (attributes & STORAGE_HIDDEN_ATTRIBUTES) != 0;
	bool is_directory = (attributes & AM_DIR) != 0;
	if (is_hidden || (!is_directory && !storage_has_extension(name, extensions)))
		return false;

	snprintf(entry->name, sizeof(entry->name), "%s", name);
	snprintf(entry->path, sizeof(entry->path), "%s%s%s", dir, dir[0] != 0 ? "/" : "", name);
	entry->size = size;
	entry->is_directory = is_directory;
	return true;
}

static uint32_t storage_list_card(
	const char *dir,
	const char *extensions,
	storage_entry_t *entries,
	uint32_t max_entries
) {
	DIR handle;
	FILINFO info;
	uint32_t count = 0;
	if (f_opendir(&handle, dir) != FR_OK)
		return 0;
	while (count < max_entries && f_readdir(&handle, &info) == FR_OK && info.fname[0] != 0) {
		uint32_t size = storage_limit_size(info.fsize);
		if (storage_add_entry(&entries[count], dir, info.fname, info.fattrib, size, extensions))
			count++;
	}
	f_closedir(&handle);
	return count;
}

static uint32_t storage_list_ffs(
	const char *dir,
	const char *extensions,
	storage_entry_t *entries,
	uint32_t max_entries
) {
	static sieffs_dirent_t entry;
	char path[STORAGE_FFS_PATH_MAX];
	sieffs_dir_t handle;
	uint32_t count = 0;
	snprintf(path, sizeof(path), "/%s", dir);
	if (sieffs_opendir(&ffs_partitions[0].volume, path, &handle))
		return 0;
	while (count < max_entries && sieffs_readdir(&handle, &entry) == 1) {
		if (storage_add_entry(&entries[count], dir, entry.name, entry.attributes, entry.size, extensions))
			count++;
	}
	sieffs_closedir(&handle);
	return count;
}

uint32_t storage_list(const char *dir, const char *extensions, storage_entry_t *entries, uint32_t max_entries) {
	uint32_t count;
	if (storage_drive == STORAGE_DRIVE_CARD) {
		count = storage_list_card(dir, extensions, entries, max_entries);
	} else {
		count = storage_list_ffs(dir, extensions, entries, max_entries);
	}
	qsort(entries, count, sizeof(entries[0]), storage_compare_entries);
	return count;
}

static bool storage_open_read(storage_file_t *file) {
	if (storage_drive == STORAGE_DRIVE_CARD)
		return f_open(&file->fil, file->path, FA_READ) == FR_OK;

	char path[STORAGE_FFS_PATH_MAX];
	snprintf(path, sizeof(path), "/%s", file->path);
	return sieffs_open(&ffs_partitions[0].volume, path, SIEFFS_O_RDONLY, NULL, &file->ffs) == SIEFFS_OK;
}

bool storage_open(const storage_entry_t *entry, storage_file_t *file) {
	snprintf(file->path, sizeof(file->path), "%s", entry->path);
	snprintf(file->name, sizeof(file->name), "%s", entry->name);
	return storage_open_read(file);
}

bool storage_open_path(const char *path, storage_file_t *file) {
	const char *slash = strrchr(path, '/');
	snprintf(file->path, sizeof(file->path), "%s", path);
	snprintf(file->name, sizeof(file->name), "%s", slash ? slash + 1 : path);
	return storage_open_read(file);
}

uint32_t storage_get_size(storage_file_t *file) {
	if (storage_drive == STORAGE_DRIVE_CARD)
		return storage_limit_size(f_size(&file->fil));
	return file->ffs.size;
}

bool storage_read(storage_file_t *file, uint32_t offset, void *buffer, uint32_t size) {
	if (storage_drive == STORAGE_DRIVE_FFS) {
		if (sieffs_seek(&file->ffs, offset, SIEFFS_SEEK_SET) < 0)
			return false;
		return sieffs_read(&file->ffs, buffer, size) == (int) size;
	}

	UINT read;
	if (f_lseek(&file->fil, offset) != FR_OK || f_read(&file->fil, buffer, size, &read) != FR_OK)
		return false;
	return read == size;
}

static bool storage_create_ffs(const char *dir, storage_file_t *file) {
	char path[STORAGE_FFS_PATH_MAX];
	snprintf(path, sizeof(path), "/%s", dir);
	int made = sieffs_mkdir(&ffs_partitions[0].volume, path);
	if (made != SIEFFS_OK && made != SIEFFS_ERR_EXIST)
		return false;

	snprintf(path, sizeof(path), "/%s", file->path);
	int flags = SIEFFS_O_WRONLY | SIEFFS_O_CREAT | SIEFFS_O_EXCL;
	return sieffs_open(&ffs_partitions[0].volume, path, flags, storage_piece, &file->ffs) == SIEFFS_OK;
}

bool storage_create(const char *dir, const char *name, storage_file_t *file) {
	snprintf(file->path, sizeof(file->path), "%s/%s", dir, name);
	snprintf(file->name, sizeof(file->name), "%s", name);
	if (storage_drive == STORAGE_DRIVE_FFS)
		return storage_create_ffs(dir, file);

	FRESULT made = f_mkdir(dir);
	if (made != FR_OK && made != FR_EXIST)
		return false;
	return f_open(&file->fil, file->path, FA_WRITE | FA_CREATE_NEW) == FR_OK;
}

bool storage_write(storage_file_t *file, const void *data, uint32_t size) {
	if (storage_drive == STORAGE_DRIVE_FFS)
		return sieffs_write(&file->ffs, data, size) == (int) size;

	UINT written;
	return f_write(&file->fil, data, size, &written) == FR_OK && written == size;
}

bool storage_close(storage_file_t *file) {
	if (storage_drive == STORAGE_DRIVE_CARD)
		return f_close(&file->fil) == FR_OK;

	bool is_closed = sieffs_close(&file->ffs) == SIEFFS_OK;
	return ffs_volume_commit() && is_closed;
}

bool storage_reopen_read(storage_file_t *file) {
	if (!storage_close(file))
		return false;
	return storage_open_read(file);
}

bool storage_remove(storage_file_t *file) {
	if (storage_drive == STORAGE_DRIVE_CARD)
		return f_unlink(file->path) == FR_OK;

	char path[STORAGE_FFS_PATH_MAX];
	snprintf(path, sizeof(path), "/%s", file->path);
	return sieffs_unlink(&ffs_partitions[0].volume, path) == SIEFFS_OK && ffs_volume_commit();
}
