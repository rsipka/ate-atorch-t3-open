// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
//
// Model of the two-button HID bootloader, written from the disassembled uboot.boot of a T3 (stock V2.0.3).
// It keeps the bootloader's quirks. usage: node online_flasher_sim.js <page.html> <backup> <app.bin> <out> <scenario>
"use strict";
const fs = require("fs");
const [page, backupPath, appPath, outPath, scenario] = process.argv.slice(2);
const Core = new Function(fs.readFileSync(page, "utf8").match(/<script id="core">([^]*?)<\/script>/)[1] + "; return Core;")();

const BASE = 0x5000, SECTOR = 4096, CHUNK = 58;
const BOUNDARY = Math.floor((BASE + SECTOR) / CHUNK), REM = (BASE + SECTOR) % CHUNK;

class Bootloader {
  constructor(flash) { this.flash = flash; this.queue = []; this.running = false; this.reset = false; }

  program(pos, bytes) {  // NOR flash: programming can only clear bits, so missing erases show up
    bytes.forEach((b, i) => { this.flash[BASE + pos + i] &= b; });
  }

  reply(...bytes) {
    const crc = Core.crcModbus(Uint8Array.from(bytes)), out = new Uint8Array(64);
    out.set([0xAA, ...bytes, crc & 0xFF, crc >> 8].slice(0, 64));  // cut like the original
    this.queue.push(out);
  }

  send(report) {
    if (report.length !== 64) return;
    const p = report.subarray(1), len = p[1];
    if (p[0] === 0xAA) {
      this.running = false;
      if (Core.crcModbus(p.subarray(0, len - 2)) !== (p[len - 2] | p[len - 1] << 8)) return;
      this.total = p[2] | p[3] << 8;
      if (this.total >= 36158) return this.reply(0x11, 6, 0, 0);
      const last = p[4], size = this.total * CHUNK + (last ? last - CHUNK : 0);
      const sectors = Math.floor(((size - BASE + 255) >> 8) / 16);  // a partial sector is not erased
      this.flash.fill(0xFF, BASE, BASE + sectors * SECTOR);
      Object.assign(this, { running: true, index: -1, first: [], pair: [], words: [], pos: SECTOR });
      return this.reply(0xBB, 7, p[2], p[3], last);
    }
    if (p[0] !== 0xCC || !this.running) return;
    const idx = p[2] | p[3] << 8, data = [...p.subarray(4, len - 2)];
    if (idx !== this.index + 1) return;  // silently ignored
    this.index = idx;
    if (idx < BOUNDARY) {
      this.first.push(...data.slice(Math.max(0, Math.min(CHUNK, BASE - idx * CHUNK))));
    } else if (idx === BOUNDARY) {
      this.first.push(...data.slice(0, REM));
      this.program(this.pos, data.slice(REM));
      this.pos += CHUNK - REM;
    } else {
      this.pair.push(...data);
      if ((idx - BOUNDARY + 1) & 1) {  // written in pairs, so an unpaired last chunk is lost
        this.words.push(...this.pair);
        this.pair = [];
        if (this.words.length >= 232) this.flush();
      }
    }
    if (idx < this.total - 1) return this.reply(0xDD, len, p[2], p[3], ...data);
    this.reply(0xEE, len, p[2], p[3], ...data);
    this.flush();
    this.program(0, this.first);  // the header sector comes last
    this.reply(0xFF, 6, 0, 0);
    this.reset = true;
  }

  flush() { this.program(this.pos, this.words); this.pos += this.words.length; this.words = []; }
}

(async () => {
  const raw = new Uint8Array(fs.readFileSync(backupPath)), device = new Bootloader(raw.slice());
  const slot = Core.combine(Core.readBackup(raw), Core.readFirmware(new Uint8Array(fs.readFileSync(appPath))));
  fs.writeFileSync(outPath + ".slot", slot);
  const file = Core.bootloaderFile(slot);
  let sent = 0, fault = scenario;
  const link = {
    send: async report => {
      const r = report.slice();
      if (++sent === 500 && fault === "corrupt") r[20] ^= 1;
      if (sent === 500 && fault === "drop") return;
      device.send(r);
    },
    receive: async () => device.queue.shift() ?? Promise.reject(new Error("The meter does not answer.")),
  };
  if (scenario !== "ok") {
    let message = "";
    await Core.flash(link, file, () => {}).catch(e => { message = e.message; });
    if (!message || device.reset) throw new Error("the fault was not noticed");
    fault = "ok";
    device.queue.length = 0;
  }
  await Core.flash(link, file, () => {});  // also proves that an interrupted transfer can be repeated
  if (!device.reset) throw new Error("the meter did not restart");
  fs.writeFileSync(outPath, device.flash);
})().catch(e => { console.log(e.message); process.exit(1); });
