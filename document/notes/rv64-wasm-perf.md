# cppos 第九章的 Wasm 解释器性能

2026-12-28 在 Intel Core i7-13700H 的 Linux x86-64 环境测量。使用 Tutorial_AwesomeModernCPP `course/cppos` 的 `6cc1c2d2`，Clang 23.1.7 编译内核，Emscripten 7.0.0 构建引擎，Node.js 26.15.1 执行 Wasm。对照是 QEMU 11.2.0 的 TCG，单核、128 MiB、默认 OpenSBI 固件。

选第九章 `ch09-preempt`，因为它不需要键盘输入，用户程序 `busy` 要做一亿次循环。两端的串口都按顺序出现 `busy: begin`、`mark: running`、`busy: end`，说明定时器在循环期间触发了调度。去掉 OpenSBI 横幅后，两端的 191 字节输出相同。

| 轮次 | QEMU 进程耗时 | Node 进程耗时 | Wasm 的 `mf_run` 合计 | Wasm MIPS |
| --- | ---: | ---: | ---: | ---: |
| 预热 | 0.508 s | 8.958 s | 8.870 s | 33.91 |
| 1 | 0.489 s | 8.851 s | 8.757 s | 34.36 |
| 2 | 0.485 s | 8.967 s | 8.871 s | 33.91 |
| 3 | 0.482 s | 9.088 s | 8.995 s | 33.45 |

每轮都启动新进程，先 QEMU 后 Node。除去预热，进程耗时的中位数分别是 0.485 秒和 8.967 秒，Node 约为 QEMU 的 18.5 倍。进程耗时包含启动、装载和退出。QEMU 还执行了固件，Wasm 则直接进入 S 态。

Wasm 每轮的 `mf_icount()` 都是 300,837,425。用它除以 `mf_run` 调用耗时和一百万，得到每秒执行的百万条指令数，中位数 33.91 MIPS。这个数只代表 Node 中的解释器。没有用 Wasm 的指令数推算 QEMU 的 MIPS，也没有把浏览器的页面开销计入。

## 复测

按[构建说明](../../example/cppos/README.md)准备引擎和内核。在仓库根目录执行以下命令，一轮预热、三轮计时。`time` 的 `real` 是进程耗时。Node 将 `mf_run` 统计写到标准错误，串口单独写入文件。

```bash
elf=build-cppos/ch09-preempt/kernel.elf
for run in 0 1 2 3
do
  time qemu-system-riscv64 -accel tcg -machine virt -m 128M -smp 1 -bios default \
    -display none -serial stdio -monitor none -nic none -no-reboot \
    -icount shift=2,sleep=off -kernel "$elf" </dev/null >"build-cppos/qemu-$run.log"
  time node wasm/harness/cppos.mjs build-wasm-rv64/engine-rv64.wasm "$elf" \
    --stats </dev/null >"build-cppos/wasm-$run.log"
done
```

## 虚拟时钟与验收

10 MHz 时钟的一个计数是 100 ns。课程测试的 `-icount shift=2` 给一条指令分配 4 ns，所以 `instructions_per_tick` 默认是 25。换成 `shift=0` 时这个值应改为 100。解释器跨多次 `mf_run` 保留余数。`wfi` 等待时可把虚拟时间推进到下次已启用的定时器事件，不给 `mf_icount` 增加虚构的指令数。

这次对比中，第 1 至 13 章都通过各章的启动检查，客体串口记录与 QEMU 逐字节相同。第十三章的 1,079 字节记录包含访问空地址、访问内核、写只读代码页三次故障，以及最后的 `all processes reaped, free pages: 256`。另在无界面 Chromium 154.0.8037.0 中加载同一份 Wasm 和第十三章 ELF，依次执行 `fault kernel`、`hello` 和 `exit`，确认能在浏览器中继续执行命令并正常关机。
