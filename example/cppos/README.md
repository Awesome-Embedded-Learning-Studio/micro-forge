# 用 micro-forge 运行 cppos

`cppos-virt` 模拟一个 RV64IMAC 核，支持 Zicsr、Zifencei、S/U 态和 Sv39 分页。机器有 128 MiB RAM，物理起点是 `0x80000000`。它直接从内核 ELF 的入口进入 S 态，在引擎里处理 SBI 控制台、关机和定时器调用。它不运行 OpenSBI，也没有 QEMU virt 板上的其他外设。

## 构建引擎

在 micro-forge 仓库根目录执行。需要 CMake 3.25 以上、Python 3.11 以上和 Emscripten。如果还没有本仓库的工具链，先运行 `bash tools/use-emsdk.sh install`。

```bash
source tools/use-emsdk.sh
cmake -S . -B build-wasm-rv64 -DMICRO_FORGE_WASM=ON -DMICRO_FORGE_MACHINE=cppos-virt
cmake --build build-wasm-rv64 -j4
node wasm/harness/selftest-rv64.mjs
```

输出是 `build-wasm-rv64/engine-rv64.wasm`。自测在内存中构造一个小 ELF，不需要下载教学内核。默认机器仍是 Cinux，在单独的 `build-wasm` 目录里构建 `engine.wasm`。两份产物只链接各自的机器和启动代码。

本地 C++ 测试用 `cmake -S . -B build` 配置，执行 `cmake --build build --target test_riscv64 -j4` 和 `build/tests/test_riscv64`。嵌入程序可链接 `micro_forge::cppos`，用 `loader::load_cppos` 把 ELF 装入 `CpposVirt::ram()`，把返回的入口传给 `boot`，然后调用 `run_for`。加载器在示例目录中，需另编译 `example/cppos/cppos_loader.cpp`，头文件搜索路径加 `example`。

## 跑教学内核

从 [Tutorial_AwesomeModernCPP 的 course/cppos 分支](https://github.com/Awesome-Embedded-Learning-Studio/Tutorial_AwesomeModernCPP/tree/course/cppos/code/volumn_codes/vol8-labs/cppos) 取得源码。将 `CPPOS_ROOT` 指向含 `ch01-boot` 等目录的那一层。需要 Clang、LLD、Ninja、带 `rv64imac/lp64` 头文件的裸机 G++ 和装有 OpenSBI 的 `qemu-system-riscv64`。

```bash
export CPPOS_ROOT="$HOME/TAMCPP-OS/code/volumn_codes/vol8-labs/cppos"
for src in "$CPPOS_ROOT"/ch*-*
do
    out="build-cppos/$(basename "$src")"
    cmake -S "$src" -B "$out" -G Ninja -DBUILD_TESTING=OFF || exit 1
    cmake --build "$out" --target kernel -j4 || exit 1
done
python3 scripts/checks/cppos.py
```

验收脚本让 QEMU 和 Node.js 分别执行每章原有的 `test/boot.cmake`。前十一章运行后关机。第十二、十三章由课程里的 `test/console.cmake` 等待 `cppos> ` 再发送下一条命令。去掉 QEMU 的 OpenSBI 横幅后，脚本逐字节比较串口记录，保留 CRLF。记录保存在 `build-cppos/logs/`。只验第十三章可加 `--chapter 13`。

要自己试试 shell，可以执行：

```bash
node wasm/harness/cppos.mjs build-wasm-rv64/engine-rv64.wasm \
    build-cppos/ch13-isolation/kernel.elf --timeout 300
```

看到 `cppos> ` 后输入 `hello`，也可以输入 `fault kernel` 再试一次 `hello`。输入 `exit` 关机。`--timeout` 是从启动开始计算的总秒数，默认 30 秒。

## 浏览器调用方式

浏览器只需加载 RV64 产物和选定章节的 ELF。下面的 `wasm`、`elf` 都是 `Uint8Array`。建议在 Worker 中分批调用 `mf_run`，让页面在两批之间发送输入。

```js
const { instance } = await WebAssembly.instantiate(wasm, {
  env: { emscripten_notify_memory_growth() {} },
})
const e = instance.exports
e._initialize()
const ptr = e.malloc(elf.length) >>> 0
if (!ptr) throw new Error('ELF allocation failed')
try {
  new Uint8Array(e.memory.buffer, ptr, elf.length).set(elf)
  if (!e.mf_boot_elf(ptr, elf.length)) throw new Error('ELF rejected')
} finally {
  e.free(ptr)
}
```

- `mf_run(100000n)` 返回 `bigint`。低 8 位沿用 ABI v1 的状态值。`0` 表示可继续运行，`wfi` 也会返回这个值。`2` 是 SBI 正常关机，退出码为 0。`4` 表示没有处理入口的非法指令，`6` 表示未处理的故障。其余高位是退出码或诊断值。`mf_rip_low/high` 在这份产物中读的是 RISC-V 的 PC。
- `mf_serial_tx()` 给出自启动以来的总字节数。用 `malloc` 申请缓冲区，再用 `mf_read_console(ptr, capacity)` 复制从头开始的串口记录。它返回复制的字节数，不消耗记录。页面只显示新增部分。每次可能扩充内存的调用之后，重新从 `e.memory.buffer` 创建视图。输入按字节调用 `mf_inject_serial`，回车发送 `10`。
- `mf_guest_ram_base()` 和 `mf_guest_ram_size()` 返回客体物理地址范围。读写客体请用 `mf_read_guest` 和 `mf_write_guest`，不能把 `0x80200000` 当作 Wasm 内存偏移。`mf_lfb_base/size` 都返回 0，因为 cppos 不使用帧缓冲。
- 实例 0 默认可用。`mf_instance_create(0, 0)` 创建拥有独立 RAM 的实例，用 `mf_instance_use` 切换，结束后用 `mf_instance_destroy` 释放。这个版本只支持机器描述规定的内存大小，不接受外部内存窗口。引擎不导出 Cinux 启动入口、x86 块翻译或快照接口。

测试环境、时钟换算和耗时见 [RV64 Wasm 性能记录](../../document/notes/rv64-wasm-perf.md)。
