// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
//
// Runs the page's own script with a minimal fake page and fake meters. Images and the protocol are stubbed;
// online_flasher_sim.js covers those. usage: node online_flasher_ui.js <page.html>
"use strict";
const assert = require("assert"), fs = require("fs");
const script = fs.readFileSync(process.argv[2], "utf8").match(/<\/script>\s*<script>([^]*?)<\/script>/)[1];
const tick = () => new Promise(resolve => setTimeout(resolve, 5));

const elements = {};
const $ = id => elements[id] ??= Object.assign(new EventTarget(), { classList: { toggle() {} }, checked: false, disabled: false,
  textContent: "", files: [], click() {}, removeAttribute() {}, replaceChildren() {} });
const hid = new EventTarget();
const flashes = [];
const Core = {
  readBackup: () => ({ model: "T3", version: "V2.0.3" }), readFirmware: () => ({ model: "T3", version: "1" }),
  bootloaderModel: () => "T3", combine: (backup, firmware) => ({ backup, firmware }), bootloaderFile: image => image,
  flash: (link, image, progress) => new Promise((resolve, reject) => { progress("Writing", 0); flashes.push({ link, image, resolve, reject }); }),
};
new Function("document", "navigator", "Core", "fetch", "addEventListener", script)(
  { getElementById: $, querySelectorAll: () => [] }, { hid }, Core, async () => ({ ok: false }), () => {});

function newMeter() {
  const meter = Object.assign(new EventTarget(), { productName: "ATORCH T3 V1.0.1", opened: false, sent: 0,
    open: async () => {}, close: async () => {}, sendReport: async () => { meter.sent++; } });
  return meter;
}
const event = (type, device, byte = 0) => Object.assign(new Event(type), { device, data: new DataView(Uint8Array.of(byte).buffer) });
const fire = (id, type = "click") => $(id).dispatchEvent(new Event(type));
async function connect(meter) { hid.requestDevice = async () => [meter]; fire("b-connect"); await tick(); }
async function choose(kind, name) {
  fire("b-" + kind);
  $("file").files = [{ name, size: 1, arrayBuffer: async () => new ArrayBuffer(1) }];
  fire("file", "change");
  await tick();
}
function confirm() {
  assert(!$("confirm").disabled);
  $("confirm").checked = true;
  fire("confirm", "change");
  assert(!$("b-flash").disabled);
}
function assertUnconfirmed(what) { assert(!$("confirm").checked && $("b-flash").disabled, what + " kept the confirmation"); }

(async () => {
  const first = newMeter(), second = newMeter();
  await choose("backup", "a.bin");
  await choose("firmware", "app.bin");
  await connect(first);
  assertUnconfirmed("the first selection");

  // Every change needs a new confirmation, also for the same model.
  for (const [what, change] of [["another backup", () => choose("backup", "b.bin")], ["another firmware", () => choose("firmware", "app.bin")],
    ["another meter", () => connect(second)], ["the same meter again", () => connect(second)]]) {
    confirm();
    await change();
    assertUnconfirmed(what);
  }
  assert($("confirm-text").textContent.includes("b.bin"));

  // While Connect waits, nothing else can start.
  confirm();
  let finish;
  hid.requestDevice = () => new Promise(resolve => { finish = () => resolve([first]); });
  fire("b-connect");
  assert($("b-flash").disabled && $("b-backup").disabled && $("confirm").disabled);
  fire("b-flash");
  await tick();
  assert.equal(flashes.length, 0);
  finish();
  await tick();
  assertUnconfirmed("a pending Connect");

  // During a transfer, the selection cannot change and only the confirmed meter is used.
  confirm();
  fire("b-flash");
  fire("b-flash");
  await connect(second);
  await choose("backup", "c.bin");
  assert.equal(flashes.length, 1);
  const { link, image, resolve } = flashes[0];
  assert.equal(image.backup.file, "b.bin");
  await link.send(new Uint8Array(64));
  assert.deepEqual([first.sent, second.sent], [1, 0]);
  second.dispatchEvent(event("inputreport", second, 2));
  first.dispatchEvent(event("inputreport", second, 2));
  first.dispatchEvent(event("inputreport", first, 1));
  assert.equal((await link.receive(1000))[0], 1);
  hid.dispatchEvent(event("disconnect", second));
  await link.send(new Uint8Array(64));
  const waiting = assert.rejects(link.receive(1000), /disconnected/);
  hid.dispatchEvent(event("disconnect", first));
  await waiting;
  await assert.rejects(link.send(new Uint8Array(64)), /disconnected/);
  resolve();
  await tick();
  assertUnconfirmed("a finished flash");

  // An error before writing stays visible.
  await connect(newMeter());
  confirm();
  Core.combine = () => { throw new Error("too large"); };
  fire("b-flash");
  await tick();
  assert.equal($("status").textContent, "too large");
})().catch(e => { console.log(e.stack); process.exit(1); });
