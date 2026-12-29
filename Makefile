# 编译和运行分开。切换工程后要重新构建，才能更新共用的运行文件。
.DEFAULT_GOAL := all
.PHONY: all build run debug gdb judge help
all: build

# 同时指定构建和启动目标时，即使用 -j 或 -k，也要等构建成功。
ifneq ($(filter all build,$(MAKECMDGOALS)),)
run debug judge: build
endif

# 实验十二的公开验收独立关机。手动演示只在本次 build 指定，避免等待键盘拖住判题。
demo ?= judge
lab12_modes := judge mmio draw frame keys shell dma solid minimum empty press overflow mgba
lab12_mode := $(filter $(lab12_modes),$(demo))
.PHONY: lab12-config
build: lab12-config
lab12-config:
ifneq ($(words $(demo)),1)
	$(error demo 只选一项，可选 $(lab12_modes))
endif
ifeq ($(lab12_mode),)
	$(error demo 只选一项，可选 $(lab12_modes))
endif
	mkdir -p build
	printf '#define LAB12_MODE demo_%s\n' '$(lab12_mode)' > build/lab12_mode.h

build run debug gdb judge:
	python3 -B tools/$@.py

# 小写 display 控制是否开窗。大写 DISPLAY 是 Ubuntu 桌面的地址，要保留原值。
ifeq ($(origin display),command line)
run debug judge: private export OSLAB_DISPLAY := $(display)
endif

ifeq ($(origin app),command line)
build: private export OSLAB_APP := $(app)
endif

include tools/clean.mk

help:
	@echo '实验十二默认 make build && make judge。演示用 make build demo=shell && make run display=1'
	@echo 'demo=mmio / dma / draw / frame / keys / shell 分别选择设备、DMA 单项、画图、用户帧、键盘、交互'
	@echo '单项验收还可选 demo=solid / minimum / empty / press / overflow / mgba，详见 README'
	@echo 'make build app=c 或 app=rust   把自己写的 myapp 放入本次内核的镜像'
	@echo 'make build app=lamps  装入串口小游戏，在 shell 里运行 lamps'
	@echo 'make build    构建当前工程，成功后更新 /tmp/oslab/kernel.elf'
	@echo 'make run      只运行本工程成功构建的内核。改过代码或换过工程先执行 make build'
	@echo 'make judge    运行同一内核。菜单选择评判范围，内核决定调用哪些测试'
	@echo 'make debug    暂停 QEMU，另开终端在同一目录执行 make gdb'
	@echo 'make run display=1    实验十二开图形窗口。judge、debug 也可加 display=1'
	@echo 'make clean    清理编译产物，保留 build/launch-* 下的运行记录'
	@echo '加 V=1 可显示详细命令，make judge V=1 还会显示原始串口输出'
