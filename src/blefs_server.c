/*
 * Hilo de trabajo de BLE-FS. Ver blefs_server.h.
 *
 * El callback de escritura GATT solo copia la orden a cmd_q. Este hilo la
 * parsea (blefs_proto), la ejecuta (blefs_fs) y contesta (blefs_gatt).
 *
 * Una orden a la vez. Mientras se manda un archivo (READ) se mira la cola
 * entre trozo y trozo: CANCEL o una desconexion cortan el envio; cualquier
 * otra orden recibe 8F orden -EBUSY. Durante una subida (WRITE_START ..
 * WRITE_END) solo se aceptan WRITE_DATA, WRITE_END, CANCEL y un WRITE_START
 * nuevo (que descarta la anterior); el resto, -EBUSY.
 */

#include "blefs_server.h"

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

#include "blefs_fs.h"
#include "blefs_gatt.h"
#include "blefs_proto.h"

LOG_MODULE_REGISTER(blefs, CONFIG_BLEFS_LOG_LEVEL);

enum msg_kind {
	MSG_CMD,
	MSG_DISCONNECTED,
	MSG_CHANGED,
};

struct msg {
	uint8_t kind;
	uint16_t len;
	uint8_t data[BLEFS_RX_MAX];
};

K_MSGQ_DEFINE(cmd_q, sizeof(struct msg), CONFIG_BLEFS_CMD_QUEUE_DEPTH, 4);

static atomic_t link_up;
static atomic_t changes;
/* Sube en cada conexion y desconexion: un READ de una conexion anterior no
 * sigue mandando a la siguiente aunque la app reconecte muy rapido. */
static atomic_t link_gen;

/* Error de un WRITE_DATA: la subida ya se ha descartado; lo que siga de
 * datos se ignora y WRITE_END devuelve este codigo. */
static int upload_failed;
static int64_t upload_started_ms;

/* Del hilo de trabajo: estaticos para no cargar su pila. */
static struct msg cur;
static struct msg peeked;
static struct blefs_cmd cmd;
static uint8_t tx[BLEFS_TX_MAX];
static uint8_t chunk[BLEFS_TX_MAX];
static uint8_t prefix_buf[1024];
static struct fs_file_t read_file;

/* ------------------------------------------------------------------------ */
/* Desde el stack de Bluetooth                                               */
/* ------------------------------------------------------------------------ */

int blefs_server_submit(const uint8_t *buf, size_t len)
{
	/* Solo lo llama el callback GATT (un hilo, el RX de Bluetooth). */
	static struct msg in;

	if (len == 0) {
		return -EINVAL;
	}
	if (len > sizeof(in.data)) {
		return -EMSGSIZE;
	}
	in.kind = MSG_CMD;
	in.len = len;
	memcpy(in.data, buf, len);

	return k_msgq_put(&cmd_q, &in, K_MSEC(CONFIG_BLEFS_RX_QUEUE_TIMEOUT_MS)) ? -EAGAIN : 0;
}

void blefs_server_connected(void)
{
	/* Sin purgar: el aviso de la desconexion anterior tiene que llegar al
	 * hilo (cierra la subida que hubiera). */
	atomic_inc(&link_gen);
	atomic_set(&link_up, 1);
}

void blefs_server_disconnected(void)
{
	static const struct msg disc = {.kind = MSG_DISCONNECTED};

	atomic_set(&link_up, 0);
	atomic_inc(&link_gen);
	/* Lo que quedara de esta conexion ya no vale. */
	k_msgq_purge(&cmd_q);
	(void)k_msgq_put(&cmd_q, &disc, K_NO_WAIT);
}

void blefs_notify_changed(void)
{
	static const struct msg chg = {.kind = MSG_CHANGED};

	atomic_inc(&changes);
	if (atomic_get(&link_up)) {
		(void)k_msgq_put(&cmd_q, &chg, K_NO_WAIT);
	}
}

/* ------------------------------------------------------------------------ */
/* Respuestas                                                                */
/* ------------------------------------------------------------------------ */

static void send(int len)
{
	if (len < 0) {
		LOG_ERR("Reply does not fit (%d)", len);
		return;
	}
	LOG_HEXDUMP_DBG(tx, len, "tx");

	int err = blefs_gatt_send_response(tx, len);

	if (err) {
		LOG_WRN("Reply not sent: %d", err);
	}
}

/* 8E para las ordenes con resultado; 8F para las demas. */
static void send_status(uint8_t op, int status)
{
	if (blefs_op_has_result(op)) {
		LOG_INF("tx %s result %d", blefs_op_name(op), blefs_wire_err(status));
		send(blefs_build_result(tx, sizeof(tx), op, status));
	} else {
		LOG_INF("tx %s error %d", blefs_op_name(op), blefs_wire_err(status));
		send(blefs_build_error(tx, sizeof(tx), op, status));
	}
}

static void send_error(uint8_t op, int code)
{
	LOG_INF("tx %s error %d", blefs_op_name(op), blefs_wire_err(code));
	send(blefs_build_error(tx, sizeof(tx), op, code));
}

static void send_changed(void)
{
	uint32_t n = (uint32_t)atomic_get(&changes);

	LOG_INF("tx CHANGED %u", n);
	send(blefs_build_changed(tx, sizeof(tx), n));
}

/* ------------------------------------------------------------------------ */
/* Ordenes                                                                   */
/* ------------------------------------------------------------------------ */

static void on_disconnected(void)
{
	if (blefs_fs_upload_active()) {
		blefs_fs_upload_abort();
	}
	upload_failed = 0;
}

static void do_info(void)
{
	uint32_t total;
	uint32_t used;
	int err = blefs_fs_info(&total, &used);

	if (err) {
		send_error(BLEFS_OP_INFO, err);
		return;
	}
	LOG_INF("tx INFO total %u used %u label \"%s\"", total, used, CONFIG_BLEFS_LABEL);
	send(blefs_build_info(tx, sizeof(tx), total, used, CONFIG_BLEFS_LABEL));
}

struct list_ctx {
	uint16_t count;
	size_t max;
};

static int list_entry(void *ctx, const struct fs_dirent *e)
{
	struct list_ctx *lc = ctx;
	bool dir = e->type == FS_DIR_ENTRY_DIR;
	int len = blefs_build_entry(tx, lc->max, dir ? BLEFS_ENTRY_DIR : BLEFS_ENTRY_FILE,
				    dir ? 0 : (uint32_t)e->size, e->name);

	if (len < 0) {
		/* No cabe en una notificacion (MTU pequena y nombre largo). */
		LOG_WRN("Entry \"%s\" skipped: name too long for MTU", e->name);
		return 0;
	}
	LOG_DBG("tx ENTRY %s %s %u", dir ? "dir " : "file", e->name, (uint32_t)e->size);
	LOG_HEXDUMP_DBG(tx, len, "tx");

	int err = blefs_gatt_send_response(tx, len);

	if (err) {
		return err;
	}
	if (lc->count < UINT16_MAX) {
		lc->count++;
	}
	return 0;
}

static void do_list(void)
{
	struct list_ctx lc = {.max = blefs_gatt_payload_max()};
	int err = blefs_fs_list(cmd.path, list_entry, &lc);

	if (err) {
		send_error(BLEFS_OP_LIST, err);
		return;
	}
	LOG_INF("tx LIST %s: %u entries", cmd.path, lc.count);
	send(blefs_build_list_end(tx, sizeof(tx), lc.count));
}

/*
 * Entre trozo y trozo de un READ: true si hay que parar (CANCEL o
 * desconexion; se dejan en la cola para el bucle principal). Las demas
 * ordenes reciben -EBUSY.
 */
static bool read_interrupted(atomic_val_t gen)
{
	if (!atomic_get(&link_up) || atomic_get(&link_gen) != gen) {
		return true;
	}
	while (k_msgq_peek(&cmd_q, &peeked) == 0) {
		if (peeked.kind == MSG_DISCONNECTED ||
		    (peeked.kind == MSG_CMD && peeked.data[0] == BLEFS_OP_CANCEL)) {
			return true;
		}
		if (k_msgq_get(&cmd_q, &peeked, K_NO_WAIT)) {
			break;
		}
		/* Entre peek y get pudo entrar una desconexion (purga + aviso). */
		if (peeked.kind == MSG_DISCONNECTED) {
			on_disconnected();
			return true;
		}
		if (peeked.kind == MSG_CHANGED) {
			send_changed();
			continue;
		}
		LOG_WRN("rx %s while sending a file: busy", blefs_op_name(peeked.data[0]));
		send_error(peeked.data[0], -EBUSY);
	}
	return false;
}

static void do_read(void)
{
	uint32_t size;
	uint32_t pos = 0;
	uint32_t crc = 0;
	int64_t t0 = k_uptime_get();
	atomic_val_t gen = atomic_get(&link_gen);
	int err = blefs_fs_open_read(&read_file, cmd.path, &size);

	if (err) {
		send_error(BLEFS_OP_READ, err);
		return;
	}
	if (cmd.offset > size) {
		(void)fs_close(&read_file);
		send_error(BLEFS_OP_READ, -EINVAL);
		return;
	}

	/* El CRC es siempre del archivo entero: al reanudar, primero el de lo
	 * que ya tiene la app. */
	while (pos < cmd.offset) {
		ssize_t n = fs_read(&read_file, prefix_buf, MIN(sizeof(prefix_buf), cmd.offset - pos));

		if (n <= 0) {
			err = n < 0 ? (int)n : -EIO;
			send_error(BLEFS_OP_READ, err);
			goto out;
		}
		crc = blefs_crc32(crc, prefix_buf, n);
		pos += n;
		if (read_interrupted(gen)) {
			LOG_INF("READ %s cancelled while resuming", cmd.path);
			goto out;
		}
	}

	size_t step = blefs_gatt_payload_max();

	LOG_INF("tx READ start %s size %u offset %u (chunks of %u)", cmd.path, size, cmd.offset,
		step);
	send(blefs_build_read_start(tx, sizeof(tx), size, cmd.offset));

	while (pos < size) {
		if (read_interrupted(gen)) {
			LOG_INF("READ %s cancelled at byte %u of %u", cmd.path, pos, size);
			goto out;
		}

		ssize_t n = fs_read(&read_file, chunk, MIN(step, size - pos));

		if (n <= 0) {
			err = n < 0 ? (int)n : -EIO;
			LOG_ERR("Read failed at byte %u: %d", pos, err);
			send_error(BLEFS_OP_READ, err);
			goto out;
		}
		crc = blefs_crc32(crc, chunk, n);
		err = blefs_gatt_send_data(chunk, n);
		if (err) {
			LOG_WRN("Data not sent at byte %u: %d", pos, err);
			goto out;
		}
		pos += n;
	}

	int64_t ms = k_uptime_get() - t0;

	LOG_INF("tx READ end %s size %u crc 0x%08x (%u bytes in %lld ms)", cmd.path, size, crc,
		size - cmd.offset, ms);
	send(blefs_build_read_end(tx, sizeof(tx), size, crc));

out:
	(void)fs_close(&read_file);
}

static void do_write_start(void)
{
	upload_failed = 0;
	upload_started_ms = k_uptime_get();
	send_status(BLEFS_OP_WRITE_START, blefs_fs_upload_start(cmd.path, cmd.size));
}

static void do_write_data(void)
{
	LOG_DBG("rx WRITE_DATA offset %u len %u", cmd.offset, cmd.data_len);

	if (upload_failed) {
		return;
	}

	bool was_active = blefs_fs_upload_active();
	int err = blefs_fs_upload_data(cmd.offset, cmd.data, cmd.data_len);

	if (err) {
		LOG_WRN("WRITE_DATA at %u (%u bytes) failed: %d", cmd.offset, cmd.data_len, err);
		send_error(BLEFS_OP_WRITE_DATA, err);
		if (was_active) {
			blefs_fs_upload_abort();
			upload_failed = err;
		}
	}
}

static void do_write_end(void)
{
	int err;

	if (upload_failed) {
		err = upload_failed;
		upload_failed = 0;
	} else {
		err = blefs_fs_upload_end(cmd.crc);
		if (!err) {
			LOG_INF("Upload took %lld ms", k_uptime_get() - upload_started_ms);
		}
	}
	send_status(BLEFS_OP_WRITE_END, err);
}

static void log_rx(void)
{
	switch (cmd.op) {
	case BLEFS_OP_READ:
		LOG_INF("rx READ %s offset %u", cmd.path, cmd.offset);
		break;
	case BLEFS_OP_WRITE_START:
		LOG_INF("rx WRITE_START %s size %u", cmd.path, cmd.size);
		break;
	case BLEFS_OP_WRITE_END:
		LOG_INF("rx WRITE_END crc 0x%08x", cmd.crc);
		break;
	case BLEFS_OP_RENAME:
		LOG_INF("rx RENAME %s -> %s", cmd.path, cmd.path2);
		break;
	case BLEFS_OP_WRITE_DATA:
		break;
	default:
		LOG_INF("rx %s %s", blefs_op_name(cmd.op), cmd.path);
		break;
	}
}

static bool allowed_during_upload(uint8_t op)
{
	return op == BLEFS_OP_WRITE_START || op == BLEFS_OP_WRITE_DATA ||
	       op == BLEFS_OP_WRITE_END || op == BLEFS_OP_CANCEL;
}

static void handle_cmd(void)
{
	LOG_HEXDUMP_DBG(cur.data, cur.len, "rx");

	int err = blefs_parse(cur.data, cur.len, &cmd);

	if (err) {
		LOG_WRN("rx %s (0x%02x, %u bytes) rejected: %d", blefs_op_name(cmd.op), cmd.op,
			cur.len, err);
		if (cmd.op == BLEFS_OP_WRITE_DATA && upload_failed) {
			return;
		}
		send_status(cmd.op, err);
		return;
	}
	log_rx();

	if (blefs_fs_upload_active() && !allowed_during_upload(cmd.op)) {
		LOG_WRN("rx %s during an upload: busy", blefs_op_name(cmd.op));
		send_error(cmd.op, -EBUSY);
		return;
	}

	switch (cmd.op) {
	case BLEFS_OP_INFO:
		do_info();
		break;
	case BLEFS_OP_LIST:
		do_list();
		break;
	case BLEFS_OP_READ:
		do_read();
		break;
	case BLEFS_OP_CANCEL:
		/* Un READ cortado ya ha parado; aqui solo queda la subida. */
		if (blefs_fs_upload_active()) {
			blefs_fs_upload_abort();
		}
		upload_failed = 0;
		break;
	case BLEFS_OP_DELETE:
		send_status(cmd.op, blefs_fs_delete(cmd.path));
		break;
	case BLEFS_OP_MKDIR:
		send_status(cmd.op, blefs_fs_mkdir(cmd.path));
		break;
	case BLEFS_OP_RENAME:
		send_status(cmd.op, blefs_fs_rename(cmd.path, cmd.path2));
		break;
	case BLEFS_OP_WRITE_START:
		do_write_start();
		break;
	case BLEFS_OP_WRITE_DATA:
		do_write_data();
		break;
	case BLEFS_OP_WRITE_END:
		do_write_end();
		break;
	default:
		break;
	}
}

static void worker(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (;;) {
		/* Una subida sin datos durante un rato se da por abandonada. */
		k_timeout_t wait = blefs_fs_upload_active()
					   ? K_MSEC(CONFIG_BLEFS_UPLOAD_TIMEOUT_MS)
					   : K_FOREVER;

		if (k_msgq_get(&cmd_q, &cur, wait)) {
			LOG_WRN("Upload idle for %d ms", CONFIG_BLEFS_UPLOAD_TIMEOUT_MS);
			blefs_fs_upload_abort();
			continue;
		}

		switch (cur.kind) {
		case MSG_CMD:
			handle_cmd();
			break;
		case MSG_DISCONNECTED:
			on_disconnected();
			break;
		case MSG_CHANGED:
			if (atomic_get(&link_up)) {
				send_changed();
			}
			break;
		default:
			break;
		}
	}
}

K_THREAD_DEFINE(blefs_worker, CONFIG_BLEFS_WORKER_STACK_SIZE, worker, NULL, NULL, NULL,
		CONFIG_BLEFS_WORKER_PRIORITY, 0, 0);
