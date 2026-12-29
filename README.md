# 实验十一 · 在同一个 Shell 里运行应用

本分支继承 `exp10-refactor`，底层来自 `exp9-refactor`。按指导书正文第 292–293 页把测试入口换成实验十一。实验十的 10 项请在实验十分支单独验收。

## 启动和结束

在课程 Ubuntu 的内核工程目录执行 `make build && make judge`，菜单选整个实验十一。需要原始串口时用 `make judge V=1`。只演示时可执行 `make build && make run`。两种启动方式都会执行内核里保留的自动测试，长跑阶段请耐心等待。

**不要在第一个 oslab> 输入命令。** 自动测试会自行输入。看到 **[实验十一] 手动演示开始** 后，等下一个 `oslab>` 再操作。终端至少留 30 行、30 列。只想看判题汇总时，在这里输入 `exit` 并回车。正常退出可见 `shell reason=1 status=0`，随后关机。以下数字和输出都是核对目标。

## 演示一 · 从输入按键到读回文件

本次不运行实验十的 files。第一次打开 notes 会创建空文件。每条 Shell 命令和冒号命令都要按回车。插入模式中只在明确要求换行时按回车。

| 操作顺序 | 看屏幕、讲原因 |
| --- | --- |
| `editor notes` → 按 `i` → 输入 `Hi` → 直接按 Esc → `:wq` → `cat notes` | `Hioslab>`。文件只有两个字节，紧跟的提示符由 Shell 打印。 |
| 再次 `editor notes` → `$` → `a` → 输入 `!` → **按一次回车** → Esc → `:wq` → `cat notes` | `Hi!` 独占一行。用 `hexdump notes` 核对 `48 69 21 0a`，最后一个字节是 LF。 |
| `editor notes` → `i` → 输入 `X` → Esc → `:q` → `:q!` → `cat notes` | 有修改时普通退出会提醒。强制退出丢弃修改，读回仍是原来的四个字节。 |
| `editor blank` → `:q` → `cat blank` → `rm blank` | 空文件存在，cat 没有正文。 |
| `notes` → `cat notes` → `rm notes` → `cat notes` → `notes` | 先是无效 ELF（-8），随后 cat 正常读回。删除后 cat 自己报文件不存在。最后 Shell 找不到程序（-2）。每次都应重新出现提示符。 |

## 演示二 · 同一份内容交给不同程序

接上一步，再用 `editor notes` 保存无换行的 `Hi`。按以下次序逐条执行。

```text
cat notes
wc notes
hexdump notes
cp notes bak
grep Hi bak
head -n 1 bak
touch empty
wc empty
echo hello kernel
calc 6 x 7
hexdump -n 16 cat
stat bak
mv bak saved
ls -l
cat saved
mv saved notes
stat saved
```

- `wc notes` 应为 0 个换行、1 个词、2 个字节，十六进制是 `48 69`。grep 会补换行，head 保留原样。空文件三个计数全是 0。
- 乘法得到 42，cat 的 ELF 文件以 `7f 45 4c 46` 开头。第一次改名成功，第二次目标 notes 已存在，saved 仍能查询到 2 字节。
- 选做编辑键（第 298–299 页）：`editor draft` 后按 i，输入 A、Tab、B，Esc 后 `:w` 保存并留在编辑器。B 显示在第 5 列，文件里排第 3 字节。用 `:q` 退出，`hexdump draft` 看 `41 09 42`。

## 演示三 · 选做应用

挂载后用课程的 install-play 安装 play，只占用本次内存镜像中的一个空槽。输入 `play note hello kernel` 后用 `cat play-note` 读回。运行 `play quiz`，按题目回答或输入 q 回车。试 `play count 3`。输入 `exit` 后重新 `make run`，play 会重新安装，上次的 play-note 已消失。

以下每次都先在 Shell 中 `exit`，回到 **Ubuntu 内核工程目录** 后再构建。选做应用沿用课程的构建工具，独立于内核和基础验收。C 应用切换源码时加 `-B` 强制重新链接。

| Ubuntu 命令 | 手动 Shell 里做什么 |
| --- | --- |
| `make -B build app=c && make run` | 课程原版 myapp 模板。分别试 `myapp SDU`、`myapp`，看 Hello, SDU! 和 Hello, world! |
| `make -B build app=c LOCAL_SOURCES="$PWD/examples/note.c" && make run` | 用本分支的 [便签程序](examples/note.c) 代替模板源文件，不覆盖原模板。依次试 `myapp Hi`、`cat notes`、`wc notes`、`hexdump notes`、`myapp Bye`、`cat notes`、`myapp`。 |
| `make build app=lamps && make run` | 输入 `lamps`，同一灯号按两次看状态恢复。输入 q 回车，再试 `echo hello` 检查键盘是否回到 Shell。 |
| `make build && make judge` | 回到不带自选应用的课程镜像，选择实验十一。 |

便签演示从新启动且没有 notes 的镜像开始。第一次保存应打印 `saved notes`，第二次提示 `notes exists`，文件仍是 Hi。不给单词则打印 `usage: myapp WORD`，返回 2。

## 验收时保留哪些记录

| 官方分组 | 用例 / 记录 | 重点核对 |
| --- | --- | --- |
| shell_file | 1 / 3 | 文件读写、编辑模式和滚屏、102400 字节容量边界 |
| shell_recovery | 4 / 4 | -2、-8、-12 三种启动失败可恢复。子任务异常完成通知为 reason=2、status=-1 |
| concurrency | 1 / 1 | C 忙循环计数增长，Rust 被唤醒并输出，两个任务同虚拟地址的数据相互独立 |
| lifecycle | 5 / 18 | 先退出或先接收、重复启动、删队列、父任务先退出、资源回收 |
| soak | 5 / 5 | 4 个 C 和 4 个 Rust 父任务各启动 256 次，前后空闲页、队列和任务槽数量相同，回收 Shell 后可取回 40925 页 |

退出后核对 **PASS 16、31/31**，保留本次 `build/launch-<数字>/`。测试用的缺页、异常程序和压力输入均由课程测试提供，不需要在手动 Shell 里伪造。

## 代码位置

- [src/main.c](src/main.c) 保留初始化，先运行实验十一全部测试，再挂载、安装 play、启动交互 Shell 并卸载关机。
- [src/exp1_10.h](src/exp1_10.h) 沿用实验十的参数复制、前台启动、完成通知和 Shell 入口。
- [src/exp1_8.h](src/exp1_8.h) 处理调度、标准输入所有权、消息队列和任务回收。[src/exp1_9.h](src/exp1_9.h) 实现 MiniFS 的读写、目录、查询和改名。
- editor、cat、wc 等来自课程盘，按键和文件内容由用户程序实际处理。
