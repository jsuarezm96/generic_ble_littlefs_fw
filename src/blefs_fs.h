/*
 * Operaciones de archivos de BLE-FS sobre el sistema de archivos de Zephyr
 * (LittleFS). Las rutas que reciben son las de la app ("/..."): aqui se
 * traducen al punto de montaje. Devuelven 0 o errno negativo de Zephyr.
 * No son reentrantes: las usa solo el hilo de trabajo (blefs_server.c).
 */

#ifndef BLEFS_FS_H_
#define BLEFS_FS_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/fs/fs.h>

/* Monta LittleFS en CONFIG_BLEFS_MOUNT_POINT (formatea si no se puede) y,
 * con CONFIG_BLEFS_SAMPLE_FILES, crea los archivos de ejemplo si la raiz
 * esta vacia. Borra el temporal de una subida cortada. */
int blefs_fs_init(void);

int blefs_fs_info(uint32_t *total, uint32_t *used);

/* Llama a cb por cada entrada de la carpeta (sin "." ni ".." ni el
 * temporal de las subidas). Si cb devuelve != 0 se para y lo devuelve. */
typedef int (*blefs_list_cb)(void *ctx, const struct fs_dirent *entry);
int blefs_fs_list(const char *path, blefs_list_cb cb, void *ctx);

int blefs_fs_delete(const char *path);
int blefs_fs_mkdir(const char *path);
int blefs_fs_rename(const char *from, const char *to);

/* Lectura: abre un archivo (no carpeta) y da su tamano. */
int blefs_fs_open_read(struct fs_file_t *file, const char *path, uint32_t *size);

/*
 * Subida: se escribe en un temporal y solo al final, si tamano y CRC
 * coinciden, se renombra al destino (rename de LittleFS: atomico, reemplaza
 * el archivo que hubiera). Asi nunca queda un archivo a medias.
 */
int blefs_fs_upload_start(const char *path, uint32_t size);
/* Escribe len bytes en offset (tiene que ser el siguiente esperado). */
int blefs_fs_upload_data(uint32_t offset, const uint8_t *data, size_t len);
int blefs_fs_upload_end(uint32_t crc);
/* Cierra y borra el temporal, si hay subida. */
void blefs_fs_upload_abort(void);
bool blefs_fs_upload_active(void);

#endif /* BLEFS_FS_H_ */
