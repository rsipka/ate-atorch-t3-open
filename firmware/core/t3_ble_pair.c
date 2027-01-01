/*
 * ATORCH T3 Open Firmware — Bluetooth Pairing Requirement (Pure C99)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#include "t3_ble_pair.h"

#include <stdio.h>
#include <string.h>

static uint32_t pair_crc32(const uint8_t *p, size_t n)
{
    uint32_t c = 0xFFFFFFFFU;
    for (size_t i = 0U; i < n; i++) {
        c ^= (uint32_t)p[i];
        for (int b = 0; b < 8; b++) {
            c = (c >> 1) ^ (0xEDB88320U & (uint32_t)(-(int32_t)(c & 1U)));
        }
    }
    return c ^ 0xFFFFFFFFU;
}

static void pair_lock(const t3_ble_pair_t *p)      { if (p->ops && p->ops->lock) p->ops->lock(p->ops_ctx); }
static void pair_unlock(const t3_ble_pair_t *p)    { if (p->ops && p->ops->unlock) p->ops->unlock(p->ops_ctx); }
static void pair_fs_lock(const t3_ble_pair_t *p)   { if (p->ops && p->ops->fs_lock) p->ops->fs_lock(p->ops_ctx); }
static void pair_fs_unlock(const t3_ble_pair_t *p) { if (p->ops && p->ops->fs_unlock) p->ops->fs_unlock(p->ops_ctx); }

static int pair_forget_all(const t3_ble_pair_t *p)
{
    return (p->ops && p->ops->forget_all) ? p->ops->forget_all(p->ops_ctx) : 0;
}

static void pair_rec_make(uint8_t rec[T3_BLE_PAIR_REC_BYTES], uint8_t require, uint8_t radio_off)
{
    memset(rec, 0, T3_BLE_PAIR_REC_BYTES);
    rec[0] = 'T'; rec[1] = '3'; rec[2] = 'B'; rec[3] = 'P';
    rec[4] = 1U; /* record version */
    rec[5] = require;
    rec[6] = radio_off;
    uint32_t crc = pair_crc32(rec, 8U);
    for (unsigned i = 0U; i < 4U; i++) rec[8U + i] = (uint8_t)(crc >> (8U * i));
}

static int pair_save(t3_ble_pair_t *p)
{
    if (!p->fs || !p->fs->mounted) return -1;
    uint8_t rec[T3_BLE_PAIR_REC_BYTES];
    pair_rec_make(rec, p->require, p->radio_off);

    int ok = 0;
    pair_fs_lock(p);
    int err = lfs_mkdir(&p->fs->lfs, T3_BLE_PAIR_CFG_DIR);
    if (err == 0 || err == LFS_ERR_EXIST) {
        lfs_file_t f;
        if (lfs_file_opencfg(&p->fs->lfs, &f, T3_BLE_PAIR_CFG_PATH,
                             LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, &p->fs->fcfg) == 0) {
            lfs_ssize_t wr = lfs_file_write(&p->fs->lfs, &f, rec, sizeof(rec));
            int cerr = lfs_file_close(&p->fs->lfs, &f);
            ok = (wr == (lfs_ssize_t)sizeof(rec) && cerr == 0);
        }
    }
    pair_fs_unlock(p);
    return ok ? 0 : -1;
}

void t3_ble_pair_init(t3_ble_pair_t *p, t3_fs_engine_t *fs, const t3_ble_pair_ops_t *ops, void *ops_ctx)
{
    memset(p, 0, sizeof(*p));
    p->fs = fs;
    p->ops = ops;
    p->ops_ctx = ops_ctx;
}

int t3_ble_pair_load(t3_ble_pair_t *p)
{
    uint8_t require = 1U, radio_off = 0U;
    int rc = -1;
    if (p->fs && p->fs->mounted) {
        uint8_t rec[T3_BLE_PAIR_REC_BYTES] = { 0 }, want[T3_BLE_PAIR_REC_BYTES];
        lfs_file_t f;
        pair_fs_lock(p);
        int err = lfs_file_opencfg(&p->fs->lfs, &f, T3_BLE_PAIR_CFG_PATH, LFS_O_RDONLY, &p->fs->fcfg);
        if (err == 0) {
            lfs_ssize_t rd = lfs_file_read(&p->fs->lfs, &f, rec, sizeof(rec));
            (void)lfs_file_close(&p->fs->lfs, &f);
            pair_rec_make(want, rec[5], rec[6]);
            if (rd == (lfs_ssize_t)sizeof(rec) && rec[5] <= 1U && rec[6] <= 1U && memcmp(rec, want, sizeof(rec)) == 0) {
                require = rec[5];
                radio_off = rec[6];
                rc = 0;
            }
        } else if (err == LFS_ERR_NOENT) {
            require = 0U;
            rc = 0;
        }
        pair_fs_unlock(p);
    }
    if (p->fs) p->fs->pair_required = require;
    uint16_t count = (p->ops && p->ops->count) ? p->ops->count(p->ops_ctx) : 0U;
    pair_lock(p);
    p->require = require;
    p->radio_off = radio_off;
    p->count   = count;
    p->disk_require   = require;
    p->disk_radio_off = radio_off;
    p->unsaved = (rc != 0) ? T3_BLE_PAIR_UNREADABLE : 0U;
    p->ready   = 1U;
    pair_unlock(p);
    return rc;
}

/* --- Bluetooth stack side --- */

static uint8_t window_open(const t3_ble_pair_t *p, uint32_t now_ms)
{
    return (p->window && (uint32_t)(now_ms - p->window_ms) < T3_BLE_PAIR_WINDOW_MS) ? 1U : 0U;
}

static uint8_t allowed_locked(const t3_ble_pair_t *p)
{
    return (!p->radio_off && (!p->require || (p->connected && p->encrypted && !p->refused))) ? 1U : 0U;
}

void t3_ble_pair_on_connect(t3_ble_pair_t *p, uint32_t now_ms)
{
    pair_lock(p);
    p->connected = 1U;
    p->encrypted = p->refused = p->pairing = p->kicked = 0U;
    p->conn_ms = now_ms;
    pair_unlock(p);
}

void t3_ble_pair_on_disconnect(t3_ble_pair_t *p)
{
    pair_lock(p);
    p->connected = p->encrypted = p->refused = p->pairing = p->kicked = 0U;
    pair_unlock(p);
}

void t3_ble_pair_on_encrypt(t3_ble_pair_t *p, uint8_t status, uint8_t enabled)
{
    pair_lock(p);
    p->encrypted = (p->connected && status == 0U && enabled) ? 1U : 0U;
    if (p->encrypted && p->pairing) {
        p->pairing = 0U;
        if (p->window) {
            p->window = 0U; /* one device per window */
            p->result = T3_BLE_PAIR_RES_PAIRED;
        }
    }
    pair_unlock(p);
}

int t3_ble_pair_on_request(t3_ble_pair_t *p, uint32_t now_ms)
{
    pair_lock(p);
    int ok = (p->ready && !p->radio_off && !p->refused && (!p->require || window_open(p, now_ms))) ? 1 : 0;
    if (ok) {
        p->pairing = 1U;
    } else {
        p->refused = 1U;
        p->refused_cnt++;
    }
    pair_unlock(p);
    return ok;
}

uint8_t t3_ble_pair_allowed(t3_ble_pair_t *p)
{
    pair_lock(p);
    uint8_t ok = allowed_locked(p);
    pair_unlock(p);
    return ok;
}

uint8_t t3_ble_pair_ready(t3_ble_pair_t *p) { return p->ready; }
uint8_t t3_ble_pair_radio_on(t3_ble_pair_t *p) { return (p->ready && !p->radio_off) ? 1U : 0U; }

/* --- Meter side --- */

void t3_ble_pair_request(t3_ble_pair_t *p, uint8_t req)
{
    pair_lock(p);
    p->req = req;
    pair_unlock(p);
}

static void window_start(t3_ble_pair_t *p, uint32_t now_ms)
{
    p->window    = 1U;
    p->window_ms = now_ms;
}

int t3_ble_pair_poll(t3_ble_pair_t *p, uint32_t now_ms)
{
    if (!p->ready) return 0;
    int kick = 0;

    pair_lock(p);
    uint8_t req = p->req;
    p->req = T3_BLE_PAIR_REQ_NONE;
    if (p->window && !window_open(p, now_ms)) p->window = 0U;
    if (req != T3_BLE_PAIR_REQ_NONE) p->result = T3_BLE_PAIR_RES_OK;
    if (req == T3_BLE_PAIR_REQ_ON) {
        /* Before the old pairings are removed, so that no device can slip in between */
        p->require = 1U;
        p->window  = 0U;
        p->refused = p->connected; /* this client paired, if at all, while anyone could */
    } else if (req == T3_BLE_PAIR_REQ_OFF) {
        p->require = 0U;
        p->window  = 0U;
    } else if (req == T3_BLE_PAIR_REQ_WINDOW && p->require && !p->radio_off) {
        if (p->window) p->window = 0U;
        else window_start(p, now_ms);
    } else if (req == T3_BLE_PAIR_REQ_FORGET) {
        p->window  = 0U;
        p->refused = p->connected;
    } else if (req == T3_BLE_PAIR_REQ_RADIO_OFF) {
        p->radio_off = 1U;
        p->window    = 0U;
    } else if (req == T3_BLE_PAIR_REQ_RADIO_ON) {
        p->radio_off = 0U;
    }
    pair_unlock(p);

    uint8_t res = T3_BLE_PAIR_RES_OK;
    uint8_t changed = 0U;
    if (req == T3_BLE_PAIR_REQ_ON) {
        if (pair_forget_all(p) != 0) {
            /* Unknown devices would stay trusted: leave it off rather than promise too much */
            res = T3_BLE_PAIR_RES_CLEAR_FAIL;
            pair_lock(p);
            p->require = 0U;
            pair_unlock(p);
        } else {
            changed = T3_BLE_PAIR_UNSAVED_REQUIRE;
            pair_lock(p);
            if (!p->radio_off) window_start(p, now_ms);
            pair_unlock(p);
        }
        kick = 1;
    } else if (req == T3_BLE_PAIR_REQ_OFF) {
        changed = T3_BLE_PAIR_UNSAVED_REQUIRE;
    } else if (req == T3_BLE_PAIR_REQ_RADIO_OFF || req == T3_BLE_PAIR_REQ_RADIO_ON) {
        changed = T3_BLE_PAIR_UNSAVED_RADIO;
    } else if (req == T3_BLE_PAIR_REQ_FORGET) {
        if (pair_forget_all(p) != 0) res = T3_BLE_PAIR_RES_CLEAR_FAIL;
        kick = 1;
    }
    if (p->require != p->disk_require) changed |= T3_BLE_PAIR_UNSAVED_REQUIRE;
    if (p->radio_off != p->disk_radio_off) changed |= T3_BLE_PAIR_UNSAVED_RADIO;
    /* Any request tries again what could not be saved before */
    if (req != T3_BLE_PAIR_REQ_NONE && (changed || (p->unsaved & (uint8_t)~T3_BLE_PAIR_UNREADABLE))) {
        int rc = pair_save(p);
        pair_lock(p);
        if (rc == 0) {
            p->unsaved        = 0U;
            p->disk_require   = p->require;
            p->disk_radio_off = p->radio_off;
        } else {
            p->unsaved |= changed;
        }
        pair_unlock(p);
    }

    uint16_t count = (p->ops && p->ops->count) ? p->ops->count(p->ops_ctx) : 0U;
    pair_lock(p);
    p->count = count;
    if (res != T3_BLE_PAIR_RES_OK) p->result = res;
    if (p->radio_off || p->refused || (!allowed_locked(p) && (uint32_t)(now_ms - p->conn_ms) >= T3_BLE_PAIR_PLAIN_MS)) kick = 1;
    if (!p->connected || p->kicked) kick = 0;
    if (kick) p->kicked = 1U;
    if (p->fs) p->fs->pair_required = p->require;
    pair_unlock(p);
    return kick;
}

void t3_ble_pair_get_view(t3_ble_pair_t *p, uint32_t now_ms, t3_ble_pair_view_t *out)
{
    memset(out, 0, sizeof(*out));
    pair_lock(p);
    out->require   = p->require;
    out->radio_off = p->radio_off;
    out->connected = p->connected;
    out->encrypted = p->encrypted;
    out->result    = p->result;
    out->unsaved   = p->unsaved;
    out->count     = p->count;
    out->refused   = p->refused_cnt;
    if (window_open(p, now_ms)) {
        out->window_s = (uint16_t)((T3_BLE_PAIR_WINDOW_MS - (uint32_t)(now_ms - p->window_ms) + 999U) / 1000U);
    }
    pair_unlock(p);
}

int t3_ble_pair_get_status(t3_ble_pair_t *p, uint32_t now_ms, char *buf, size_t cap)
{
    t3_ble_pair_view_t v;
    t3_ble_pair_get_view(p, now_ms, &v);
    int n = snprintf(buf, cap, "STATE=%u,OPEN=%u,COUNT=%u,ENC=%u,REFUSED=%lu", (unsigned)v.require,
                     (unsigned)v.window_s, (unsigned)v.count, (unsigned)v.encrypted, (unsigned long)v.refused);
    return (n > 0 && (size_t)n < cap) ? 0 : -200;
}

/* --- The library's list of stored pairings --- */

#define BOND_PEER  0x20U
#define BOND_LOCAL 0x26U /* the meter's own address, all 0xFF = missing */
#define BOND_FLAGS 0x2CU /* low four bits 0xA: in use */

static uint8_t bond_addr_blank(const uint8_t *a)
{
    for (unsigned i = 1U; i < 6U; i++) if (a[i] != a[0]) return 0U;
    return (a[0] == 0x00U || a[0] == 0xFFU) ? 1U : 0U;
}

int t3_ble_bond_repair(const t3_ble_bond_ops_t *ops, void *ctx, const uint8_t peer[6],
                       const uint8_t local[6])
{
    static const uint8_t none[6] = { 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU };
    uint8_t rec[T3_BLE_BOND_BYTES], back[T3_BLE_BOND_BYTES];
    int done = 0, failed = 0;
    if (bond_addr_blank(peer) || bond_addr_blank(local)) return -1;
    for (unsigned idx = 0U; idx < T3_BLE_BOND_MAX; idx++) {
        if (ops->read(ctx, idx, rec) != (int)sizeof(rec) || (rec[BOND_FLAGS] & 0x0FU) != 0x0AU) continue;
        if (memcmp(&rec[BOND_PEER], peer, 6U) != 0 || memcmp(&rec[BOND_LOCAL], none, 6U) != 0) continue;
        memcpy(&rec[BOND_LOCAL], local, 6U);
        if (ops->write(ctx, idx, rec) == (int)sizeof(rec) && ops->read(ctx, idx, back) == (int)sizeof(back) &&
            memcmp(rec, back, sizeof(rec)) == 0) done++;
        else failed = 1;
    }
    return failed ? -1 : done;
}
