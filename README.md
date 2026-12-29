# 实验十二 · 图形显示、键盘与 mGBA

从 `exp11-refactor` 接续。根据指导书正文第 303–348 页和任务书第 96–104 页，默认构建运行实验十二全部 18 项。中间演示有独立构建选项，不需要来回注释代码。

## 先跑整章

在课程 Ubuntu 的 C 内核工程目录执行以下命令，菜单选 **实验十二**。

```bash
make build
make judge display=1
```

可以用 `make judge` 无窗口评测，也可以用 `make judge display=1 V=1` 查看原始串口。工具会自动按键、截屏，测试过程中不要手动输入。**最后直接关机，不等 Shell，不用输入 exit。** 下列结果是指导书的核对目标，实际结果以当次终端汇总和 `build/launch-<数字>/` 为准。

| 组别 | 项数 | 中间现象和检查重点 |
| --- | ---: | --- |
| DMA-01、02 | 2 | 4097 字节跨两页，按 8192 对齐。旧租约失效，固定期间不能释放。耗尽普通页后提交失败，归还页后重试成功。 |
| FRAME-05 至 12 | 8 | 格式、长度或尺寸错误返回 -22。保护区和跨页缺页返回 -14，地址回绕返回 -75。先前的蓝图应保留。 |
| FRAME-01 至 04、INPUT-01 至 03 | 7 | 纯蓝、棋盘格、最小尺寸补边、1280 × 720 四色边框。空读不改缓冲区，短按 A 成组交付，溢出后能继续接收。 |
| MGBA-01 | 1 | 测试自带课程镜像和 `course-test.gba`。第 16、32、48 帧依次为蓝、红、蓝，第 50 帧后退出。 |
| **整章** | **18** | **PASS 18，记录 18/18**。检查最后两项 `graphics.input.overflow-recover` 和 `graphics.mgba.rom-load-display-input`。 |

## 现场逐步演示

`demo` 在 **make build** 时选择，`display=1` 在启动时选择。每行都是独立的一次开机。想重复刚才的手动演示，直接执行 `make run display=1` 即可。切回判题时重新执行不带 demo 的 `make build`。

| 步骤 | 在 Ubuntu 终端执行 | 看哪里，怎么退出 |
| --- | --- | --- |
| 1. 扫描窗口 | `make build demo=mmio && make run` | 看 slot 0–7，各读 magic、version、id。课程平台有一台 16 号 GPU 和两台 18 号输入设备。扫描后关机。 |
| 2. 单测 DMA | `make build demo=dma && make judge` | 菜单只选实验十二的 DMA-01。检查偏移 4096 可访问，4097 越界。此构建只调用这一项。 |
| 3. 内核画图 | `make build demo=draw && make run display=1` | 80 × 48 蓝底，右上方一个 16 × 16 黄块。串口看 `start=0`、`draw=0`，在串口按回车，看 `stop=0`。 |
| 4. 用户提交 | `make build demo=frame && make run display=1` | 用户程序提交 64 × 64 蓝帧，把原数组改红后退出。窗口保持蓝色，显卡使用自己的副本。回串口按回车。 |
| 5. 短按 A | `make build demo=keys && make run display=1` | 等串口显示首次读取记录数，再点击 **QEMU 窗口**，轻按英文 A 并松开。程序结束后回串口按回车。 |
| 6. 交互应用 | `make build demo=shell && make run display=1` | 在 **串口终端** 等 `oslab>`，按下文操作。第一帧之前图形窗口可能显示 Display output is not active。 |

### 单独复查指导书中的测试

例如执行 `make build demo=press && make judge display=1`，只在菜单里选 INPUT-02。菜单只筛选要核对的记录，运行哪个测试由编译时的入口决定。若单项构建后选整章，其余项会显示 NOT_RUN。

| 构建选项 | 只选这一项 | 核对重点 |
| --- | --- | --- |
| `demo=dma` | DMA-01 | 对齐、地址翻译和内存耗尽 |
| `demo=solid` | FRAME-01 | 64 × 64 全蓝，用户修改原图不影响显示 |
| `demo=minimum` | FRAME-03 | 1 × 1 紫色像素、3 × 20 窄图、20 × 3 扁图按边缘补足 |
| `demo=empty` | INPUT-01 | 空读期间同伴仍能被唤醒 |
| `demo=press` | INPUT-02 | 错误地址后仍能读回完整的按下和松开 |
| `demo=overflow` | INPUT-03 | 溢出标记和后续六条记录 |
| `demo=mgba` | MGBA-01 | 自动运行课程测试卡带，观察蓝、红、蓝 |

### 讲清键盘输出

- 空读预期为 0，缓冲区未改动为 1。图形键盘与串口分别接收输入。
- 短按 A，先看 `type=1 code=30 value=1`，再看全零的同步事件 SYN。松开时 value 变成 0，后面也跟一条 SYN。来源是 1，序号连续。四条可以分两次返回。
- 自动测试声明容量为 1、3、16 时依次收到 0、2、2 条。每次只交付完整的一组。错误地址重试时，队首的按键仍在。
- 16 次按下再松开占满 64 条，第 17 次按下带 SYN 再来 2 条。溢出记录报告丢弃 66 条。随后松开、按下、松开共读到 6 条。

### 在同一个 Shell 里操作

1. 在串口输入 `play move`。点击图形窗口，按四次右方向键，让青色方块碰到金色格子。也可以按 Esc 回到 Shell。
2. 在串口输入 `mgba pokemon.gba --frames 50`。使用课程盘已有文件，运行 50 帧自动返回。这里的手动运行没有自动评测的三次颜色断言。
3. 输入 `mgba pokemon.gba`，在图形窗口用方向键、Z/X、Enter、Backspace 操作。Esc 退出应用，回到串口。存档需要先在应用内保存，退出时写回本次内存镜像，同一次开机可再次读取。
4. 在串口输入 `exit`，观察 `shell reason=1 status=0` 和 `session=0 stop=0`，内核卸载镜像并关机。

## 代码怎么找

- [src/main.c](src/main.c) 管理启动次序、各项手动演示与自动验收。整章入口只在键盘初始化之后调用，各用例自行控制显示和测试镜像。
- [src/devices.h](src/devices.h) 的 `map_devices` 安装只允许内核访问的页表项。`scan_devices` 按设备号和键码 30 区分 GPU、键盘和平板。DMA 与普通页共用分配状态，`dma_find` 核对租约编号和范围，`dma_release` 拒绝归还仍在使用的页。
- [src/exp1_8.h](src/exp1_8.h) 的 `task_syscall` 按 a7 分派 1033、1034。[src/graphics.h](src/graphics.h) 的 `display_submit` 预检地址、复制整帧后交给驱动，`input_read` 先取完整事件，再验证整个输出容量，写成功后才提交消费。
- [Makefile](Makefile) 将本次演示选项写入已忽略的 `build/lab12_mode.h`。课程自带的驱动、应用、测试、评分和启动工具保持原样。
