# 实验十 · 从 Shell 启动前台程序

本分支基于 `exp9-refactor`。在课程 Ubuntu 的工程目录执行 `make build && make judge`，选择整个实验十。要看普通串口输出可以执行 `make run`，改源码或换工程之后先重新构建。

两种启动方式都先调用实验十测试入口。自动测试期间由课程工具发送输入，不要抢先敲键。看到 **[实验十] 手动演示开始** 后，再等真正的 `oslab>` 提示符。参考指导书正文第 258、267–271 页。

## 手动演示

课程盘挂载后先运行 files。它会写入、读回、删除并重建 notes。前面看到删除后读 -2 是预期现象。下列命令在同一次启动中依次输入，每次等提示符回来。

| 操作 | 预期现象 |
| --- | --- |
| 只按回车 | 空行后再次提示 |
| `notes` | shell 报 invalid ELF，返回 -8，没有子任务 |
| `cat` | 出现 usage，程序自行退出，状态 2 |
| `cat notes` | 输出 Hello from MiniFS! |
| `rm notes` | 删除成功时没有正文 |
| `cat notes` | cat 报 file not found。程序已成功启动，退出状态为 1 |
| `notes` | shell 报 program not found，返回 -2 |
| `exit` | 查看 shell reason=1 status=0，等待 QEMU 退出 |

## 自动检查和源码

目标是程序入口和标准输入 2 项、spawn 6 项、完成通知 2 项。每项有 C 与 Rust 两条记录。判题要等关机后核对最终 **PASS 10、20/20**。这里的数字是验收目标。

- [src/main.c](src/main.c) 复制并校验用户参数，检查队列预约，装载前台任务，发送完成记录，启动交互式 Shell。
- [src/exp1_8.h](src/exp1_8.h) 在创建成功后转交输入，切离任务栈后自动回收，接收成功才解除预约。查看 create_common、run_scheduler、task_exit_current、oslab_task_join、destroy_queue、receive_record 和 task_syscall。
- [src/exp1_9.h](src/exp1_9.h) 保留 MiniFS 查找、读写、列目录、查询和改名。实验九的独立演示及判题留在原分支。
