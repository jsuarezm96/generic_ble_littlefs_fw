/*
 * BLE-FS v1: formato de los mensajes entre la app (BleFileManager) y el
 * sensor. Solo parseo y construccion de bytes: no sabe nada de Bluetooth ni
 * del sistema de archivos, y compila sin Zephyr (tests en native_sim).
 *
 * La especificacion manda en la app: config/device.json. Resumen:
 *
 *   - Enteros little-endian. str8 = 1 byte de longitud + UTF-8 (sin 0 final).
 *   - La app escribe las ordenes en la caracteristica de control; las
 *     respuestas llegan por notificaciones en la de respuestas y los bytes
 *     de un archivo, crudos, en la de datos (cada trozo ocupa MTU - 3).
 *   - Rutas de la app: empiezan por "/", como mucho BLEFS_PATH_MAX bytes.
 *
 *   Orden        Peticion                       Respuesta
 *   INFO         01                             81 ver:u8 total:u32 usado:u32 etiqueta:str8
 *   LIST         02 ruta:str8                   82 tipo:u8 tam:u32 nombre:str8 (x N), 83 n:u16
 *   READ         03 offset:u32 ruta:str8        84 tam:u32 offset:u32, datos, 85 tam:u32 crc32:u32
 *   CANCEL       04                             (ninguna)
 *   DELETE       05 ruta:str8                   8E 05 estado:i16
 *   MKDIR        06 ruta:str8                   8E 06 estado:i16
 *   RENAME       07 de:str8 a:str8              8E 07 estado:i16
 *   WRITE_START  08 tam:u32 ruta:str8           8E 08 estado:i16
 *   WRITE_DATA   09 offset:u32 datos...         (ninguna; error: 8F 09 codigo)
 *   WRITE_END    0A crc32:u32                   8E 0A estado:i16
 *   (error)                                     8F orden:u8 codigo:i16
 *   (aviso)                                     86 contador:u32
 *
 *   El CRC32 es el de zlib (IEEE 802.3, reflejado, 0xEDB88320) del archivo
 *   entero desde el byte 0, tambien al leer desde un offset > 0.
 *
 *   Estados y codigos: 0 = bien, errno negativo si no (ver blefs_wire_err).
 */

#ifndef BLEFS_PROTO_H_
#define BLEFS_PROTO_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BLEFS_PROTO_VERSION 1

#ifdef CONFIG_BLEFS_MAX_PATH
#define BLEFS_PATH_MAX CONFIG_BLEFS_MAX_PATH
#else
#define BLEFS_PATH_MAX 64
#endif

/* Ordenes (app -> sensor). */
enum blefs_op {
	BLEFS_OP_INFO = 0x01,
	BLEFS_OP_LIST = 0x02,
	BLEFS_OP_READ = 0x03,
	BLEFS_OP_CANCEL = 0x04,
	BLEFS_OP_DELETE = 0x05,
	BLEFS_OP_MKDIR = 0x06,
	BLEFS_OP_RENAME = 0x07,
	BLEFS_OP_WRITE_START = 0x08,
	BLEFS_OP_WRITE_DATA = 0x09,
	BLEFS_OP_WRITE_END = 0x0A,
};

/* Respuestas y avisos (sensor -> app). */
enum blefs_rsp {
	BLEFS_RSP_INFO = 0x81,
	BLEFS_RSP_ENTRY = 0x82,
	BLEFS_RSP_LIST_END = 0x83,
	BLEFS_RSP_READ_START = 0x84,
	BLEFS_RSP_READ_END = 0x85,
	BLEFS_RSP_CHANGED = 0x86,
	BLEFS_RSP_RESULT = 0x8E,
	BLEFS_RSP_ERROR = 0x8F,
};

/* Tipo de cada entrada de LIST (fs.entryTypes del .json). */
enum blefs_entry_type {
	BLEFS_ENTRY_FILE = 1,
	BLEFS_ENTRY_DIR = 2,
};

/*
 * Codigos que se mandan por el aire. Son errno negativos de Zephyr, menos
 * dos: en Zephyr (picolibc y libc minima) ENOTEMPTY es 90 y ENAMETOOLONG
 * 91, pero la app (config/device.json, fakeSensor.ts) espera -39 y -36,
 * los de Linux. blefs_wire_err() hace esa traduccion.
 */
#define BLEFS_WIRE_ENOTEMPTY (-39)
#define BLEFS_WIRE_ENAMETOOLONG (-36)

/* Orden ya parseada. Las rutas se copian (terminadas en 0); data apunta al
 * buffer de entrada, asi que solo vale mientras viva ese buffer. */
struct blefs_cmd {
	uint8_t op;
	uint32_t offset; /* READ, WRITE_DATA */
	uint32_t size;   /* WRITE_START */
	uint32_t crc;    /* WRITE_END */
	char path[BLEFS_PATH_MAX + 1]; /* LIST, READ, DELETE, MKDIR, WRITE_START; RENAME: de */
	char path2[BLEFS_PATH_MAX + 1]; /* RENAME: a */
	const uint8_t *data; /* WRITE_DATA */
	size_t data_len;
};

/*
 * Parsea una orden. Devuelve 0, -EINVAL (mal formada, ruta no valida,
 * bytes de mas), -ENAMETOOLONG (ruta de mas de BLEFS_PATH_MAX) o -ENOTSUP
 * (orden desconocida). out->op queda puesto siempre que haya al menos un
 * byte, para poder contestar con el codigo de la orden.
 */
int blefs_parse(const uint8_t *buf, size_t len, struct blefs_cmd *out);

/*
 * Comprueba una ruta de la app: empieza por "/", sin "//", sin componentes
 * "." ni "..", sin bytes 0 ni '\\'. Se admite una "/" final (se quita al
 * traducirla). 0 o -EINVAL.
 */
int blefs_path_check(const char *path, size_t len);

/*
 * Traduce una ruta de la app a la del sistema de archivos: mount + ruta,
 * sin "/" final ("/" -> mount). 0, -EINVAL o -ENAMETOOLONG si no cabe.
 */
int blefs_path_to_fs(const char *mount, const char *path, char *out, size_t cap);

/* Ultimo componente de una ruta ("/a/b" -> "b", "/" -> ""). */
const char *blefs_path_basename(const char *path);

/* Constructores: escriben en out (cap bytes) y devuelven la longitud o
 * -ENOMEM si no cabe. */
int blefs_build_info(uint8_t *out, size_t cap, uint32_t total, uint32_t used, const char *label);
int blefs_build_entry(uint8_t *out, size_t cap, uint8_t type, uint32_t size, const char *name);
int blefs_build_list_end(uint8_t *out, size_t cap, uint16_t count);
int blefs_build_read_start(uint8_t *out, size_t cap, uint32_t size, uint32_t offset);
int blefs_build_read_end(uint8_t *out, size_t cap, uint32_t size, uint32_t crc);
int blefs_build_result(uint8_t *out, size_t cap, uint8_t op, int status);
int blefs_build_error(uint8_t *out, size_t cap, uint8_t op, int code);
int blefs_build_changed(uint8_t *out, size_t cap, uint32_t counter);

/* errno negativo local -> codigo de la app (ver BLEFS_WIRE_*). */
int16_t blefs_wire_err(int err);

/* Ordenes que contestan con 8E (resultado) en vez de 8F (error). */
int blefs_op_has_result(uint8_t op);

/*
 * CRC32 de zlib, incremental: crc = blefs_crc32(0, a, na);
 * crc = blefs_crc32(crc, b, nb) da el de a+b.
 */
uint32_t blefs_crc32(uint32_t crc, const void *data, size_t len);

/* "f5000001-0b1e-4f5a-9c3d-1a2b3c4d5e6f" -> 16 bytes en el orden de BLE
 * (little-endian, el ultimo byte del texto primero). 0 o -EINVAL. */
int blefs_uuid_parse(const char *str, uint8_t out[16]);

/* Nombre para una orden, para los logs. */
const char *blefs_op_name(uint8_t op);

#ifdef __cplusplus
}
#endif

#endif /* BLEFS_PROTO_H_ */
