/*
 * ATORCH T3 Open Firmware — USB CDC-ACM SCPI session & bounded TX logic (pure C99, host-tested)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef T3_USB_SESS_H
#define T3_USB_SESS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define T3_USB_PKT_MAX        64U     /* full-speed bulk packet; never pass more to the USB library */
#define T3_USB_TX_BUDGET_US   500000U /* total time one received packet's replies may wait for the host */
/* The same while audio streams over BLE: its queue holds about 290 ms at 24 kHz. Must stay above the 2 ms
 * that a reading host may need, or longer replies would be cut off. */
#define T3_USB_TX_BUDGET_STREAM_US 20000U
#define T3_USB_PKTS_PER_TURN  2U      /* then the BLE channel gets its turn */
#define T3_USB_AUDIO_TURN_MS  250U    /* one packet this often while streamed audio is waiting to be sent */

typedef enum {
    T3_USB_EV_NONE = 0,
    T3_USB_EV_OPEN,   /* new session: the host has raised DTR */
    T3_USB_EV_CLOSE   /* DTR dropped, bus reset, attach or detach */
} t3_usb_ev_t;

typedef struct {
    /* Written by the USB interrupt (stop also clears dtr) */
    volatile uint8_t  dtr;
    volatile uint8_t  dtr_seen;  /* the host uses DTR; until then replies are sent without it */
    volatile uint16_t irq_gen;
    /* Written by the USB stack task only */
    volatile uint8_t  online;
    volatile uint16_t task_gen;
    /* Used by the SCPI task only */
    uint16_t seen_irq;
    uint16_t seen_task;
    uint32_t waited_us;
    uint8_t  drop;               /* rest of the replies to the current packet is discarded */
    uint8_t  stalled;            /* the host stopped reading: do not wait again until it reads */
    uint8_t  mid_line;           /* the last byte sent was not LF */
    uint8_t  need_lf;            /* send LF before the next reply */
    uint32_t turn_ms;            /* time of the last turn that could read packets */
} t3_usb_sess_t;

typedef struct {
    /* Queue one packet (n <= 64; n = 0 is a zero-length packet): 0 queued, 1 busy, -1 not connected. */
    int      (*try_send)(const uint8_t *p, uint16_t n);
    /* Wait a little (step counts up from 0 for each packet); returns the time waited in us. */
    uint32_t (*wait)(uint32_t step);
    /* T3_USB_TX_BUDGET_*; asked again before every wait, since a recording may start meanwhile. */
    uint32_t (*budget_us)(void);
} t3_usb_io_t;

void t3_usb_sess_init(t3_usb_sess_t *s);

/* USB interrupt */
void t3_usb_sess_line_state(t3_usb_sess_t *s, uint16_t value); /* SET_CONTROL_LINE_STATE wValue */
void t3_usb_sess_bus_reset(t3_usb_sess_t *s);

/* USB stack task */
void t3_usb_sess_start(t3_usb_sess_t *s);
void t3_usb_sess_stop(t3_usb_sess_t *s);

/* SCPI task */
t3_usb_ev_t t3_usb_sess_peek_event(const t3_usb_sess_t *s);
t3_usb_ev_t t3_usb_sess_take_event(t3_usb_sess_t *s);
/* Packets that may be read in this turn. Streamed audio goes first, but even if BLE is so slow that its queue
 * never empties, commands such as AUDio:CAPture:STOP still get through: one packet per T3_USB_AUDIO_TURN_MS. */
uint32_t    t3_usb_sess_turn_pkts(t3_usb_sess_t *s, uint8_t audio_waiting, uint32_t now_ms);
void        t3_usb_sess_rx_begin(t3_usb_sess_t *s); /* before the commands of one packet run */
uint32_t    t3_usb_sess_write(t3_usb_sess_t *s, const t3_usb_io_t *io, const uint8_t *p, int len);

#ifdef __cplusplus
}
#endif

#endif /* T3_USB_SESS_H */
