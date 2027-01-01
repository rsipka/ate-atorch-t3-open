/*
 * ATORCH T3 Open Firmware — Bluetooth Pairing Requirement (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 *
 * With "require pairing" on, a client can use the meter only over an encrypted link, and new
 * devices can pair only while the pairing window is open. Only the meter itself can change this.
 */
#ifndef T3_BLE_PAIR_H
#define T3_BLE_PAIR_H

#include <stddef.h>
#include <stdint.h>

#include "t3_fs.h"

#ifdef __cplusplus
extern "C" {
#endif

#define T3_BLE_PAIR_CFG_DIR   "/cfg"
#define T3_BLE_PAIR_CFG_PATH  T3_FS_BLE_PAIR_PATH
#define T3_BLE_PAIR_REC_BYTES 12U
#define T3_BLE_PAIR_WINDOW_MS 60000U /* PAIR NEW DEVICE */
#define T3_BLE_PAIR_PLAIN_MS  30000U /* longest connection without encryption while pairing is required */

/* Requests from the touch screen, carried out by t3_ble_pair_poll() */
enum {
    T3_BLE_PAIR_REQ_NONE = 0,
    T3_BLE_PAIR_REQ_ON,     /* forgets all devices, requires pairing, opens the window */
    T3_BLE_PAIR_REQ_OFF,
    T3_BLE_PAIR_REQ_WINDOW, /* opens the window, or closes an open one */
    T3_BLE_PAIR_REQ_FORGET,
    T3_BLE_PAIR_REQ_RADIO_OFF, /* disconnects, and stays invisible until switched on again */
    T3_BLE_PAIR_REQ_RADIO_ON
};

/* Result of the last request */
enum {
    T3_BLE_PAIR_RES_OK = 0,
    T3_BLE_PAIR_RES_PAIRED,     /* a device paired in the last window */
    T3_BLE_PAIR_RES_CLEAR_FAIL, /* stored pairings could not be removed */
    T3_BLE_PAIR_RES_SAVE_FAIL,  /* works now, but is lost on power off */
    T3_BLE_PAIR_RES_LOAD_FAIL,  /* saved setting unreadable: on until changed on the meter */
    T3_BLE_PAIR_RES_RADIO_SAVE_FAIL /* Bluetooth on/off works now, but is lost on power off */
};

typedef struct {
    void     (*lock)(void *ctx);
    void     (*unlock)(void *ctx);
    void     (*fs_lock)(void *ctx);
    void     (*fs_unlock)(void *ctx);
    int      (*forget_all)(void *ctx); /* 0 = all stored pairings removed */
    uint16_t (*count)(void *ctx);      /* stored pairings */
} t3_ble_pair_ops_t;

typedef struct {
    uint8_t  require;
    uint8_t  radio_off;
    uint8_t  connected;
    uint8_t  encrypted;
    uint8_t  result;    /* T3_BLE_PAIR_RES_* */
    uint16_t window_s;  /* seconds left, 0 = closed */
    uint16_t count;
    uint32_t refused;   /* pairing attempts refused since boot */
} t3_ble_pair_view_t;

typedef struct {
    t3_fs_engine_t          *fs;
    const t3_ble_pair_ops_t *ops;
    void                    *ops_ctx;
    uint8_t  ready;     /* settings loaded */
    uint8_t  require;
    uint8_t  radio_off; /* Bluetooth switched off */
    uint8_t  connected;
    uint8_t  encrypted;
    uint8_t  refused;   /* this connection tried to pair outside the window: never trusted */
    uint8_t  pairing;   /* this connection is pairing inside the window */
    uint8_t  kicked;    /* disconnect already asked for */
    uint8_t  window;
    uint8_t  req;
    uint8_t  result;
    uint16_t count;
    uint32_t window_ms;
    uint32_t conn_ms;
    uint32_t refused_cnt;
} t3_ble_pair_t;

void t3_ble_pair_init(t3_ble_pair_t *p, t3_fs_engine_t *fs, const t3_ble_pair_ops_t *ops, void *ops_ctx);

/* Reads the saved setting. No file = off (new meter: a blank flash is formatted and mounted first).
 * Damaged file or file system not mounted = on, and Bluetooth on (it can be switched off on the meter).
 * Until this has run, no device can pair. */
int  t3_ble_pair_load(t3_ble_pair_t *p);

/* Bluetooth stack callbacks: short, no flash access */
void t3_ble_pair_on_connect(t3_ble_pair_t *p, uint32_t now_ms);
void t3_ble_pair_on_disconnect(t3_ble_pair_t *p);
void t3_ble_pair_on_encrypt(t3_ble_pair_t *p, uint8_t status, uint8_t enabled);
int  t3_ble_pair_on_request(t3_ble_pair_t *p, uint32_t now_ms); /* new pairing: 1 = confirm, 0 = leave it, poll disconnects */

/* 1 = the connected client may use the meter */
uint8_t t3_ble_pair_allowed(t3_ble_pair_t *p);
uint8_t t3_ble_pair_ready(t3_ble_pair_t *p);
/* 1 = the meter may advertise: setting loaded and Bluetooth not switched off */
uint8_t t3_ble_pair_radio_on(t3_ble_pair_t *p);

void t3_ble_pair_request(t3_ble_pair_t *p, uint8_t req);
/* Carries out requests and timeouts (flash access). Returns 1 if the client must be disconnected. */
int  t3_ble_pair_poll(t3_ble_pair_t *p, uint32_t now_ms);

void t3_ble_pair_get_view(t3_ble_pair_t *p, uint32_t now_ms, t3_ble_pair_view_t *out);
int  t3_ble_pair_get_status(t3_ble_pair_t *p, uint32_t now_ms, char *buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* T3_BLE_PAIR_H */
