# 实验 007：timer 输入捕获测频

> **前置：005 + 006 + Clock checkpoint**。
> 007 是第一个双板实验：**板 A 捕获**、**板 B 出信号源**。
> 板 A 的 `main.c` 用 TIM2_CH1 / PA0 捕获外部上升沿；板 B 的 `pwm_source.c`
> 用 TIM3_CH3 / PB0 输出**固定 50% 占空比**的方波。
> 时钟基线不变：HSE bypass 8 MHz → PLL → 180 MHz；APB1 /4 = 45 MHz，
> APB1 定时器时钟 ×2 = 90 MHz。两块板的 `main()` 第一行都是 `board_clock_init()`。

## 现象

黑盒行为规格：只描述外部可观察的行为，是写代码前的契约、烧录后的验收清单。

1. **源板（板 B）**：PB0 输出固定 50% 占空比的方波：默认 1 kHz（高 500 µs / 低 500 µs）；
   改 `PWM_FREQ_HZ` 重新烧录后为 10 kHz（50 µs / 50 µs）或 100 kHz（5 µs / 5 µs）。
   LA 测 PB0：周期与高电平宽度都稳定，占空比 50%，与捕获板无关。
2. **捕获板（板 A）**：接上 1 kHz 源后，`capture_count` 每秒约 +1000，
   `period_ticks` 约 1000，`freq_hz` 约 1000；`overcapture_count` 保持 0，LD3 熄灭。
   第一次捕获只建立基准，第二条边沿之后才有 `freq_hz`。
3. **换频率**：源 10 kHz 时 `period_ticks` 约 100、`freq_hz` 约 10000；
   源 100 kHz 且捕获 `CAPTURE_PSC = 8`（10 MHz）时 `period_ticks` 约 100、
   `freq_hz` 约 100000。`freq_hz` 的误差应在一两个计数以内（见表）。
4. **信号丢失 / 无边沿**：拔掉信号，或把源改成 0% / 100% 占空比后，
   `capture_count` 停止增长，`freq_hz` **停留在最后一个有效值**（陈旧值），
   不会自己归零。第一版没有超时检测，这是刻意留下的“可故障注入”现象。
5. **时钟失败路径**：任一块板 `board_clock_init()` 失败时 LD3 常亮；
   捕获板不启动 TIM2，源板不启动 TIM3，PB0 保持 GPIO 低（无沿是显式保证）；`clock_status` 给出失败步骤。

第 1–3 条必须成立；第 4 条是信号丢失/无边沿的故障注入；第 5 条沿用 005/006 的失败路径。

## 目的

核心一句话：**007 把 006 的“输出比较”翻过来——006 写 CCR 决定什么时候翻转输出，007 读 CCR 记录外部边沿到来时的 CNT。**

005 给系统装上时基，006 让硬件产生波形；两者都还是“MCU 对外输出”。
007 第一次让 MCU 测量外部世界：

```text
板 B: PB0 / TIM3_CH3, 固定 50%
  -- 杜邦线 --> 板 A: PA0 / TIM2_CH1 (AF1)

TIM2CLK 90 MHz → PSC 89 → 1 MHz 自由运行计数器
  → TI1 上升沿 → CCR1 ← CNT，CC1IF
  → NVIC IRQ28 → TIM2_IRQHandler
  → period = CCR1_now - CCR1_last
  → freq_hz = 1 MHz / period
```

关键区别：**输入捕获的时间戳是硬件在边沿瞬间锁存的**，CPU 中断延迟不影响周期精度；
CPU 只负责读时间戳、做减法。影响精度的是计数器分辨率（PSC）和会不会丢捕获（CC1OF），
不是“中断来不来得及”。这正好和 005 的软件翻转形成对照：005 的 ISR 一拖长，LED 周期就变；
007 的 ISR 拖长只可能丢捕获，已经锁存的时间戳仍然是准的。

三层认知增量：

- **外设/寄存器层**：捕获通道三件套。
  - `CCMR1.CC1S = 01`：IC1 映射到 TI1；`IC1PSC = 00`：每个边沿捕获；`IC1F = 0000`：不滤波；
  - `CCER.CC1P = 0`：上升沿；`CC1E = 1`：使能捕获；
  - `DIER.CC1IE = 1`；`SR.CC1IF` 由读 `CCR1` 清除（RM0390 §17.4.5）；正常路径不要再写 `SR`；
  - `SR.CC1OF`：过捕获标志。ISR 太慢、下一个边沿已经到来时置位；
  - `PSC = 89` 把 90 MHz 降到 1 MHz，`ARR = 0xFFFFFFFF` 让 32 位计数器自由运行。
  - 验证：调试器 watch `TIM2->CNT / CCR1 / SR`；LA 看 PA0。
- **架构层**：硬件时间戳 vs 软件采样。
  - CPU 不轮询、不读 GPIO，主循环 `__WFI()`；
  - ISR 只做“读、减、除”，1 kHz–100 kHz 都能跟上；
  - 丢捕获用 `CC1OF` 检测：不能拿被覆盖的 `CCR1` 当新时间戳，要清标志并让下一个边沿重新对齐；
  - 验证：故障注入里人为拖长 ISR，看 `overcapture_count` 和 `capture_valid`。
- **时钟/物理层**：测频是 Clock checkpoint 的另一种验收。
  - TIM2CLK = PCLK1 × 2 = 90 MHz；`PSC = 89` → 1 MHz；
  - `PSC` / 90 MHz 继续写死、不按 `board_clock_apb1_timer_hz()` 反算，理由同 005/006：
    时钟树错了，测出来的频率按比例错（2×/4×），这正是要暴露的现象；
  - 1 kHz 源在 1 MHz 时间基下应是 1000 个计数；**1 个计数就是 0.1%**，先看 1–2 个计数的量化/捕获抖动；
    差 1% 以上且多频率一致，再查源实际频率、双板时钟或公式；差 2×/4× 先查 APB1 分频和 ×2 规则。
  - 验证：LA 测源周期，和 `period_ticks` 对照。

刻意不做：占空比测量（PWM input mode，两个通道映射到同一个 TI1）、信号丢失超时、
UART 上报（011）、DMA 捕获（008）、输入滤波的噪声量化、高级定时器、RTOS tick。
单实验单认知点。

## 为什么不能直接用 006 当频率源

这是 007 最容易踩的坑，也是本实验要单独做一个 `exp007_pwm_source` 的原因。

006 的呼吸包络会到 0% / 100% 端点，各保持 **2 个 PWM 周期（2 ms）**：

- 100% 端点：`CCR3 = 1000 > ARR`，PB0 连续高 2 ms；紧接着的 99.9% 周期前 999 µs 仍为高，
  所以 LA 上是一段约 **2.999 ms 的连续高电平**，后面才出现 1 µs 低脉冲；
- 0% 端点对称：约 **2.999 ms 连续低电平**，夹 1 µs 高脉冲。

上升沿捕获对这段“无边沿”的读数就是约 3 ms 的周期，即 **约 333 Hz**，而不是 1 kHz。
用 006 当源，`freq_hz` 会在每个呼吸周期端点掉到 333 Hz，然后又回到 1 kHz。
这不是捕获代码错，是**周期法测频要求信号一直有边沿**。

所以 007 的源板必须输出固定 50%（或至少远离 0%/100%）的方波。`pwm_source.c` 就是这样一个
测试夹具：同样的 TIM3_CH3/PB0、同样的 PWM 模式 1，但没有 TIM7、没有呼吸包络，CCR3 固定 50%。
它不是第二个实验，是 007 的板 B 固件；根 `CMakeLists.txt` 仍然只登记 `007_timer_capture` 一个实验目录。

## 为什么是 TIM2 / PA0

- **TIM2 是 32 位**。1 MHz 计数下量程 4295 s，1 kHz–100 kHz 根本不会溢出；
  16 位 TIM3 在 1 MHz 下 65.5 ms 就回绕，低于 ~15 Hz 的信号还要加溢出中断，
  会把“输入捕获”这个单认知点搞成“捕获 + 溢出计数”两个点。
- **PA0 的 AF1 就是 TIM2_CH1**。F446 的 CubeF4 例程（`TIM_ParallelSynchro` 等）也是把
  PA.00 配成 `GPIO_AF1_TIM2`；PA0 在 ST morpho 排针上有引出，不占用 LD1/LD2/LD3/B1。
- **不用 TIM3**：16 位；PA6/PB4/PC6 的排针可用性也不如 PA0（PB4 还是 NJTRST）。
- **不用 TIM1/TIM8**：高级定时器，输入捕获虽不需要 MOE，但会把 MOE/BDTR/死区这一层带进来。
- **不用 TIM5**：同样 32 位，但 PA0 上 TIM2_CH1 更经典，例程更多，认知负担更小。
- **备选**：如果 PA0 不好接线，用 **PA1 / TIM2_CH2**，同一个 TIM2；除了 TIM2 的通道 2 位
  （`CC2S`/`CC2E`/`CC2IE`/`CCR2`），还要把 GPIOA 的 PA1 配成 AF1、下拉。
  PA9/TIM1_CH2 也能做输入捕获，但会引入高级定时器，不作为首选。

## 时基与分辨率

| 量 | 值 | 来源 |
|---|---:|---|
| TIM2CLK | 90 MHz | APB1 /4 = 45 MHz，×2 规则 |
| 捕获 `PSC` / `ARR` | 89 / 0xFFFFFFFF | 1 MHz 自由运行计数器 |
| 默认分辨率 | 1 µs / count | `PSC = 89` |
| 1 kHz 期望周期 | 1000 counts | 1 MHz / 1 kHz |
| 10 kHz 期望周期 | 100 counts | 1 MHz / 10 kHz |
| 100 kHz，PSC=89 | 10 counts | ±10% 量化，不用于验收 |
| 100 kHz，PSC=8 | 100 counts | 10 MHz，1% 量化 |
| 100 kHz，PSC=0 | 900 counts | 90 MHz，0.11% 量化 |
| 32 位量程 @1 MHz | 4295 s | 2³² / 1 MHz |
| 32 位量程 @10 MHz | 429 s | 2³² / 10 MHz |
| 32 位量程 @90 MHz | 47.7 s | 2³² / 90 MHz |

```text
freq_hz  = CAPTURE_CLK_HZ / period_ticks
         = (90 MHz / (PSC + 1)) / period_ticks
PSC = 89 → 1 MHz；PSC = 8 → 10 MHz；PSC = 0 → 90 MHz
```

`CAPTURE_CLK_HZ` 由 `CAPTURE_PSC` 推导，`_Static_assert` 保证 90 MHz 能被 `PSC + 1` 整除。
默认 `PSC = 89`，1 个计数 = 1 µs，数字最直观；100 kHz 时改 `CAPTURE_PSC = 8U`，
重新烧录捕获板即可。1 MHz 下 100 kHz 只有 10 个计数，±1 个计数就是 ±10%，不要用它验收 100 kHz。

## 关键寄存器与操作

**捕获板（TIM2_CH1 / PA0）**

| 寄存器/位 | 作用 | 本实验设置 |
|---|---|---|
| `RCC->AHB1ENR.GPIOAEN` | GPIOA 时钟 | 1 |
| `GPIOA->MODER0` | PA0 模式 | `10` 复用 |
| `GPIOA->AFR[0]` nibble0 | PA0 复用 | AF1 = TIM2_CH1 |
| `GPIOA->PUPDR0` | PA0 上下拉 | `10` 下拉（源拔掉时定低） |
| `RCC->APB1ENR.TIM2EN` | TIM2 时钟 | 1 |
| `TIM2->PSC / ARR / CNT` | 时基 | 89 / 0xFFFFFFFF / 0 |
| `TIM2->CCMR1.CC1S` | IC1 映射 | `01` = TI1 |
| `TIM2->CCMR1.IC1PSC` | 捕获预分频 | `00` 每个边沿 |
| `TIM2->CCMR1.IC1F` | 输入滤波 | `0000` 不滤波 |
| `TIM2->CCER.CC1P / CC1E` | 极性/使能 | 0 上升沿 / 1 使能 |
| `TIM2->DIER.CC1IE` | 捕获中断 | 1 |
| `TIM2->SR.CC1IF / CC1OF` | 捕获/过捕获标志 | CC1IF 读 `CCR1` 清；CC1OF 写 0 清 |
| `TIM2->CCR1` | 捕获到的 CNT | ISR 读取 |
| `TIM2->EGR.UG` | 装载 PSC/ARR | 1 |
| `TIM2->CR1.CEN` | 启动计数 | 1 |
| `NVIC_EnableIRQ(TIM2_IRQn)` | IRQ28 | 优先级 1 |
| `period_ticks` / `freq_hz` | 测量结果 | `volatile uint32_t` |

**源板（TIM3_CH3 / PB0）**

| 寄存器/位 | 作用 | 本实验设置 |
|---|---|---|
| `GPIOB->MODER0 / AFR[0]` | PB0 | `10` 复用 / AF2 = TIM3_CH3 |
| `GPIOB->OSPEEDR0` | PB0 速度 | `10` medium（100 kHz 边沿） |
| `RCC->APB1ENR.TIM3EN` | TIM3 时钟 | 1 |
| `TIM3->PSC / ARR / CNT` | 时基 | 89 / 999（1 kHz）/ 0 |
| `TIM3->CCR3` | 占空比 | 500（50%） |
| `TIM3->CCMR2.OC3M / OC3PE` | PWM 模式 1 / 预装载 | `110` / 1 |
| `TIM3->CCER.CC3E` | 输出使能 | 1 |
| `TIM3->CR1.ARPE / CEN` | ARR 预装载 / 启动 | 1 / 1 |
| `TIM3->DIER` | 中断 | **0，波形零中断** |

源频率表（`PSC = 89`，1 MHz 计数）：

| `PWM_FREQ_HZ` | `TIM3_ARR` | `CCR3` | 高电平 | 1 MHz 捕获周期 | 10 MHz 捕获周期 |
|---:|---:|---:|---:|---:|---:|
| 1000 | 999 | 500 | 500 µs | 1000 | 10000 |
| 10000 | 99 | 50 | 50 µs | 100 | 1000 |
| 100000 | 9 | 5 | 5 µs | 10 | 100 |

`pwm_source.c` 用 `_Static_assert` 保证：1 MHz 计数能被 `PWM_FREQ_HZ` 整除，
且计数器状态数为偶数，`CCR3 = (ARR+1)/2` 是精确 50%。

## 应用层流程图

```text
板 B（源）：
  board_clock_init() → 180 MHz
  GPIOB：PB0 / PB14 先配普通输出并拉低
  时钟失败 → LD3 常亮，PB0 保持 GPIO 低（无边沿是显式保证）
  时钟通过 → PB0 切 MODER=10 / AFR=AF2（同 006 的修法）
  RCC->APB1ENR |= TIM3EN；回读
  TIM3：PSC=89；ARR=1e6/PWM_FREQ_HZ-1；CCR3=(ARR+1)/2
        CCMR2：OC3M=110，OC3PE=1；CR1.ARPE=1
        EGR=UG；SR=0；CCER=CC3E；CR1.CEN=1
  while (1) { __WFI(); }          ← 波形由 TIM3 硬件维持，无中断

板 A（捕获）：
  board_clock_init() → 180 MHz；失败 LD3 常亮 + WFI
  GPIOA：PA0 MODER=10 / AFR=AF1 / PUPDR=下拉
  RCC->APB1ENR |= TIM2EN；回读
  TIM2：CR1=0；DIER=0；CCER=0；PSC=89；ARR=0xFFFFFFFF；CNT=0
        CCMR1：CC1S=01，IC1PSC=00，IC1F=0
        EGR=UG；SR=0
        CCER：CC1P=0，CC1E=1；DIER：CC1IE=1
        NVIC TIM2_IRQn；CR1.CEN=1；DSB；__enable_irq()
  while (1) { __WFI(); }          ← 每个上升沿唤醒一次

TIM2_IRQHandler：                    ← 每个上升沿
  sr = TIM2->SR
  if (!CC1IF) return
  now = TIM2->CCR1                   ← 读 CCR1 会清 CC1IF（RM0390 §17.4.5）
  if (CC1OF) { 清 CC1IF/CC1OF；overcapture_count++；capture_valid=0；return }
  （不要再写 SR 清 CC1IF：读已清；读之后来的边沿保留 CC1IF，下一次中断处理）
  if (!capture_valid) { last_capture=now；capture_valid=1；return }
  period = now - last_capture；last_capture = now
  period_ticks = period；freq_hz = CAPTURE_CLK_HZ / period；capture_count++
```

## 实现

| 文件 | 作用 |
|---|---|
| [`main.c`](main.c) | 板 A：TIM2_CH1/PA0 输入捕获、周期/频率计算、CC1OF 重对齐 |
| [`pwm_source.c`](pwm_source.c) | 板 B：TIM3_CH3/PB0 固定 50% 方波源（`PWM_FREQ_HZ` 可选） |
| [`CMakeLists.txt`](CMakeLists.txt) | `exp007_timer_capture` + `exp007_pwm_source`、两个烧录入口、产物 |
| [`board_clock.{h,c}`](../../platform/stm32f446ze/clock/board_clock.c) | 平台时钟，两块板共用，007 不改动 |

007 相对 006 的增量代码只有三块：PA0 的 AF1 输入配置、TIM2 捕获通道配置、ISR 里的
“读 CCR1 → 减上次时间戳 → 除出频率”。源板则是 006 的 TIM3 通道配置去掉 TIM7/呼吸包络，
把 `CCR3` 固定成 50%。

构建与烧录（E1 入口不变）：

```bash
cmake --preset stm32f446ze-debug

# 板 B：先烧源，LA 确认 1 kHz / 50%
ninja -C build/debug flash_exp007_pwm_source

# 板 A：再烧捕获
ninja -C build/debug flash_exp007_timer_capture
```

改源频率：编辑 `pwm_source.c` 的 `PWM_FREQ_HZ`（1000 / 10000 / 100000），重新烧板 B。
改捕获分辨率：编辑 `main.c` 的 `CAPTURE_PSC`（89 / 8 / 0），重新烧板 A；`CAPTURE_CLK_HZ`
会随之重算。VS Code 的 F5 选择器里已加入 `007 timer_capture`；源板不需要调试。

固件占用（本机实测快照，Arm GNU Toolchain 15.3.Rel2）：

| 固件 | 构建 | text | data | bss | RAM | ROM |
|---|---|---:|---:|---:|---:|---:|
| `exp007_timer_capture` | Debug `-Og -g3` | 2008 B | 4 B | 1588 B | 1592 B (1.21%) | 2012 B (0.38%) |
| `exp007_timer_capture` | Release `-O2` | 1808 B | 4 B | 1588 B | 1592 B (1.21%) | 1812 B (0.35%) |
| `exp007_pwm_source` | Debug `-Og -g3` | 1800 B | 4 B | 1572 B | 1576 B (1.20%) | 1804 B (0.34%) |
| `exp007_pwm_source` | Release `-O2` | 1640 B | 4 B | 1572 B | 1576 B (1.20%) | 1644 B (0.31%) |

链接期仍有 4 条 `nano.specs` syscall 虚警，与 005/006 相同（见 platform CMakeLists 注释）；
编译器告警集 `-Wall -Wextra -Wpedantic` 下 0 告警。

## 验证与故障注入

**调试器 watch**

- `period_ticks`：最后一个有效周期（TIM2 counts）；
- `freq_hz`：`CAPTURE_CLK_HZ / period_ticks`；
- `capture_count`：有效周期数；1 kHz 时每秒约 +1000；
- `overcapture_count`：`CC1OF` 次数；
- `last_capture` / `capture_valid`：第一次捕获只建立基准；
- `TIM2->CCR1`、`TIM2->CNT`、`TIM2->SR`：捕获瞬间的硬件状态。

**LA**：CH0 → 板 B PB0，CH1 → 板 A PA0，GND → 公共地；采样率 ≥1 MS/s。
先量源周期/高电平宽度，再和 `period_ticks` 对照。

**默认验收**

| 源 | 捕获 `PSC` | 期望 `period_ticks` | 期望 `freq_hz` | 备注 |
|---|---:|---:|---:|---|
| 1 kHz | 89 | 1000 | 1000 | 1 µs 分辨率，0.1% 量化 |
| 10 kHz | 89 | 100 | 10000 | 1% 量化 |
| 100 kHz | 8 | 100 | 100000 | 10 MHz，1% 量化 |
| 100 kHz | 89 | 10 | 100000 | ±10% 量化，仅作对照，不用于验收 |

复查点：

1. `capture_count` 每秒增量 ≈ 源频率；`freq_hz` 在一两个计数内；
2. 源改 10 kHz / 100 kHz 后，`period_ticks` 按 1/f 变化；
3. 捕获 `PSC` 从 89 改 8，1 kHz 的 `period_ticks` 从 1000 变 10000，`freq_hz` 仍是 1000——
   说明时间基和公式同步；
4. 源周期与 LA 一致；差 2×/4× 先查 APB1 分频和 ×2 规则。
5. 误差预算先排除量化：1 kHz / 1 MHz 下 **1 个计数就是 0.1%**，10 kHz 下 **1 个计数就是 1%**；
   0.1%–0.2% 在 1 kHz 很可能只是 1–2 个计数（量化/异步相位），不要先归因于双板时钟。
   多组频率、长时间平均后仍有同号相对偏差，才把两块板 HSE（各自 ST-LINK MCO）和 LA 时基
   列入预算；两边独立，最坏相加，实际也可能部分抵消。LA 本身的采样率/时基也有限，不是绝对真值。

**故障注入（可复现）**

- **源 0% / 100% 占空比**：把 `pwm_source.c` 的 `TIM3_DUTY` 临时改成 0 或 `TIM3_ARR + 1`，PB0 无边沿；
  `capture_count` 停，`freq_hz` 停留在最后一个值。这直接复现 006 端点“~3 ms 无边沿 → 333 Hz”的坑。
- **拔掉信号**：同上；PA0 下拉保证输入定低，不会浮空乱捕获。
- **改捕获 PSC 但不同步改公式**：把 `freq_hz` 的公式临时写成固定的 `1000000U / period`
  （不再用 `CAPTURE_CLK_HZ`），再把 `CAPTURE_PSC` 改 8；读数会按 10× 比例错。
  改回 `CAPTURE_CLK_HZ / period` 后恢复。说明“时间基必须和公式一致”。
- **ISR 人为拖长**：在 `now = TIM2->CCR1` **之前**加超过一个信号周期的忙等，`CC1OF` 置位，
  `overcapture_count` 增加；`capture_valid` 被清 0，下一个边沿重新对齐，频率随后恢复。
  如果忙等加在读数之后，新边沿只会置 `CC1IF`，它保留给下一次中断，不会被丢——两种位置都值得看。
  这证明时间戳是硬件锁存的，丢的是捕获，不是时间戳本身。
- **改源频率**：1k → 10k，`period_ticks` 1000 → 100；验证公式。
- **输入滤波（可选）**：长线/噪声下把 `IC1F` 从 0 改成 `0011` 等，比较 `period_ticks` 抖动；
  干净源不需要滤波。
- **边沿极性（可选）**：`CC1P = 1` 改下降沿；50% 方波下周期不变，说明周期测量对极性不敏感。

**未做 / 延伸**

- **占空比**：PWM input mode（TIM2_CH1 + CH2 都映射 TI1，一个捕上升、一个捕下降），
  可同时得到周期和高电平时间；会把单认知点扩成两个，留作延伸。
- **信号丢失超时**：第一版不检测，`freq_hz` 是陈旧值；可在后续用第二个时基或
  `ARR` 超时 + `UIE` 实现，但要处理超时后的重新对齐。
- **高频率**：>1 MHz 时 1 µs 分辨率不够；可把 `CAPTURE_PSC` 降到 0（90 MHz，47.7 s 量程）。
- **16 位溢出对照**：若用 TIM3 16 位，低频会溢出；007 用 TIM2 32 位就是为了避开这个额外主题。

## 验收记录

⬜ 待上板（用户验收后填写）。

已完成的验证：Debug / Release 双配置编译通过，编译 0 告警（`-Wall -Wextra -Wpedantic`），
两个 target 的产物尺寸见“实现”一节；`CAPTURE_PSC = 8/0`、`PWM_FREQ_HZ = 10k/100k/5k`
的编译期变体均通过静态断言。

未做：上板烧录、LA 实测、故障注入对照——留待上板练习。

## 硬件连接

**007 需要两块 NUCLEO-F446ZE + 两根杜邦线（信号 + 地）+ LA**：

| 板 | 角色 | 引脚 | 说明 |
|---|---|---|---|
| 板 B | 源 | PB0 / TIM3_CH3（AF2） | 固定 50%，1 kHz 默认；同时驱动 LD1 |
| 板 A | 捕获 | PA0 / TIM2_CH1（AF1） | 下拉输入；备用 PA1 / TIM2_CH2 |
| — | 地 | GND ↔ GND | 两块板必须共地 |
| LA | 观测 | CH0 → PB0，CH1 → PA0，GND → 公共地 | ≥1 MS/s |

- PA0 在 ST morpho 排针上，按板子丝印找；不要接错到相邻的 PA1。PA0 不好接时改 PA1/TIM2_CH2，
  GPIOA 和 TIM2 通道 2 一起改（见“为什么是 TIM2 / PA0”的备选）。
- PB0 也驱动 LD1（SB120 ON、SB119 OFF），LED 负载会轻微影响 100 kHz 边沿；
  先用 LA 看 PB0 边沿，若太慢，源改 PB1 / TIM3_CH4（AF2，无 LED）或降到 10 kHz。
- 两块板各自 USB 供电，**不要互接 5V**；只接信号和 GND。
- 不使用 B1 / LD2；LD3 只作时钟失败指示。
- 源的 50% 占空比是刻意的：0%/100% 时没有边沿，周期法测不到频率（见“为什么不能直接用 006”）。

## 依据

- RM0390 §17.3.5（input capture mode）、§17.4.1（CR1）、§17.4.4（DIER）、§17.4.5（SR）、
  §17.4.6（EGR）、§17.4.7（CCMR1）、§17.4.9（CCER）、§17.4.10（CNT）、§17.4.11（PSC）、
  §17.4.12（ARR）、§17.4.13（CCR1）
- RM0390 §6（RCC / APB 定时器 ×2，沿用 Clock checkpoint）
- DS10693（STM32F446xC/E datasheet）Table 11：PA0 = TIM2_CH1 @ AF1；PB0 = TIM3_CH3 @ AF2
- UM1974 §7.5（LEDs）、§7.8（OSC clock supply）、§7.12（solder bridges）与连接器表
- 005 README（时基模型、PSC/ARR 写死的测量仪哲学）
- 006 README（PWM 模式 1、CCMR2/CCR/CCER、预装载；也是“为什么不能用 006 的呼吸波形当源”的反面教材）

[RM0390](../../docs/mcu/STM32F446/reference_manual/rm0390-stm32f446xx-advanced-armbased-32bit-mcus-stmicroelectronics.pdf) ·
[DS10693](../../docs/mcu/STM32F446/datasheet/stm32f446mc.pdf) ·
[UM1974](../../docs/board/NUCLEO-F446ZE/user_manual/um1974-stm32-nucleo144-boards-mb1137-stmicroelectronics.pdf)
