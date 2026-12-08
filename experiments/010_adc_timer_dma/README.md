# 实验 010：adc + timer 触发 + 环形 DMA

> **前置：008（DMA 流 / LISR / LIFCR）+ 009（ADC1_IN3 / PA3 / ADCCLK 22.5 MHz）**；
> 005 的时钟基线不变；006 的定时器通道 / PWM 经验为 TIM3 打底。
> 010 新增的认知：**定时器触发 ADC、DMA 外设请求搬运、半缓冲生产者/消费者、CPU 睡眠**。
> 009 的“CPU 轮询每一次转换”到此结束；010 把节拍交给 TIM3，把搬运交给 DMA2。

## 现象

黑盒行为规格：只描述外部可观察的行为，是写代码前的契约、烧录后的验收清单。

1. **初始态**：上电复位后 LD1 / LD2 / LD3 熄灭；时钟、PA3 模拟、PA6 复用、ADC1、
   DMA2 Stream 0、TIM3 配置完成后，TIM3 开始产生 **10 kHz** 的 CC1 触发。
2. **触发**：TIM3_CH1（PA6 / Arduino D12）以 10 kHz、50% 占空比输出；每个上升沿
   同时是 ADC 的 CC1 触发沿。ADC1_IN3 每次触发转换一次（21.9 µs），转换完向
   DMA2 Stream 0 发一次请求。
3. **环形 DMA**：DMA2 Stream 0 Channel 0 把 ADC1->DR 的半字写入 `adc_buffer[256]`，
   循环覆盖；每 128 个样本（12.8 ms）产生 HT / TC 中断，LD2 在每个半缓冲翻转一次
   （约 39 Hz 方波）。
4. **CPU 半缓冲处理**：DMA ISR 只交接“哪一半完成了”；主循环在 `__WFI()` 等待，
   被 HT/TC 唤醒后处理刚完成的一半（min / max / sum / last），更新
   `adc_last` / `adc_avg` / `adc_mv` / `adc_min` / `adc_max` / `adc_blocks`；
   LD1 每 32 个半缓冲翻转一次（约 0.41 s，约 1.2 Hz 闪烁）。
5. **过载可见**：`adc_missed` 在半缓冲完成时 CPU 还在处理上一半（或上一半尚未处理）
   时递增；正常 10 kHz 下应保持 0。
6. **错误**：ADC 过载（OVR）或 DMA 总线/FIFO/直接模式错误 → `adc_error` 置位
   （位掩码：1 = OVR、2 = DMA，可同时），TIM3 和 DMA2 Stream 0 停止，LD1/LD2 熄灭、LD3 常亮，
   `dma_error_flags` 保存 DMA 错误快照。
7. **时钟失败**：`board_clock_init()` 失败 → LD3 常亮、外设不启动，`clock_status`
   给出失败步骤（沿用 005–009 契约）。

第 1–5 条是正常路径；第 6–7 条是失败路径。

## 目的

核心一句话：**010 把“等一次转换、搬一个样本”从 CPU 手里彻底拿走——定时器决定采样率，
DMA 把样本连续写进环形缓冲，CPU 只按半缓冲批量处理。**

009 的数据路径是“CPU 发 SWSTART → 轮询 EOC → 读 DR”，CPU 100% 忙等；010 换成：

```text
TIM3_CH1 (PA6, 10 kHz) --CC1--> ADC1_IN3 --DR--> DMA2 Stream0 Ch0 --> adc_buffer[256]
       |                                                                |
       +-- LA CH0 (D12)                                     HT/TC 每 128 样本
                                                                        |
                                                        CPU 处理刚完成的一半
                                                        （WFI 睡在另外 12.8 ms 里）
```

CPU 的活：初始化 → 睡 → 被 HT/TC 唤醒 → 处理 128 个样本 → 继续睡。
DMA 的活：每次 ADC 请求搬一个半字，128 次后 HT，256 次后 TC，然后循环。
定时器的活：每 100 µs 产生一个 CC1 边沿，决定采样率。

这就是“外设 paced、DMA moved、CPU batched”的三层分工；011 的 UART 打印和 013 的
ring buffer 都会复用这个“生产者/消费者”模型。

### 为什么是 TIM3_CH1 / PA6（D12）

- **ADC 的规则触发源正好有 TIM3_CC1**：RM0390 §13.6 的 `EXTSEL` 表里
  `0111` = Timer 3 CC1 event。TIM3 在 APB1，内核时钟 90 MHz，和 005–007 的时钟模型一致。
- **CC1 有引脚，TRGO 没有**：PA6 = TIM3_CH1（AF2）= Arduino D12，LA 可以直接探到
  **真正的触发沿**；如果选 TRGO，触发只在芯片内部，LA 只能看别的信号推断。
- **PWM mode 2 让“触发沿 = 引脚上升沿”**：PWM mode 2 在 `CNT >= CCR1` 时输出高，
  比较匹配（CC1 事件）正好是上升沿；LA 看到的 PA6 上升沿就是 ADC 的 CC1 触发沿
  （转换在几个 ADCCLK 的触发延迟后开始）。
- **为什么不是别的定时器**：TIM2 在 007 里做输入捕获（本实验是独立 target，但没必要
  换一个更绕的时钟源）；TIM4 在 ADC 触发表里只有 CC4，引脚不如 D12 方便；TIM5 的
  CC1/CC2/CC3 在 PA0/PA1/PA2 上；TIM1/TIM8 是高级定时器，要 MOE/BDTR/死区，违背
  单实验单认知点。TIM3_CH1 是“触发引脚 + 时钟模型 + 通用定时器”三者最省事的组合。
- **006 用了 TIM3_CH3 / PB0**：010 用的是同一个定时器的 CH1 / PA6，两个实验是不同
  target、不同引脚、不同通道，不冲突。

### 为什么是 DMA2 Stream 0 Channel 0

- **ADC1 的 DMA 请求就映射到 DMA2 Stream 0 Channel 0**（RM0390 Table 29；CubeF4 的
  `ADC_RegularConversion_DMA` 例程也是 `ADC1 + DMA2_Stream0 + DMA_CHANNEL_0`）。
  `CHSEL = 000`；**注意** CMSIS 的 `DMA_SxCR_CHSEL_0` 是 CHSEL 字段的 bit0
  （字段值 001 = 通道 1），不是“通道 0”。DMA1 没有 ADC1 请求，选错控制器/流/通道，
  ADC 的请求就没有流去服务。
- **16 位半字**：ADC1->DR 的低 16 位就是 12 位结果；`PSIZE = MSIZE = 01`（half-word），
  `PINC = 0`、`MINC = 1`，直接模式（PSIZE = MSIZE，无 packing）。用 16 位而不是 32 位
  是刻意的：一个样本 2 B，256 个样本 512 B；HAL 例程用 word 是把整个 32 位 DR 搬走，
  是另一种合法选择，但对 12 位数据来说浪费一半 RAM。
- **循环 + HT/TC**：`CIRC = 1`、`HTIE = 1`、`TCIE = 1`；128 个样本后 HT，256 个后 TC，
  然后 NDTR 自动重装、地址回到缓冲区开头。
- **DDS = 1**：ADC_CR2 的 DMA disable selection；置 1 后，NDTR 到 0 之后 ADC 仍继续
  发请求（循环 DMA 需要）；如果 DDS = 0，第一轮 256 个样本后请求就停，随后 ADC
  继续转换却没人读 DR，最终 OVR。
- **错误中断**：`TEIE / DMEIE / FEIE` 全开。`PAR = &ADC1->DR`，`M0AR = adc_buffer`，
  `NDTR = 256`；`FCR = FEIE`（直接模式，不设 FIFO 阈值）。

### 为什么 10 kHz、256、128

- **10 kHz**：009 的 480 cycles @ 22.5 MHz = 21.9 µs/次，上限约 45.7 kSPS；10 kHz 留了
  4.5 倍余量，LA 上 100 µs 一个周期很好量。010 要展示的是“路径”，不是把 ADC 拉到极限；
  100 kHz 用来演示“转换期间的触发被忽略”，OVR 则用停 DMA 注入（见故障注入）。
- **256 个样本（512 B）**：半缓冲 128 个样本 = **12.8 ms**，CPU 处理 128 个样本只需要
  几 µs，余量巨大；全缓冲 25.6 ms 对观察/LED 又太长。256 是“延迟、RAM、中断频率”的
  折中，也是 2 的幂，索引简单。
- **78.125 个半缓冲/s**：LD2 每半翻转一次 → 39 Hz 方波；LD1 每 32 个半翻转一次 →
  0.41 s / 次（约 1.2 Hz 闪烁）。这两个频率都可以在 LA 上直接量。
- **可改**：`ARR = 199` → 5 kHz（半缓冲 25.6 ms）；`ARR = 49` → 20 kHz；`ARR = 9` →
  100 kHz（转换期间的多余触发被忽略，实际转换率被钳在 45.7 kSPS 以下，不会 OVR）。
  `ADC_BUFFER_SIZE = 128` → 半缓冲 64 样本 / 6.4 ms。改完重编译即可。

### 为什么半缓冲 + WFI

- **生产者/消费者**：DMA 写一半时，CPU 处理刚完成的另一半；HT/TC 是“这一半稳定了”
  的硬件边界。全缓冲只在 TC 处理，延迟翻倍；每样本中断则是 10 kHz 中断风暴，违背
  “让 DMA 批量化”的初衷。
- **CPU 睡眠**：主循环在 `__WFI()` 等待，HT/TC 中断把它唤醒；处理完继续睡。正常负载
  远小于 1%，和 009 的 100% 轮询形成对照。
- **诊断**：`half_ready` / `completed_half` / `processing` / `adc_missed` 把
  “CPU 有没有跟上”变成可观察量；`adc_missed > 0` 就是“半缓冲完成时 CPU 还在忙”。
- **掩码 WFI**：`check → __disable_irq() → 再 check → WFI → __enable_irq()`，避免
  “检查为 0 后被中断打断、WFI 睡死”的丢唤醒窗口（和 008 的写法同源）。

### 为什么 OVRIE + DMA 错误中断

- **ADC OVR**：`DMA = 1` 时 overrun 检测使能；如果下一次转换完成时 DR 还没被 DMA 读走，
  OVR 置位、DMA 请求被阻塞。010 打开 `ADC_CR1.OVRIE`，用 **ADC_IRQn（18）** 捕获，
  清 OVR、停 TIM3/DMA、LD3；`adc_error` 的 bit0 置位。正常 10 kHz 不会发生；停 DMA
  或让请求无人服务才会发生。单纯提高触发率只会让转换期间的多余触发被忽略，不会 OVR。
- **DMA 错误**：`TEIF / DMEIF / FEIF` 走 **DMA2_Stream0_IRQn（56）**；停 TIM3/DMA、
  LD3；`adc_error` 的 bit1 置位，`dma_error_flags` 保留快照。把 `M0AR` 指到 CCM 就能看到 TEIF。
- **触发源丢失不报错**：如果 TIM3 被停掉，HT/TC 不再来，`adc_blocks` 冻结，但没有任何
  中断/错误——主循环会一直睡。这是“没有时间基准的 DMA 路径”的天然边界；生产系统要加
  watchdog/TIM7 超时。010 的 README 把它明确列为“延伸”，不假装已经处理。

### 没有软件校准

- F446 的 ADC_CR2 没有 CAL / RSTCAL 位（RM0390 §13.13.3），和 009 一样；代码只等
  tSTAB（DS10693 最大 3 µs）。ADC 的精度按 datasheet 36 MHz 档参考；10 kHz 远低于上限。

### 三层认知增量

- **外设/寄存器层**：三套外设的“触发—转换—搬运”链。
  - **TIM3**：`PSC / ARR / CCR1` 定 10 kHz；`CCMR1.OC1M = 111`（PWM mode 2）+
    `OC1PE`；`CCER.CC1E`；`EGR.UG` 装载；`CR1.CEN` 启动；`DIER = 0`（定时器自己
    不中断）；PA6 = AF2。
  - **ADC1**：`CR2` 的 `EXTEN = 01`、`EXTSEL = 0111`、`DMA = 1`、`DDS = 1`、
    `ADON = 1`、`CONT = 0`、`EOCS = 0`；`CR1.OVRIE = 1`；`SMPR2.SMP3 = 111`；
    `SQR1.L = 0`、`SQR3.SQ1 = 3`。
  - **DMA2 Stream0**：`CHSEL = 000`、`DIR = 00`、`PINC = 0`、`MINC = 1`、
    `PSIZE = MSIZE = 01`、`CIRC = 1`、`HTIE / TCIE / TEIE / DMEIE = 1`；
    `PAR / M0AR / NDTR`；`FCR = FEIE`；`LISR / LIFCR` 的 W1C。
  - **NVIC**：ADC_IRQn = 18、DMA2_Stream0_IRQn = 56，优先级都是 1。
- **架构层**：DMA 是第二个总线主机。
  - 008 的 DMA 是 mem2mem（CPU 写 EN 就开始）；010 是**外设请求**驱动：ADC 每次
    转换发一个请求，DMA 才搬一个样本；DMA 不决定采样率，TIM3 决定。
  - CPU 不再“拥有”每个样本：它只拥有**半缓冲**；数据在 SRAM 里由 DMA 写、CPU 读，
    两者用 HT/TC 的时序边界解耦。
  - ADC 的取数方式在 009（轮询）/010（DMA 批量）里形成对照；EOC 中断是延伸，
    012 的 UART 中断是另一条外设线。
- **时钟/物理层**：
  - TIM3CLK = 90 MHz → PSC 89 → 1 MHz → ARR 99 → 10 kHz；CC1 在 50 µs 处匹配。
  - ADCCLK = PCLK2 / 4 = 22.5 MHz；Tconv = 480 + 12 = 492 cycles ≈ 21.9 µs。
  - 10 kHz 下每 100 µs 一次转换，21.9 µs 忙、78.1 µs 空闲；DMA 20 kB/s。
  - 半缓冲 12.8 ms；LD2 39 Hz；LD1 2.44 Hz 翻转。
  - VDDA/VREF+ = 3.3 V 标称；mV 换算和 009 相同。

## 关键寄存器与操作

| 寄存器/位 | 作用 | 本实验设置 |
|---|---|---|
| `RCC->AHB1ENR.GPIOAEN/GPIOBEN/DMA2EN` | GPIO / DMA2 时钟（AHB1） | 1 |
| `RCC->APB1ENR.TIM3EN` | TIM3 时钟（APB1） | 1 |
| `RCC->APB2ENR.ADC1EN` | ADC1 时钟（APB2） | 1 |
| `ADC123_COMMON->CCR.ADCPRE` | ADCCLK 分频 | `01` = PCLK2/4 = 22.5 MHz |
| `GPIOA->MODER.MODER3` | PA3 模拟 | `11` |
| `GPIOA->MODER.MODER6` | PA6 复用 | `10` |
| `GPIOA->AFR[0].AFR6` | PA6 复用功能 | AF2 = TIM3_CH1 |
| `GPIOB->MODER` | PB0 / PB7 / PB14 输出 | 01 / 01 / 01 |
| `TIM3->PSC / ARR / CCR1` | 10 kHz、50% | 89 / 99 / 50 |
| `TIM3->CCMR1` | CH1 PWM mode 2 + 预装载 | `OC1M=111`、`OC1PE=1` |
| `TIM3->CCER` | CH1 输出使能 | `CC1E=1`，高有效 |
| `TIM3->CR1` | 启动 | `CEN=1`（main 最后置位） |
| `TIM3->EGR` | 装载 PSC/ARR/CCR1 | `UG=1` |
| `ADC1->CR1` | 12 位 + 过载中断 | `OVRIE=1`，RES=00，扫描关 |
| `ADC1->CR2.EXTEN` | 外部触发极性 | `01` 上升沿 |
| `ADC1->CR2.EXTSEL` | 触发源 | `0111` = TIM3_CC1 |
| `ADC1->CR2.DMA / DDS` | DMA 请求 / 循环保持 | 1 / 1 |
| `ADC1->CR2.ADON / CONT / EOCS / ALIGN` | 上电 / 单次 / EOC 时机 / 对齐 | 1 / 0 / 0 / 0 |
| `ADC1->SMPR2.SMP3` | 通道 3 采样时间 | `111` = 480 cycles |
| `ADC1->SQR1.L / SQR3.SQ1` | 序列长度 / 通道 | 0（1 次） / 3 |
| `ADC1->SR.OVR` | 过载标志 | OVRIE 中断里清 |
| `DMA2_Stream0->PAR` | 外设地址 | `(uint32_t)&ADC1->DR` |
| `DMA2_Stream0->M0AR` | 内存地址 | `(uint32_t)adc_buffer` |
| `DMA2_Stream0->NDTR` | 半字数量 | 256 |
| `DMA2_Stream0->CR` | 流配置 | CHSEL=000、DIR=00、MINC=1、PINC=0、PSIZE=MSIZE=01、CIRC=1、HTIE/TCIE/TEIE/DMEIE=1 |
| `DMA2_Stream0->FCR` | FIFO 错误中断 | `FEIE=1`（直接模式） |
| `DMA2->LISR / LIFCR` | HT/TC/错误标志 / W1C | 读 LISR，写 LIFCR |
| `NVIC` | 两个中断 | ADC_IRQn=18、DMA2_Stream0_IRQn=56，优先级 1 |

容易踩的坑：

- **ADC1 的 DMA 请求是 DMA2 Stream 0 Channel 0**：不是 DMA1、不是别的流/通道；
  `CHSEL = 000`。注意 CMSIS 的 `DMA_SxCR_CHSEL_0` 是 CHSEL 字段的 bit0
  （字段值 001 = 通道 1），不是“通道 0”；通道 0 必须让整个字段为 0。选错不会报错，
  只会“ADC 转换、没人搬、最后 OVR”。
- **16 位半字**：`PSIZE = MSIZE = 01`，`PINC = 0`，`MINC = 1`；ADC->DR 的低 16 位
  是结果。用 32 位 word 也能工作（HAL 例程就这样），但本实验用半字省一半 RAM。
- **`CIRC = 1` 和 `DDS = 1` 缺一不可**：只开 CIRC、DDS=0，第一轮 256 个样本后 ADC
  不再发请求；只开 DDS、CIRC=0，NDTR 到 0 后流停。两者一起才是“无限环形”。
- **ADC `DMA = 1` 才产生请求**；`EOCS = 0` + `DMA = 1` 时 OVR 检测是开的；10 kHz
  不会 OVR。OVR 发生在 DR 没被读走的场景（停 DMA、DDS=0、请求无人服务）；单纯提高
  触发率只会让转换期间的多余触发被忽略，不会 OVR。`OVRIE = 1` 让真正的 OVR 变成
  可见的 LD3，而不是静默丢数据。
- **TIM3_CC1 触发**：`EXTSEL = 0111`、`EXTEN = 01`；`CC1M = 111`（PWM mode 2）让
  PA6 在比较匹配处上升；`CC1E = 1` 才有引脚输出。PA6 必须是 AF2，不是 GPIO。
- **PA6 只是监视脚**：即使把 PA6 改回 GPIO，TIM3 的 CC1 事件仍在内部产生，ADC 仍会
  被触发；LA 看不到而已。不要把“LA 没波形”误判成“ADC 没触发”。
- **TIM3 自己不开中断**：`DIER = 0`；`CC1IF / UIF` 只是状态位，ADC 触发和 DMA 都不依赖
  它们；init 清一次 SR 即可，运行中不用反复清。
- **TIM3 时钟是 90 MHz**：PSC 89 / ARR 99 才是 10 kHz；换时钟树要重算。代码用
  `_Static_assert(BOARD_APB1_TIMER_HZ == 90000000U)` 把平台时钟钉住。
- **HT/TC 标志是 W1C**：写 `DMA2->LIFCR`，不是写 LISR；清错寄存器会反复进中断。
- **半缓冲协议**：DMA ISR 只写 `completed_half` / `half_ready`；主循环在关中断下
  取走并清 `half_ready`，再置 `processing`。`adc_missed` 是“CPU 迟到了”的诊断，
  不是错误；正常应恒 0。
- **缓冲区必须在 SRAM1**：CCM（0x10000000）DMA 够不到；把 `M0AR` 指到 CCM 会 TEIF。
- **触发源丢失不报错**：停 TIM3 后没有 HT/TC，`adc_blocks` 冻结、主循环睡死；
  010 不做超时恢复（见“延伸”）。
- **没有软件校准**：F446 没有 CAL/RSTCAL；不要照抄 F3 的校准代码。
- **LD2 是示波器监视**：39 Hz 人眼看是微亮/闪烁，不是“坏了”；LA 看 PB7 才是正解。
- **GPIO 只用 BSRR**：LD2 的半缓冲翻转走“读 ODR 判状态 + BSRR 写回”，不做
  `ODR ^=` 的整端口读改写；BSRR 原子、只影响目标位（005–008 的惯例）。

## 应用层流程图

```text
前置：board_clock_init() → 180 MHz / PCLK2 90 MHz / APB1 timer 90 MHz
      （失败：LD3 常亮 + WFI 死等）

初始化：
  GPIOB：PB0（LD1 心跳）/ PB7（LD2 半缓冲监视）/ PB14（LD3 错误）输出，熄灭
  GPIOA：PA3 模拟；PA6 AF2（TIM3_CH1，D12 监视）
  RCC：GPIOA/GPIOB/DMA2EN；TIM3EN；ADC1EN；回读
  ADC123_COMMON->CCR：ADCPRE = 01（PCLK2/4 = 22.5 MHz）
  ADC1：CR1=OVRIE（12 位）；CR2=0；SMPR2.SMP3=111；SQR1.L=0；SQR3.SQ1=3
        CR2 = ADON | DMA | DDS | EXTEN=01 | EXTSEL=0111
        等 tSTAB；清 SR；读 DR；NVIC ADC_IRQn
  DMA2 Stream0：EN=0；清标志；PAR=&DR；M0AR=buffer；NDTR=256
        CR = MINC | PSIZE=MSIZE=01 | CIRC | HTIE | TCIE | TEIE | DMEIE
             （CHSEL=000，通道 0；不要写 DMA_SxCR_CHSEL_0）
        FCR = FEIE；NVIC DMA2_Stream0_IRQn
  TIM3：PSC=89；ARR=99；CCR1=50；CCMR1=PWM2+OC1PE；CCER=CC1E；EGR=UG；SR=0；CEN=0
        │
        ▼
  __DSB(); __enable_irq()
  DMA2_Stream0->CR |= EN          ← 先让 DMA 准备好
  TIM3->CR1 |= CEN                ← 再让触发开始
        │
        ▼
  for (;;)
    if (adc_error) → LD3，WFI
    __disable_irq(); if (!half_ready) __WFI(); __enable_irq()
    if (half_ready)
       __disable_irq(); half=completed_half; half_ready=0; processing=1; __enable_irq()
       process_half(half)          ← 128 个样本的 min/max/sum/last
       __disable_irq(); processing=0; __enable_irq()
        │
        └─ HT/TC ISR：清标志；completed_half=0/1；half_ready=1；LD2 翻转
           ADC OVR / DMA 错误 ISR：adc_error bit0/bit1 置位；停 TIM3/DMA；LD3
```

## 实现

| 文件 | 作用 |
|---|---|
| [`main.c`](main.c) | TIM3_CC1 10 kHz 触发 + ADC1_IN3 + DMA2 Stream0 环形 256 半字 + 半缓冲处理 |
| [`CMakeLists.txt`](CMakeLists.txt) | target `exp010_adc_timer_dma`、烧录入口、`.map/.bin/.hex` 产物 |
| [`board_clock.{h,c}`](../../platform/stm32f446ze/clock/board_clock.c) | 平台时钟，010 不改动 |

数据布局：`adc_buffer[256]`（`uint16_t`，512 B，`.bss`）由 DMA 写、CPU 读；9 个 4 B
观测变量（`adc_last / adc_avg / adc_mv / adc_min / adc_max / adc_blocks / adc_missed /
adc_error / dma_error_flags`）；3 个 4 B 半缓冲交接量（`half_ready / completed_half /
processing`）；1 B 的 `clock_status`。`.bss` 的其余字节来自启动/库。

构建与烧录（E1 入口不变）：

```bash
cmake --preset stm32f446ze-debug
ninja -C build/debug flash_exp010_adc_timer_dma   # 构建 + 烧录 + verify + reset
```

固件占用（本机实测快照，Arm GNU Toolchain 15.3.Rel2）：

| 构建 | text | data | bss | RAM | ROM |
|---|---:|---:|---:|---:|---:|
| Debug `-Og -g3` | 2796 B | 4 B | 2132 B | 2136 B (1.63%) | 2800 B (0.53%) |
| Release `-O2` | 2520 B | 4 B | 2132 B | 2136 B (1.63%) | 2524 B (0.48%) |

链接期 4 条 nano.specs syscall 虚警同前。

## 验证与故障注入

**调试器 watch**

- `adc_last` / `adc_avg` / `adc_mv` / `adc_min` / `adc_max` / `adc_blocks` /
  `adc_missed` / `adc_error` / `dma_error_flags`；
- `half_ready` / `completed_half` / `processing`；
- `adc_buffer[]`：刚完成的一半应跟随电位器；另一半正在被 DMA 改写；
- `clock_status`：LD3 亮且 `adc_error == 0` 时，看时钟失败在哪一步；
- `ADC123_COMMON->CCR`：ADCPRE = 01；
- `ADC1->CR1`：OVRIE=1、RES=00；`ADC1->CR2`：ADON=1、DMA=1、DDS=1、
  EXTEN=01、EXTSEL=0111、CONT=0、EOCS=0、ALIGN=0；
- `ADC1->SMPR2`：SMP3=111；`SQR1`：L=0；`SQR3`：SQ1=3；
- `DMA2_Stream0->CR`：CHSEL=000、MINC=1、PINC=0、PSIZE=MSIZE=01、CIRC=1、
  HTIE=1、TCIE=1；`NDTR` 在 256→1 间循环（TC 后重装）；`PAR=0x4001204C`；`M0AR=adc_buffer`；
- `TIM3->PSC / ARR / CCR1 / CCMR1 / CCER / CR1`：89 / 99 / 50 / OC1M=111 / CC1E=1 /
  CEN=1；`CNT` 在 0..99 循环。

**LA（逻辑分析仪）**

- **CH0 → D12 / PA6**：10 kHz、50% 方波；上升沿 = ADC 的 CC1 触发沿。
- **CH1 → PB7 / LD2**：39 Hz 方波；每 12.8 ms 翻转一次（半缓冲节拍）。
- **CH2 → PB0 / LD1**（可选）：2.44 Hz 翻转（每 32 个半缓冲，约 0.41 s）。
- **GND**：与开发板共地。时基建议 CH0 用 20 µs/div、CH1 用 5 ms/div。

**默认验收**

1. 烧录后 LD1 以约 1.2 Hz 闪烁、LD2 微亮（39 Hz）、LD3 灭；`adc_error = 0`、
   `adc_missed = 0`，`adc_blocks` 每秒增加约 78。
2. 电位器从 GND 拧到 3.3 V：`adc_last` / `adc_avg` 接近 0 → 接近 4095，
   `adc_mv` 接近 0 → 接近 3300，中点约 2048 / 1650；`adc_min` / `adc_max` 覆盖全范围。
3. LA 量 PA6：10 kHz ± 少量误差，占空比约 50%；PB7：约 39 Hz；PB0：约 2.44 Hz。
4. 读寄存器：上面的 watch 列表逐项对照；`DMA2_Stream0->NDTR` 应循环，`PAR` 指向
   ADC1->DR，`M0AR` 指向 `adc_buffer`。
5. 缓冲检查：在 HT/TC 附近 halt，读 `adc_buffer` 的已完成半；`completed_half` 指出
   哪一半是刚完成的；`adc_blocks` 随每次处理递增；`adc_missed` 保持 0。
6. 改速率：`TIM3->ARR = 199`（5 kHz）重新编译/复位；PA6 变 5 kHz，半缓冲 25.6 ms，
   `adc_blocks` 约 39/s，仍无错误。再改回 99。
7. 改缓冲：`ADC_BUFFER_SIZE = 128`（半 64），PA6 仍 10 kHz，半缓冲 6.4 ms，
   `adc_blocks` 约 156/s，LD2 约 78 Hz；仍无错误。再改回 256。
8. CPU 睡眠：在 main 停在 `__WFI()` 时 halt，确认 `adc_blocks` 在 DMA ISR 里继续增长；
   CPU 不在轮询。这是 010 相对 009 的核心现象。

**故障注入**

- **停 TIM3**（`TIM3->CR1 &= ~CEN`）：没有触发，`adc_blocks` 冻结，`adc_error = 0`，
  主循环停在 WFI；HT/TC 不再来。这是“触发源丢失”，010 不自动检测（见“延伸”）。
- **改错 EXTSEL**：把 `ADC1->CR2.EXTSEL` 改成 `0110`（TIM2_TRGO，但 TIM2 没启动）；
  没有触发，现象同上；说明“触发源必须真的有事件”。
- **ADC OVR**：先停 TIM3 和 DMA 流，再只重启 TIM3（DMA 流保持 `EN=0`）。ADC 继续按
  10 kHz 转换，但 DMA 请求没人服务、DR 不被读走；下一次转换完成即 OVR，
  `adc_error` 的 bit0 置位、LD3 亮、TIM3/DMA 停。注意：单纯提高触发率不会 OVR，
  见下一条。
- **触发被忽略（不是 OVR）**：把 `ARR` 改成 9（100 kHz）重新启动，DMA 保持正常。
  PA6 仍是 100 kHz，但一次转换要 21.9 µs；转换期间到达的触发被 ADC 直接忽略，
  不会排队，DR 仍被 DMA 及时读走，所以 **不会 OVR**。实际转换率由 21.9 µs 的
  转换时间和触发相位决定（100 kHz 下大约每 3 个触发接受 1 个，约 33 kSPS，
  上限 45.7 kSPS）；`adc_blocks` 的增速会明显高于 78/s，但 `adc_error` 保持 0。
  这条演示“触发是边沿事件，不是队列”。
- **DMA TEIF**：先停 TIM3 和 DMA 流，把 `M0AR` 指到 CCM（`0x10000000`）或非法地址，
  再启动 DMA、重启 TIM3。DMA 写总线错误 → TEIF；`adc_error` 的 bit1 置位、
  `dma_error_flags` 非 0、LD3 亮。
- **CPU 太慢**：在 `process_half()` 里加约 20 ms 忙等（>12.8 ms 半周期）。HT/TC 仍来，
  但 CPU 还在处理上一半，`adc_missed` 递增；DMA 会覆盖，数据不再保证。去掉忙等恢复。
- **DDS = 0**：停 TIM3/DMA，清 `ADC_CR2.DDS`，重启。第一轮 256 个样本后 ADC 不再发
  请求；继续转换却没人读 DR，OVR → `adc_error = 1`、LD3。说明 DDS 对循环 DMA 的必要性。
- **CHSEL 改 1**：停 TIM3/DMA，用调试器把 `DMA2_Stream0->CR` 的 CHSEL 字段置 001
  （等价于写 CMSIS 的 `DMA_SxCR_CHSEL_0`），再启动。DMA2 Stream0 的 channel 1
  不是 ADC1；ADC 请求没有流服务，DR 没人读，
  OVR → `adc_error` 的 bit0。说明“流/通道映射”不是玄学。
  （若改代码里的 `ADC1_DMA_CHANNEL`，`_Static_assert` 会先拦住这个故意的错误。）
- **ADC DMA = 0**：停 TIM3/DMA，清 `ADC_CR2.DMA`，重启。ADC 转换但无 DMA 请求；
  `EOCS=0` 时 overrun 检测关闭，所以既不搬也不报错，`adc_blocks` 冻结——静默丢数据，
  比 OVR 更危险，这也是 010 要打开 DMA/OVR 的理由。
- **PA6 改 GPIO**：ADC 仍会被内部 CC1 触发（LA 看不到 PA6）；证明“引脚只是监视，
  触发是 CC1 事件”。不要因此误判 ADC 没工作。
- **不要把 ADCPRE 改成 /2**：45 MHz 超过 datasheet 的 36 MHz 上限，超 spec，不是
  可解释的故障注入。
- **不要给 A0 接 5 V**：ADC 输入上限是 VDDA（3.3 V）。

**延伸（不做）**：触发丢失超时（TIM7/SysTick watchdog）；DMA 双缓冲模式（DBM/M1AR）；
FIFO/burst 调优；多通道扫描 + DMA；过采样/平均；UART 流式输出（011/014）；
OVR/TEIF 后的自动恢复（重新初始化 ADC/DMA）；DWT 统计 CPU 负载。

## 验收记录

⬜ 待补（用户上板自行验收后填写）。

已完成的验证：Debug / Release 双配置编译通过，编译 0 告警（`-Wall -Wextra -Wpedantic`），
产物尺寸见"实现"一节；关键寄存器位名/位域取值（DMA CHSEL/CIRC/HTIE/TCIE、ADC DMA/DDS/
EXTEN/EXTSEL、TIM3 OC1M/CC1E 等）按 CMSIS 头文件与 RM0390 核对。本次修订修正了初稿中
`DMA_SxCR_CHSEL_0` 的误用（该宏是 CHSEL 的 bit0 = 通道 1；ADC1 是通道 0）以及
"100 kHz 触发会 OVR"的错误预期（实际是转换期间的多余触发被忽略）。未做：上板烧录、
LA 测量、故障注入——均留待上板练习。

## 硬件连接

**010 只需要一块 NUCLEO-F446ZE + 一个 10 k 电位器 + LA（可选但推荐）+ 调试器，不需要第二块板。**

- **A0（CN9 pin 1）= PA3 = ADC1_IN3**：电位器中间抽头接 A0；两端接 3.3 V / GND。
- **LA CH0 → D12 / PA6**：10 kHz 触发监视；**CH1 → PB7 / LD2**：半缓冲节拍
  （39 Hz）；**CH2 → PB0 / LD1**（可选）：心跳（2.44 Hz）；**GND** 共地。
  D12 在 Arduino 排针上；PB7/PB0 也可以在 Zio 排针上探。
- **LD1（绿色，PB0）**：心跳，约 1.2 Hz；**LD2（蓝色，PB7）**：39 Hz 半缓冲监视
  （人眼微亮，主要给 LA）；**LD3（红色，PB14）**：ADC/DMA/时钟错误。
- **SWD 调试器**：`adc_*`、`adc_buffer`、DMA/ADC/TIM 寄存器是主要观测手段；
  LA 用来验证 10 kHz 触发和 12.8 ms 半缓冲节拍。
- 不需要第二块板；电位器接线与 009 相同。

## 依据

- RM0390 §9.3.9（循环模式）、§9.3.18（流配置顺序）、§9.4（DMA 中断：HT/TC/TE/DME/FE）、
  §9.5.3（LIFCR）、§9.5.5（SxCR）、§9.5.6（NDTR）、§9.5.7（PAR）、§9.5.8（M0AR）、
  §9.5.10（SxFCR）、Table 29（DMA2 request mapping：ADC1 = Stream0 Ch0）
- RM0390 §13.3.3（ADCCLK）、§13.3.4（通道）、§13.3.5（单次转换）、§13.5（采样时间）、
  §13.6（外部触发与 EXTSEL=0111 TIM3_CC1）、§13.8.1（DMA/OVR）、§13.13.1（SR）、
  §13.13.2（CR1：OVRIE）、§13.13.3（CR2：DMA/DDS/EXTEN/EXTSEL）、
  §13.13.5（SMPR2）、§13.13.9/§13.13.11（SQR1/SQR3）、§13.13.16（ADC_CCR：ADCPRE）
- RM0390 §17.3.9（PWM mode）、§17.4.7（CCMR1）、§17.4.9（CCER）、
  §17.4.11/§17.4.12（PSC/ARR）、§17.4.14（CCR1）、§17.4.6（EGR）、§17.4.1（CR1）
- DS10693 Table 74（fADC 最大 36 MHz、tSTAB 最大 3 µs、Rain 50 kΩ、CADC 4 pF）、
  Table 77（36 MHz 档静态精度 ±4/±7 LSB）、Table 10/11（PA6 = TIM3_CH1 AF2）
- UM1974 Table 18（NUCLEO-F446ZE：A0 = CN9 pin 1 = PA3 = ADC123_IN3；
  D12 = PA6）
- CMSIS `stm32f446xx.h`（DMA / ADC / TIM / NVIC 位宏与 IRQ 号）
- STM32CubeF4 `ADC_RegularConversion_DMA` 例程（`ADCx = ADC1`、
  `ADCx_DMA_STREAM = DMA2_Stream0`、`ADCx_DMA_CHANNEL = DMA_CHANNEL_0`）
- 008/009 README（DMA 流/标志写法、ADC1_IN3/ADCCLK/时钟失败契约）

[RM0390](../../docs/mcu/STM32F446/reference_manual/rm0390-stm32f446xx-advanced-armbased-32bit-mcus-stmicroelectronics.pdf) ·
[DS10693](../../docs/mcu/STM32F446/datasheet/stm32f446mc.pdf) ·
[UM1974](../../docs/board/NUCLEO-F446ZE/user_manual/um1974-stm32-nucleo144-boards-mb1137-stmicroelectronics.pdf) ·
[ADC_RegularConversion_DMA 例程](../../third_party/STM32CubeF4/Projects/STM32446E_EVAL/Examples/ADC/ADC_RegularConversion_DMA/Inc/main.h)
