/*
 * Operaciones de archivos de BLE-FS sobre LittleFS. Ver blefs_fs.h.
 */

#include "blefs_fs.h"

#include <errno.h>
#include <string.h>

#include <zephyr/fs/littlefs.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/storage/flash_map.h>

#include "blefs_proto.h"

LOG_MODULE_REGISTER(blefs_fs, CONFIG_BLEFS_LOG_LEVEL);

#define MOUNT CONFIG_BLEFS_MOUNT_POINT

/* Temporal de las subidas, en la raiz. LIST no lo muestra. */
#define TMP_NAME ".blefs_upload.tmp"
#define TMP_FS_PATH MOUNT "/" TMP_NAME
#define TMP_APP_PATH "/" TMP_NAME

/* Ruta del sistema de archivos: montaje + ruta de la app. */
#define FS_PATH_MAX (sizeof(MOUNT) + BLEFS_PATH_MAX + 1)

#if !DT_NODE_EXISTS(DT_NODELABEL(blefs_partition))
#error "Falta la particion blefs_partition en el devicetree (boards/*.overlay)"
#endif

FS_LITTLEFS_DECLARE_DEFAULT_CONFIG(lfs_data);

static struct fs_mount_t mnt = {
	.type = FS_LITTLEFS,
	.fs_data = &lfs_data,
	.storage_dev = (void *)PARTITION_ID(blefs_partition),
	.mnt_point = MOUNT,
	/* Si no se puede montar, se formatea a mano (con log) en init. */
	.flags = FS_MOUNT_FLAG_NO_FORMAT,
};

static struct {
	bool active;
	struct fs_file_t file;
	char dest[FS_PATH_MAX];
	uint32_t size;
	uint32_t got;
	uint32_t crc;
} up;

/* ------------------------------------------------------------------------ */

static bool is_root(const char *app_path)
{
	/* Solo barras: "/" (el parser no deja pasar "//"). */
	return strspn(app_path, "/") == strlen(app_path);
}

static int to_fs(const char *app_path, char *out)
{
	/* El temporal no se toca desde la app (ni con "/x/../"; el parser ya
	 * rechaza "..", aqui solo queda el nombre exacto). */
	size_t n = strlen(TMP_APP_PATH);

	if (strncmp(app_path, TMP_APP_PATH, n) == 0 &&
	    (app_path[n] == '\0' || app_path[n] == '/')) {
		return -EACCES;
	}
	return blefs_path_to_fs(MOUNT, app_path, out, FS_PATH_MAX);
}

static int write_file(const char *fs_path, const void *data, size_t len)
{
	struct fs_file_t f;
	int err;

	fs_file_t_init(&f);
	err = fs_open(&f, fs_path, FS_O_CREATE | FS_O_WRITE);
	if (err) {
		return err;
	}

	ssize_t n = fs_write(&f, data, len);

	err = fs_close(&f);
	if (n < 0) {
		return (int)n;
	}
	return n == (ssize_t)len ? err : -ENOSPC;
}

#ifdef CONFIG_BLEFS_SAMPLE_FILES
static int count_entries(void *ctx, const struct fs_dirent *entry)
{
	ARG_UNUSED(entry);
	(*(int *)ctx)++;
	return 0;
}

static void create_samples(void)
{
	static const char readme[] =
		"Hola desde la XIAO nRF52840.\n"
		"\n"
		"Este archivo lo crea el firmware BLE-FS al arrancar si la raiz\n"
		"del sistema de archivos esta vacia. Puedes borrarlo, renombrarlo o\n"
		"descargarlo desde la app BleFileManager.\n";
	static uint8_t block[250];
	int count = 0;
	int err;

	if (blefs_fs_list("/", count_entries, &count) || count > 0) {
		return;
	}

	LOG_INF("Empty filesystem: creating sample files");
	err = write_file(MOUNT "/LEEME.txt", readme, sizeof(readme) - 1);
	if (err) {
		LOG_ERR("Sample LEEME.txt failed: %d", err);
		return;
	}

	err = fs_mkdir(MOUNT "/ejemplos");
	if (err) {
		LOG_ERR("Sample folder failed: %d", err);
		return;
	}

	/* 10 000 bytes con un patron conocido: la descarga ocupa varios trozos
	 * y su CRC32 se puede comprobar (tools/blefs_test.py). */
	struct fs_file_t f;

	fs_file_t_init(&f);
	err = fs_open(&f, MOUNT "/ejemplos/datos.bin", FS_O_CREATE | FS_O_WRITE);
	if (err) {
		LOG_ERR("Sample datos.bin failed: %d", err);
		return;
	}
	for (uint32_t pos = 0; pos < 10000 && !err; pos += sizeof(block)) {
		for (size_t i = 0; i < sizeof(block); i++) {
			uint32_t v = pos + i;

			block[i] = (uint8_t)(v ^ (v >> 8));
		}

		size_t len = MIN(sizeof(block), 10000 - pos);
		ssize_t n = fs_write(&f, block, len);

		if (n != (ssize_t)len) {
			err = n < 0 ? (int)n : -ENOSPC;
		}
	}
	(void)fs_close(&f);
	if (err) {
		LOG_ERR("Sample datos.bin failed: %d", err);
	}
}
#endif

int blefs_fs_init(void)
{
	int err = fs_mount(&mnt);

	if (err) {
		LOG_WRN("Mount %s failed (%d): formatting", MOUNT, err);
		err = fs_mkfs(FS_LITTLEFS, (uintptr_t)PARTITION_ID(blefs_partition), &lfs_data,
			      0);
		if (err) {
			LOG_ERR("Format failed: %d", err);
			return err;
		}
		err = fs_mount(&mnt);
		if (err) {
			LOG_ERR("Mount after format failed: %d", err);
			return err;
		}
	}

	/* Una subida cortada por un reinicio deja el temporal. */
	err = fs_unlink(TMP_FS_PATH);
	if (err == 0) {
		LOG_INF("Removed leftover upload temp file");
	}

	uint32_t total = 0;
	uint32_t used = 0;

	(void)blefs_fs_info(&total, &used);
	LOG_INF("LittleFS mounted at %s: %u of %u bytes used", MOUNT, used, total);

#ifdef CONFIG_BLEFS_SAMPLE_FILES
	create_samples();
#endif
	return 0;
}

int blefs_fs_info(uint32_t *total, uint32_t *used)
{
	struct fs_statvfs st;
	int err = fs_statvfs(MOUNT, &st);

	if (err) {
		return err;
	}

	uint64_t t = (uint64_t)st.f_frsize * st.f_blocks;
	uint64_t f = (uint64_t)st.f_frsize * st.f_bfree;

	*total = (uint32_t)MIN(t, UINT32_MAX);
	*used = (uint32_t)MIN(t - f, UINT32_MAX);
	return 0;
}

int blefs_fs_list(const char *path, blefs_list_cb cb, void *ctx)
{
	static struct fs_dirent entry;
	char fs_path[FS_PATH_MAX];
	struct fs_dir_t dir;
	bool root = is_root(path);
	int err = to_fs(path, fs_path);

	if (err) {
		return err;
	}

	fs_dir_t_init(&dir);
	err = fs_opendir(&dir, fs_path);
	if (err) {
		/* Un archivo en vez de carpeta. */
		if (err != -ENOENT && fs_stat(fs_path, &entry) == 0 && entry.type == FS_DIR_ENTRY_FILE) {
			return -ENOTDIR;
		}
		return err;
	}

	for (;;) {
		err = fs_readdir(&dir, &entry);
		if (err || entry.name[0] == '\0') {
			break;
		}
		if (strcmp(entry.name, ".") == 0 || strcmp(entry.name, "..") == 0 ||
		    (root && strcmp(entry.name, TMP_NAME) == 0)) {
			continue;
		}
		err = cb(ctx, &entry);
		if (err) {
			break;
		}
	}

	(void)fs_closedir(&dir);
	return err;
}

int blefs_fs_delete(const char *path)
{
	char fs_path[FS_PATH_MAX];
	int err;

	if (is_root(path)) {
		return -EINVAL;
	}
	err = to_fs(path, fs_path);
	return err ? err : fs_unlink(fs_path);
}

int blefs_fs_mkdir(const char *path)
{
	char fs_path[FS_PATH_MAX];
	int err;

	if (is_root(path)) {
		return -EEXIST;
	}
	err = to_fs(path, fs_path);
	return err ? err : fs_mkdir(fs_path);
}

int blefs_fs_rename(const char *from, const char *to)
{
	static struct fs_dirent entry;
	char fs_from[FS_PATH_MAX];
	char fs_to[FS_PATH_MAX];
	int err;

	if (is_root(from) || is_root(to)) {
		return -EINVAL;
	}
	err = to_fs(from, fs_from);
	if (err) {
		return err;
	}
	err = to_fs(to, fs_to);
	if (err) {
		return err;
	}
	err = fs_stat(fs_from, &entry);
	if (err) {
		return err;
	}
	/* LittleFS reemplazaria el destino: la app espera "ya existe". */
	if (fs_stat(fs_to, &entry) == 0) {
		return -EEXIST;
	}
	return fs_rename(fs_from, fs_to);
}

int blefs_fs_open_read(struct fs_file_t *file, const char *path, uint32_t *size)
{
	static struct fs_dirent entry;
	char fs_path[FS_PATH_MAX];
	int err = to_fs(path, fs_path);

	if (err) {
		return err;
	}
	err = fs_stat(fs_path, &entry);
	if (err) {
		return err;
	}
	if (entry.type != FS_DIR_ENTRY_FILE) {
		return -EISDIR;
	}

	fs_file_t_init(file);
	err = fs_open(file, fs_path, FS_O_READ);
	if (err) {
		return err;
	}
	*size = (uint32_t)entry.size;
	return 0;
}

/* ------------------------------------------------------------------------ */
/* Subidas                                                                   */
/* ------------------------------------------------------------------------ */

bool blefs_fs_upload_active(void)
{
	return up.active;
}

void blefs_fs_upload_abort(void)
{
	if (!up.active) {
		return;
	}
	up.active = false;
	(void)fs_close(&up.file);
	(void)fs_unlink(TMP_FS_PATH);
	LOG_INF("Upload to %s aborted (%u of %u bytes)", up.dest, up.got, up.size);
}

static int check_parent(const char *fs_path)
{
	static struct fs_dirent entry;
	char parent[FS_PATH_MAX];
	const char *slash = strrchr(fs_path, '/');
	size_t n = slash ? (size_t)(slash - fs_path) : 0;

	/* La raiz (el punto de montaje) siempre existe. */
	if (n <= strlen(MOUNT)) {
		return 0;
	}
	memcpy(parent, fs_path, n);
	parent[n] = '\0';

	int err = fs_stat(parent, &entry);

	if (err) {
		return err;
	}
	return entry.type == FS_DIR_ENTRY_DIR ? 0 : -ENOTDIR;
}

int blefs_fs_upload_start(const char *path, uint32_t size)
{
	static struct fs_dirent entry;
	uint32_t total;
	uint32_t used;
	int err;

	/* Una subida a medias se descarta (la app reintenta desde 0). */
	blefs_fs_upload_abort();

	if (is_root(path)) {
		return -EISDIR;
	}
	err = to_fs(path, up.dest);
	if (err) {
		return err;
	}
	if (fs_stat(up.dest, &entry) == 0 && entry.type == FS_DIR_ENTRY_DIR) {
		return -EISDIR;
	}
	err = check_parent(up.dest);
	if (err) {
		return err;
	}
	if (blefs_fs_info(&total, &used) == 0 && size > total - used) {
		return -ENOSPC;
	}

	(void)fs_unlink(TMP_FS_PATH);
	fs_file_t_init(&up.file);
	err = fs_open(&up.file, TMP_FS_PATH, FS_O_CREATE | FS_O_WRITE);
	if (err) {
		return err;
	}

	up.size = size;
	up.got = 0;
	up.crc = 0;
	up.active = true;
	return 0;
}

int blefs_fs_upload_data(uint32_t offset, const uint8_t *data, size_t len)
{
	if (!up.active || offset != up.got || len > up.size - up.got) {
		return -EINVAL;
	}

	ssize_t n = fs_write(&up.file, data, len);

	if (n < 0) {
		return (int)n;
	}
	if (n != (ssize_t)len) {
		return -ENOSPC;
	}
	up.crc = blefs_crc32(up.crc, data, len);
	up.got += len;
	return 0;
}

int blefs_fs_upload_end(uint32_t crc)
{
	int err;

	if (!up.active) {
		return -EINVAL;
	}
	if (up.got != up.size) {
		LOG_WRN("Upload size mismatch: got %u of %u", up.got, up.size);
		blefs_fs_upload_abort();
		return -EIO;
	}
	if (up.crc != crc) {
		LOG_WRN("Upload CRC mismatch: 0x%08x, app says 0x%08x", up.crc, crc);
		blefs_fs_upload_abort();
		return -EIO;
	}

	up.active = false;
	err = fs_close(&up.file);
	if (!err) {
		err = fs_rename(TMP_FS_PATH, up.dest);
	}
	if (err) {
		(void)fs_unlink(TMP_FS_PATH);
		return err;
	}
	LOG_INF("Upload saved: %s (%u bytes, crc 0x%08x)", up.dest, up.size, crc);
	return 0;
}
