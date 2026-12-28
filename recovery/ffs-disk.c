#include "ffs-disk.h"
#include "ffs-volume.h"
#include "fat-boot.h"

#include <ff.h>
#include <pmb887x.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define FAT16_EOC 0xFFF8
#define FFS_MAX_DEPTH 32
#define FFS_ATTRIBUTES (AM_RDO | AM_HID | AM_SYS | AM_ARC)
#define FFS_PREFIX "1:/FFS_0"
#define FFS_ROOT_LEN (sizeof(FFS_PREFIX) - 1)
#define FFS_MAX_SECTORS 131072
#define FFS_MAX_SLOTS UINT16_MAX
#define FFS_CLUSTER_SECTORS 4
#define FFS_MAX_FILES 4096
#define FFS_INITIAL_FILES 64

struct ffs_cluster {
	uint16_t file;
	uint16_t offset;
};

struct ffs_map {
	uint32_t count;
	uint16_t *files;
	struct ffs_cluster *clusters;
};

struct ffs_disk_state {
	struct ffs_map maps[2];
	uint32_t clusters;
	bool *directories;
	uint16_t *sector_map;
	uint32_t file_capacity;
	sieffs_file_t *handles;
	uint16_t *free_handles;
	bool *used_handles;
	bool *changed;
	bool *overwritten;
	uint32_t slot_capacity;
	uint8_t (*cache)[MSC_SECTOR_SIZE];
	uint16_t *free_slots;
	uint32_t *saved_sectors;
};

static struct ffs_disk_state *state;
static struct ffs_map *current;
static struct ffs_map *pending;
static uint32_t free_slots;
static uint32_t free_handles;
static uint32_t data_sector;
static FATFS fs;
static struct fat_boot exported_boot;
static char path[FFS_ROOT_LEN + SIEFFS_PATH_MAX + 1];
static char *const relative = path + FFS_ROOT_LEN;
static sieffs_dirent_t entry;
static FILINFO info;
static FIL file;
static bool dirty;
static uint8_t buffer[4096];
uint32_t ffs_sector_count;

static bool ffs_resize(void **items, uint32_t count, uint32_t item_size) {
	void *resized = realloc(*items, (size_t) count * item_size);
	if (!resized)
		return false;
	*items = resized;
	return true;
}

static bool ffs_resize_slots(uint32_t capacity) {
	return ffs_resize((void **) &state->cache, capacity, MSC_SECTOR_SIZE) &&
		ffs_resize((void **) &state->free_slots, capacity, sizeof(state->free_slots[0])) &&
		ffs_resize((void **) &state->saved_sectors, capacity, sizeof(state->saved_sectors[0]));
}

static bool ffs_reserve_slots(uint32_t needed) {
	if (needed <= free_slots)
		return true;
	uint32_t limit = MIN(ffs_sector_count, FFS_MAX_SLOTS);
	uint32_t added = needed - free_slots;
	if (added > limit - state->slot_capacity)
		return false;
	uint32_t capacity = MIN(MAX(state->slot_capacity * 2, state->slot_capacity + added), limit);
	if (!ffs_resize_slots(capacity)) {
		capacity = state->slot_capacity + added;
		if (!ffs_resize_slots(capacity))
			return false;
	}
	memmove(&state->free_slots[capacity - state->slot_capacity], state->free_slots,
		free_slots * sizeof(state->free_slots[0]));
	for (uint32_t i = 0; i < capacity - state->slot_capacity; i++)
		state->free_slots[i] = state->slot_capacity + i + 1;
	free_slots += capacity - state->slot_capacity;
	state->slot_capacity = capacity;
	return true;
}

static bool ffs_grow_files(void) {
	if (state->file_capacity == FFS_MAX_FILES)
		return false;
	uint32_t capacity = MIN(MAX(state->file_capacity * 2, FFS_INITIAL_FILES), FFS_MAX_FILES);
	bool is_resized = ffs_resize((void **) &state->handles, capacity, sizeof(state->handles[0])) &&
		ffs_resize((void **) &state->free_handles, capacity, sizeof(state->free_handles[0])) &&
		ffs_resize((void **) &state->used_handles, capacity, sizeof(state->used_handles[0])) &&
		ffs_resize((void **) &state->changed, capacity, sizeof(state->changed[0])) &&
		ffs_resize((void **) &state->overwritten, capacity, sizeof(state->overwritten[0])) &&
		ffs_resize((void **) &state->maps[0].files, capacity, sizeof(state->maps[0].files[0])) &&
		ffs_resize((void **) &state->maps[1].files, capacity, sizeof(state->maps[1].files[0]));
	if (!is_resized)
		return false;
	for (uint32_t i = state->file_capacity; i < capacity; i++) {
		state->free_handles[free_handles++] = i;
		state->overwritten[i] = false;
	}
	state->file_capacity = capacity;
	return true;
}

static sieffs_file_t *ffs_sector_source(uint32_t sector, uint32_t *offset) {
	uint32_t index = sector - data_sector;
	struct ffs_cluster cluster = current->clusters[index / FFS_CLUSTER_SECTORS];
	if (!cluster.file)
		return NULL;
	*offset = (cluster.offset * FFS_CLUSTER_SECTORS + index % FFS_CLUSTER_SECTORS) * MSC_SECTOR_SIZE;
	return &state->handles[current->files[cluster.file - 1]];
}

static bool ffs_read_sector(uint32_t sector, uint8_t *data) {
	uint16_t slot = state->sector_map[sector];
	if (slot) {
		memcpy(data, state->cache[slot - 1], MSC_SECTOR_SIZE);
		return true;
	}
	memset(data, 0, MSC_SECTOR_SIZE);
	if (sector < data_sector)
		return true;
	uint32_t offset;
	sieffs_file_t *source = ffs_sector_source(sector, &offset);
	if (!source || offset >= source->size)
		return true;
	uint32_t size = source->size - offset;
	if (size > MSC_SECTOR_SIZE)
		size = MSC_SECTOR_SIZE;
	if (sieffs_seek(source, offset, SIEFFS_SEEK_SET) < 0)
		return false;
	return sieffs_read(source, data, size) == (int) size;
}

bool ffs_disk_read(uint32_t sector, uint32_t count, void *data) {
	if (sector >= ffs_sector_count || count > ffs_sector_count - sector)
		return false;
	for (uint32_t i = 0; i < count; i++) {
		if (!ffs_read_sector(sector + i, (uint8_t *) data + i * MSC_SECTOR_SIZE))
			return false;
	}
	return true;
}

bool ffs_disk_write(uint32_t sector, uint32_t count, const void *data) {
	if (sector >= ffs_sector_count || count > ffs_sector_count - sector)
		return false;
	uint32_t needed = 0;
	for (uint32_t i = 0; i < count; i++)
		needed += !state->sector_map[sector + i];
	if (!ffs_reserve_slots(needed))
		return false;
	for (uint32_t i = 0; i < count; i++) {
		uint16_t *slot = &state->sector_map[sector + i];
		if (!*slot)
			*slot = state->free_slots[--free_slots];
		memcpy(state->cache[*slot - 1], (const uint8_t *) data + i * MSC_SECTOR_SIZE, MSC_SECTOR_SIZE);
	}
	dirty = true;
	return true;
}

static bool ffs_take_handle(uint16_t *handle) {
	if (!free_handles && !ffs_grow_files())
		return false;
	*handle = state->free_handles[--free_handles];
	memset(&state->handles[*handle], 0, sizeof(state->handles[0]));
	return true;
}

static void ffs_collect_free_handles(void) {
	memset(state->used_handles, 0, state->file_capacity * sizeof(state->used_handles[0]));
	for (uint32_t i = 0; i < current->count; i++)
		state->used_handles[current->files[i]] = true;
	free_handles = 0;
	for (uint32_t i = 0; i < state->file_capacity; i++) {
		if (!state->used_handles[i])
			state->free_handles[free_handles++] = i;
	}
}

static bool ffs_export_file(sieffs_volume_t *vol, uint32_t size) {
	if (!size)
		return true;
	if (current->count == FFS_MAX_FILES || f_expand(&file, size, 1) != FR_OK)
		return false;
	uint16_t handle;
	if (!ffs_take_handle(&handle))
		return false;
	if (sieffs_open(vol, relative, SIEFFS_O_RDONLY, NULL, &state->handles[handle]))
		return false;
	current->files[current->count++] = handle;
	uint32_t first = file.obj.sclust - 2;
	for (uint32_t i = 0; i * FFS_CLUSTER_SECTORS * MSC_SECTOR_SIZE < size; i++)
		current->clusters[first + i] = (struct ffs_cluster) { current->count, i };
	return true;
}

static bool ffs_append(size_t length, const char *name) {
	size_t size = strlen(name);
	if (!size || length + size + 2 > sizeof(path) || strchr(name, '/') || strchr(name, '\\'))
		return false;
	path[length] = '/';
	memcpy(path + length + 1, name, size + 1);
	return true;
}

static bool ffs_export_tree(sieffs_volume_t *vol, uint32_t depth) {
	sieffs_dir_t dir;
	if (depth >= FFS_MAX_DEPTH || sieffs_opendir(vol, depth ? relative : "/", &dir))
		return false;
	size_t length = strlen(path);
	int result;
	while ((result = sieffs_readdir(&dir, &entry)) == 1) {
		if (!ffs_append(length, entry.name))
			return false;
		sieffs_stat_t st;
		int status = sieffs_stat(vol, relative, &st);
		if (status == SIEFFS_ERR_NOENT) {
			path[length] = 0;
			continue;
		}
		if (status)
			return false;
		if (entry.is_dir) {
			if (f_mkdir(path) != FR_OK || !ffs_export_tree(vol, depth + 1))
				return false;
		} else {
			if (f_open(&file, path, FA_WRITE | FA_CREATE_NEW) != FR_OK)
				return false;
			bool ok = ffs_export_file(vol, st.size);
			if (f_close(&file) != FR_OK || !ok)
				return false;
		}
		info.fdate = st.time >> 16;
		info.ftime = st.time;
		if (f_utime(path, &info) != FR_OK || f_chmod(path, st.attributes, FFS_ATTRIBUTES) != FR_OK)
			return false;
		path[length] = 0;
	}
	return !result && !sieffs_closedir(&dir);
}

static bool ffs_write_file(sieffs_file_t *target, bool exists, uint32_t size) {
	static uint8_t original[4096];
	for (uint32_t offset = 0; offset < size;) {
		UINT chunk = size - offset;
		if (chunk > sizeof(buffer))
			chunk = sizeof(buffer);
		UINT received;
		if (f_read(&file, buffer, chunk, &received) != FR_OK || received != chunk)
			return false;
		if (exists && offset + chunk <= target->size) {
			if (sieffs_read(target, original, chunk) != (int) chunk)
				return false;
			if (!memcmp(buffer, original, chunk)) {
				offset += chunk;
				continue;
			}
			if (sieffs_seek(target, offset, SIEFFS_SEEK_SET) < 0)
				return false;
		}
		if (sieffs_write(target, buffer, chunk) != (int) chunk)
			return false;
		offset += chunk;
	}
	return size >= target->size || !sieffs_truncate(target, size);
}

static bool ffs_update_file(sieffs_volume_t *vol, bool exists, uint32_t size) {
	static uint8_t piece[4096];
	sieffs_file_t target;
	if (sieffs_open(vol, relative, SIEFFS_O_RDWR | SIEFFS_O_CREAT, piece, &target))
		return false;
	bool is_written = ffs_write_file(&target, exists, size);
	return !sieffs_close(&target) && is_written;
}

static bool ffs_prune(sieffs_volume_t *vol, uint32_t depth, bool remove_all) {
	size_t length = strlen(path);
	sieffs_dir_t dir;
	if (depth >= FFS_MAX_DEPTH || sieffs_opendir(vol, depth ? relative : "/", &dir))
		return false;
	int result;
	while ((result = sieffs_readdir(&dir, &entry)) == 1) {
		if (!ffs_append(length, entry.name))
			return false;
		sieffs_stat_t st;
		int lookup = sieffs_stat(vol, relative, &st);
		if (lookup == SIEFFS_ERR_NOENT) {
			path[length] = 0;
			continue;
		}
		if (lookup)
			return false;
		bool directory = entry.is_dir;
		FRESULT status = remove_all ? FR_NO_FILE : f_stat(path, &info);
		if (status != FR_OK && status != FR_NO_FILE)
			return false;
		bool remove = status == FR_NO_FILE || directory != !!(info.fattrib & AM_DIR);
		if (directory && !ffs_prune(vol, depth + 1, remove))
			return false;
		if (remove && (directory ? sieffs_rmdir(vol, relative) : sieffs_unlink(vol, relative)))
			return false;
		path[length] = 0;
		if (remove) {
			sieffs_closedir(&dir);
			if (sieffs_opendir(vol, depth ? relative : "/", &dir))
				return false;
		}
	}
	return !result && !sieffs_closedir(&dir);
}

static bool ffs_claim_cluster(uint32_t *cluster, struct ffs_cluster owner) {
	if (*cluster < 2 || *cluster >= fs.n_fatent)
		return false;
	uint32_t index = *cluster - 2;
	if (state->directories[index] || pending->clusters[index].file)
		return false;

	uint32_t offset = *cluster * sizeof(uint16_t);
	uint16_t slot = state->sector_map[fs.fatbase + offset / MSC_SECTOR_SIZE];
	if (!slot)
		return false;
	uint16_t next;
	memcpy(&next, state->cache[slot - 1] + offset % MSC_SECTOR_SIZE, sizeof(next));
	state->directories[index] = !owner.file;
	pending->clusters[index] = owner;
	*cluster = next;
	return true;
}

static bool ffs_validate_directory(uint32_t first, uint32_t parent) {
	uint32_t cluster = first;
	do {
		if (!ffs_claim_cluster(&cluster, (struct ffs_cluster) { 0 }))
			return false;
	} while (cluster < FAT16_EOC);

	struct fat_entry entries[MSC_SECTOR_SIZE / sizeof(struct fat_entry)];
	if (!ffs_read_sector(data_sector + (first - 2) * FFS_CLUSTER_SECTORS, (uint8_t *) entries))
		return false;
	if (memcmp(entries[0].name, ".          ", 11) || memcmp(entries[1].name, "..         ", 11))
		return false;
	if (!(entries[0].attributes & AM_DIR) || !(entries[1].attributes & AM_DIR))
		return false;
	return entries[0].cluster == first && entries[1].cluster == parent;
}

static bool ffs_same_source(struct ffs_cluster old, const sieffs_file_t *target, uint32_t offset) {
	if (!old.file || old.offset != offset)
		return false;
	const sieffs_file_t *source = &state->handles[current->files[old.file - 1]];
	return source->vol == target->vol && source->id == target->id;
}

static bool ffs_plan_file(sieffs_volume_t *vol, bool exists) {
	uint32_t size = f_size(&file);
	uint32_t cluster = file.obj.sclust;
	if (!size && cluster)
		return false;
	if (size && pending->count == FFS_MAX_FILES)
		return false;
	uint16_t handle;
	if (!ffs_take_handle(&handle))
		return false;
	sieffs_file_t *target = &state->handles[handle];
	if (exists && sieffs_open(vol, relative, SIEFFS_O_RDONLY, NULL, target))
		return false;

	bool changed = !exists || target->size != size;
	for (uint32_t i = 0; i * FFS_CLUSTER_SECTORS * MSC_SECTOR_SIZE < size; i++) {
		uint32_t first = cluster;
		struct ffs_cluster owner = { pending->count + 1, i };
		if (!ffs_claim_cluster(&cluster, owner))
			return false;
		if (!ffs_same_source(current->clusters[first - 2], target, i))
			changed = true;
		uint32_t sector = data_sector + (first - 2) * FFS_CLUSTER_SECTORS;
		for (uint32_t j = 0; j < FFS_CLUSTER_SECTORS; j++) {
			if (state->sector_map[sector + j])
				changed = true;
		}
	}
	if (size && cluster < FAT16_EOC)
		return false;
	if (changed && target->size) {
		for (uint32_t i = 0; i < current->count; i++) {
			const sieffs_file_t *source = &state->handles[current->files[i]];
			if (source->vol == vol && source->id == target->id) {
				state->overwritten[i] = true;
				break;
			}
		}
	}
	if (!size || !changed) {
		state->free_handles[free_handles++] = handle;
		if (!size)
			return true;
		handle = current->files[current->clusters[file.obj.sclust - 2].file - 1];
	}
	state->changed[pending->count] = changed;
	pending->files[pending->count++] = handle;
	return true;
}

static bool ffs_is_source_preserved(uint32_t index) {
	struct ffs_cluster old = current->clusters[index];
	if (!old.file)
		return false;
	struct ffs_cluster next = pending->clusters[index];
	if (state->directories[index])
		return true;
	if (!next.file || !state->overwritten[old.file - 1])
		return false;
	return !ffs_same_source(old, &state->handles[pending->files[next.file - 1]], next.offset);
}

static bool ffs_preserve_sources(void) {
	uint32_t needed = 0;
	for (uint32_t i = 0; i < fs.n_fatent - 2; i++) {
		if (!ffs_is_source_preserved(i))
			continue;
		uint32_t first = data_sector + i * FFS_CLUSTER_SECTORS;
		for (uint32_t sector = first; sector < first + FFS_CLUSTER_SECTORS; sector++)
			needed += !state->sector_map[sector];
	}
	if (!ffs_reserve_slots(needed))
		return false;
	uint32_t count = 0;
	for (uint32_t i = 0; i < fs.n_fatent - 2; i++) {
		if (!ffs_is_source_preserved(i))
			continue;
		uint32_t first = data_sector + i * FFS_CLUSTER_SECTORS;
		for (uint32_t sector = first; sector < first + FFS_CLUSTER_SECTORS; sector++) {
			if (state->sector_map[sector])
				continue;
			uint16_t slot = state->free_slots[free_slots - count - 1];
			if (!ffs_read_sector(sector, state->cache[slot - 1]))
				return false;
			state->saved_sectors[count++] = sector;
		}
	}
	for (uint32_t i = 0; i < count; i++) {
		uint32_t sector = state->saved_sectors[i];
		state->sector_map[sector] = state->free_slots[--free_slots];
	}
	return true;
}

static bool ffs_import_file(sieffs_volume_t *vol, bool exists) {
	uint32_t size = f_size(&file);
	if (!size)
		return ffs_update_file(vol, exists, 0);
	uint32_t index = pending->clusters[file.obj.sclust - 2].file - 1;
	if (!state->changed[index])
		return true;
	if (!ffs_update_file(vol, exists, size))
		return false;
	return !sieffs_open(vol, relative, SIEFFS_O_RDONLY, NULL, &state->handles[pending->files[index]]);
}

static bool ffs_import_tree(sieffs_volume_t *vol, uint32_t depth, uint32_t parent, bool apply) {
	DIR dir;
	if (depth >= FFS_MAX_DEPTH || f_opendir(&dir, path) != FR_OK)
		return false;
	if (!apply && !ffs_validate_directory(dir.obj.sclust, parent)) {
		f_closedir(&dir);
		return false;
	}
	size_t length = strlen(path);
	for (;;) {
		if (f_readdir(&dir, &info) != FR_OK)
			return false;
		if (!info.fname[0])
			return f_closedir(&dir) == FR_OK;
		if (!ffs_append(length, info.fname) || info.fsize > fs.n_fatent * fs.csize * MSC_SECTOR_SIZE)
			return false;
		uint16_t attributes = info.fattrib & FFS_ATTRIBUTES;
		uint32_t time = ((uint32_t) info.fdate << 16) | info.ftime;
		sieffs_stat_t st;
		int result = sieffs_stat(vol, relative, &st);
		if (result && result != SIEFFS_ERR_NOENT)
			return false;
		if (!result && ((info.fattrib ^ st.attributes) & AM_DIR))
			return false;
		if (info.fattrib & AM_DIR) {
			if (apply && result && sieffs_mkdir(vol, relative))
				return false;
			if (!ffs_import_tree(vol, depth + 1, dir.obj.sclust, apply))
				return false;
		} else {
			if (f_open(&file, path, FA_READ) != FR_OK)
				return false;
			bool ok = apply ? ffs_import_file(vol, !result) : ffs_plan_file(vol, !result);
			if (f_close(&file) != FR_OK || !ok)
				return false;
		}
		if (apply) {
			if (sieffs_stat(vol, relative, &st))
				return false;
			if (st.time != time && sieffs_set_time(vol, relative, time))
				return false;
			attributes |= st.attributes & ~FFS_ATTRIBUTES;
			if (st.attributes != attributes && sieffs_set_attr(vol, relative, attributes))
				return false;
		}
		path[length] = 0;
	}
}

static bool ffs_validate_roots(void) {
	DIR dir;
	if (f_opendir(&dir, "1:/") != FR_OK)
		return false;
	uint32_t found = 0;
	for (;;) {
		if (f_readdir(&dir, &info) != FR_OK)
			return false;
		if (!info.fname[0])
			break;
		if (!(info.fattrib & AM_DIR))
			return false;
		uint32_t index = 0;
		while (index < FFS_VOLUMES && strcmp(info.fname, ffs_volume_names[index]))
			index++;
		if (index == FFS_VOLUMES)
			return false;
		if (!ffs_partitions[index].flash.nblocks)
			return false;
		if (found & (1u << index))
			return false;
		found |= 1u << index;
	}
	if (f_closedir(&dir) != FR_OK)
		return false;
	for (uint32_t i = 0; i < FFS_VOLUMES; i++) {
		if (ffs_partitions[i].flash.nblocks && !(found & (1u << i)))
			return false;
	}
	return true;
}

static bool ffs_import(bool apply) {
	for (uint32_t i = 0; i < FFS_VOLUMES; i++) {
		if (!ffs_partitions[i].flash.nblocks)
			continue;
		memcpy(path, FFS_PREFIX, sizeof(FFS_PREFIX));
		path[FFS_ROOT_LEN - 1] += i;
		sieffs_volume_t *vol = &ffs_partitions[i].volume;
		if (!ffs_import_tree(vol, 0, 0, apply))
			return false;
	}
	if (!apply)
		return true;
	for (uint32_t i = 0; i < FFS_VOLUMES; i++) {
		if (!ffs_partitions[i].flash.nblocks)
			continue;
		memcpy(path, FFS_PREFIX, sizeof(FFS_PREFIX));
		path[FFS_ROOT_LEN - 1] += i;
		if (!ffs_prune(&ffs_partitions[i].volume, 0, false))
			return false;
	}
	return ffs_volume_commit();
}

static void ffs_publish_map(void) {
	struct ffs_map *previous = current;
	current = pending;
	pending = previous;
	for (uint32_t i = data_sector; i < ffs_sector_count; i++) {
		uint16_t *slot = &state->sector_map[i];
		if (!*slot)
			continue;
		uint32_t offset;
		const sieffs_file_t *source = ffs_sector_source(i, &offset);
		if (!source)
			continue;
		if (offset + MSC_SECTOR_SIZE > source->size) {
			uint32_t used = offset < source->size ? source->size - offset : 0;
			static const uint8_t ZERO[MSC_SECTOR_SIZE] = { 0 };
			if (memcmp(state->cache[*slot - 1] + used, ZERO, MSC_SECTOR_SIZE - used))
				continue;
		}
		state->free_slots[free_slots++] = *slot;
		*slot = 0;
	}
}

static bool ffs_sync(void) {
	if (!dirty)
		return true;
	struct fat_boot boot;
	if (!ffs_disk_read(0, 1, &boot))
		return false;
	if (memcmp(&boot, &exported_boot, offsetof(struct fat_boot, drive)) || boot.signature != exported_boot.signature)
		return false;
	bool ok = f_mount(&fs, "1:", 1) == FR_OK && fs.fs_type == FS_FAT16 && fs.database == data_sector;
	if (ok) {
		pending->count = 0;
		memset(pending->clusters, 0, state->clusters * sizeof(pending->clusters[0]));
		ffs_collect_free_handles();
		memset(state->directories, 0, state->clusters * sizeof(state->directories[0]));
		memset(state->overwritten, 0, state->file_capacity * sizeof(state->overwritten[0]));
		ok = ffs_validate_roots() && ffs_import(false) && ffs_preserve_sources() && ffs_import(true);
	}
	f_mount(NULL, "1:", 0);
	if (!ok) {
		ffs_volume_commit();
		return false;
	}

	ffs_publish_map();
	dirty = false;
	return true;
}

static bool ffs_export(const char *label) {
	MKFS_PARM params = { .fmt = FM_SFD | FM_FAT, .au_size = FFS_CLUSTER_SECTORS * MSC_SECTOR_SIZE };
	if (f_mkfs("1:", &params, buffer, sizeof(buffer)) != FR_OK)
		return false;
	if (!ffs_disk_read(0, 1, &exported_boot))
		return false;
	size_t length = strlen(label);
	if (length > sizeof(exported_boot.label))
		return false;
	char volume[sizeof(exported_boot.label) + 3] = "1:";
	memcpy(volume + 2, label, length + 1);
	memset(exported_boot.label, ' ', sizeof(exported_boot.label));
	memcpy(exported_boot.label, label, length);
	if (!ffs_disk_write(0, 1, &exported_boot))
		return false;
	if (f_mount(&fs, "1:", 1) != FR_OK || f_setlabel(volume) != FR_OK)
		return false;
	if (fs.fs_type != FS_FAT16 || fs.csize != FFS_CLUSTER_SECTORS)
		return false;
	data_sector = fs.database;
	for (uint32_t i = 0; i < FFS_VOLUMES; i++) {
		if (!ffs_partitions[i].flash.nblocks)
			continue;
		memcpy(path, FFS_PREFIX, sizeof(FFS_PREFIX));
		path[FFS_ROOT_LEN - 1] += i;
		if (f_mkdir(path) != FR_OK || !ffs_export_tree(&ffs_partitions[i].volume, 0))
			return false;
	}
	return true;
}

void ffs_disk_stop(void) {
	if (state) {
		for (uint32_t i = 0; i < ARRAY_SIZE(state->maps); i++) {
			free(state->maps[i].files);
			free(state->maps[i].clusters);
		}
		free(state->directories);
		free(state->sector_map);
		free(state->handles);
		free(state->free_handles);
		free(state->used_handles);
		free(state->changed);
		free(state->overwritten);
		free(state->cache);
		free(state->free_slots);
		free(state->saved_sectors);
		free(state);
	}
	state = NULL;
	ffs_volume_release();
}

static bool ffs_allocate_sectors(void) {
	state->clusters = (ffs_sector_count + FFS_CLUSTER_SECTORS - 1) / FFS_CLUSTER_SECTORS;
	state->sector_map = calloc(ffs_sector_count, sizeof(state->sector_map[0]));
	state->directories = calloc(state->clusters, sizeof(state->directories[0]));
	for (uint32_t i = 0; i < ARRAY_SIZE(state->maps); i++)
		state->maps[i].clusters = calloc(state->clusters, sizeof(state->maps[i].clusters[0]));
	return state->sector_map && state->directories && state->maps[0].clusters && state->maps[1].clusters;
}

struct msc_disk ffs_disk_init(sieffs_layout_t layout, flash_program_t program, const char *label) {
	struct msc_disk disk = { .name = label };
	ffs_disk_stop();
	state = calloc(1, sizeof(*state));
	if (!state)
		return disk;
	current = &state->maps[0];
	pending = &state->maps[1];
	free_slots = 0;
	free_handles = 0;
	data_sector = 0;
	ffs_sector_count = 0;
	if (!ffs_volume_mount(layout, program))
		return disk;

	bool is_writable = program != NULL;
	for (uint32_t i = 0; i < FFS_VOLUMES; i++) {
		struct ffs_partition *part = &ffs_partitions[i];
		if (!part->flash.nblocks)
			continue;
		if (part->volume.readonly)
			is_writable = false;
		uint32_t total;
		sieffs_statvfs(&part->volume, &total, NULL);
		ffs_sector_count += total / MSC_SECTOR_SIZE;
	}
	if (!ffs_sector_count || ffs_sector_count > FFS_MAX_SECTORS || !ffs_allocate_sectors())
		return disk;
	bool ok = ffs_export(label);
	f_mount(NULL, "1:", 0);
	if (!ok)
		return disk;
	dirty = false;
	disk.sectors = ffs_sector_count;
	disk.read = ffs_disk_read;
	if (is_writable) {
		disk.write = ffs_disk_write;
		disk.sync = ffs_sync;
	}
	return disk;
}
