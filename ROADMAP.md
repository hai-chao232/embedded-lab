# embedded-lab 学习路线与实验清单

状态图例：⬜ 未开始 · 🟡 进行中 · ✅ 完成 · ⏸ 延后 · — 不适用

本路线同时推进三条能力线：

- **硬件机制线**：通过实验逐步理解 MCU、外设、总线、中断、DMA、通信协议和 RTOS。
- **工程能力线**：逐步完善构建、调试、产物分析、可复现环境、CI、静态分析和发布流程。
- **抽象与移植线**：先在 L1 建立硬件认知，再学习 L2/L3 厂商抽象，并在移植阶梯中建立 vendor-neutral 的平台接口。

原则是：**工程能力在“有真实问题可解释时”引入，不为了基础设施本身暂停实验主线。**

抽象同样服从这个原则：**先理解硬件，再接受抽象；先看到真实差异，再建立平台接口。**

**当前规划口径（2026-12）**

- 阶段按学习内容划分；Level 按实现手段划分，两者不是同一个坐标轴。
- 001–022 先在 NUCLEO-F446ZE 上以 L1 为主线完成硬件学习（022 USB 是框架级例外）；这一阶段不引入跨板平台抽象，也不购买新开发板。
- 022 完成后再在 F446 上做 L2/L3 厂商抽象对照。L2/L3 是 STM32 专用抽象，不是跨厂商平台。
- 真正的跨板学习放在最后的移植阶梯：同 MCU、不同板卡 → 同厂商、同核、不同 MCU → 跨厂商同核 → 跨厂商、不同核/工具链。
- E2 已完成；当前下一步从 015 开始，按顺序完成到 022。
- 006–014 的验收与 Debounce 等检查点延后回填，不阻塞后续路线。

---

## Level 约定

| Level | 手段 | 说明 |
|:-----:|------|------|
| L1 | 寄存器 / CMSIS | 直接操作硬件，理解机制 |
| L2 | STM32 LL | 厂商底层抽象 |
| L3 | HAL | 快速工程开发 |
| — | RTOS / Framework | 架构能力 |

- **Level 是“实现手段”，不是学习阶段。**
- 同一外设尽量经历 L1 → L2 → L3 对照；本路线先统一完成 001–022 以 L1 为主的硬件学习，再集中做 L2/L3 对照，不要求每个实验做完 L1 就立即接 L2/L3。
- 一个实验可以混合多个层次，避免为了凑层级而重复写无关代码；但要在 README 中写清哪部分属于哪个层次。
- 例外：USB 直接从框架级开始（TinyUSB / ST USB Device），不手搓 Chapter 9。
- L2/L3 的覆盖受 STM32CubeF4 驱动范围限制；跨板/跨厂商能力不靠 Level 获得，见后文的“移植阶梯”。

---

## P0：仓库与裸机构建基线 ✅

P0 的目标不是“做完整工程系统”，而是建立一个**最小、可理解、可继续扩展的裸机仓库基线**。

已完成：

- [x] 仓库基本目录骨架确定；后续只在路线指定阶段按真实需求引入抽象/平台能力，不做无需求的目录重排。
- [x] CMake + Ninja 构建链路跑通。
- [x] GNU Arm Embedded Toolchain 可用于 `arm-none-eabi` 交叉编译。
- [x] STM32CubeF4 v1.28.3 通过 Git submodule 接入并锁定版本。
- [x] STM32F446ZE CMSIS / startup / `system_stm32f4xx.c` 接入。
- [x] STM32F446ZE linker script 接入。
- [x] Cortex-M4F 基础编译 / 链接参数生效。
- [x] `001_gpio_output` 最小程序可生成 ELF。
- [x] 已使用 `nm` / `size` 等工具初步分析最小 ELF。
- [x] 已建立第三方许可。

P0 **有意不包含**以下工程增强，它们被明确安排到 E1，而不是遗忘：

- `-Wall / -Wextra / -Wpedantic`
- linker `.map`
- post-build `.bin / .hex`
- 自动 `size`
- Debug / Release 构建模型

完成本节后进入实验 001，不在 P0 阶段继续扩展骨架。

---

## 第一阶段：MCU 底层机制（14 次，以 L1 为主）

001–014 是 F446-only 的 L1 硬件学习代码；本阶段保留寄存器实现作为后续对照的参考，不承担跨板或平台接口验证。

| 编号 | 实验 | 依赖 | 硬件 | 状态 |
|:----:|------|------|------|:----:|
| 001 | gpio_output 点灯 | P0 | 板载 LED + 调试器（万用表 / LA 可选） | ✅ |
| 002 | gpio_input 按键轮询 | 001 + E1 | 按键 | ✅ |
| 003 | exti 外部中断 | 002 | 按键 + LED | ✅ |
| 004 | nvic 优先级与抢占 | 003 | 按键 + LED | ✅ |
| 005 | timer 基本定时中断 | 004 + Clock checkpoint | LED | ✅ |
| 006 | timer PWM 呼吸灯 | 005 | LED + LA | 🟡 |
| 007 | timer 输入捕获测频 | 006 | 板2 PWM 输出 + LA | 🟡 |
| 008 | dma mem2mem 搬运 | 005 | 调试器 | 🟡 |
| 009 | adc 电位器采样 | 005 | 电位器 | 🟡 |
| 010 | adc + timer 触发 + 环形 DMA | 008, 009 | 电位器 + LA | 🟡 |
| 011 | uart 轮询收发 | 004 | ST-Link VCP (USART3) | 🟡 |
| 012 | uart 中断收发 | 011 | ST-Link VCP (USART3) | 🟡 |
| 013 | uart ring buffer | 012 | ST-Link VCP (USART3) | 🟡 |
| 014 | uart DMA 收发 | 008, 013 | ST-Link VCP (USART3) | 🟡 |

> **007 备注**：007 是双板实验，`experiments/007_timer_capture/` 同时构建
> `exp007_timer_capture`（板 A，TIM2_CH1/PA0 输入捕获）和 `exp007_pwm_source`
> （板 B，TIM3_CH3/PB0 固定 50% 方波）。不能直接用 006 的呼吸波形当源：
> 006 在 0%/100% 端点各有约 3 ms 无边沿，周期法会读成 ~333 Hz，而不是 1 kHz。
>
> **009 备注**：单板实验。A0（CN9 pin 1）= PA3 = ADC1_IN3；10 k 电位器两端接
> 3.3 V / GND，中间抽头接 A0。009 只做软件触发 + 轮询（单认知点：ADC 采样链路）；
> 010 才加定时器触发 + 环形 DMA。009 的数值用调试器 watch，LD1 仅作心跳、LD3 报错。
>
> **010 备注**：TIM3_CH1（PA6 / Arduino D12，AF2）产生 10 kHz 触发，ADC1_IN3 每次
> 触发转换一次，DMA2 Stream0 Ch0 循环写入 256 个半字；HT/TC 每 128 个样本（12.8 ms）
> 中断一次，CPU 处理刚完成的一半。LA：D12 看 10 kHz 触发，PB7/LD2 看半缓冲节拍
> （约 39 Hz）；LD1 心跳、LD3 报错。010 不占用第二块板。

### 001 的阶段目标

001 不只是“点亮 LED”。它负责第一次完整跑通：

1. 根据 Datasheet / Reference Manual / 开发板手册确认 GPIO 与板载 LED。
2. 理解 RCC 和 GPIO 的必要寄存器。
3. 使用 CMSIS 寄存器方式完成 GPIO 输出。
4. 编译、链接并分析固件。
5. 使用 OpenOCD / ST-LINK 烧录。

---

## E1：工程基线 v1（001 完成后、002 开始前）✅

E1 是 P0 的工程化补全点：001 已经能生成 ELF，E1 把“构建 → 烧录 → 产物分析 → 调试/发布”补成可重复的基线。每项都围绕 001 的真实产物做，不提前造基础设施。

进度：E1.0 ✅ · E1.1 ✅ · E1.2 ✅ · E1.3 ✅

| 项 | 解决的问题 | 实现落点 | 关键验收 |
|---|---|---|---|
| **E1.0 烧录入口** | 每个实验都要手写 OpenOCD、知道调试器品牌 | 板级 `openocd.cfg` + `scripts/flash.sh` + `stm32f446ze_add_flash_target()` | 一条 `ninja -C build/debug flash_exp001_gpio_output` 完成构建 + 烧录 + verify + reset |
| **E1.1 告警基线** | 告警不可见、质量随实验漂移 | `cmake/warnings.cmake`，由 platform 自动继承 | `-Wall -Wextra -Wpedantic` 生效；编译 0 告警 |
| **E1.2 产物与链接分析** | 只有 ELF，Flash 占用和链接来源不可见 | `cmake/firmware.cmake` + `embedded_add_firmware_artifacts()` | `.map/.bin/.hex/size` 齐全；`.bin` 与 verify 字节对照 |
| **E1.3 Debug/Release** | 无调试信息，Debug/Release 混用 | `cmake/build_type.cmake` + 两个 preset | Debug `-Og -g3` / Release `-O2 -DNDEBUG`；`build/debug`、`build/release` 分离 |

**为什么先做 E1.0**：没有稳定的烧录入口，后面的告警、产物、构建类型都没有“真实上板”的验证对象；OpenOCD 版本、ST-Link 驱动、bash/CRLF 这些主机侧问题，也越早收进基线越不会污染后续实验。

留待后续验证（不阻塞）：

- Release 版实际烧录运行；`.bin/.hex` 实际烧录（当前 flash 入口走 elf）。
- `-Og` 与 `-O2` 在当前小实验恰好同尺寸，不代表一般规律。

---

## Clock checkpoint：004 → 005

状态：✅（2026-11-24 上板验收）· 落点 `platform/stm32f446ze/clock/board_clock.{h,c}`。

在 Timer 实验开始之前完成平台时钟基线：

- 理解 HSI / HSE / PLL / AHB / APB 时钟树。
- 明确 NUCLEO-F446ZE 当前外部时钟来源与板级连接。
- 配置目标系统时钟：HSE bypass → PLL → 180 MHz（如最终平台方案保持该目标）。
- 正确配置 Flash latency、总线分频和相关电源 / 时钟约束。
- 更新 `SystemCoreClock`。
- 用可观测手段验证实际频率，而不是只相信寄存器配置。
- 特别理解 APB prescaler 与 Timer clock 倍频规则。

落地与验收：

- 树：HSE bypass 8 MHz → PLL（M=4 / N=180 / P=2）→ SYSCLK = HCLK = 180 MHz；APB1 /4 = 45 MHz、
  APB2 /2 = 90 MHz；TIM7CLK = 90 MHz、APB2 定时器 180 MHz；Flash 5 WS + prefetch / I/D cache。
- 回读：`RCC->PLLCFGR = 0x07402D04`、`RCC->CFGR = 0x0000940A`、`FLASH->ACR = 0x705`、
  `PWR_CSR.VOSRDY = 1`、`SystemCoreClock = 180000000`。
- 实测：005 的 `ms_ticks` 10 s 增 10003（1000.3 Hz）；`ARR` 改 1999 后 500.1 Hz，与公式成比例。
- 踩过的坑：F446 的 `VOS` 只在 PLL 打开后生效（PLL 关闭时稳压器被强制在 scale 3，`VOSRDY` 为 0），
  顺序必须是 写 `VOS` → 开 PLL → 等 `PLLRDY` → 等 `VOSRDY`。细节见 [platform README](platform/stm32f446ze/README.md)。

Timer / PWM / Capture 之后都以此时钟基线为前提。

---

## Debounce checkpoint：005 之后（⏸ 延后）

状态：⏸ 延后（2026-12 决定；不阻塞后续主线，之后补做）。

005 的 1ms tick 跑通后，回访 003，做一次“裸 EXTI vs 定时采样消抖”的对照：

- **A（对照）**：003 的裸 EXTI，每个上升沿立即翻转，抖动可见；
- **B**：005 的 1ms tick 采样 + 10–20ms 稳定判定，一次按压只翻转一次；
- **C（可选）**：独立按键 + 外部 RC（10k/100nF，τ≈1ms）的硬件消抖，和 B 对比。

对照指标：一次按压的 LED 翻转次数、按下到翻转的延迟、CPU 成本、逻辑分析仪上 PC13 边沿数 vs PB0 翻转数。

注意：板载 C52 串 R60=100Ω，按 100nF 估算 τ≈10µs，是 snubber/EMI 电容，不是有效的硬件消抖；硬件对照请在面包板上用独立按键做。

这不是新编号实验，而是 005 之后的横切对照；003 先保留裸抖动作为 A 组。

---

## E2：第一阶段工程收尾（014 完成后）✅

E2 的目标是从“在当前开发机上能稳定构建”升级到“仓库能够持续、可重复地验证”。

完成结果（2026-12-17）：

- [x] **Arm GNU Toolchain 版本策略**：锁定 15.3.Rel2（GCC 15.3.1）；
  [cmake/toolchain_check.cmake](cmake/toolchain_check.cmake) 在 configure 时校验；
  CI 下载官方 Linux 归档并校验 SHA256（`463df966...`）。
- [x] **新机器 bootstrap**：[BUILD.md](BUILD.md) 记录 Windows 从零步骤、工具版本、
  VS Code 调试路径与故障排查；CI 在干净 Ubuntu runner 上验证 Linux 等价流程。
- [x] **CI**：[.github/workflows/ci.yml](.github/workflows/ci.yml) 在 push main / PR /
  手动触发时运行；Debug 与 Release 两个矩阵 job 全量 configure + build，
  并校验第一阶段 15 个 ELF 清单；另有独立的 Cppcheck job。
- [x] **`-Werror` 评估**：CI 使用 `-DEMBEDDED_WARNINGS_AS_ERRORS=ON`，对项目编译告警
  零容忍；本地默认仍只告警，可用同一选项开启严格模式。链接阶段 newlib-nano/nosys
  基线提示不受编译器 `-Werror` 影响。
- [x] **更严格告警**：14 个实验在 Debug / Release 下经 `-Wshadow -Wundef -Wconversion`
  验证后仍为 0 编译告警，已纳入基线；`-Wcast-qual` 等其余严格项暂不机械全开。
- [x] **静态分析**：采用 `cppcheck-wheel` 1.5.1（Cppcheck 2.17.1），
  [scripts/static_analysis.py](scripts/static_analysis.py) 只分析自有代码并屏蔽
  `third_party` CMSIS 误报；CI 已接入并通过。
- [x] **Debug / Release 构建稳定性**：本地与 CI 均全量构建；14 个实验生成 15 个 ELF
  （007 双板）；编译 0 告警。
- [x] **第一版可复现文档**：[BUILD.md](BUILD.md)；同批更新 README、cmake/README、
  scripts/README 与 [requirements-build.txt](requirements-build.txt) /
  [requirements-static-analysis.txt](requirements-static-analysis.txt)。

CI 首次运行（[run 49987513342](https://github.com/hai-chao232/embedded-lab/actions/runs/49987513342)）：
Build (Debug)、Build (Release)、Static analysis (Cppcheck) 全部成功。

> 边界：CI 只验证干净环境中的配置、构建、告警与静态分析，**不烧录、不运行板级实验**；
> 006–014 的 🟡 仍表示用户上板验收未填写，E2 不替代这些验收；验收回填按当前决定延后。

> 告警范围：因为 `embedded_warnings` 是 target 级策略，platform 目标带入的 CMSIS
> `system_stm32f4xx.c` 也接受同一套 `-Werror` 检查；当前固定工具链/CubeF4 下为 0 告警。
> 将来升级若厂商源码出现新告警，应针对该源文件局部放宽，而不是全局关闭 `-Werror`。

E2 完成后，工程基线闭环；**硬件学习主线继续按 L1 推进到 022**。E2 之后不再另设 E3 工程阶段，后续工程能力按真实需要补。

---

## 第二阶段：通信能力（015–022，F446，L1 为主）

这是按学习内容划分的第二组实验，不意味着从 015 起引入平台接口或厂商抽象。015–022 和 001–014 共同组成硬件基础学习主线。

| 编号 | 实验 | 主导 Level | 硬件 | 状态 |
|:----:|------|:----------:|------|:----:|
| 015 | i2c bit-bang 软件模拟 | L1 | 24LC256 + LA | ⬜ |
| 016 | i2c 硬件外设 | L1 | 24LC256 + LA | ⬜ |
| 017 | spi 寄存器级 | L1 | W25Q64 + LA | ⬜ |
| 018 | spi 硬件外设 + JEDEC ID | L1 | W25Q64 + LA | ⬜ |
| 019 | qspi 四线模式提速对比 | L1 | W25Q64 + LA | ⬜ |
| 020 | eeprom / flash 读写与故障注入 | L1（沿用 I2C/SPI） | 24LC256 / W25Q64 | ⬜ |
| 021 | can loopback + 双板对发 | L1 | CAN 收发器 ×2（待补） | ⬜ |
| 022 | usb cdc 虚拟串口 | 框架级（例外） | USB 线 | ⬜ |

说明：

- 015–021 的主线是 L1；020 的新认知主要是设备协议与故障注入，不新增一种 MCU 外设寄存器机制。
- 022 USB CDC 沿用 Level 例外，直接用 ST USB Device Library（其下当然会用 HAL PCD），不要求先做一套“手写 USB L1”。
- 本阶段所有实验都在 F446 上完成；不引入跨板平台接口。
- 协议笔记在对应实验开始前补齐（`docs/protocols/i2c`、`spi`、`can`）。
- 硬件：015–020 的材料在 [硬件.md](硬件.md) 中已有；021 需要两个 CAN 收发器（每块 NUCLEO-F446ZE 一个），022 需要一根可传数据的 USB 线。当前阶段不购买新开发板。
- 工程配套按需推进，不另开工程阶段：协议波形与关键证据归档；通信错误/恢复路径的故障注入；必要的仪器/主机侧辅助脚本。`host-side test` 仍按第三阶段安排。

> 021 的 CAN 双板对发需要两端各一个收发器；终端按总线规则配置 120Ω。022 的 USB 端口是 NUCLEO 的用户 USB 口（CN13），不是 ST-Link VCP。

---

## 硬件基础里程碑（001–022）

完成标准：001–022 的代码与学习实验按本路线完成（022 为框架级例外）；验收记录、Debounce 等检查点允许后补。

- 001–022 的硬件学习实现保留为参考；后续 L2/L3 是对照变体，不替代它们。
- 到此前不引入 vendor-neutral 平台接口，不要求跨板。
- 下一个学习关卡是 L2/L3 厂商抽象对照；不是直接跨厂商。

---

## L2/L3 厂商抽象对照（022 之后）

状态：⬜ 未开始

目标：在完成 L1 之后，用同一批实验体验 STM32CubeF4 的 LL / HAL，理解厂商抽象层的便利和代价：它替我们隐藏了什么，又留下了哪些仍需处理的东西。

边界：

- 仍在 NUCLEO-F446ZE 上完成，不买新板。
- **全量对照**：对 001–022 中凡有对应厂商库支持的实验都做 L2/L3 对照，不做“只挑几个代表”的抽样；L1 参考实现保留。
- **L3**：用 HAL 重做除 022 之外的实验；022 的 USB CDC 仍按框架级例外（ST USB Device Library + HAL PCD），不算纯 L3 实验。
- **L2**：只在 STM32CubeF4 实际提供 LL 驱动的地方做。当前 LL 覆盖 GPIO、EXTI、TIM、ADC、DMA、USART、I2C、SPI 等；**没有 CAN、QSPI 的 LL**，NVIC 是 Cortex-M 内核的 CMSIS 能力，不硬造一个“L2 版本”。
- L2/L3 是同一实验的独立实现变体，沿用原实验编号；不与 L1 混在同一个文件里用条件编译切换。
- 黑盒行为与验收口径保持一致，便于比较“寄存器 / LL / HAL”。
- L2/L3 都是 STM32 厂商内部抽象，不是跨厂商平台接口；它们不替代下一节的移植阶梯。

---

## 移植阶梯（L2/L3 之后）

状态：⬜ 未开始

L2/L3 仍然只解决 STM32 内部的抽象；跨板/跨厂商是另一条能力轴。下面按“变量一次增加一个”推进：

| 顺序 | 比较对象 | 主要变化 | 本步产出 |
|:----:|----------|----------|----------|
| 1 | 同一 MCU、不同板卡 | 引脚、LED/按键、板级外设、板级时钟等 | `board` 封装 / 板级接口；验证“换板只动板级层” |
| 2 | 同一厂商、同核、不同 MCU | 外设实例、启动、时钟、厂商库适配 | 厂商抽象层的移植清单：用了 HAL/LL 后仍然需要补什么 |
| 3 | 不同厂商、同核 | vendor 寄存器、库、外设实现不同 | 自己的 vendor-neutral 平台接口 + 各厂商后端；第一次真正的跨厂商平台 |
| 4 | 不同厂商、不同核/工具链 | 内核、编译工具链、调试、启动 | 把平台扩展到不同架构；接口保持对 vendor/内核无关 |

约束与备注：

- 每次只增加一个变量；第 4 步才把内核/工具链差异放进来。不要一开始就拿“不同厂商 + 不同内核”的板卡同时验证。
- 第 1 步需要同一颗 MCU 的另一块板卡。现有两块 NUCLEO-F446ZE 是同一块板，无法验证这一层；同 MCU 的其他板卡可选但有限，且往往是完整评估板。若找不到成本合适的板卡，可与第 2 步合并，并明确记录“同时改变了板卡和 MCU”两个变量。
- 第 2 步优先选同核的另一颗 MCU，把厂商抽象层的适配单独看清；不同核的变化留到第 4 步。
- 第 3 步（例如同核、跨厂商的 GD32F4 一类）才开始设计平台公共接口。公共接口不向实验暴露 vendor 头文件或寄存器；厂商实现放在后端。
- 001–022 的硬件学习实现不作为跨板移植的验证目标；本阶梯使用后续平台实验和端口验证工程。
- 新开发板到对应步骤再选型购买；**现在不买新板**。买即归档：手册/原理图进 `docs/board/<board>/`，vendor 固件库进 `third_party/` 并记录版本与许可。
- 不买 STM32 pin-to-pin 克隆板来当跨厂商验证；ESP32 / RP2040 等 SDK 优先的平台不用于 L1/L2/L3 和本移植阶梯，留到后续网络或独立 SDK 学习阶段再评估。

各粒度的边界（来自实际验证，而不是提前设计）：

- **换板子**（同 MCU、不同板卡）：差异是引脚、板级外设、板级时钟等，靠 `platform/<board>/` 的 board 封装；
- **换 MCU**（同厂商、同核、不同型号）：差异是外设实例、启动、时钟、厂商库；L2/L3 可以减少工作量，但仍需板级移植；
- **换厂商**（同核）：L2/L3 不再通用，需要自建 vendor-neutral 平台接口和多个后端；
- **换内核/工具链**：连内核、编译和调试链路都变，平台接口必须保持对内核无假设。

---

## 第三阶段：软件架构（对应 `frameworks/`，规划中）

在 L2/L3 与移植阶梯之后，再进入框架阶段。Super Loop（天然贯穿早期实验）→ Protothreads → EventOS Nano → QP-nano → FreeRTOS → ChibiOS → Zephyr。

边界与集成策略见 [frameworks/README.md](frameworks/README.md)。

这一阶段的工程能力重点逐步转向：

- 模块边界与接口。
- host-side test。
- 静态分析。
- RTOS 调试与运行时观测。
- 不同 framework 的构建隔离与可重复集成。

---

## 第四阶段：网络（规划中）

TCP/IP + MQTT，与 Linux 主机通信。

STM32F446 本身无以太网 MAC，需要补网络模块（例如 W5500 SPI 以太网或 Wi-Fi 模块），硬件届时确定。

重点加入：

- 网络抓包。
- 超时 / 断线 / 重连故障注入。
- 长时间运行稳定性测试。
- 主机端测试工具与日志分析。

---

## 第五阶段：综合项目（`projects/`，规划中）

用前四阶段能力完成一个接近真实产品的完整嵌入式设备。

最终工程能力目标包括：

- Debug / Release 正式发布流程。
- 固件版本信息。
- 构建产物归档。
- Flash / RAM size budget。
- 自动化构建与基本测试。
- 第三方依赖与许可证复核。
- 可复现的发布说明。
