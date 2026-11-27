/*
 * Abrir la consola USB a 1200 baudios (y cerrarla) reinicia la XIAO en el
 * bootloader UF2 de Adafruit, como en Arduino: aparece la unidad USB para
 * copiar el .uf2 sin pulsar el reset dos veces (tools/bootloader.py).
 */

#ifndef UF2_TOUCH_H_
#define UF2_TOUCH_H_

int uf2_touch_init(void);

#endif /* UF2_TOUCH_H_ */
