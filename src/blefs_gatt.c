/*
 * Capa Bluetooth de BLE-FS. Ver blefs_gatt.h.
 *
 * Control de flujo de las notificaciones: un semaforo con
 * CONFIG_BLEFS_TX_CREDITS creditos. Cada notificacion toma uno y lo devuelve
 * cuando el stack la ha mandado (callback de bt_gatt_notify_cb). Si no hay
 * credito, el hilo que envia espera; si aun asi faltan buffers (-ENOMEM),
 * reintenta. Nunca se descarta un trozo ni se bloquea el stack.
 */

#include "blefs_gatt.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "blefs_proto.h"
#include "blefs_server.h"

LOG_MODULE_REGISTER(blefs_gatt, CONFIG_BLEFS_LOG_LEVEL);

BUILD_ASSERT(BT_L2CAP_RX_MTU >= CONFIG_BT_L2CAP_TX_MTU,
	     "BT_BUF_ACL_RX_SIZE tiene que ser al menos BT_L2CAP_TX_MTU + 4");
BUILD_ASSERT(CONFIG_BLEFS_TX_CREDITS <= CONFIG_BT_ATT_TX_COUNT,
	     "BLEFS_TX_CREDITS no puede superar BT_ATT_TX_COUNT");

/* Los UUID salen de Kconfig (texto) y se rellenan antes de bt_enable(). */
static struct bt_uuid_128 uuid_svc = {.uuid = {BT_UUID_TYPE_128}};
static struct bt_uuid_128 uuid_ctrl = {.uuid = {BT_UUID_TYPE_128}};
static struct bt_uuid_128 uuid_resp = {.uuid = {BT_UUID_TYPE_128}};
static struct bt_uuid_128 uuid_data = {.uuid = {BT_UUID_TYPE_128}};

static struct bt_conn *current_conn;
static struct k_spinlock conn_lock;

static K_SEM_DEFINE(tx_credits, 0, CONFIG_BLEFS_TX_CREDITS);

static char dev_name[CONFIG_BT_DEVICE_NAME_MAX + 1];

static void adv_work_handler(struct k_work *work);
static K_WORK_DEFINE(adv_work, adv_work_handler);

/* ------------------------------------------------------------------------ */
/* Servicio                                                                  */
/* ------------------------------------------------------------------------ */

static ssize_t on_control_write(struct bt_conn *conn, const struct bt_gatt_attr *attr,
				const void *buf, uint16_t len, uint16_t offset, uint8_t flags)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(attr);
	ARG_UNUSED(flags);

	if (offset != 0) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
	}

	/* Solo copiar a la cola: el trabajo lo hace blefs_server.c. */
	int err = blefs_server_submit(buf, len);

	switch (err) {
	case 0:
		return len;
	case -EMSGSIZE:
	case -EINVAL:
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
	default:
		LOG_WRN("Command queue full: write rejected");
		return BT_GATT_ERR(BT_ATT_ERR_INSUFFICIENT_RESOURCES);
	}
}

static void resp_ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	ARG_UNUSED(attr);
	LOG_INF("Response notifications %s", value == BT_GATT_CCC_NOTIFY ? "on" : "off");
}

static void data_ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	ARG_UNUSED(attr);
	LOG_INF("Data notifications %s", value == BT_GATT_CCC_NOTIFY ? "on" : "off");
}

/* Indices: 0 servicio, 1-2 control, 3-4 respuestas, 5 su CCC, 6-7 datos,
 * 8 su CCC. */
#define ATTR_RESP_VALUE 4
#define ATTR_DATA_VALUE 7

BT_GATT_SERVICE_DEFINE(blefs_svc,
	BT_GATT_PRIMARY_SERVICE(&uuid_svc.uuid),
	BT_GATT_CHARACTERISTIC(&uuid_ctrl.uuid,
			       BT_GATT_CHRC_WRITE | BT_GATT_CHRC_WRITE_WITHOUT_RESP,
			       BT_GATT_PERM_WRITE, NULL, on_control_write, NULL),
	BT_GATT_CHARACTERISTIC(&uuid_resp.uuid, BT_GATT_CHRC_NOTIFY, BT_GATT_PERM_NONE, NULL,
			       NULL, NULL),
	BT_GATT_CCC(resp_ccc_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
	BT_GATT_CHARACTERISTIC(&uuid_data.uuid, BT_GATT_CHRC_NOTIFY, BT_GATT_PERM_NONE, NULL,
			       NULL, NULL),
	BT_GATT_CCC(data_ccc_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
);

/* ------------------------------------------------------------------------ */
/* Notificaciones                                                            */
/* ------------------------------------------------------------------------ */

static struct bt_conn *conn_get(void)
{
	k_spinlock_key_t key = k_spin_lock(&conn_lock);
	struct bt_conn *conn = current_conn ? bt_conn_ref(current_conn) : NULL;

	k_spin_unlock(&conn_lock, key);
	return conn;
}

static bool conn_is_current(struct bt_conn *conn)
{
	k_spinlock_key_t key = k_spin_lock(&conn_lock);
	bool same = current_conn == conn;

	k_spin_unlock(&conn_lock, key);
	return same;
}

static void notify_sent(struct bt_conn *conn, void *user_data)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(user_data);
	k_sem_give(&tx_credits);
}

static int notify(int attr_index, const uint8_t *buf, size_t len)
{
	struct bt_conn *conn = conn_get();
	int err;

	if (!conn) {
		return -ENOTCONN;
	}

	for (;;) {
		if (k_sem_take(&tx_credits, K_MSEC(100)) != 0) {
			if (!conn_is_current(conn)) {
				err = -ENOTCONN;
				break;
			}
			continue;
		}

		struct bt_gatt_notify_params params = {
			.attr = &blefs_svc.attrs[attr_index],
			.data = buf,
			.len = len,
			.func = notify_sent,
		};

		err = bt_gatt_notify_cb(conn, &params);
		if (err == 0) {
			break;
		}
		k_sem_give(&tx_credits);
		if ((err == -ENOMEM || err == -ENOBUFS) && conn_is_current(conn)) {
			k_sleep(K_MSEC(5));
			continue;
		}
		break;
	}

	bt_conn_unref(conn);
	return err;
}

int blefs_gatt_send_response(const uint8_t *buf, size_t len)
{
	return notify(ATTR_RESP_VALUE, buf, len);
}

int blefs_gatt_send_data(const uint8_t *buf, size_t len)
{
	return notify(ATTR_DATA_VALUE, buf, len);
}

size_t blefs_gatt_payload_max(void)
{
	struct bt_conn *conn = conn_get();
	size_t n = 20;

	if (conn) {
		n = bt_gatt_get_mtu(conn) - 3;
		bt_conn_unref(conn);
	}
	return MIN(n, BLEFS_TX_MAX);
}

/* ------------------------------------------------------------------------ */
/* Conexion                                                                  */
/* ------------------------------------------------------------------------ */

static void mtu_exchanged(struct bt_conn *conn, uint8_t err, struct bt_gatt_exchange_params *p)
{
	ARG_UNUSED(p);
	if (err) {
		LOG_WRN("MTU exchange failed (ATT err %u)", err);
	}
	LOG_INF("ATT MTU %u (data chunks of %u bytes)", bt_gatt_get_mtu(conn),
		bt_gatt_get_mtu(conn) - 3);
}

static struct bt_gatt_exchange_params mtu_params = {.func = mtu_exchanged};

static void connected(struct bt_conn *conn, uint8_t err)
{
	char addr[BT_ADDR_LE_STR_LEN];
	k_spinlock_key_t key;

	bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));
	if (err) {
		LOG_WRN("Connection to %s failed (HCI err 0x%02x)", addr, err);
		return;
	}

	key = k_spin_lock(&conn_lock);
	if (current_conn) {
		/* Con BT_MAX_CONN=1 no deberia pasar. */
		k_spin_unlock(&conn_lock, key);
		LOG_WRN("Second connection from %s: dropping it", addr);
		(void)bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
		return;
	}
	current_conn = bt_conn_ref(conn);
	k_spin_unlock(&conn_lock, key);

	LOG_INF("Connected: %s", addr);

	k_sem_reset(&tx_credits);
	for (int i = 0; i < CONFIG_BLEFS_TX_CREDITS; i++) {
		k_sem_give(&tx_credits);
	}
	blefs_server_connected();

	/* MTU 247, paquetes de 251 bytes y PHY 2M: lo que acepte la central. */
	err = bt_gatt_exchange_mtu(conn, &mtu_params);
	if (err && err != -EALREADY) {
		LOG_WRN("MTU exchange request failed: %d", err);
	}
	err = bt_conn_le_data_len_update(conn, BT_LE_DATA_LEN_PARAM_MAX);
	if (err) {
		LOG_WRN("Data length update request failed: %d", err);
	}
	err = bt_conn_le_phy_update(conn, BT_CONN_LE_PHY_PARAM_2M);
	if (err) {
		LOG_WRN("PHY update request failed: %d", err);
	}
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	k_spinlock_key_t key = k_spin_lock(&conn_lock);
	bool ours = current_conn == conn;

	if (ours) {
		bt_conn_unref(current_conn);
		current_conn = NULL;
	}
	k_spin_unlock(&conn_lock, key);

	LOG_INF("Disconnected (reason 0x%02x)", reason);
	if (ours) {
		blefs_server_disconnected();
	}
}

static void recycled(void)
{
	/* La conexion ya esta libre: se vuelve a anunciar. */
	k_work_submit(&adv_work);
}

static void le_param_updated(struct bt_conn *conn, uint16_t interval, uint16_t latency,
			     uint16_t timeout)
{
	ARG_UNUSED(conn);
	LOG_INF("Connection params: interval %u.%02u ms, latency %u, timeout %u ms",
		interval * 125 / 100, (interval * 125) % 100, latency, timeout * 10);
}

static void le_data_len_updated(struct bt_conn *conn, struct bt_conn_le_data_len_info *info)
{
	ARG_UNUSED(conn);
	LOG_INF("Data length: tx %u bytes, rx %u bytes", info->tx_max_len, info->rx_max_len);
}

static void le_phy_updated(struct bt_conn *conn, struct bt_conn_le_phy_info *param)
{
	ARG_UNUSED(conn);
	LOG_INF("PHY: tx %u, rx %u (2 = 2M)", param->tx_phy, param->rx_phy);
}

BT_CONN_CB_DEFINE(blefs_conn_cb) = {
	.connected = connected,
	.disconnected = disconnected,
	.recycled = recycled,
	.le_param_updated = le_param_updated,
	.le_data_len_updated = le_data_len_updated,
	.le_phy_updated = le_phy_updated,
};

static void att_mtu_updated(struct bt_conn *conn, uint16_t tx, uint16_t rx)
{
	ARG_UNUSED(conn);
	LOG_INF("ATT MTU updated: tx %u, rx %u", tx, rx);
}

static struct bt_gatt_cb gatt_cb = {
	.att_mtu_updated = att_mtu_updated,
};

/* ------------------------------------------------------------------------ */
/* Anuncio                                                                   */
/* ------------------------------------------------------------------------ */

static const uint8_t ad_flags = BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR;

/* UUID del servicio en el anuncio; el nombre, en la respuesta al escaneo. */
static struct bt_data ad[] = {
	{.type = BT_DATA_FLAGS, .data_len = 1, .data = &ad_flags},
	{.type = BT_DATA_UUID128_ALL, .data_len = 16, .data = uuid_svc.val},
};

static struct bt_data sd[] = {
	{.type = BT_DATA_NAME_COMPLETE, .data = (const uint8_t *)dev_name},
};

static void adv_start(void)
{
	int err = bt_le_adv_start(BT_LE_ADV_CONN_FAST_2, ad, ARRAY_SIZE(ad), sd, ARRAY_SIZE(sd));

	if (err == -EALREADY) {
		return;
	}
	if (err) {
		LOG_ERR("Advertising failed to start: %d", err);
		return;
	}
	LOG_INF("Advertising as %s", dev_name);
}

static void adv_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	adv_start();
}

static void make_name(void)
{
	size_t n = strlen(CONFIG_BLEFS_NAME_PREFIX);

	strncpy(dev_name, CONFIG_BLEFS_NAME_PREFIX, sizeof(dev_name) - 1);

#ifdef CONFIG_BLEFS_NAME_ID_SUFFIX
	uint8_t id[16];
	ssize_t len = hwinfo_get_device_id(id, sizeof(id));
	uint16_t v = 0;

	/* Se pliega el ID entero a 16 bits (XOR por parejas de bytes). */
	for (ssize_t i = 0; i < len; i++) {
		v ^= (uint16_t)id[i] << ((i & 1) ? 0 : 8);
	}
	if (len > 0 && n + 4 < sizeof(dev_name)) {
		snprintf(&dev_name[n], sizeof(dev_name) - n, "%04X", v);
	}
#else
	ARG_UNUSED(n);
#endif
}

static int parse_uuids(void)
{
	struct {
		const char *text;
		struct bt_uuid_128 *uuid;
	} uuids[] = {
		{CONFIG_BLEFS_UUID_SERVICE, &uuid_svc},
		{CONFIG_BLEFS_UUID_CONTROL, &uuid_ctrl},
		{CONFIG_BLEFS_UUID_RESPONSE, &uuid_resp},
		{CONFIG_BLEFS_UUID_DATA, &uuid_data},
	};

	for (size_t i = 0; i < ARRAY_SIZE(uuids); i++) {
		if (blefs_uuid_parse(uuids[i].text, uuids[i].uuid->val)) {
			LOG_ERR("Bad UUID in Kconfig: \"%s\"", uuids[i].text);
			return -EINVAL;
		}
	}
	return 0;
}

int blefs_gatt_start(void)
{
	int err = parse_uuids();

	if (err) {
		return err;
	}
	make_name();
	sd[0].data_len = strlen(dev_name);

	err = bt_enable(NULL);
	if (err) {
		LOG_ERR("Bluetooth init failed: %d", err);
		return err;
	}
	err = bt_set_name(dev_name);
	if (err) {
		LOG_WRN("bt_set_name failed: %d", err);
	}
	bt_gatt_cb_register(&gatt_cb);

	LOG_INF("Service %s", CONFIG_BLEFS_UUID_SERVICE);
	adv_start();
	return 0;
}
