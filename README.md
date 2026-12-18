# embedded-lab

[![CI](https://github.com/hai-chao232/embedded-lab/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/hai-chao232/embedded-lab/actions/workflows/ci.yml)

一个长期、统一、可逐步扩展的个人嵌入式实验平台。

> 不是"买几块开发板、学几个协议"，而是用同一套硬件体系系统练习
> MCU 底层机制、通信协议、事件驱动框架、RTOS、网络协议与调试分析能力，
> 最终独立完成一个接近真实产品形态的嵌入式系统。
>
> 板子可以换，但实验体系、学习方法、代码结构一直保留。

## 实验四原则

所有实验尽量做到：**可观察、可测量、可故障注入、可复现**。

"程序跑通"只是及格线。重点是：为什么成功？逻辑分析仪看到什么？

寄存器是什么状态？中断什么时候发生？异常时怎么应对？

## 开发层次纪律

| Level | 手段 | 目的 |
|:-----:|------|------|
| L1 | 寄存器 / CMSIS | 理解硬件 |
| L2 | STM32 LL | 理解厂商驱动抽象 |
| L3 | HAL | 快速工程开发 |
| — | RTOS / Framework | 架构能力 |

Level 是实现手段，不是学习阶段。同一外设最终尽量按 L1 → L2 → L3 对照；本路线先统一完成 001–022 以 L1 为主的硬件学习，再做 L2/L3 对照。这样以后看到 HAL，你知道它下面在干什么。
例外：USB 直接从框架级开始（TinyUSB / ST USB Device），不手搓 Chapter 9。

## 当前路线

以 [ROADMAP.md](ROADMAP.md) 为准：

- 001–022 先在 NUCLEO-F446ZE 上以 L1 为主线完成硬件学习（022 USB 为框架级例外）；期间不引入跨板平台抽象，不买新开发板。
- 022 之后在 F446 上做 L2/L3 厂商抽象对照；L2/L3 仍只属于 STM32 厂商内部，不是跨厂商平台。
- 最后按移植阶梯推进：同 MCU 不同板卡 → 同厂商同核不同 MCU → 跨厂商同核（此时开始自建 vendor-neutral 平台接口）→ 跨厂商/跨核/工具链。

## 目录结构
```
embedded-lab/
├── CMakeLists.txt          # 构建根入口（实验在此显式登记）
├── CMakePresets.json       # VS Code CMake Tools 与命令行共用同一套构建逻辑
├── BUILD.md                # E2：环境/工具版本锁定、新机器 bootstrap、构建调试与产物分析
├── ROADMAP.md              # 学习路线、Level 约定与移植阶梯
├── requirements-build.txt  # E2：构建 job 的 CMake/Ninja 精确版本
├── requirements-static-analysis.txt  # E2：静态分析 job 的 Cppcheck 精确版本
├── THIRD_PARTY_NOTICES.md  # 第三方组件许可声明
├── .github/workflows/      # E2：CI（Debug/Release 全量构建 + 静态分析）
├── cmake/                  # 交叉编译工具链与项目级构建策略
├── docs/                   # 板卡 / MCU / Cortex-M 手册与笔记、协议知识
├── third_party/            # 第三方代码唯一入口（STM32CubeF4，submodule）
├── platform/               # 板级粘合层（每块板只有一份：时钟、linker、printf 重定向…）
├── experiments/            # 实验（main.c、README、artifacts）
├── frameworks/             # 软件架构框架（config/port 放各自目录）
├── common/                 # 与硬件无关的可复用件（既不认识 MCU，也不认识 RTOS）
├── scripts/                # 烧录、调试、仪器辅助脚本
└── projects/               # 综合项目（区别于单点实验）
```
核心原则：**公共 MCU 基础设施只有一份**

每个实验只保留真正属于自己的文件，杜绝几十个实验各复制一坨 HAL。

## 快速开始

工具链：Arm GNU Toolchain **15.3.Rel2**（GCC 15.3.1，configure 时会校验版本）、CMake ≥ 3.21（E2 基线 4.4.3）、Ninja（E2 基线 1.13.2）、OpenOCD 0.12.0 + ST-Link。
完整版本表、新机器从零构建、CI 与静态分析见 [BUILD.md](BUILD.md)。
`flash_<target>` 走 `scripts/flash.sh`，Windows 上需要 Git Bash 或 MSYS2 的 bash。

```bash
# 首次克隆后初始化 submodule（CubeF4 含嵌套 submodule，必须 --recursive）
git submodule update --init --recursive

# 首次配置 / CMake 发生结构变化后重新配置（E1.3 起分 Debug / Release）
cmake --preset stm32f446ze-debug      # 日常调试：-Og -g3 → build/debug
cmake --preset stm32f446ze-release    # 发布构建：-O2 -DNDEBUG → build/release

# 构建全部实验（或 ninja -C build/debug <experiment_target> 只构建一个）
cmake --build --preset debug
cmake --build --preset release

# 构建（如有必要）+ OpenOCD 烧录 + verify + reset（日常烧 Debug 版）
ninja -C build/debug flash_<experiment_target>   # 例如 flash_exp001_gpio_output

# VS Code：先完成上面的 configure，再按 F5（Cortex-Debug + OpenOCD）
```

## 自动验证与质量基线（E2）

- **CI**：[.github/workflows/ci.yml](.github/workflows/ci.yml) 在干净的 GitHub Actions 机器上
  分别构建 Debug 与 Release，并运行 Cppcheck 静态分析。
- **版本锁定**：CI 下载 Arm GNU Toolchain 15.3.Rel2 并校验 SHA256；构建工具使用
  [requirements-build.txt](requirements-build.txt)，静态分析工具使用
  [requirements-static-analysis.txt](requirements-static-analysis.txt) 中的精确版本。
- **产物校验**：CI 在 Debug / Release 构建后通过
  [scripts/verify_firmware_artifacts.sh](scripts/verify_firmware_artifacts.sh)
  校验第一阶段 15 个 ELF 的名称清单，不只是看构建进程退出码。
- **告警**：CI 用 `-DEMBEDDED_WARNINGS_AS_ERRORS=ON` 把编译告警当错误；
  本地默认仍只显示 warning，需要严格模式时在自己的配置命令中加入这个选项。
- **静态分析**：`python scripts/static_analysis.py`（脚本与边界见
  [scripts/static_analysis.py](scripts/static_analysis.py) 和 [BUILD.md](BUILD.md)）。
- **CI 不替代上板验收**：它只验证干净环境中的配置、构建、告警和静态分析，
  不能烧录或运行 NUCLEO-F446ZE。各实验的硬件现象仍按对应 README 验收。
