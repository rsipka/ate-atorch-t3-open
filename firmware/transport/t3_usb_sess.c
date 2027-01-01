/*
 * ATORCH T3 Open Firmware — USB CDC-ACM SCPI session & bounded TX logic (pure C99, host-tested)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include "t3_usb_sess.h"

#include <stddef.h>

void t3_usb_sess_init(t3_usb_sess_t *s)
{
    /* Keeps the interrupt and USB stack fields: the cable may be connected before the SCPI task runs. */
    s->seen_irq  = s->irq_gen;
    s->seen_task = s->task_gen;
    s->waited_us = 0U;
    s->drop      = 0U;
    s->stalled   = 0U;
    s->mid_line  = 0U;
    s->need_lf   = 0U;
}

void t3_usb_sess_line_state(t3_usb_sess_t *s, uint16_t value)
{
    uint8_t dtr = (value & 1U) ? 1U : 0U;
    uint8_t chg = (dtr != s->dtr) ? 1U : 0U;
    s->dtr = dtr;
    if (dtr) s->dtr_seen = 1U;
    if (chg) s->irq_gen++;
}

void t3_usb_sess_bus_reset(t3_usb_sess_t *s)
{
    s->dtr      = 0U;
    s->dtr_seen = 0U;
    s->irq_gen++;
}

void t3_usb_sess_start(t3_usb_sess_t *s)
{
    s->task_gen++;
    s->online = 1U;
}

void t3_usb_sess_stop(t3_usb_sess_t *s)
{
    s->online = 0U;
    s->dtr    = 0U; /* the next bus reset would clear it too, but only after the next start */
    s->task_gen++;
}

static uint8_t sess_changed(const t3_usb_sess_t *s)
{
    return (s->irq_gen != s->seen_irq || s->task_gen != s->seen_task) ? 1U : 0U;
}

t3_usb_ev_t t3_usb_sess_peek_event(const t3_usb_sess_t *s)
{
    if (!sess_changed(s)) return T3_USB_EV_NONE;
    return (s->online && s->dtr) ? T3_USB_EV_OPEN : T3_USB_EV_CLOSE;
}

t3_usb_ev_t t3_usb_sess_take_event(t3_usb_sess_t *s)
{
    if (!sess_changed(s)) return T3_USB_EV_NONE;
    s->seen_irq  = s->irq_gen; /* before dtr: a later change gives another event */
    s->seen_task = s->task_gen;
    s->stalled   = 0U;
    s->mid_line  = 0U;
    s->need_lf   = 0U;
    return (s->online && s->dtr) ? T3_USB_EV_OPEN : T3_USB_EV_CLOSE;
}

uint32_t t3_usb_sess_turn_pkts(t3_usb_sess_t *s, uint8_t audio_waiting, uint32_t now_ms)
{
    if (audio_waiting && (uint32_t)(now_ms - s->turn_ms) < T3_USB_AUDIO_TURN_MS) return 0U;
    s->turn_ms = now_ms;
    return audio_waiting ? 1U : T3_USB_PKTS_PER_TURN;
}

void t3_usb_sess_rx_begin(t3_usb_sess_t *s)
{
    s->drop      = 0U;
    s->waited_us = 0U;
    s->need_lf   = s->mid_line; /* all replies end with LF, so an open line was cut off */
}

/* A reply belongs to the session its command came from. */
static uint8_t may_write(const t3_usb_sess_t *s)
{
    return (s->online && (s->dtr || !s->dtr_seen) && !sess_changed(s)) ? 1U : 0U;
}

static int send_packet(t3_usb_sess_t *s, const t3_usb_io_t *io, const uint8_t *p, uint16_t n)
{
    for (uint32_t step = 0U;; step++) {
        if (!may_write(s)) break;
        int rc = io->try_send(p, n);
        if (rc == 0) {
            s->stalled = 0U;
            if (n > 0U) s->mid_line = (p[n - 1U] != (uint8_t)'\n') ? 1U : 0U;
            return 0;
        }
        if (rc < 0 || s->stalled) break;
        if (s->waited_us >= io->budget_us()) {
            s->stalled = 1U;
            break;
        }
        s->waited_us += io->wait(step);
    }
    s->drop = 1U;
    return -1;
}

uint32_t t3_usb_sess_write(t3_usb_sess_t *s, const t3_usb_io_t *io, const uint8_t *p, int len)
{
    uint32_t sent = 0U;
    uint16_t n = 0U;
    if (!p || len <= 0 || s->drop) return 0U;
    if (s->need_lf) { /* end the line that an earlier stall cut off */
        static const uint8_t lf = (uint8_t)'\n';
        if (send_packet(s, io, &lf, 1U) != 0) return 0U;
        s->need_lf = 0U;
    }
    while (sent < (uint32_t)len) {
        uint32_t left = (uint32_t)len - sent;
        n = (left > T3_USB_PKT_MAX) ? (uint16_t)T3_USB_PKT_MAX : (uint16_t)left;
        if (send_packet(s, io, p + sent, n) != 0) return sent;
        sent += n;
    }
    /* A full last packet does not end the host's transfer: add a zero-length packet. */
    if (n == T3_USB_PKT_MAX) (void)send_packet(s, io, NULL, 0U);
    return sent;
}
