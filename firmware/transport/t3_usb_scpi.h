/*
 * ATORCH T3 Open Firmware — USB CDC-ACM SCPI transport (side [HID] USB-C port)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef T3_USB_SCPI_H
#define T3_USB_SCPI_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Hooks called by the patched SDK files. The first three run in the USB interrupt. */
void t3_usb_scpi_on_line_state(uint16_t value); /* cdc.c: SET_CONTROL_LINE_STATE */
void t3_usb_scpi_on_bus_reset(void);            /* cdc.c: bus reset */
void t3_usb_scpi_on_rx_irq(void);               /* task_pc.c: packet received */
void t3_usb_scpi_on_start(void);                /* task_pc.c: end of usb_start() */
void t3_usb_scpi_on_stop(void);                 /* task_pc.c: start of usb_pause(), before buffers are freed */

/* Called by the "t3_scpi" task. */
void     t3_usb_scpi_init(void);
void     t3_usb_scpi_task_init(void);
/* audio_waiting: streamed audio is queued for BLE. Returns 1 if more data may be waiting: do not sleep. */
uint8_t  t3_usb_scpi_poll(uint8_t audio_waiting);
uint32_t t3_usb_scpi_static_ram_bytes(void);

#ifdef __cplusplus
}
#endif

#endif /* T3_USB_SCPI_H */
