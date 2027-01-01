/*
 * ATORCH T3 Open Firmware — USB CDC-ACM SCPI transport (side [HID] USB-C port)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The SDK's cdc.c supplies the descriptors, control requests and endpoint setup. Data goes through the
 * USB library one packet at a time, in the "t3_scpi" task, with s_lock held so that detach cannot free
 * the endpoint buffers in the middle of an access. An unread packet makes the host wait (NAK), so there
 * is no receive ring to overflow.
 */
#include "system/includes.h"
#include "app_config.h"
#include "usb/usb_config.h"
#include "usb/device/usb_stack.h"
#include "t3_usb_scpi.h"
#include "t3_usb_sess.h"
#include "t3_ble_scpi.h"
#include "t3_scpi.h"
#include "t3_audio.h"
#include "t3_sampler.h"
#include "t3_evlog.h"

#define USB_DEV          0
#define TURNS_PER_YIELD  8U

/* MUSB endpoint control bits */
#define TXCSR_TXPKTRDY   0x0001U
#define TXCSR_FLUSHFIFO  0x0008U
#define RXCSR_RXPKTRDY   0x0001U
#define RXCSR_FLUSHFIFO  0x0010U

static t3_usb_sess_t    s_sess;
static OS_MUTEX         s_lock;
static volatile uint8_t s_ready;      /* s_lock and the task semaphore exist */
static uint8_t          s_open;
static uint8_t          s_busy_turns;
static uint8_t          s_rx_pkt[T3_USB_PKT_MAX] __attribute__((aligned(4)));
static t3_scpi_chan_t   s_usb_chan;

static void wake_task(void)
{
    if (s_ready) t3_ble_scpi_wake_tx();
}

void t3_usb_scpi_on_line_state(uint16_t value)
{
    t3_usb_sess_line_state(&s_sess, value);
    wake_task();
}

void t3_usb_scpi_on_bus_reset(void)
{
    t3_usb_sess_bus_reset(&s_sess);
    wake_task();
}

void t3_usb_scpi_on_rx_irq(void)
{
    wake_task();
}

void t3_usb_scpi_on_start(void)
{
    t3_usb_sess_start(&s_sess);
    wake_task();
}

void t3_usb_scpi_on_stop(void)
{
    t3_usb_sess_stop(&s_sess); /* no new endpoint access from here on */
    if (s_ready) {
        os_mutex_pend(&s_lock, 0); /* wait for the access in progress (one packet) */
        os_mutex_post(&s_lock);
    }
    wake_task();
}

/* Call with s_lock held. */
static uint8_t ep_usable(void)
{
    if (!s_sess.online) return 0U;
    struct usb_device_t *dev = usb_id2device(USB_DEV);
    return (dev && dev->bDeviceStates == USB_CONFIGURED) ? 1U : 0U;
}

/* Returns the packet length (0 for a zero-length packet), or -1 if there is no packet. */
static int rx_packet(void)
{
    int n = -1;
    os_mutex_pend(&s_lock, 0);
    if (ep_usable()) {
        /* Ask for exactly the received length: with a larger length the library goes on to read a
         * following packet into the space left, and cuts it short. */
        n = usb_read_rxcount(USB_DEV, CDC_DATA_EP_OUT);
        if (n > (int)T3_USB_PKT_MAX) n = (int)T3_USB_PKT_MAX;
        if (n > 0) {
            n = (int)usb_g_bulk_read(USB_DEV, CDC_DATA_EP_OUT, s_rx_pkt, (u32)n, 0);
        } else if (n == 0) {
            u32 csr = usb_read_rxcsr(USB_DEV, CDC_DATA_EP_OUT);
            if (csr & RXCSR_RXPKTRDY) {
                usb_write_rxcsr(USB_DEV, CDC_DATA_EP_OUT, (csr & ~0x174U) | RXCSR_FLUSHFIFO);
            } else {
                n = -1;
            }
        }
    }
    os_mutex_post(&s_lock);
    return n;
}

static int tx_try(const uint8_t *p, uint16_t n)
{
    int rc = -1;
    os_mutex_pend(&s_lock, 0);
    if (ep_usable()) {
        if (usb_read_txcsr(USB_DEV, CDC_DATA_EP_IN) & TXCSR_TXPKTRDY) {
            rc = 1; /* the host has not read the previous packet; the library would busy-wait */
        } else {
            u32 w = usb_g_bulk_write(USB_DEV, CDC_DATA_EP_IN, p, n);
            rc = (n == 0U || w == n) ? 0 : 1;
        }
    }
    os_mutex_post(&s_lock);
    return rc;
}

static uint32_t tx_wait(uint32_t step)
{
    if (step < 40U) { /* a host that is reading takes a packet well within 2 ms */
        udelay(50);
        return 50U;
    }
    os_time_dly(1);
    return 10000U;
}

static uint32_t tx_budget_us(void)
{
    return t3_audio_stream_is_active() ? T3_USB_TX_BUDGET_STREAM_US : T3_USB_TX_BUDGET_US;
}

static const t3_usb_io_t s_io = { tx_try, tx_wait, tx_budget_us };

static int usb_write(const void *data, int len, void *ud)
{
    (void)ud;
    uint8_t was_stalled = s_sess.stalled;
    (void)t3_usb_sess_write(&s_sess, &s_io, (const uint8_t *)data, len);
    if (s_sess.stalled && !was_stalled) {
        t3_sampler_log_event(T3_EVSEV_WARN, T3_EVSRC_SYS, "USB_TX_STALL", len, 0);
    }
    return len;
}

/* Drop a reply that the previous session never read. */
static void tx_flush(void)
{
    os_mutex_pend(&s_lock, 0);
    if (ep_usable()) {
        u32 csr = usb_read_txcsr(USB_DEV, CDC_DATA_EP_IN);
        if (csr & TXCSR_TXPKTRDY) {
            usb_write_txcsr(USB_DEV, CDC_DATA_EP_IN, (csr & ~TXCSR_TXPKTRDY) | TXCSR_FLUSHFIFO);
        }
    }
    os_mutex_post(&s_lock);
}

static void handle_event(void)
{
    t3_usb_ev_t ev = t3_usb_sess_take_event(&s_sess);
    if (ev == T3_USB_EV_NONE) return;
    tx_flush();
    t3_scpi_chan_reset_rx(&s_usb_chan);
    t3_sampler_on_usb_disconnect(); /* a remote lock ends with its session, as on BLE */

    uint8_t open = (ev == T3_USB_EV_OPEN) ? 1U : 0U;
    if (open != s_open) {
        s_open = open;
        t3_sampler_log_event(open ? T3_EVSEV_INFO : T3_EVSEV_NOTICE, T3_EVSRC_SYS,
                             open ? "USB_CONN" : "USB_DISC", 0, 0);
    }
}

/* Returns 1 if it stopped at the limit, so more packets may be waiting. */
static uint8_t feed_packets(uint32_t max)
{
    uint32_t i = 0U;
    for (; i < max; i++) {
        int n = rx_packet();
        if (n < 0) break;
        /* The host may have opened the port just now: then this packet belongs to the new session. */
        if (t3_usb_sess_peek_event(&s_sess) == T3_USB_EV_OPEN) handle_event();
        t3_usb_sess_rx_begin(&s_sess);
        if (n > 0) t3_scpi_chan_feed(&s_usb_chan, s_rx_pkt, (size_t)n);
    }
    return (i == max) ? 1U : 0U;
}

uint8_t t3_usb_scpi_poll(uint8_t audio_waiting)
{
    uint32_t pkts = t3_usb_sess_turn_pkts(&s_sess, audio_waiting, (uint32_t)jiffies_msec());
    if (pkts == 0U) return 0U;
    if (t3_usb_sess_peek_event(&s_sess) == T3_USB_EV_CLOSE) {
        /* First run what the host sent before it closed the port (e.g. echo "*RST" > /dev/ttyACM0) */
        (void)feed_packets(pkts);
    }
    handle_event();

    uint8_t more = feed_packets(pkts);
    if (!more) {
        s_busy_turns = 0U;
    } else if (++s_busy_turns >= TURNS_PER_YIELD) {
        s_busy_turns = 0U;
        os_time_dly(1); /* let the UI task run under a continuous stream of commands */
    }
    return more;
}

void t3_usb_scpi_init(void)
{
    os_mutex_create(&s_lock);
    s_ready = 1U;
}

void t3_usb_scpi_task_init(void)
{
    t3_scpi_chan_init(&s_usb_chan, T3_SCPI_CHAN_USB, usb_write, NULL);
    t3_usb_sess_init(&s_sess);
}

uint32_t t3_usb_scpi_static_ram_bytes(void)
{
    return (uint32_t)(sizeof(s_sess) + sizeof(s_lock) + sizeof(s_rx_pkt) + sizeof(s_usb_chan));
}
