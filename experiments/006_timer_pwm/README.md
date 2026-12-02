# 实验 006：timer PWM 呼吸灯

> **前置：005 + Clock checkpoint**（见 [ROADMAP](../../ROADMAP.md)）。
> 时钟基线不变：HSE bypass 8 MHz → PLL → SYSCLK 180 MHz；APB1 /4 = 45 MHz，
> APB1 定时器时钟 ×2 = 90 MHz。`main()` 第一行仍是 `board_clock_init()`。
> 006 新增的认知只有一层：**定时器通道**（`CCMR / CCR / CCER`）。时基模型与 005 完全相同。

## 现象

黑盒行为规格：只描述外部可观察的行为，是写代码前的契约、烧录后的验收清单。

1. **初始态**：上电复位后 LD1 从全暗开始；时钟 / TIM3 / TIM7 初始化完成后，LD1 做三角波呼吸：**2 s 渐亮到全亮 → 2 s 渐暗到全暗**，一个呼吸周期 4 s，无限循环。
2. **两个时间尺度**：呼吸的"载体"是 **1 kHz PWM**（周期 1 ms），由 TIM3 硬件在 PB0 上直接产生；占空比从 0% 到 100% 线性变化，每 2 ms 走一步（0.1%/步），**每个占空比保持 2 个 PWM 周期**。LA 测 PB0：**载波周期恒 1 ms，高电平宽度在 0–1 ms 之间缓慢变化**；端点附近例外，见第 3 条。1 kHz 远高于闪烁感知阈，肉眼看到的是平滑呼吸，不是闪。
3. **端点可达（LA 口径）**：真 0% / 真 100% 各保持 2 ms（2 个 PWM 周期）。由于相邻的 99.9% / 0.1% 周期几乎全高 / 全低，LA 上最亮处是**连续高约 2.999 ms、夹一个 1 µs 低脉冲**，最暗处对称（连续低约 2.999 ms、夹 1 µs 高脉冲）；端点附近上升沿间隔约 3 ms 而非 1 ms。这是"2 ms 包络步进 + 1 ms 载波"的固有拼接，不是故障；不是停在 0.1% / 99.9%。
4. **CPU 预算只影响包络（验证变体）**：在 TIM7 ISR 里人为加入 >1 ms 忙等，呼吸变慢（tick 丢），但 **PWM 周期仍是 1 ms**——对照 005：同样的故障注入会让 005 的 LED 周期直接变长。006 里"快速翻转"已经不属于 CPU。
5. **时钟失败路径**：`board_clock_init()` 失败时 LD3 常亮、LD1 保持熄灭（TIM3 不启动），`clock_status` 给出失败步骤。

第 1–3 条必须成立；第 4 条是与 005 的核心对照；第 5 条沿用 005 的失败路径。

## 目的

核心一句话：**006 把"快速翻转引脚"从 CPU 手里拿走，交给硬件输出比较；CPU 只负责慢的亮度包络。**

005 的 LED 每次翻转都是 ISR 里的一次 CPU 事件，1 ms 是预算不是保证——ISR 一拖长就丢 tick、周期走样。006 把问题拆成两个时间尺度：

```text
快尺度（1 kHz 波形）：TIM3CLK → PSC → CNT → ARR → CH3 比较 → OC3REF → CCER → PB0
                     纯硬件，DIER = 0，一个中断都不需要

慢尺度（4 s 包络）： TIM7 1 ms tick → ISR → 每 2 ms 三角波走一步 → 写 TIM3->CCR3
                     CPU 只做这件事；OC3PE 预装载保证新占空比在周期边界生效
```

这就是 005 故障注入留下的问题的答案：波形由硬件维持，CPU 抖动只污染包络，不污染载波。后面的输入捕获（007）、ADC 触发（010）、UART 波特率，都是同一套"硬件产生快事件、软件处理慢逻辑"的分工。

### 为什么是 TIM3_CH3，而不是别的

引脚事实先于定时器偏好（DS10693 Table 10 / Table 11，已核对）：

| PB0 的定时器复用 | AF | 性质 |
|---|:---:|---|
| TIM1_CH2N | AF1 | 高级定时器**互补**输出，要 MOE/BDTR/死区 |
| **TIM3_CH3** | **AF2** | 通用定时器**直通**通道，CCxE 一位即使能 |
| TIM8_CH2N | AF3 | 同 TIM1，互补输出 |

- **TIM7 出局**：basic timer，没有通道——这正是 005 选它的原因，时基和波形分两步学。
- **TIM1/TIM8 出局**：PB0 上只有它们的互补输出 CH2N。用它们就得引入 `BDTR.MOE`、死区、刹车这一整层高级定时器概念，违背单实验单认知点。
- **TIM3 胜出**：PB0 唯一的直通定时器通道；APB1，与 TIM7 同享 90 MHz，时钟模型零新增。
- **板载三个 LED 其实都能出 PWM**（DS10693 Table 11）：LD2（PB7）= TIM4_CH2 @ AF2，LD3（PB14）= TIM12_CH1 @ AF9（另有 TIM1_CH2N / TIM8_CH2N 互补输出）。选 LD1 不是"唯一可行"，而是三个可行方案里取延续性最好的：001–005 一直用 LD1，TIM3 与 TIM7 同在 APB1、同享 90 MHz，时钟模型零新增；TIM4 方案完全等价，TIM12 是 16 位双通道定时器，也够用。

### 006 第一次用 AF 模式

001/005 里 PB0 是 `MODER = 01`（通用输出），CPU 通过 ODR/BSRR 拥有引脚。006 把 `MODER = 10`（复用）+ `AFR[0] = AF2`，引脚交给 TIM3：**此后 ODR 对 PB0 无效**，写 GPIO 不再能点亮 LD1。这是"外设拥有引脚"的第一个现场，007 的输入捕获、011 的 UART 都会复用同一机制。

### 三层认知增量

- **外设/寄存器层**：通道三件套。
  - `CCMR2.OC3M = 110`（PWM 模式 1）+ `CC3S = 00`（输出方向）；
  - `CCR3` 决定占空比：`CNT < CCR3` 时 OC3REF 为高；`CCR3 = 0` 恒低、`CCR3 > ARR` 恒高（RM0390 §17.3.9）；
  - `CCER.CC3P = 0`（高有效）+ `CC3E = 1`（输出使能）；通用定时器没有 MOE 门；
  - `CCMR2.OC3PE = 1` + `CR1.ARPE = 1`：CCR/ARR 预装载，写进 preload，**更新事件才进 shadow**；启动前必须 `EGR.UG` 装载一次。
  - 验证：调试器 watch `TIM3->CNT / CCR3 / CCMR2 / CCER`；LA 看 PB0。
- **架构层**：两个时间尺度、两种所有权。
  - TIM3 `DIER = 0`：波形不需要任何中断；TIM7 沿用 005 的 1 ms tick 只更新占空比；
  - ISR 预算仍是 1 ms，但超预算的后果从"波形走样"降级为"包络变慢"；
  - 预装载是硬件给的"无毛刺更新"：任意时刻写 CCR3，新值都在下一个周期边界生效，不会把脉冲拦腰截断。
  - 验证：故障注入对照 005（现象第 4 条）。
- **时钟/物理层**：沿用 Clock checkpoint，无新增。
  - TIM3CLK = TIM7CLK = PCLK1 × 2 = 90 MHz；PWM 周期和呼吸周期仍是时钟树的"测量仪"；
  - `PSC/ARR` 继续写死、不按 `board_clock_apb1_timer_hz()` 反算，理由同 005：反算会把时钟树的错悄悄吃掉。

刻意不做：输入捕获（007）、DMA（008）、中心对齐模式、互补输出/死区（高级定时器，本阶段不排）、gamma 校正（见"延伸"）、优先级实验（004 已讲）。

工程线：006 不新增任何工程设施，复用 E1 构建/烧录入口与 platform clock。

## 时基与占空比计算

| 量 | 值 | 来源 |
|---|---:|---|
| TIM3CLK / TIM7CLK | 90 MHz | APB1 /4 = 45 MHz，×2 规则 |
| TIM3 `PSC` / `ARR` | 89 / 999 | 90 MHz / 90 / 1000 = **1 kHz PWM** |
| TIM7 `PSC` / `ARR` | 89 / 999 | 同 005，**1 ms tick** |
| 占空比分辨率 | 0.1%/count | ARR+1 = 1000 个计数状态 |
| 包络步进 | 每 2 ms 一步 | tick /2 |
| 单程斜坡 | 1000 步 × 2 ms = 2 s | 0 → 1000 |
| 呼吸周期 | 4 s | 三角波往返 |

```text
f_PWM   = TIM3CLK / ((PSC+1)(ARR+1)) = 90 MHz / 90 / 1000 = 1 kHz
duty    = CCR3 / (ARR+1)             = CCR3 / 1000
CCR3=0 → 0%（恒低）；CCR3=500 → 50%；CCR3=1000 > ARR → 100%（恒高）
```

两个尺度为什么必须分开：PWM 频率下限由"不可感知闪烁"决定（这里取 1 kHz，留足余量）；呼吸周期由观感决定（秒级）。若用同一个定时器既出波形又软件翻转，就退回 005 的 CPU 预算问题。

## 关键寄存器与操作

| 寄存器/位 | 作用 | 本实验设置 |
|---|---|---|
| `RCC->AHB1ENR.GPIOBEN` | GPIOB 时钟 | 1 |
| `GPIOB->MODER0` | PB0 模式 | `10` 复用（005 是 `01`） |
| `GPIOB->AFR[0]` nibble0 | PB0 复用选择 | AF2 = TIM3_CH3 |
| `RCC->APB1ENR.TIM3EN / TIM7EN` | 定时器时钟 | 1 / 1 |
| `TIM3->PSC / ARR / CNT` | 时基 | 89 / 999 / 0 |
| `TIM3->CCMR2.CC3S` | 通道方向 | `00` 输出（CC3E=0 时才可写） |
| `TIM3->CCMR2.OC3M` | 输出模式 | `110` PWM 模式 1 |
| `TIM3->CCMR2.OC3PE` | CCR3 预装载 | 1 |
| `TIM3->CR1.ARPE` | ARR 预装载 | 1 |
| `TIM3->CCR3` | 占空比 | 0 → 1000 三角波，ISR 每 2 ms 写 |
| `TIM3->CCER.CC3P / CC3E` | 极性 / 输出使能 | 0（高有效）/ 1 |
| `TIM3->EGR.UG` | 启动前装载 preload；会置 UIF | 1 |
| `TIM3->DIER` | 中断使能 | **0，波形零中断** |
| `TIM3->CR1.CEN` | 启动计数 | 1 |
| TIM7 全套 | 1 ms tick | 与 005 完全相同 |
| `NVIC_EnableIRQ(TIM7_IRQn)` | IRQ55 | 只开 TIM7，TIM3 无中断 |

容易踩的坑：

- **`CC3S` 只在 `CC3E = 0` 时可写**（RM0390 §17.4 注）：先配 CCMR2，最后才置 CCER。
- **预装载 + 忘记 UG**：`OC3PE/ARPE` 开着时，写进 PSC/ARR/CCR3 的值停在 preload，不 `EGR.UG` 就不进 shadow，计数器按旧值（复位值）跑。005 的 UG 是为了清 UIF 时序，006 的 UG 是**装载必需**。
- **`CCR3 = ARR` 不是 100%**：`CNT < CCR3` 才为高，CCR3=999 时只有 999/1000；真 100% 要 `CCR3 > ARR`（取 1000），真 0% 要 `CCR3 = 0`。
- **AF 模式下 ODR 无效**：调试时想手动点灯验证 LED，得先把 MODER 改回 01；反过来，忘了切 AF 是"PWM 配置全对但灯不亮"的第一嫌疑。
- **`UIF` 仍是 rc_w0**：TIM7 ISR 不清就反复进；TIM3 的 UG 会置 UIF，启动前清掉即可——运行中每个更新事件都会重新置 UIF，SR 不会保持 0，但 DIER=0 无害，只是可观察量。
- **多 flag 定时器的清标志写法**：TIM7 只有 UIF，`SR &= ~UIF` 读改写安全；将来在 TIM3 这类有 CCxIF 的定时器里，建议直接写 `SR = ~UIF`（rc_w0 位写 1 不变），避免读改写窗口吞掉刚置位的其他标志。
- **周期成 2×/4× 走样先查时钟树**：APB1 预分频与 ×2 规则，同 005；差 1% 左右是 HSE 精度。

## 应用层流程图

```text
前置：board_clock_init() → 180 MHz（失败：LD3 常亮 + WFI 死等）

初始化：
  GPIOB 时钟；PB0 / PB14 先配普通输出并拉低
  时钟失败 → LD3 常亮，PB0 保持 GPIO 低（LD1 熄灭是显式保证）
  时钟通过 → PB0 切 MODER=10 + AFR[0]=AF2（TIM3_CH3），引脚交给定时器
  RCC->APB1ENR |= TIM3EN | TIM7EN；回读

  TIM3（波形，零中断）：
    PSC=89；ARR=999；CNT=0；CCR3=0（全暗）
    CCMR2：CC3S=00，OC3M=110（PWM1），OC3PE=1
    CR1.ARPE=1
    EGR=UG（装载 preload）；SR=0
    CCER：CC3P=0，CC3E=1
    CR1.CEN=1                        ← PB0 开始出 1 kHz，占空比 0%

  TIM7（包络，同 005）：
    PSC=89；ARR=999；EGR=UG；SR=0；DIER=UIE
    NVIC_SetPriority / EnableIRQ(TIM7_IRQn)
    CR1.CEN=1；__DSB()；__enable_irq()
        │
        ▼
  while (1) { __WFI(); }             ← 每 1 ms 被 TIM7 唤醒

TIM7_IRQHandler：                     ← 每 1 ms
  清 UIF；ms_ticks++
  每 2 ms：
    三角波走一步（0→1000→0，端点折返）
    TIM3->CCR3 = duty                ← 写 preload，下个更新事件进 shadow
                                       PWM 周期边界生效，无毛刺
```

## 实现

| 文件 | 作用 |
|---|---|
| [`main.c`](main.c) | TIM3_CH3 硬件 PWM + TIM7 1 ms tick 三角波包络；时钟失败 LD3 常亮 |
| [`CMakeLists.txt`](CMakeLists.txt) | target `exp006_timer_pwm`、烧录入口 `flash_exp006_timer_pwm`、`.map/.bin/.hex` 产物 |
| [`board_clock.{h,c}`](../../platform/stm32f446ze/clock/board_clock.c) | 平台时钟，006 不改动 |

分工不变：**时钟是平台事实，波形与包络是实验事实**。006 相对 005 的增量代码只有三块：PB0 切 AF、TIM3 通道配置、ISR 里把"翻转 LD1"换成"写 CCR3"。

构建与烧录（E1 入口不变）：

```bash
cmake --preset stm32f446ze-debug
ninja -C build/debug flash_exp006_timer_pwm   # 构建 + 烧录 + verify + reset
```

固件占用（本机实测快照，Arm GNU Toolchain 15.3.Rel2）：

| 构建 | text | data | bss | RAM | ROM |
|---|---:|---:|---:|---:|---:|
| Debug `-Og -g3` | 2040 B | 4 B | 1580 B | 1584 B (1.21%) | 2044 B (0.39%) |
| Release `-O2` | 1880 B | 4 B | 1580 B | 1584 B (1.21%) | 1884 B (0.36%) |

对照 005（Debug text 1880 B）：多出的约 160 B 是 TIM3 通道配置与三角波逻辑；链接期 4 条 nano.specs syscall 虚警与 005 相同（见 platform CMakeLists 注释）。

## 验证与故障注入

**默认验收（上板后补记录）**

1. LA（LA1010）CH0 → PB0：载波周期恒 1 ms；高电平宽度从 0 缓慢涨到 1 ms 再落回 0；每个占空比保持 2 个周期；一个完整呼吸 4 s。
2. 端点：最亮处连续高约 2.999 ms、夹 1 µs 低脉冲；最暗处对称。端点附近上升沿间隔约 3 ms 是正常拼接（见"现象"第 3 条），不要误判为载波丢周期。
3. 调试器 watch：`ms_ticks` 每秒 +1000；`TIM3->CCR3`（OC3PE=1，读到的是 preload 值）在 0–1000 三角往返；`TIM3->CNT` 在 0–999 循环；`TIM3->DIER = 0`；`TIM3->SR.UIF` 周期性置位（无中断，仅观察）。
4. 改 `TIM3_ARR`（如 1999）重新烧录：PWM 周期变 2 ms。注意 `DUTY_MAX = ARR+1` 联动：斜坡步数变成 2000，呼吸周期随之变 8 s——包络的**时间基准**仍由 TIM7 决定（每步 2 ms 不变），变的是步数。只想改呼吸快慢就改 `BREATH_STEP_TICKS`。
5. 周期成 2×/4× 整数倍偏差：先查 APB1 预分频与 ×2 规则；差 1% 左右是 HSE 精度。

**故障注入（与 005 对照，本实验的核心验证）**

- 在 TIM7 ISR 加 >1 ms 忙等：`ms_ticks` 丢 tick，呼吸明显变慢；**LA 上 PWM 周期仍 1 ms**。同一故障在 005 里直接拉长 LED 周期。结论：载波归硬件，包络归 CPU。
- 去掉 `OC3PE`（写 0）再跑：CCR3 立即生效，LA 上可见个别周期被拦腰截断（毛刺）；装回预装载后消失。
- 忘了 `EGR.UG`：PSC/ARR/CCR3 停在 preload，PWM 频率/占空比不是设计值——这是 006 新增的"必须 UG"现场。
- 把 PB0 MODER 改回 01：PWM 配置全对但 LD1 不亮（引脚所有权还在 GPIO）。

**延伸（定性，不做）**：三角波占空比是线性亮度，但人眼感知近似对数，低占空比段会显得"变化快"。gamma 校正（占空比按感知曲线重映射）属于观感优化，不影响本实验的机制结论，留待有兴趣时做。

## 验收记录

⬜ 待补（用户上板自行验收后填写）。

已完成的验证：Debug / Release 双配置编译通过，编译 0 告警（`-Wall -Wextra -Wpedantic`），产物尺寸见"实现"一节。
未做：上板烧录、LA 实测、故障注入对照——均留待上板练习。

## 硬件连接

**006 不新增硬件**：只用板载 LD1；LA1010 已有（见 [硬件.md](../../硬件.md)）。

- LD1（绿色） → PB0（SB120 ON、SB119 OFF），高电平 → ON
- PB0 复用：AF2 = TIM3_CH3（DS10693 Table 11）
- 逻辑分析仪：CH0 → PB0，GND → 板 GND；采样率建议 ≥1 MS/s（1 kHz 载波、最窄脉冲 µs 级）

![LD1](../001_gpio_output/artifacts/picture/LD1.png)

不使用 B1 / LD2 / LD3（LD3 仅时钟失败指示）；Debounce checkpoint 仍按 ROADMAP 另行安排。

## 依据

- DS10693（STM32F446xC/E datasheet）Table 11（alternate function mapping）：PB0 = TIM3_CH3 @ AF2、PB7 = TIM4_CH2 @ AF2、PB14 = TIM12_CH1 @ AF9；Table 10 为引脚描述（同一组复用信号，无 AF 编号）
- RM0390 §17.3.8（output compare：OCxPE 预装载语义）、§17.3.9（PWM mode：模式 1 电平规则、CCR=0 / CCR>ARR 端点、UG 装载、边沿对齐）、§17.4.8（TIMx_CCMR2：CC3S 写约束）、§17.4.9（TIMx_CCER 位定义）
- RM0390 §6（RCC / APB 定时器 ×2，沿用 Clock checkpoint）
- UM1974 §7.5（LEDs：LD1 = PB0，高有效）
- 005 README（时基模型、PSC/ARR 写死的测量仪哲学、故障注入对照基线）

[RM0390](../../docs/mcu/STM32F446/reference_manual/rm0390-stm32f446xx-advanced-armbased-32bit-mcus-stmicroelectronics.pdf) · [DS10693](../../docs/mcu/STM32F446/datasheet/stm32f446mc.pdf) · [UM1974](../../docs/board/NUCLEO-F446ZE/user_manual/um1974-stm32-nucleo144-boards-mb1137-stmicroelectronics.pdf)
