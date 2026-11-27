/*
 * Hilo de trabajo de BLE-FS: recibe las ordenes en una cola, las ejecuta
 * (sistema de archivos, envio de respuestas y datos) y cancela y cierra lo
 * que haya abierto al desconectar. Nada de esto corre en el RX de Bluetooth.
 */

#ifndef BLEFS_SERVER_H_
#define BLEFS_SERVER_H_

#include <stddef.h>
#include <stdint.h>

/*
 * Encola una orden recibida (desde el callback de escritura GATT). Si la
 * cola esta llena espera hasta CONFIG_BLEFS_RX_QUEUE_TIMEOUT_MS: con write
 * con respuesta eso frena a la app. 0, -EMSGSIZE (orden demasiado larga),
 * -EINVAL (vacia) o -EAGAIN (cola llena).
 */
int blefs_server_submit(const uint8_t *buf, size_t len);

/* Desde los callbacks de conexion. */
void blefs_server_connected(void);
void blefs_server_disconnected(void);

/*
 * Avisa a la app (mensaje 86 con un contador) de que algo ha cambiado en el
 * sistema de archivos por otra via (otro modulo del firmware, USB...). La
 * app vuelve a leer la carpeta. Se puede llamar desde cualquier hilo.
 */
void blefs_notify_changed(void);

#endif /* BLEFS_SERVER_H_ */
