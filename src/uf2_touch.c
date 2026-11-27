/*
 * 1200 baudios en la consola USB -> bootloader UF2. Ver uf2_touch.h.
 * (Igual que src/kayak_bootloader.c de kayak_sensor_nrf52_dev.)
 */

#include "uf2_touch.h"

#include <errno.h>

#include <hal/nrf_power.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/iterable_sections.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/usb/usbd.h>

LOG_MODULE_REGISTER(uf2_touch, CONFIG_BLEFS_LOG_LEVEL);

/* GPREGRET que el bootloader de Adafruit lee al arrancar (DFU_MAGIC_UF2_RESET). */
#define UF2_BOOT_MAGIC 0x57
#define TOUCH_BAUD 1200
/* Margen para terminar la transferencia de control USB. */
#define REBOOT_DELAY_MS 300

static void reboot_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	LOG_INF("Rebooting into the UF2 bootloader");
	k_msleep(50);
	nrf_power_gpregret_set(NRF_POWER, 0, UF2_BOOT_MAGIC);
	sys_reboot(SYS_REBOOT_COLD);
}

static K_WORK_DELAYABLE_DEFINE(reboot_work, reboot_work_handler);

static void usb_msg_cb(struct usbd_context *const ctx, const struct usbd_msg *const msg)
{
	uint32_t baud = 0;
	uint32_t dtr = 1;

	ARG_UNUSED(ctx);

	if (msg->type != USBD_MSG_CDC_ACM_LINE_CODING &&
	    msg->type != USBD_MSG_CDC_ACM_CONTROL_LINE_STATE) {
		return;
	}
	if (uart_line_ctrl_get(msg->dev, UART_LINE_CTRL_BAUD_RATE, &baud) ||
	    uart_line_ctrl_get(msg->dev, UART_LINE_CTRL_DTR, &dtr)) {
		return;
	}
	/* Como Arduino: 1200 baudios con DTR bajado. */
	if (baud == TOUCH_BAUD && !dtr) {
		(void)k_work_schedule(&reboot_work, K_MSEC(REBOOT_DELAY_MS));
	}
}

int uf2_touch_init(void)
{
	/* El contexto USB lo crea la placa (consola CDC ACM); hay uno. */
	STRUCT_SECTION_FOREACH(usbd_context, ctx) {
		return usbd_msg_register_cb(ctx, usb_msg_cb);
	}
	return -ENODEV;
}
