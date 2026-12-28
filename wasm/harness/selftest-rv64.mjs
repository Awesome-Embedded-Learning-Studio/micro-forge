// No external kernel or cross compiler required. Construct a single RV64
// PT_LOAD with code and a zero-fill tail, then check the public reactor ABI.
import assert from "node:assert/strict";
import { loadEngine, decodeExit, EXIT_KIND } from "./engine.mjs";

const e = await loadEngine(process.argv[2] ?? "build-wasm-rv64/engine-rv64.wasm");
assert.equal(e.mf_abi_version(), 1);
assert.equal(e.mf_boot_cinux, undefined);
assert.equal(e.mf_wasm_block, undefined);
assert.equal(e.mf_guest_ram_base(), 0x80000000);
assert.equal(e.mf_guest_ram_size(), 128 << 20);
assert.equal(e.mf_lfb_base(), 0);
assert.equal(e.mf_lfb_size(), 0);

const entry = 0x80200000;
const code = [0x00200893, 0x73, 0x00100893, 0x73, 0x00800893, 0x73]; // getchar, putchar, shutdown
const image = Buffer.alloc(120 + 4 * code.length);
image.set([0x7f, 69, 76, 70, 2, 1, 1]);
image.writeUInt16LE(2, 16);
image.writeUInt16LE(243, 18);
image.writeUInt32LE(1, 20);
image.writeBigUInt64LE(BigInt(entry), 24);
image.writeBigUInt64LE(64n, 32);
image.writeUInt16LE(64, 52);
image.writeUInt16LE(56, 54);
image.writeUInt16LE(1, 56);
image.writeUInt32LE(1, 64);
image.writeUInt32LE(5, 68);
image.writeBigUInt64LE(120n, 72);
image.writeBigUInt64LE(BigInt(entry), 80);
image.writeBigUInt64LE(BigInt(entry), 88);
image.writeBigUInt64LE(BigInt(code.length * 4), 96);
image.writeBigUInt64LE(64n, 104);
code.forEach((word, i) => image.writeUInt32LE(word, 120 + i * 4));

const ptr = e.malloc(image.length);
assert.ok(ptr);
new Uint8Array(e.memory.buffer, ptr, image.length).set(image);
assert.equal(e.mf_instance_use(0), 1);
assert.equal(e.mf_write_guest(entry + 32, ptr, 4), 1);
assert.equal(e.mf_boot_elf(ptr, 64), 0);
assert.equal(e.mf_boot_elf(0xfffffff0, image.length), 0);
assert.equal(e.mf_peek32(entry + 32), 0x464c457f);
assert.equal(e.mf_boot_elf(ptr, image.length), 1);
assert.equal(e.mf_peek32(entry + 32), 0);
assert.equal(e.mf_rip_low(), entry);
assert.equal(e.mf_read_guest(entry, ptr, 4), 1);
assert.equal(new DataView(e.memory.buffer).getUint32(ptr, true), code[0]);
assert.equal(e.mf_write_guest(0x7fffffff, ptr, 1), 0);
assert.equal(e.mf_read_guest(0x87ffffff, ptr, 2), 0);
e.mf_inject_serial(65);
assert.equal(e.mf_run(2n), 0n);
assert.equal(e.mf_icount(), 2n);

const handle = e.mf_instance_create(0, 0);
assert.ok(handle);
assert.equal(e.mf_instance_use(handle), 1);
assert.equal(e.mf_icount(), 0n);
assert.equal(e.mf_peek32(entry), 0);
e.mf_instance_destroy(handle);
assert.equal(e.mf_instance_use(handle), 0);
assert.equal(e.mf_icount(), 2n);
assert.deepEqual(decodeExit(e.mf_run(100n)), { kind: EXIT_KIND.EXIT, code: 0 });
assert.equal(e.mf_icount(), 6n);
assert.equal(e.mf_serial_tx(), 1n);
assert.equal(e.mf_read_console(ptr, 1), 1n);
assert.equal(new Uint8Array(e.memory.buffer)[ptr], 65);
e.free(ptr);
console.log("RV64 selftest: PASS (ELF, physical window, instances, serial, shutdown)");
