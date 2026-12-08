# 实验 009：adc 电位器采样

> **前置：005（时钟基线 + 中断模型）**，不依赖 006/007/008——它们的状态不阻塞本实验。
> 时钟基线不变：HSE bypass 8 MHz → PLL → SYSCLK 180 MHz、PCLK2 90 MHz。
> ADC 的模拟时钟 ADCCLK 由 PCLK2 / 4 = **22.5 MHz**（≤ datasheet 的 36 MHz 上限）。
> 009 新增的认知只有一个：**ADC 的采样—转换—读数链路**（SMPR / SQR / CR2 / SR / DR）。

## 现象

黑盒行为规格：只描述外部可观察的行为，是写代码前的契约、烧录后的验收清单。

1. **初始态**：上电复位后 LD1 / LD3 均熄灭；时钟初始化、PA3 模拟配置、ADC1 配置完成后，
   主循环开始连续采样 A0（PA3 / ADC1_IN3）。
2. **采样**：每次软件触发一次转换，轮询 EOC 后读 DR；`adc_raw` 为 0..4095，
   `adc_mv` 为按 3.3 V 满量程换算的毫伏值；`adc_min` / `adc_max` 记录本次上电以来的
   最小 / 最大原始值，`adc_samples` 递增。
3. **电位器扫描**：从 GND 端拧到 3.3 V 端，`adc_raw` 从接近 0 单调升到接近 4095，
   `adc_mv` 从接近 0 升到接近 3300；中点约 `adc_raw = 2048`、`adc_mv = 1650`。
4. **心跳**：每 `ADC_HEARTBEAT_SAMPLES`（20000）次成功采样翻转一次 LD1，约 0.45 s 翻转一次
   （约 1 Hz 闪烁），表示采样循环在跑；LD3 保持熄灭。
5. **ADC 错误**：EOC 轮询超时（例如 ADON=0、SWSTART 没发）→ `adc_error = 1`、
   LD1 熄灭、LD3 常亮、停止采样。
6. **时钟失败**：`board_clock_init()` 失败 → LD3 常亮、ADC 不启动，`clock_status` 给出失败步骤
   （沿用 005/006/007/008 契约）。

第 1–4 条是正常路径；第 5–6 条是失败路径。

## 目的

核心一句话：**009 把“连续变化的模拟电压”变成“CPU 能读的数字量”——采样保持、12 位量化、
VDDA 参考、EOC 通知。**

沿用前面的框架：002 读的是数字 0/1，007 用定时器测的是数字频率；009 走到信号链更前面：

```text
CPU 的活：配置 ADC → SWSTART → 轮询 EOC → 读 DR → 换算 mV / 统计 min/max
ADC 的活：采样保持 → SAR 12 次比较 → 结果写入 DR，EOC 置位
```

“采样”和“使用”刻意分开：ADC 只负责把电压变成码；换算、统计、心跳都是普通 CPU 代码。
这样“哪些事是模拟外设做的、哪些是 CPU 做的”在代码结构上一目了然。

### 为什么是 ADC1 / PA3，为什么是现在

- **A0 就是 PA3 / ADC1_IN3**：NUCLEO-F446ZE 的 Arduino A0 在 CN9 pin 1，UM1974 Table 18 明确
  `A0 ADC PA3 ADC123_IN3`。电位器抽头接 A0，不需要飞线到 MCU 引脚。
- **ADC1 是最小形态**：独立模式、单通道、软件触发；ADC2/ADC3 没有额外收益，ADC3 的通道
  还在 PF3/PF5 等其他引脚上。先把“一个通道怎么采”走通，010 再谈多通道 / 触发 / DMA。
- **为什么不用定时器触发 / DMA / 中断**：009 只回答“ADC 怎么工作”。软件触发 + 轮询是
  最小配置；代价是 CPU 100% 忙等，这正好是 010 要解决的问题。010 用定时器 CC1 触发
  ADC + 环形 DMA，把 CPU 从轮询里解放出来。
- **为什么 12 位、右对齐**：ADC1 复位默认 12 位、右对齐；0..4095 直接对应 0..VDDA，
  `raw * 3300 / 4095` 就是毫伏。左对齐 / 6 位会改变刻度，是后面的故障注入素材。

### 为什么 ADCCLK = PCLK2 / 4

- ADC 的模拟时钟来自 PCLK2，经 `ADC_CCR.ADCPRE` 分频（**注意：不在 RCC_CFGR**）：
  `00` = /2、`01` = /4、`10` = /6、`11` = /8。
- 005 的时钟基线给出 PCLK2 = 90 MHz。`ADCPRE` 复位值是 `00`，也就是 **45 MHz**，
  超过 datasheet 的 **36 MHz** 上限（DS10693 Table 74）。009 第一件事就是把
  `ADCPRE` 改成 `01`：90 / 4 = **22.5 MHz**，是最快的合法档。
- 22.5 MHz 下 480 cycles 采样 = 21.3 µs，加 12 cycles 转换 = **21.9 µs**，
  转换速率上限约 **45.7 kSPS**；循环里还有换算/统计开销，实际约 40–45 kSPS。

### 为什么 480 cycles 采样时间

- 电位器是电阻分压器：10 k 电位器在中点附近的戴维南电阻最大约 2.5 kΩ，再加杜邦线/
  接触电阻；ADC 的采样电容 `CADC` 典型 4 pF（DS10693 Table 74）。
- 采样时间越短，采样电容越来不及充到输入电压；480 cycles 是数据手册的最长档，
  对高阻源最稳。代价是速率，但对“手拧电位器”完全够用；010 再讨论速率与多通道。
- 数据手册 `Rain` 最大 50 kΩ；本实验的源阻抗远低于此，480 cycles 有充足余量。

### 为什么没有“校准”步骤

- RM0390 的 ADC_CR2 **没有 CAL / RSTCAL 位**（§13.13.3 的 CR2 描述里 bit31 是 Reserved）；
  STM32F446 不提供 F3 那类用户校准序列。网上一些 F4 例程里的 `ADC_CR2_CAL` 在 F446
  头文件里根本不存在，照抄会编译不过。
- 代码只等 **tSTAB**（上电稳定时间，DS10693 最大 3 µs）再开始第一次转换；精度按
  datasheet 的 ADC 静态精度表（36 MHz 档典型 ±4 LSB、最大 ±7 LSB；22.5 MHz 在合法
  范围内，按该表参考）。
- 本实验不做平均/过采样；读数有 1–2 LSB 抖动是正常的，010 的 DMA 缓冲和 011 的 UART
  打印会更容易观察。

### 参考电压与换算

- NUCLEO-F446ZE 的 VDDA/VREF+ 通常通过 SB12 接到 VDD = 3.3 V（UM1974 Table 12：SB12 ON）；
  若板上改过 SB12，AREF 可能由外部提供，换算要按实际 VREF+ 改 `ADC_VREF_MV`。
- `adc_mv = (raw * 3300 + 2047) / 4095`：0 → 0 mV，4095 → 3300 mV 的端点拟合；
  与理想 `raw * 3300 / 4096` 的差异 ≤ 1 LSB。1 个码约 0.806 mV。
- 绝对精度取决于 3.3 V 轨和 VREF+；比例测量（`raw / 4095`）不受参考绝对误差影响。

### 三层认知增量

- **外设/寄存器层**：ADC 的“六件套”。
  - `RCC->AHB1ENR.GPIOAEN`：GPIOA 在 AHB1；
  - `RCC->APB2ENR.ADC1EN`：ADC1 在 APB2，注意不是 AHB1；
  - `ADC123_COMMON->CCR.ADCPRE`：ADC 模拟时钟分频，**在 ADC 公共寄存器里**；
  - `GPIOA->MODER.MODER3 = 11`：PA3 模拟模式；`PUPDR = 00` 无上下拉；
  - `ADC1->CR1`：12 位、扫描关、无中断；
  - `ADC1->CR2`：ADON=1、CONT=0、EOCS=0、ALIGN=0、EXTEN=00；每次采样置 SWSTART；
  - `ADC1->SMPR2.SMP3`：通道 3 采样时间 480 cycles；
  - `ADC1->SQR1.L = 0`：规则序列 1 次；`ADC1->SQR3.SQ1 = 3`：通道 3；
  - `ADC1->SR.EOC`：转换完成；读 `ADC1->DR` 清 EOC；
  - `ADC1->SR.OVR`：本实验不用——EOCS=0 且 DMA=0 时 overrun 检测关闭（§13.8.3），
    每轮先读 DR 再发下一次 SWSTART，结构上不会覆盖。
- **架构层**：模拟外设的三种取数方式。
  - **轮询**（本实验）：CPU 等 EOC，简单、确定，但 100% 占用 CPU；
  - **中断**（EOCIE）：CPU 可以睡觉，但每次转换一次中断，频率高时开销大；
  - **DMA**（010）：ADC 每次转换直接写内存，CPU 批量处理；定时器触发决定采样率。
  - SAR 的本质：采样保持 → 逐次比较 12 次 → 得到码；转换期间输入应保持稳定。
- **时钟/物理层**：ADCCLK、Tconv、tSTAB、源阻抗、参考电压。
  - ADCCLK ≤ 36 MHz；/4 = 22.5 MHz；
  - Tconv = 480 + 12 = 492 cycles ≈ 21.9 µs；
  - tSTAB ≈ 3 µs；上电后先等再采；
  - 源阻抗 × 采样电容决定建立误差；10 k 电位器 + 480 cycles 有充足余量；
  - VDDA/VREF+ = 3.3 V；输入不能超过 VDDA。

## 关键寄存器与操作

| 寄存器/位 | 作用 | 本实验设置 |
|---|---|---|
| `RCC->AHB1ENR.GPIOAEN` | GPIOA 时钟（AHB1） | 1 |
| `RCC->APB2ENR.ADC1EN` | ADC1 时钟（**APB2**） | 1 |
| `ADC123_COMMON->CCR.ADCPRE` | ADCCLK 分频 | `01` = PCLK2/4 = 22.5 MHz |
| `GPIOA->MODER.MODER3` | PA3 模式 | `11` 模拟 |
| `GPIOA->PUPDR.PUPDR3` | PA3 上下拉 | `00` 无 |
| `ADC1->CR1` | 分辨率/扫描/中断 | `0`：12 位、扫描关、无中断 |
| `ADC1->CR2.ADON` | ADC 上电 | 1 |
| `ADC1->CR2.CONT` | 连续转换 | 0（单次） |
| `ADC1->CR2.EOCS` | EOC 时机 | 0（序列结束；本实验序列长度 1） |
| `ADC1->CR2.ALIGN` | 数据对齐 | 0（右对齐） |
| `ADC1->CR2.EXTEN` | 外部触发 | `00`（软件触发） |
| `ADC1->CR2.SWSTART` | 启动规则转换 | 每次采样写 1 |
| `ADC1->SMPR2.SMP3` | 通道 3 采样时间 | `111` = 480 cycles |
| `ADC1->SQR1.L` | 规则序列长度 | `0` = 1 次转换 |
| `ADC1->SQR3.SQ1` | 第 1 个转换通道 | `3` = ADC1_IN3 |
| `ADC1->SR.EOC` | 转换完成 | 轮询；读 DR 清 |
| `ADC1->DR` | 12 位结果 | 右对齐，0..4095 |
| `ADC1->SR.OVR` | 溢出 | 不用；EOCS=0/DMA=0 时检测关闭 |

容易踩的坑：

- **ADCPRE 在 ADC_CCR，不在 RCC_CFGR**：F446 的 ADC 预分频在 `ADC123_COMMON->CCR` 的
  bits 17:16；复位值 `00` = PCLK2/2。PCLK2 90 MHz 时这是 45 MHz，**超过 36 MHz 上限**；
  009 必须先写 `/4`。不要把它当成 RCC 的位。
- **PA3 必须是模拟模式**：`MODER=11` 才把引脚接到 ADC；输入模式（`00`）下 ADC 通道
  不再跟随引脚电压，读数是浮空/噪声。
- **EOC 靠读 DR 清除**：只读 SR 不清 EOC；`adc_sample_once()` 在返回前读 DR。
- **SWSTART 只有在 ADON=1 时有效**：ADON=0 时写 SWSTART 不会启动转换，轮询会超时。
- **F446 没有 CAL/RSTCAL**：不要照抄 F3 或其它器件的校准代码；本器件只等 tSTAB。
- **480 vs 3 cycles**：短采样时间遇到高阻源会“充不满”，读数偏低/偏高；
  480 cycles 是数据手册最长档，适合电位器。
- **VDDA / VREF+**：NUCLEO 的 VDDA/VREF+ 通常由 SB12 接到 3.3 V，上板前用万用表确认；
  输入电压不能超过 VDDA，
  电位器两端只能接 3.3 V / GND，不能接 5 V。
- **右对齐**：左对齐时 12 位结果在 bits 15:4，`adc_raw` 会变成 16 倍；6 位分辨率时
  raw 只有 0..63——同一个 mV 公式都会“看起来不对”。
- **EOCS=0 + DMA=0 时 overrun 检测关闭**：这是 009 的刻意选择；010 打开 DMA 后才需要
  认真处理 OVR。
- **轮询是 100% CPU**：本实验故意如此；010 的定时器触发 + DMA 才是“让 CPU 干别的”。

## 应用层流程图

```text
前置：board_clock_init() → 180 MHz / PCLK2 90 MHz（失败：LD3 常亮 + WFI 死等）

初始化：
  GPIOB：PB0（LD1 心跳）/ PB14（LD3 错误）普通输出，熄灭
  GPIOA：PA3 模拟，无上下拉
  RCC：AHB1ENR.GPIOAEN；APB2ENR.ADC1EN；回读
  ADC123_COMMON->CCR：ADCPRE = 01（PCLK2 / 4 = 22.5 MHz）
  ADC1：CR1=0（12 位）；CR2=0；SMPR2.SMP3=111（480 cycles）
        SQR1.L=0（1 次）；SQR3.SQ1=3（通道 3）
  ADC1->CR2 = ADON；等 tSTAB；清 SR；读 DR
        │
        ▼
  for (;;)
    CR2 |= SWSTART
    while (!EOC) { 超时？ }
    raw = DR（读 DR 清 EOC）
    adc_raw = raw；adc_mv = raw*3300/4095
    adc_min/adc_max；++adc_samples
    每 20000 次：翻转 LD1
        │
        └─ EOC 超时 → adc_error=1，LD1 灭，LD3 亮，WFI 死等
```

## 实现

| 文件 | 作用 |
|---|---|
| [`main.c`](main.c) | ADC1_IN3 单通道软件触发 + EOC 轮询 + mV 换算/统计；LD1 心跳 / LD3 错误 |
| [`CMakeLists.txt`](CMakeLists.txt) | target `exp009_adc_potentiometer`、烧录入口、`.map/.bin/.hex` 产物 |
| [`board_clock.{h,c}`](../../platform/stm32f446ze/clock/board_clock.c) | 平台时钟，009 不改动 |

数据布局：6 个 4 B 的 `volatile` 观测变量（`adc_raw` / `adc_mv` / `adc_min` / `adc_max` /
`adc_samples` / `adc_error`）+ 1 B 的 `clock_status`；没有数组、没有 DMA 缓冲。`.bss`
里的其余字节来自启动/库，和本实验的数据结构无关。

构建与烧录（E1 入口不变）：

```bash
cmake --preset stm32f446ze-debug
ninja -C build/debug flash_exp009_adc_potentiometer   # 构建 + 烧录 + verify + reset
```

固件占用（本机实测快照，Arm GNU Toolchain 15.3.Rel2）：

| 构建 | text | data | bss | RAM | ROM |
|---|---:|---:|---:|---:|---:|
| Debug `-Og -g3` | 2084 B | 4 B | 1596 B | 1600 B (1.22%) | 2088 B (0.40%) |
| Release `-O2` | 1836 B | 4 B | 1596 B | 1600 B (1.22%) | 1840 B (0.35%) |

链接期 4 条 nano.specs syscall 虚警同前。

## 验证与故障注入

**调试器 watch**

- `adc_raw` / `adc_mv` / `adc_min` / `adc_max` / `adc_samples` / `adc_error`；
- `clock_status`：LD3 亮且 `adc_error == 0` 时，看它是时钟失败的哪一步；
- `ADC123_COMMON->CCR`：ADCPRE = 01（22.5 MHz）；
- `ADC1->CR1` / `CR2` / `SMPR2` / `SQR1` / `SQR3`：12 位、单次、软件触发、480 cycles、
  序列长度 1、通道 3；
- `ADC1->DR`：0..4095，随电位器变化；
- EOC 是瞬态标志，读 DR 即清；主要看 `adc_samples` 增长和 `DR` 变化，不要指望随手 halt
  就正好停在 EOC=1。

**默认验收**

1. 烧录后 LD1 以约 1 Hz 闪烁、LD3 灭；`adc_error = 0`，`adc_samples` 持续增长。
2. 电位器从 GND 拧到 3.3 V：`adc_raw` 接近 0 → 接近 4095，`adc_mv` 接近 0 → 接近 3300，
   中点约 2048 / 1650；`adc_min` / `adc_max` 覆盖整个扫描范围。
3. 用万用表测 A0 抽头电压，与 `adc_mv` 对比：考虑 VDDA 公差和 ADC 精度，差值应在几十 mV 内。
4. 读寄存器：`ADC_CCR.ADCPRE=01`、`SMPR2.SMP3=111`、`SQR1.L=0`、`SQR3.SQ1=3`、
   `CR2.ADON=1 / CONT=0 / EOCS=0 / ALIGN=0 / EXTEN=00`。
5. 测速率：隔 1 s 读两次 `adc_samples`，差值约 4×10^4；LD1 心跳约 0.45 s 翻转一次。
6. 改 `ADC_HEARTBEAT_SAMPLES`（如 40000）重新烧录：心跳变慢，采样数值不变。

**故障注入**

- **短采样时间 + 高阻源**：`SMP3` 改 `000`（3 cycles），在电位器抽头与 A0 之间串 100 kΩ。
  采样电容来不及建立，`adc_raw` 明显偏离万用表电压（偏低或随上一个通道电压漂移）。
  改回 480 cycles 后恢复——这是“采样时间 vs 源阻抗”的现场。
- **PA3 不配模拟**：把 `GPIOA->MODER` 的 PA3 改回输入（`00`）。ADC 不再接到引脚，
  `adc_raw` 不再跟随电位器（接近 0 或漂移）。
- **通道改 0**：`SQR3.SQ1 = 0`。ADC 去采 PA0（本实验未驱动），`adc_raw` 变成浮空噪声，
  不再跟随 A0 的电位器。
- **左对齐**：`CR2.ALIGN = 1`。12 位结果进 bits 15:4，`adc_raw` 超过 4095（最高 65520），
  `adc_mv` 超过 3300（约 52800）——对齐位放错的典型现象。
- **6 位分辨率**：`CR1.RES = 11`。`adc_raw` 只有 0..63，`adc_mv` 约 0..50；
  `adc_raw` 看起来“很小”，但 ADC 本身没错，是刻度和公式不匹配。
- **序列长度改 2**：`SQR1.L = 1`。序列变成 ch3、ch0（SQ2 复位 0），DR 里是最后一次
  ch0 的结果，`adc_raw` 变成 PA0 的噪声。总转换时间 = (480+12) + (3+12) = 507 cycles
  ≈ 22.5 µs，**不是** 43.7 µs——第二次转换的通道 0 用复位值 SMP0=000（3 cycles）；
  只有两个通道都配成 480 cycles 才会接近翻倍。
- **ADON=0**：把 `ADC1->CR2 = ADC_CR2_ADON;` 改成 `ADC1->CR2 = 0U;`。SWSTART 不会启动
  转换，EOC 永不置位，`adc_sample_once()` 超时 → `adc_error=1`、LD1 灭、LD3 亮。
- **不要把 ADCPRE 改成 /2**：45 MHz 超过 datasheet 的 36 MHz 上限，属于超 spec 运行；
  它可能“看起来还能跑”，但精度/寿命没有保证，不是可解释的故障注入。
- **不要给 A0 接 5 V**：输入上限是 VDDA（3.3 V）；电位器两端只接 3.3 V / GND。

**延伸（不做）**：定时器触发 + DMA 环形缓冲（010）；EOC 中断；过采样/平均值；
VREFINT 反推 VDDA；模拟看门狗；注入通道；多通道扫描。

工程线：009 不新增工程设施，复用 E1 构建/烧录入口与 platform clock。

## 验收记录

⬜ 待补（用户上板自行验收后填写）。

已完成的验证：Debug / Release 双配置编译通过，编译 0 告警（`-Wall -Wextra -Wpedantic`），
产物尺寸见"实现"一节；关键寄存器位名/位域取值（ADCPRE、SMP3、SQR1.L、SQR3.SQ1、CR2、
EOCS 等）按 CMSIS 头文件与 RM0390 核对。未做：上板烧录、电位器扫描、故障注入——
均留待上板练习。

## 硬件连接

**009 只需要一块 NUCLEO-F446ZE + 一个 10 k 电位器 + 调试器，不接线到第二块板。**

- **A0（CN9 pin 1）= PA3 = ADC1_IN3**：电位器中间抽头接 A0。
- 电位器两端：一端接 **3.3 V**，另一端接 **GND**；不要接 5 V。
  3.3 V / GND 从 CN8 / CN9 的电源引脚取（以板子丝印为准）。
- 上电前用万用表确认抽头在 0..3.3 V 之间；上电后先用手拧到两端，看 `adc_raw` 是否
  接近 0 / 4095。
- **LD1（绿色，PB0）**：心跳，约 1 Hz；**LD3（红色，PB14）**：ADC/时钟错误；
  LD2（蓝色，PB7）本实验不用。
- **SWD 调试器**：`adc_*` 变量和 ADC 寄存器是本实验的主要观测手段；万用表可选，
  用来对比抽头电压与 `adc_mv`。
- 不需要 LA，也不需要第二块板。

## 依据

- RM0390 §13.3.1（ADC on/off、ADON）、§13.3.3（ADC clock：PCLK2 分频）、
  §13.3.4（通道选择）、§13.3.5（单次转换）、§13.3.7（时序/tSTAB）、
  §13.4（数据对齐）、§13.5（逐通道采样时间、Tconv = 采样 + 12 cycles）、
  §13.8.3（无 DMA/无 overrun 检测）、§13.13.3（ADC_CR2：无 CAL/RSTCAL）、
  §13.13.5（SMPR2）、§13.13.9/§13.13.11（SQR1/SQR3）、§13.13.14（DR）、
  §13.13.16（ADC_CCR：ADCPRE 编码）
- RM0390 §6（RCC：GPIOAEN 在 AHB1ENR，ADC1EN 在 APB2ENR）
- DS10693 §6.3.21 Table 74（fADC 最大 36 MHz、tSTAB 最大 3 µs、Rain 50 kΩ、CADC 4 pF）、
  Table 77（36 MHz 档静态精度 ±4/±7 LSB）
- UM1974 Table 18（NUCLEO-F446ZE：A0 = CN9 pin 1 = PA3 = ADC123_IN3）、
  SB12（VDDA/VREF+ 接 VDD）
- CMSIS `stm32f446xx.h`（ADC1 / ADC123_COMMON、ADCPRE、SMP3、SQR1/SQR3、CR2、SR、DR 位宏）
- 005/008 README（时钟失败契约、调试器观测/心跳/错误指示的写法）

[RM0390](../../docs/mcu/STM32F446/reference_manual/rm0390-stm32f446xx-advanced-armbased-32bit-mcus-stmicroelectronics.pdf) ·
[DS10693](../../docs/mcu/STM32F446/datasheet/stm32f446mc.pdf) ·
[UM1974](../../docs/board/NUCLEO-F446ZE/user_manual/um1974-stm32-nucleo144-boards-mb1137-stmicroelectronics.pdf) ·
[MB1137](../../docs/board/NUCLEO-F446ZE/schematic/MB1137.pdf)
