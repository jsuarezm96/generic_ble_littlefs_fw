/*
 * Tests de src/blefs_proto.c: parseo de ordenes, construccion de
 * respuestas, rutas, UUID y CRC32. Los bytes esperados salen de
 * config/device.json y de fakeSensor.ts de la app.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "blefs_proto.h"

static struct blefs_cmd cmd;
static uint8_t out[300];

#define PARSE(...)                                                                                 \
	({                                                                                         \
		static const uint8_t _b[] = {__VA_ARGS__};                                         \
		blefs_parse(_b, sizeof(_b), &cmd);                                                 \
	})

#define EXPECT_BYTES(len, ...)                                                                     \
	do {                                                                                       \
		static const uint8_t _e[] = {__VA_ARGS__};                                         \
		zassert_equal((len), sizeof(_e), "length %d, expected %u", (int)(len),             \
			      (unsigned)sizeof(_e));                                               \
		zassert_mem_equal(out, _e, sizeof(_e));                                            \
	} while (0)

/* Mensaje con una ruta: op + [prefijo] + str8(path). */
static size_t with_path(uint8_t *buf, const uint8_t *prefix, size_t plen, const char *path)
{
	size_t n = strlen(path);

	memcpy(buf, prefix, plen);
	buf[plen] = (uint8_t)n;
	memcpy(&buf[plen + 1], path, n);
	return plen + 1 + n;
}

/* ------------------------------------------------------------------------ */
/* CRC32                                                                     */
/* ------------------------------------------------------------------------ */

/* Referencia bit a bit (zlib) para comparar con la de la tabla. */
static uint32_t crc_ref(const uint8_t *p, size_t n)
{
	uint32_t c = 0xFFFFFFFFu;

	while (n--) {
		c ^= *p++;
		for (int k = 0; k < 8; k++) {
			c = (c >> 1) ^ (0xEDB88320u & -(c & 1));
		}
	}
	return ~c;
}

ZTEST(blefs_crc, test_known_vectors)
{
	zassert_equal(blefs_crc32(0, "", 0), 0);
	zassert_equal(blefs_crc32(0, "123456789", 9), 0xCBF43926u);
	zassert_equal(blefs_crc32(0, "The quick brown fox jumps over the lazy dog", 43),
		      0x414FA339u);
	zassert_equal(blefs_crc32(0, "a", 1), 0xE8B7BE43u);
}

ZTEST(blefs_crc, test_incremental_equals_whole)
{
	static uint8_t data[10000];

	/* El patron de /ejemplos/datos.bin (src/blefs_fs.c). */
	for (uint32_t i = 0; i < sizeof(data); i++) {
		data[i] = (uint8_t)(i ^ (i >> 8));
	}

	uint32_t whole = blefs_crc32(0, data, sizeof(data));

	zassert_equal(whole, crc_ref(data, sizeof(data)));

	/* Como al reanudar: prefijo hasta el offset y luego trozos de 244. */
	for (size_t split = 0; split <= sizeof(data); split += 1237) {
		uint32_t c = blefs_crc32(0, data, split);

		for (size_t pos = split; pos < sizeof(data); pos += 244) {
			size_t n = MIN(244, sizeof(data) - pos);

			c = blefs_crc32(c, &data[pos], n);
		}
		zassert_equal(c, whole, "split at %u", (unsigned)split);
	}
}

ZTEST(blefs_crc, test_all_byte_values)
{
	uint8_t data[256];

	for (int i = 0; i < 256; i++) {
		data[i] = (uint8_t)i;
	}
	zassert_equal(blefs_crc32(0, data, sizeof(data)), crc_ref(data, sizeof(data)));
	zassert_equal(blefs_crc32(0, data, sizeof(data)), 0x29058C73u);
}

ZTEST_SUITE(blefs_crc, NULL, NULL, NULL, NULL, NULL);

/* ------------------------------------------------------------------------ */
/* Parseo                                                                    */
/* ------------------------------------------------------------------------ */

ZTEST(blefs_parse, test_info_and_cancel)
{
	zassert_equal(PARSE(0x01), 0);
	zassert_equal(cmd.op, BLEFS_OP_INFO);
	zassert_equal(PARSE(0x04), 0);
	zassert_equal(cmd.op, BLEFS_OP_CANCEL);
	/* Bytes de mas. */
	zassert_equal(PARSE(0x01, 0x00), -EINVAL);
	zassert_equal(cmd.op, BLEFS_OP_INFO);
}

ZTEST(blefs_parse, test_empty_and_unknown)
{
	zassert_equal(blefs_parse(NULL, 0, &cmd), -EINVAL);
	zassert_equal(PARSE(0x7F, 1, 2), -ENOTSUP);
	zassert_equal(cmd.op, 0x7F, "op is kept to answer 8F 7F");
	zassert_equal(PARSE(0x81), -ENOTSUP);
}

ZTEST(blefs_parse, test_list_paths)
{
	zassert_equal(PARSE(0x02, 1, '/'), 0);
	zassert_equal(cmd.op, BLEFS_OP_LIST);
	zassert_str_equal(cmd.path, "/");

	zassert_equal(PARSE(0x02, 4, '/', 'a', '/', 'b'), 0);
	zassert_str_equal(cmd.path, "/a/b");

	/* "/" final admitida. */
	zassert_equal(PARSE(0x02, 3, '/', 'a', '/'), 0);

	/* UTF-8 tal cual. */
	zassert_equal(PARSE(0x02, 3, '/', 0xC3, 0xB1), 0);
	zassert_str_equal(cmd.path, "/\xC3\xB1");
}

ZTEST(blefs_parse, test_bad_paths)
{
	zassert_equal(PARSE(0x02, 0), -EINVAL, "empty");
	zassert_equal(PARSE(0x02, 1, 'a'), -EINVAL, "no leading slash");
	zassert_equal(PARSE(0x02, 3, '/', '/', 'a'), -EINVAL, "double slash");
	zassert_equal(PARSE(0x02, 3, '/', '.', '.'), -EINVAL, "..");
	zassert_equal(PARSE(0x02, 5, '/', '.', '.', '/', 'x'), -EINVAL, "../x");
	zassert_equal(PARSE(0x02, 4, '/', 'a', '/', '.'), -EINVAL, ".");
	zassert_equal(PARSE(0x02, 3, '/', 0, 'a'), -EINVAL, "NUL");
	zassert_equal(PARSE(0x02, 3, '/', '\\', 'a'), -EINVAL, "backslash");
	/* Pero "..." o ".a" son nombres validos. */
	zassert_equal(PARSE(0x02, 4, '/', '.', '.', '.'), 0);
	zassert_equal(PARSE(0x02, 3, '/', '.', 'a'), 0);
}

ZTEST(blefs_parse, test_truncated_str8)
{
	zassert_equal(PARSE(0x02), -EINVAL, "no length byte");
	zassert_equal(PARSE(0x02, 5, '/', 'a'), -EINVAL, "length past the end");
	zassert_equal(PARSE(0x02, 1, '/', 'x'), -EINVAL, "trailing byte");
}

ZTEST(blefs_parse, test_path_length_limit)
{
	char path[BLEFS_PATH_MAX + 2];
	uint8_t buf[BLEFS_PATH_MAX + 4];
	const uint8_t op = BLEFS_OP_LIST;

	memset(path, 'x', sizeof(path));
	path[0] = '/';

	path[BLEFS_PATH_MAX] = '\0';
	zassert_equal(blefs_parse(buf, with_path(buf, &op, 1, path), &cmd), 0);
	zassert_equal(strlen(cmd.path), BLEFS_PATH_MAX);

	path[BLEFS_PATH_MAX] = 'x';
	path[BLEFS_PATH_MAX + 1] = '\0';
	zassert_equal(blefs_parse(buf, with_path(buf, &op, 1, path), &cmd), -ENAMETOOLONG);
}

ZTEST(blefs_parse, test_read)
{
	/* 03 offset:u32 ruta:str8 */
	zassert_equal(PARSE(0x03, 0x10, 0x27, 0x00, 0x00, 2, '/', 'f'), 0);
	zassert_equal(cmd.op, BLEFS_OP_READ);
	zassert_equal(cmd.offset, 10000);
	zassert_str_equal(cmd.path, "/f");

	zassert_equal(PARSE(0x03, 0xFF, 0xFF, 0xFF, 0xFF, 2, '/', 'f'), 0);
	zassert_equal(cmd.offset, 0xFFFFFFFFu);

	zassert_equal(PARSE(0x03, 0x00, 0x00, 0x00), -EINVAL);
	zassert_equal(PARSE(0x03, 0x00, 0x00, 0x00, 0x00), -EINVAL, "no path");
}

ZTEST(blefs_parse, test_delete_mkdir)
{
	zassert_equal(PARSE(0x05, 2, '/', 'a'), 0);
	zassert_equal(cmd.op, BLEFS_OP_DELETE);
	zassert_equal(PARSE(0x06, 2, '/', 'd'), 0);
	zassert_equal(cmd.op, BLEFS_OP_MKDIR);
	zassert_str_equal(cmd.path, "/d");
}

ZTEST(blefs_parse, test_rename)
{
	zassert_equal(PARSE(0x07, 2, '/', 'a', 3, '/', 'b', 'c'), 0);
	zassert_equal(cmd.op, BLEFS_OP_RENAME);
	zassert_str_equal(cmd.path, "/a");
	zassert_str_equal(cmd.path2, "/bc");

	zassert_equal(PARSE(0x07, 2, '/', 'a'), -EINVAL, "missing target");
	zassert_equal(PARSE(0x07, 2, '/', 'a', 1, 'b'), -EINVAL, "bad target");
}

ZTEST(blefs_parse, test_write)
{
	zassert_equal(PARSE(0x08, 0x00, 0x01, 0x00, 0x00, 4, '/', 'u', 'p', 'l'), 0);
	zassert_equal(cmd.op, BLEFS_OP_WRITE_START);
	zassert_equal(cmd.size, 256);
	zassert_str_equal(cmd.path, "/upl");

	zassert_equal(PARSE(0x09, 0xF4, 0x00, 0x00, 0x00, 0xAA, 0xBB, 0xCC), 0);
	zassert_equal(cmd.op, BLEFS_OP_WRITE_DATA);
	zassert_equal(cmd.offset, 244);
	zassert_equal(cmd.data_len, 3);
	zassert_equal(cmd.data[0], 0xAA);
	zassert_equal(cmd.data[2], 0xCC);

	/* Trozo vacio: valido (lo decide la capa de archivos). */
	zassert_equal(PARSE(0x09, 0, 0, 0, 0), 0);
	zassert_equal(cmd.data_len, 0);
	zassert_equal(PARSE(0x09, 0, 0, 0), -EINVAL);

	zassert_equal(PARSE(0x0A, 0x26, 0x39, 0xF4, 0xCB), 0);
	zassert_equal(cmd.op, BLEFS_OP_WRITE_END);
	zassert_equal(cmd.crc, 0xCBF43926u);
	zassert_equal(PARSE(0x0A, 1, 2, 3), -EINVAL);
	zassert_equal(PARSE(0x0A, 1, 2, 3, 4, 5), -EINVAL);
}

ZTEST_SUITE(blefs_parse, NULL, NULL, NULL, NULL, NULL);

/* ------------------------------------------------------------------------ */
/* Construccion                                                              */
/* ------------------------------------------------------------------------ */

ZTEST(blefs_build, test_info)
{
	int n = blefs_build_info(out, sizeof(out), 0x00200000, 0x1234, "fake");

	EXPECT_BYTES(n, 0x81, 0x01, 0x00, 0x00, 0x20, 0x00, 0x34, 0x12, 0x00, 0x00, 4, 'f', 'a',
		     'k', 'e');
}

ZTEST(blefs_build, test_list)
{
	int n = blefs_build_entry(out, sizeof(out), BLEFS_ENTRY_FILE, 10000, "datos.bin");

	EXPECT_BYTES(n, 0x82, 0x01, 0x10, 0x27, 0x00, 0x00, 9, 'd', 'a', 't', 'o', 's', '.', 'b',
		     'i', 'n');

	n = blefs_build_entry(out, sizeof(out), BLEFS_ENTRY_DIR, 0, "d");
	EXPECT_BYTES(n, 0x82, 0x02, 0, 0, 0, 0, 1, 'd');

	n = blefs_build_list_end(out, sizeof(out), 258);
	EXPECT_BYTES(n, 0x83, 0x02, 0x01);
}

ZTEST(blefs_build, test_read)
{
	int n = blefs_build_read_start(out, sizeof(out), 10000, 244);

	EXPECT_BYTES(n, 0x84, 0x10, 0x27, 0, 0, 0xF4, 0, 0, 0);

	n = blefs_build_read_end(out, sizeof(out), 10000, 0xCBF43926u);
	EXPECT_BYTES(n, 0x85, 0x10, 0x27, 0, 0, 0x26, 0x39, 0xF4, 0xCB);
}

ZTEST(blefs_build, test_result_and_error)
{
	int n = blefs_build_result(out, sizeof(out), BLEFS_OP_DELETE, 0);

	EXPECT_BYTES(n, 0x8E, 0x05, 0x00, 0x00);

	n = blefs_build_result(out, sizeof(out), BLEFS_OP_DELETE, -ENOENT);
	EXPECT_BYTES(n, 0x8E, 0x05, 0xFE, 0xFF);

	n = blefs_build_error(out, sizeof(out), BLEFS_OP_LIST, -EBUSY);
	EXPECT_BYTES(n, 0x8F, 0x02, 0xF0, 0xFF);

	n = blefs_build_error(out, sizeof(out), BLEFS_OP_READ, -EINVAL);
	EXPECT_BYTES(n, 0x8F, 0x03, 0xEA, 0xFF);

	n = blefs_build_changed(out, sizeof(out), 7);
	EXPECT_BYTES(n, 0x86, 7, 0, 0, 0);
}

ZTEST(blefs_build, test_wire_errors_match_app_table)
{
	/* config/device.json "errors" */
	zassert_equal(blefs_wire_err(0), 0);
	zassert_equal(blefs_wire_err(5), 0, "positive is success");
	zassert_equal(blefs_wire_err(-ENOENT), -2);
	zassert_equal(blefs_wire_err(-EIO), -5);
	zassert_equal(blefs_wire_err(-ENOMEM), -12);
	zassert_equal(blefs_wire_err(-EACCES), -13);
	zassert_equal(blefs_wire_err(-EBUSY), -16);
	zassert_equal(blefs_wire_err(-EEXIST), -17);
	zassert_equal(blefs_wire_err(-EINVAL), -22);
	zassert_equal(blefs_wire_err(-ENOSPC), -28);
	zassert_equal(blefs_wire_err(-ENOTEMPTY), -39);
	zassert_equal(blefs_wire_err(-ENAMETOOLONG), -36);
	zassert_equal(blefs_wire_err(-ENOTSUP), -134);
	zassert_equal(blefs_wire_err(-ECANCELED), -140);
	zassert_equal(blefs_wire_err(-100000), INT16_MIN);

	int n = blefs_build_result(out, sizeof(out), BLEFS_OP_DELETE, -ENOTEMPTY);

	EXPECT_BYTES(n, 0x8E, 0x05, 0xD9, 0xFF);
}

ZTEST(blefs_build, test_does_not_overflow)
{
	zassert_equal(blefs_build_info(out, 14, 0, 0, "fake"), -ENOMEM);
	zassert_equal(blefs_build_info(out, 15, 0, 0, "fake"), 15);
	zassert_equal(blefs_build_entry(out, 7, 1, 0, "a"), -ENOMEM);
	zassert_equal(blefs_build_entry(out, 8, 1, 0, "a"), 8);
	zassert_equal(blefs_build_list_end(out, 2, 0), -ENOMEM);
	zassert_equal(blefs_build_read_start(out, 8, 0, 0), -ENOMEM);
	zassert_equal(blefs_build_result(out, 3, 5, 0), -ENOMEM);
	zassert_equal(blefs_build_changed(out, 4, 0), -ENOMEM);

	char name[300];

	memset(name, 'n', sizeof(name) - 1);
	name[sizeof(name) - 1] = '\0';
	zassert_equal(blefs_build_entry(out, sizeof(out), 1, 0, name), -ENOMEM, "> 255 bytes");
}

ZTEST(blefs_build, test_result_ops)
{
	zassert_true(blefs_op_has_result(BLEFS_OP_DELETE));
	zassert_true(blefs_op_has_result(BLEFS_OP_MKDIR));
	zassert_true(blefs_op_has_result(BLEFS_OP_RENAME));
	zassert_true(blefs_op_has_result(BLEFS_OP_WRITE_START));
	zassert_true(blefs_op_has_result(BLEFS_OP_WRITE_END));
	zassert_false(blefs_op_has_result(BLEFS_OP_INFO));
	zassert_false(blefs_op_has_result(BLEFS_OP_LIST));
	zassert_false(blefs_op_has_result(BLEFS_OP_READ));
	zassert_false(blefs_op_has_result(BLEFS_OP_WRITE_DATA));
}

ZTEST_SUITE(blefs_build, NULL, NULL, NULL, NULL, NULL);

/* ------------------------------------------------------------------------ */
/* Rutas y UUID                                                              */
/* ------------------------------------------------------------------------ */

ZTEST(blefs_paths, test_to_fs)
{
	char buf[32];

	zassert_equal(blefs_path_to_fs("/lfs", "/", buf, sizeof(buf)), 0);
	zassert_str_equal(buf, "/lfs");
	zassert_equal(blefs_path_to_fs("/lfs", "/a/b.txt", buf, sizeof(buf)), 0);
	zassert_str_equal(buf, "/lfs/a/b.txt");
	zassert_equal(blefs_path_to_fs("/lfs/", "/a/", buf, sizeof(buf)), 0);
	zassert_str_equal(buf, "/lfs/a");
	zassert_equal(blefs_path_to_fs("/", "/", buf, sizeof(buf)), 0);
	zassert_str_equal(buf, "/");
	zassert_equal(blefs_path_to_fs("/", "/x", buf, sizeof(buf)), 0);
	zassert_str_equal(buf, "/x");

	zassert_equal(blefs_path_to_fs("/lfs", "a", buf, sizeof(buf)), -EINVAL);
	zassert_equal(blefs_path_to_fs("/lfs", "/../x", buf, sizeof(buf)), -EINVAL);
	zassert_equal(blefs_path_to_fs("/lfs", "/abc", buf, 8), -ENAMETOOLONG);
	zassert_equal(blefs_path_to_fs("/lfs", "/abc", buf, 9), 0);
}

ZTEST(blefs_paths, test_basename)
{
	zassert_str_equal(blefs_path_basename("/a/b"), "b");
	zassert_str_equal(blefs_path_basename("/a"), "a");
	zassert_str_equal(blefs_path_basename("/"), "");
}

ZTEST(blefs_paths, test_uuid)
{
	uint8_t u[16];
	static const uint8_t expected[16] = {0x6f, 0x5e, 0x4d, 0x3c, 0x2b, 0x1a, 0x3d, 0x9c,
					     0x5a, 0x4f, 0x1e, 0x0b, 0x01, 0x00, 0x00, 0xf5};

	zassert_equal(blefs_uuid_parse("f5000001-0b1e-4f5a-9c3d-1a2b3c4d5e6f", u), 0);
	zassert_mem_equal(u, expected, 16);
	zassert_equal(blefs_uuid_parse("F5000001-0B1E-4F5A-9C3D-1A2B3C4D5E6F", u), 0);
	zassert_mem_equal(u, expected, 16);

	zassert_equal(blefs_uuid_parse("f5000001-0b1e-4f5a-9c3d-1a2b3c4d5e6", u), -EINVAL);
	zassert_equal(blefs_uuid_parse("f5000001x0b1e-4f5a-9c3d-1a2b3c4d5e6f", u), -EINVAL);
	zassert_equal(blefs_uuid_parse("g5000001-0b1e-4f5a-9c3d-1a2b3c4d5e6f", u), -EINVAL);
	zassert_equal(blefs_uuid_parse("", u), -EINVAL);
}

ZTEST_SUITE(blefs_paths, NULL, NULL, NULL, NULL, NULL);
