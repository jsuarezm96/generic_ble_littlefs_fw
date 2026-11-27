/*
 * Firmware generico BLE-FS v1 para la Seeed XIAO nRF52840: expone el
 * LittleFS de la flash QSPI por Bluetooth LE para la app BleFileManager.
 *
 *   blefs_proto  formato de los mensajes (sin Zephyr, con tests)
 *   blefs_fs     operaciones de archivos sobre LittleFS
 *   blefs_gatt   anuncio, conexion, servicio GATT y notificaciones
 *   blefs_server hilo de trabajo: cola de ordenes y ejecucion
 *   uf2_touch    1200 baudios en el USB -> bootloader UF2
 */

#include <app_version.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "blefs_fs.h"
#include "blefs_gatt.h"
#include "blefs_proto.h"
#include "uf2_touch.h"

LOG_MODULE_REGISTER(main, CONFIG_BLEFS_LOG_LEVEL);

int main(void)
{
	int err;

	LOG_INF("BLE-FS v%d firmware %s on %s", BLEFS_PROTO_VERSION, APP_VERSION_STRING,
		CONFIG_BOARD_TARGET);

#ifdef CONFIG_BLEFS_UF2_TOUCH
	err = uf2_touch_init();
	if (err) {
		LOG_WRN("UF2 touch not available: %d", err);
	}
#endif

	/* Sin sistema de archivos el Bluetooth sigue: cada orden dara error. */
	err = blefs_fs_init();
	if (err) {
		LOG_ERR("Filesystem not available: %d", err);
	}

	err = blefs_gatt_start();
	if (err) {
		LOG_ERR("Bluetooth not available: %d", err);
	}
	return 0;
}
