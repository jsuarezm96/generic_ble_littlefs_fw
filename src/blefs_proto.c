/*
 * BLE-FS v1: parseo y construccion de mensajes. Ver blefs_proto.h.
 * Solo C estandar: lo usan el firmware y los tests (tests/proto).
 */

#include "blefs_proto.h"

#include <errno.h>
#include <string.h>

/* ------------------------------------------------------------------------ */
/* Enteros little-endian                                                     */
/* ------------------------------------------------------------------------ */

static uint32_t get_u32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

static uint8_t *put_u16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	return p + 2;
}

static uint8_t *put_u32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
	return p + 4;
}

/* ------------------------------------------------------------------------ */
/* Rutas                                                                     */
/* ------------------------------------------------------------------------ */

int blefs_path_check(const char *path, size_t len)
{
	if (len == 0 || path[0] != '/') {
		return -EINVAL;
	}

	/* Recorre los componentes entre barras. */
	size_t start = 1;

	for (size_t i = 1; i <= len; i++) {
		if (i < len) {
			char c = path[i];

			if (c == '\0' || c == '\\') {
				return -EINVAL;
			}
			if (c != '/') {
				continue;
			}
		}

		size_t n = i - start;

		if (n == 0) {
			/* "//" en medio; una "/" final (o la raiz) vale. */
			if (i < len) {
				return -EINVAL;
			}
		} else if ((n == 1 && path[start] == '.') ||
			   (n == 2 && path[start] == '.' && path[start + 1] == '.')) {
			return -EINVAL;
		}
		start = i + 1;
	}

	return 0;
}

int blefs_path_to_fs(const char *mount, const char *path, char *out, size_t cap)
{
	size_t plen = strlen(path);
	size_t mlen = strlen(mount);

	if (blefs_path_check(path, plen)) {
		return -EINVAL;
	}

	/* Sin "/" final: "/" se queda en "" y la ruta es el punto de montaje. */
	while (plen > 0 && path[plen - 1] == '/') {
		plen--;
	}
	while (mlen > 0 && mount[mlen - 1] == '/') {
		mlen--;
	}

	if (mlen + plen + 1 > cap) {
		return -ENAMETOOLONG;
	}
	memcpy(out, mount, mlen);
	memcpy(out + mlen, path, plen);
	out[mlen + plen] = '\0';
	if (mlen + plen == 0) {
		/* Montaje en "/" y ruta "/". */
		if (cap < 2) {
			return -ENAMETOOLONG;
		}
		out[0] = '/';
		out[1] = '\0';
	}
	return 0;
}

const char *blefs_path_basename(const char *path)
{
	const char *slash = strrchr(path, '/');

	return slash ? slash + 1 : path;
}

/* ------------------------------------------------------------------------ */
/* Parseo                                                                    */
/* ------------------------------------------------------------------------ */

static int read_str8(const uint8_t *buf, size_t len, size_t *pos, char *out)
{
	if (*pos >= len) {
		return -EINVAL;
	}

	size_t n = buf[*pos];

	if (*pos + 1 + n > len) {
		return -EINVAL;
	}
	if (n > BLEFS_PATH_MAX) {
		return -ENAMETOOLONG;
	}
	memcpy(out, &buf[*pos + 1], n);
	out[n] = '\0';
	*pos += 1 + n;
	return blefs_path_check(out, n);
}

int blefs_parse(const uint8_t *buf, size_t len, struct blefs_cmd *out)
{
	size_t pos = 1;
	int err;

	memset(out, 0, sizeof(*out));
	if (len == 0) {
		return -EINVAL;
	}
	out->op = buf[0];

	switch (out->op) {
	case BLEFS_OP_INFO:
	case BLEFS_OP_CANCEL:
		break;

	case BLEFS_OP_LIST:
	case BLEFS_OP_DELETE:
	case BLEFS_OP_MKDIR:
		err = read_str8(buf, len, &pos, out->path);
		if (err) {
			return err;
		}
		break;

	case BLEFS_OP_READ:
	case BLEFS_OP_WRITE_START:
		if (len < 5) {
			return -EINVAL;
		}
		if (out->op == BLEFS_OP_READ) {
			out->offset = get_u32(&buf[1]);
		} else {
			out->size = get_u32(&buf[1]);
		}
		pos = 5;
		err = read_str8(buf, len, &pos, out->path);
		if (err) {
			return err;
		}
		break;

	case BLEFS_OP_RENAME:
		err = read_str8(buf, len, &pos, out->path);
		if (err) {
			return err;
		}
		err = read_str8(buf, len, &pos, out->path2);
		if (err) {
			return err;
		}
		break;

	case BLEFS_OP_WRITE_DATA:
		if (len < 5) {
			return -EINVAL;
		}
		out->offset = get_u32(&buf[1]);
		out->data = &buf[5];
		out->data_len = len - 5;
		return 0;

	case BLEFS_OP_WRITE_END:
		if (len < 5) {
			return -EINVAL;
		}
		out->crc = get_u32(&buf[1]);
		pos = 5;
		break;

	default:
		return -ENOTSUP;
	}

	/* Nada de bytes sobrantes. */
	return pos == len ? 0 : -EINVAL;
}

/* ------------------------------------------------------------------------ */
/* Construccion                                                              */
/* ------------------------------------------------------------------------ */

static uint8_t *put_str8(uint8_t *p, const char *s, size_t n)
{
	*p++ = (uint8_t)n;
	memcpy(p, s, n);
	return p + n;
}

int blefs_build_info(uint8_t *out, size_t cap, uint32_t total, uint32_t used, const char *label)
{
	size_t n = strlen(label);

	if (n > 255 || cap < 11 + n) {
		return -ENOMEM;
	}

	uint8_t *p = out;

	*p++ = BLEFS_RSP_INFO;
	*p++ = BLEFS_PROTO_VERSION;
	p = put_u32(p, total);
	p = put_u32(p, used);
	p = put_str8(p, label, n);
	return (int)(p - out);
}

int blefs_build_entry(uint8_t *out, size_t cap, uint8_t type, uint32_t size, const char *name)
{
	size_t n = strlen(name);

	if (n > 255 || cap < 7 + n) {
		return -ENOMEM;
	}

	uint8_t *p = out;

	*p++ = BLEFS_RSP_ENTRY;
	*p++ = type;
	p = put_u32(p, size);
	p = put_str8(p, name, n);
	return (int)(p - out);
}

int blefs_build_list_end(uint8_t *out, size_t cap, uint16_t count)
{
	if (cap < 3) {
		return -ENOMEM;
	}
	out[0] = BLEFS_RSP_LIST_END;
	put_u16(&out[1], count);
	return 3;
}

static int build_u8_u32_u32(uint8_t *out, size_t cap, uint8_t code, uint32_t a, uint32_t b)
{
	if (cap < 9) {
		return -ENOMEM;
	}
	out[0] = code;
	put_u32(put_u32(&out[1], a), b);
	return 9;
}

int blefs_build_read_start(uint8_t *out, size_t cap, uint32_t size, uint32_t offset)
{
	return build_u8_u32_u32(out, cap, BLEFS_RSP_READ_START, size, offset);
}

int blefs_build_read_end(uint8_t *out, size_t cap, uint32_t size, uint32_t crc)
{
	return build_u8_u32_u32(out, cap, BLEFS_RSP_READ_END, size, crc);
}

static int build_status(uint8_t *out, size_t cap, uint8_t code, uint8_t op, int status)
{
	if (cap < 4) {
		return -ENOMEM;
	}
	out[0] = code;
	out[1] = op;
	put_u16(&out[2], (uint16_t)blefs_wire_err(status));
	return 4;
}

int blefs_build_result(uint8_t *out, size_t cap, uint8_t op, int status)
{
	return build_status(out, cap, BLEFS_RSP_RESULT, op, status);
}

int blefs_build_error(uint8_t *out, size_t cap, uint8_t op, int code)
{
	return build_status(out, cap, BLEFS_RSP_ERROR, op, code);
}

int blefs_build_changed(uint8_t *out, size_t cap, uint32_t counter)
{
	if (cap < 5) {
		return -ENOMEM;
	}
	out[0] = BLEFS_RSP_CHANGED;
	put_u32(&out[1], counter);
	return 5;
}

int16_t blefs_wire_err(int err)
{
	if (err >= 0) {
		return 0;
	}
	switch (-err) {
	case ENOTEMPTY:
		return BLEFS_WIRE_ENOTEMPTY;
	case ENAMETOOLONG:
		return BLEFS_WIRE_ENAMETOOLONG;
	/* Fijos por si la libc los numera de otra forma (glibc en native_sim). */
	case ENOTSUP:
		return -134;
	case ECANCELED:
		return -140;
	default:
		break;
	}
	return err < INT16_MIN ? INT16_MIN : (int16_t)err;
}

int blefs_op_has_result(uint8_t op)
{
	switch (op) {
	case BLEFS_OP_DELETE:
	case BLEFS_OP_MKDIR:
	case BLEFS_OP_RENAME:
	case BLEFS_OP_WRITE_START:
	case BLEFS_OP_WRITE_END:
		return 1;
	default:
		return 0;
	}
}

/* ------------------------------------------------------------------------ */
/* CRC32 (zlib)                                                              */
/* ------------------------------------------------------------------------ */

/* Tabla de 16 entradas (un nibble por paso): 64 bytes de flash y ~10x mas
 * rapido que bit a bit; de sobra frente a lo que da la radio. */
static const uint32_t crc_nibble[16] = {
	0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4,
	0x4DB26158, 0x5005713C, 0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C,
	0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C,
};

uint32_t blefs_crc32(uint32_t crc, const void *data, size_t len)
{
	const uint8_t *p = data;

	crc = ~crc;
	while (len--) {
		crc ^= *p++;
		crc = (crc >> 4) ^ crc_nibble[crc & 0x0F];
		crc = (crc >> 4) ^ crc_nibble[crc & 0x0F];
	}
	return ~crc;
}

/* ------------------------------------------------------------------------ */
/* UUID                                                                      */
/* ------------------------------------------------------------------------ */

static int hex_val(char c)
{
	if (c >= '0' && c <= '9') {
		return c - '0';
	}
	if (c >= 'a' && c <= 'f') {
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F') {
		return c - 'A' + 10;
	}
	return -1;
}

int blefs_uuid_parse(const char *str, uint8_t out[16])
{
	uint8_t be[16];
	size_t n = 0;

	if (strlen(str) != 36) {
		return -EINVAL;
	}
	for (size_t i = 0; i < 36;) {
		if (i == 8 || i == 13 || i == 18 || i == 23) {
			if (str[i] != '-') {
				return -EINVAL;
			}
			i++;
			continue;
		}

		int hi = hex_val(str[i]);
		int lo = hex_val(str[i + 1]);

		if (hi < 0 || lo < 0) {
			return -EINVAL;
		}
		be[n++] = (uint8_t)((hi << 4) | lo);
		i += 2;
	}
	for (size_t i = 0; i < 16; i++) {
		out[i] = be[15 - i];
	}
	return 0;
}

const char *blefs_op_name(uint8_t op)
{
	switch (op) {
	case BLEFS_OP_INFO:
		return "INFO";
	case BLEFS_OP_LIST:
		return "LIST";
	case BLEFS_OP_READ:
		return "READ";
	case BLEFS_OP_CANCEL:
		return "CANCEL";
	case BLEFS_OP_DELETE:
		return "DELETE";
	case BLEFS_OP_MKDIR:
		return "MKDIR";
	case BLEFS_OP_RENAME:
		return "RENAME";
	case BLEFS_OP_WRITE_START:
		return "WRITE_START";
	case BLEFS_OP_WRITE_DATA:
		return "WRITE_DATA";
	case BLEFS_OP_WRITE_END:
		return "WRITE_END";
	default:
		return "?";
	}
}
