/*
 * Capa Bluetooth de BLE-FS: anuncio, conexion (una sola), servicio GATT y
 * envio de notificaciones con control de flujo. Lo que llega a la
 * caracteristica de control se pasa tal cual a blefs_server_submit().
 */

#ifndef BLEFS_GATT_H_
#define BLEFS_GATT_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/bluetooth/l2cap.h>

/* Mayor notificacion posible (MTU ATT - 3) y mayor orden que se acepta. */
#define BLEFS_TX_MAX (CONFIG_BT_L2CAP_TX_MTU - 3)
#define BLEFS_RX_MAX (BT_L2CAP_RX_MTU - 3)

/* Arranca Bluetooth, pone el nombre (BleFs-XXXX) y empieza a anunciarse. */
int blefs_gatt_start(void);

/*
 * Mandan una notificacion por la caracteristica de respuestas o por la de
 * datos. Bloquean (sin descartar nada) hasta que hay sitio en la cola de
 * envio; devuelven 0, -ENOTCONN si se cae la conexion o el error de
 * bt_gatt_notify_cb (p. ej. -EINVAL si la app no se ha suscrito).
 * Solo desde un hilo (no desde el RX de Bluetooth ni interrupciones).
 */
int blefs_gatt_send_response(const uint8_t *buf, size_t len);
int blefs_gatt_send_data(const uint8_t *buf, size_t len);

/* Bytes de datos por notificacion en la conexion actual: MTU - 3. */
size_t blefs_gatt_payload_max(void);

#endif /* BLEFS_GATT_H_ */
