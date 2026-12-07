// Development test only; no Node dependency in deployed applications.
import { readFile } from 'node:fs/promises';
import assert from 'node:assert/strict';
const {instance}=await WebAssembly.instantiate(await readFile('build/wasm/tern-luma.wasm'));
for(const [rgb,want] of [[0,0],[0xffffff,255],[0xff0000,76],[0x00ff00,150],[0x0000ff,29]])assert.equal(instance.exports.tern_luma(rgb),want);
