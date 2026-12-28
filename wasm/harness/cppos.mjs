// node wasm/harness/cppos.mjs engine-rv64.wasm kernel.elf [--stats] [--timeout 30]
// Keep stdout byte-exact for cppos's CMake serial driver. Only read stdin
// at a shell prompt, one line at a time, even if a whole script was piped in.
import { readFileSync } from "node:fs";
import { createInterface } from "node:readline";
import { parseArgs } from "node:util";
import { decodeExit, EXIT_KIND, loadEngine } from "./engine.mjs";

const prompt = Buffer.from("cppos> ");
const capacity = 256 * 1024; // Same transcript limit as cppos/test/boot.cmake.

function boot(e, path) {
  const elf = readFileSync(path);
  const ptr = e.malloc(elf.length);
  if (!ptr) throw new Error(`cannot allocate ${elf.length} bytes for ${path}`);
  try {
    new Uint8Array(e.memory.buffer, ptr, elf.length).set(elf);
    if (e.mf_boot_elf(ptr, elf.length) !== 1) throw new Error(`mf_boot_elf refused ${path}`);
  } finally {
    e.free(ptr);
  }
}

async function readLine(input, lines, deadline) {
  let timedOut = false;
  const timer = setTimeout(() => {
    timedOut = true;
    input.close();
  }, deadline - performance.now());
  try {
    const line = await lines.next();
    if (timedOut) throw new Error("serial input timed out");
    if (line.done) throw new Error("EOF at cppos prompt");
    return Buffer.from(line.value + "\n");
  } finally {
    clearTimeout(timer);
  }
}

async function run(e, timeout, stats) {
  const ptr = e.malloc(capacity);
  if (!ptr) throw new Error("cannot allocate console buffer");
  const deadline = performance.now() + timeout * 1000;
  let input, lines;
  let sent = 0;
  let elapsed = 0n;
  try {
    for (;;) {
      if (performance.now() >= deadline) throw new Error(`run timed out after ${timeout}s`);
      const start = process.hrtime.bigint();
      const packed = e.mf_run(100_000n);
      elapsed += process.hrtime.bigint() - start;
      const { kind, code } = decodeExit(packed);
      const total = Number(e.mf_serial_tx());
      if (total !== sent) {
        if (total < sent || total >= capacity) throw new Error(`invalid serial count: ${total}`);
        const n = Number(e.mf_read_console(ptr, capacity));
        if (n !== total) throw new Error(`incomplete console: ${n} of ${total} bytes`);
        // Read the current memory after every call that can grow it. Copy
        // the delta before the next mf_read_console can reuse the buffer.
        const bytes = Buffer.from(e.memory.buffer, ptr, n);
        process.stdout.write(Buffer.from(bytes.subarray(sent)));
        sent = n;
        if (kind === EXIT_KIND.RUNNING && bytes.subarray(-prompt.length).equals(prompt)) {
          input ??= createInterface({ input: process.stdin, terminal: false, crlfDelay: Infinity });
          lines ??= input[Symbol.asyncIterator]();
          const line = await readLine(input, lines, deadline);
          for (const byte of line) e.mf_inject_serial(byte);
        }
      }
      if (kind === EXIT_KIND.RUNNING) continue;
      if (kind !== EXIT_KIND.EXIT || code !== 0) {
        throw new Error(`unexpected stop: kind=${kind} code=${code}`);
      }
      if (stats) {
        const icount = Number(e.mf_icount());
        const seconds = Number(elapsed) / 1e9;
        console.error(JSON.stringify({ icount, seconds, mips: icount / seconds / 1e6, serial: sent }));
      }
      return;
    }
  } catch (error) {
    const pc = (BigInt(e.mf_rip_high()) << 32n) | BigInt(e.mf_rip_low());
    throw new Error(`${error.message} (pc=0x${pc.toString(16)}, icount=${e.mf_icount()})`);
  } finally {
    input?.close();
    e.free(ptr);
  }
}

try {
  const { values, positionals } = parseArgs({
    args: process.argv.slice(2),
    allowPositionals: true,
    options: { stats: { type: "boolean" }, timeout: { type: "string", default: "30" } },
  });
  const timeout = Number(values.timeout);
  if (positionals.length !== 2 || !Number.isFinite(timeout) || timeout <= 0) {
    throw new Error("usage: cppos.mjs engine-rv64.wasm kernel.elf [--stats] [--timeout SECONDS]");
  }
  const e = await loadEngine(positionals[0]);
  boot(e, positionals[1]);
  await run(e, timeout, values.stats);
} catch (error) {
  console.error(`cppos: ${error.message}`);
  process.exitCode = 1;
}
