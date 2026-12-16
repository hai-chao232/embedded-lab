# 实验 011：uart 轮询收发

> **前置：004（NVIC 已学过，本实验不使用中断）；005 的时钟基线不变。**
> 011 新增的认知：**USART 帧格式、波特率分频、轮询 TX/RX（TXE/RXNE）、错误标志与清除序列。**
> 010 让 CPU 睡在 DMA 后面，011 故意让 CPU 在 `USART3->SR` 上忙等——先把“只靠轮询”的代价看清楚，
> 012 的 RXNE/TXE/TC 中断、013 的 ring buffer、014 的 DMA 才有对照。

## 现象

黑盒行为规格：只描述外部可观察的行为，是写代码前的契约、烧录后的验收清单。

1. **初始态**：上电复位后 LD1 / LD2 / LD3 熄灭；`board_clock_init()` 成功后
   `board_console_init()` 把 PD8/PD9 配成 USART3_TX/USART3_RX（AF7），115200 8N1、无流控，并使能 TX/RX。
   随后 LD1（绿色）常亮，串口终端（ST-Link VCP）输出一行启动横幅：
   `exp011: USART3 polling echo @115200 8N1; send '?' for stats`。
2. **轮询回显**：终端发送任意一个字节（0x00–0xFF）→ MCU 原样回显该字节；
   `uart_rx_bytes` 与 `uart_echo_bytes` 各加 1，`uart_last_byte` 更新为该字节，LD2（蓝色）翻转一次。
   回显路径：主循环读 `USART3->DR` → `board_console_putc()` 轮询 TXE → 写 `USART3->DR`。
3. **状态命令 '?'**：收到 0x3F（'?'）时先回显 '?'，随后 `printf()` 输出一行状态：
   `STAT rx=<n> echo=<n> stat=<n> ORE=<n> FE=<n> NE=<n> PE=<n> err=0x<hex>`；
   `uart_stat_requests` 加 1。`rx`/`echo` 只统计正常字节（不含横幅、状态行本身）；
   正常回显时两者始终相等。`err` 是观察到的 `USART3->SR` 错误位累积掩码：
   `PE=0x1`、`FE=0x2`、`NE=0x4`、`ORE=0x8`。
4. **无中断**：011 不打开 RXNEIE / TCIE / TXEIE / PEIE / IDLEIE，不配置 NVIC；
   CPU 在主循环中反复读 `USART3->SR`，空闲时也不睡眠（与 010 的 `__WFI()` 形成对照）。
5. **错误**：ORE（溢出）/ FE（帧错误）/ NE（噪声）/ PE（校验错误）任一被观察到 →
   对应的 `uart_*_count` 加 1，`uart_error_bits` 按位或入该标志，当前字节被丢弃
   （不进入 `rx`/`echo` 计数），读 SR 后再读 DR 清除 RXNE 与全部错误标志，LD3（红色）点亮并保持；
   主循环继续运行。正常 115200 8N1 下四个计数恒为 0，LD3 保持熄灭。
6. **已知边界**：接收只有 RDR 一个字节。打印 '?' 状态行（或调试器 halt）期间主循环不读 RX，
   对端继续发送时下一个字节会置 ORE；这是轮询 + 单字节接收缓冲的固有代价，正是 012/013 的动机。
7. **时钟失败**：`board_clock_init()` 失败 → LD3 常亮，不初始化 console、不输出横幅，
   `clock_status` 给出失败步骤，主循环进入 `__WFI()` 死等（沿用 005–010 的失败契约）。

第 1–4 条是正常路径；第 5 条是错误路径；第 6 条是已知限制；第 7 条是时钟失败路径。

## 目的

核心一句话：**011 用最直接的方式把 UART 摊开——CPU 亲自等 TXE 才写 DR、等 RXNE 才读 DR，
并亲眼看到 ORE/FE/NE/PE 这些平时被库藏起来的错误位。**

```text
PC 串口终端 --USB--> ST-Link VCP (虚拟串口)
                          |
                          +--- PD8: USART3_TX (AF7)  <-- MCU 发
                          +--- PD9: USART3_RX (AF7)  --> MCU 收
                          |
                    USART3 @ APB1 45 MHz, 115200 8N1
                          |
                 主循环：while (1) {
                     sr = USART3->SR;
                     有 ORE/FE/NE/PE ? 计数、清标志、LD3；
                     有 RXNE ? 读 DR → 回显 → 若为 '?' 打印 STAT；
                 }
```

010 的数据路径是“TIM3 定节拍 → DMA 搬样本 → CPU 批量处理并睡眠”；011 把 CPU 放回每一字节前面：
没有 DMA、没有中断、没有 FIFO，只有一个 RDR 字节。两者的对比就是 011–014 的主线：

| 实验 | 接收/发送归属 | CPU 状态 |
|---|---|---|
| 010 | ADC 定时器触发 + DMA 环形缓冲 | 半缓冲之间 `__WFI()` |
| **011** | **CPU 轮询 RXNE / TXE** | **主循环忙等** |
| 012 | RXNE + TXE/TC 中断收发 | 主循环可睡眠 |
| 013 | 中断 + ring buffer | 中断与主循环解耦 |
| 014 | DMA 收发 | CPU 只处理整块/事件 |

### 为什么是 USART3 / PD8 / PD9

- **板载虚拟串口**：NUCLEO-F446ZE 的 ST-LINK 把 USART3（PD8 TX、PD9 RX，AF7）接到虚拟串口
  （UM1974 §7.9、表 9、表 12）。默认 SB5/SB6 ON 把它接到 ST-LINK；SB7/SB4 默认也为 ON，
  所以 PD8/PD9 同时引到 ST morpho（便于 LA 探测）。不需要额外的 USB-TTL 就能在 PC 终端看到 TX/RX。
- **与 platform 规划一致**：[platform README](../../platform/stm32f446ze/README.md) 从一开始就把
  “printf 重定向到板载 ST-Link 虚拟串口（USART3，PD8/PD9）”留给 011。011 用同一条串口完成接收和回显，
  一个终端、一根 USB 线就能验收；CH340 仍可用在以后的其它 USART/焊桥配置上，但不是 011 的必需项。
- **不要同时外接 CH340**：默认焊桥下 PD8/PD9 已经连到 ST-LINK；再用外部 UART 直接并接会产生驱动冲突。
  若要改走 CH340，先按 UM1974 §7.9/表 9/表 12 处理焊桥，或换到另一个 USART（例如 Arduino D0/D1 的 USART6）。
- **USART3 在 APB1**：PCLK1 = 45 MHz（005 的时钟基线），所以 BRR 由 45 MHz 算出；不要误用 APB2 的 90 MHz。
- **AF7**：PD8/PD9 是 AF7（USART1/2/3/UART5/SPDIFRX 列），不是 AF8；DS10693 Table 11 可查。

### 为什么是 115200 8N1

- **帧格式**：8 位数据、无校验、1 停止位 = 1 start + 8 data（LSB first）+ 1 stop = 10 bit/字节。
  115200 baud 下约 **86.9 µs/字节**，连续吞吐约 11.5 kB/s；终端、CH340、ST-Link VCP 都支持这个标准速率。
- **BRR 计算**（RM0390 §25.4.4、§25.6.3；OVER8 = 0，16 倍过采样）：

  ```text
  USARTDIV = fCK / (16 × baud)
           = 45,000,000 / (16 × 115,200) = 24.4140625
  BRR      = round(USARTDIV × 16) = round(45,000,000 / 115,200)
           = round(390.625) = 391 = 0x187
  实际 baud = 45,000,000 / 391 ≈ 115,089.5  (-0.096 %)
  ```

  代码不写死 45 MHz：`board_clock_pclk1_hz()` 读回实际分频后按
  `(pclk1 + baud/2) / baud` 取整写入 BRR；同时用 `_Static_assert` 在编译期检查
  `BOARD_PCLK1_HZ` 下的 BRR 范围与 2 % 误差上限。把 `BOARD_CONSOLE_BAUD_HZ` 改成 9600
  （BRR = 4688）也满足约束，终端同步改速率即可。
- **16 倍过采样**：默认 OVER8 = 0；接收器在起始位和每位上取 3 个采样点做多数/确认（RM0390 §25.4.3），
  对时钟偏差有容忍度；不要为了“快”把 OVER8 打开——115200 离 45 MHz/16 的上限很远，不需要。
- **无校验/无流控**：8N1 是串口终端和调试口最通用的组合；校验（PCE）、9 位、2 停止位、
  RTS/CTS 都留作“延伸”，不把 011 变成协议大全。

### 为什么是轮询，以及它的代价

- **TXE 轮询**：`board_console_putc()` 等 `USART3->SR.TXE=1`（TDR 空）再写 `USART3->DR`；
  逐字节回显不需要等 `TC`（TC 是“最后一帧也移出去了”）。只有关 USART 或进低功耗前才必须等 TC
  （RM0390 §25.4.2 第 8 步）；本实验从不关闭 USART。
- **RXNE 轮询**：主循环等 `USART3->SR.RXNE=1` 再读 `USART3->DR`。RDR 只有一个字节，
  读走前下一个字节到达就会置 ORE（RM0390 §25.4.3）；回显/打印期间 CPU 不读 RX，所以会溢出。
- **CPU 占用**：空闲时主循环 100 % 在 `SR` 上自旋，没有 `__WFI()`。这不是“错”，而是 011 要建立的
  基准：012 用 RXNE/TXE/TC 中断后，主循环才能睡眠；013 用 ring buffer 后，打印与接收才能解耦。
- **`?` 状态行是故意会堵住接收的**：统计行约 80 字符，115200 下约 7 ms；这 7 ms 里对端再发 ≥2 个字节
  就会 ORE。验收与故障注入里会把这条变成可观察现象，而不是把它藏起来。

### 为什么错误不停止，LD3 常亮

- UART 的 ORE/FE/NE/PE 是可恢复的错误：清标志后接收器继续工作；不像 010 的 ADC/DMA 错误那样需要停外设。
  所以错误路径只累计计数/位掩码、点亮 LD3，然后继续轮询；正常通信可立即恢复，但 LD3 保持亮
  （粘滞），让“曾经发生过错误”在板上可见，直到复位。
- **清除序列**：先读 `USART_SR`，再读 `USART_DR`；这一步同时清 RXNE 和 ORE/FE/NE/PE
  （RM0390 §25.6.1/§25.4.3）。只读 DR、不先读 SR，不会按手册的清除序列清错误标志。
- **字节丢弃策略**：本实验在观察到任一错误位时把这次从 DR 读到的内容丢弃（不进入 `rx`/`echo` 计数）。
  手册指出 ORE 且 RXNE=1 时 RDR 里可能是上一条**有效**数据；011 选择丢弃它，换取“错误期间不处理数据”的
  简单契约；更精细的逐字节错误语义留给 012/013 的接收路径。
- **PE 在 8N1 下不会出现**：`PCE=0` 时接收器不做奇偶校验，PE 不会置位；`uart_pe_count` 保留在计数里
  是为了对齐 SR 位图/以后打开校验的对照，正常验收应保持 0。
- **IDLE 不是错误**：011 不使用 IDLE 中断，也不把 IDLE 当数据或错误处理；它不参与主循环分支。

### printf 重定向与固件开销

- 平台把 console 拆成两层（012 起复用硬件层）：`platform/stm32f446ze/console/board_console.{h,c}`
  的 `board_console_hw_init()` 配置 GPIOD/USART3/BRR 并打开 UE/TE/RE，`board_console_putc()` 轮询 TXE；
  `board_console_stdio.c` 的 `board_console_init()` 调硬件层并使 stdout 无缓冲，`_write()` 把
  `printf()` 重定向到 `board_console_putc()`，并把 `\n` 展开成 CRLF，方便串口终端。
- **stdout 无缓冲**：`board_console_init()` 里调用 `setvbuf(stdout, NULL, _IONBF, 0)`，
  避免 `__smakebuf_r()` 为 stdout 申请堆缓冲区（本工程没有为 malloc 提供 `_sbrk` 堆）。
  `printf()` 仍把 newlib 的 stdio/malloc 相关对象带入链接（`_sbrk` 是 nosys 的失败桩），
  但 `_IONBF` 路径不调用 malloc；这解释了体积增长和链接期 5 条 `_close/_fstat/_isatty/_lseek/_read`
  未实现告警（见“实现”和“验收记录”）。
- **只链接需要的实验**：CMake 目标分两层：`platform_stm32f446ze_console`（硬件层 + printf 层，011 链接）
  与 `platform_stm32f446ze_console_hw`（仅硬件层，012 链接）；001–010 两者都不链接，构建闭包不变。
- **代价可见**：Debug 下相比 010 增加约 4 KB text（见“实现”尺寸表）；这就是以后对 printf
  保持克制的直观数据。

## 关键寄存器与操作

| 寄存器/位 | 作用 | 本实验设置 |
|---|---|---|
| `RCC->AHB1ENR.GPIODEN` | GPIOD 时钟（AHB1） | 1 |
| `RCC->APB1ENR.USART3EN` | USART3 时钟（APB1，PCLK1 = 45 MHz） | 1 |
| `GPIOD->MODER[17:16]/[19:18]` | PD8/PD9 模式 | `10` = 复用功能 |
| `GPIOD->AFR[1][3:0]/[7:4]` | PD8/PD9 复用号 | `7` = AF7（USART3_TX/RX） |
| `GPIOD->OTYPER[8]/[9]` | TX/RX 输出类型 | 0 = 推挽 |
| `GPIOD->OSPEEDR` / `PUPDR` | 速度 / 上下拉 | 00 = 低速 / 无上下拉 |
| `USART3->BRR` | 波特率分频 | 391 = `0x187`（OVER8=0，16×） |
| `USART3->CR1` | 使能与帧格式 | `UE=1, TE=1, RE=1`（`0x200C`）；`M=0, PCE=0, OVER8=0`；所有中断使能为 0 |
| `USART3->CR2` | 停止位/同步模式 | 0：STOP=00（1 stop）、CLKEN=0（异步）、CPOL/CPHA=0 |
| `USART3->CR3` | DMA/流控/协议模式 | 0：无 DMA、无 CTS/RTS、无半双工/LIN/IrDA/智能卡 |
| `USART3->SR.TXE` | TDR 空，可写下一个字节 | 写 DR 前轮询等待（`board_console_putc`） |
| `USART3->SR.TC` | 最后一帧发送完成 | 本实验不等待；关 USART/进低功耗前才需要 |
| `USART3->SR.RXNE` | RDR 有字节可读 | 主循环轮询 |
| `USART3->SR.ORE/FE/NE/PE` | 溢出/帧错误/噪声/校验错误 | 主循环检查并计数；读 SR 后读 DR 清除 |
| `USART3->DR` | 写 = TDR，读 = RDR | 回显写；接收读；读 DR 清 RXNE（并配合前面的 SR 读清错误） |
| `NVIC` / USART3 IRQ | 中断 | 本实验不使用；`CR1` 的 TXEIE/TCIE/RXNEIE/PEIE/IDLEIE 全 0，NVIC 也不使能 |

容易踩的坑：

- **USART3 在 APB1**：PCLK1 = 45 MHz，不是 APB2 的 90 MHz；先 `board_clock_init()` 再算 BRR。
  改时钟树后所有 BRR 都要重算（代码从 `board_clock_pclk1_hz()` 实时取值）。
- **BRR 的两种编码**：OVER8=0 时 `BRR = round(fCK/baud)`，Mantissa 在 [15:4]、Fraction 在 [3:0]；
  OVER8=1 时 Fraction 只有 3 位且 bit3 必须为 0，公式变成 `fCK/(8×USARTDIV)`。011 固定 OVER8=0。
- **AFR 是半寄存器**：PD8/PD9 用 `GPIOD->AFR[1]`（PD8/PD9 的半区），不是 AFR[0]；AF7 不是 AF8。
- **PD8/PD9 同时连 VCP 和 morpho**：默认 SB5/SB6 与 SB7/SB4 都 ON。VCP 工作正常，
  但不要在 PD8/PD9 上再接外部 UART 驱动器；要改 CH340 先处理焊桥。
- **TXE ≠ TC**：TXE 只表示可以写下一个字节；最后字节还在移位寄存器时 TXE 已置位。
  要关 USART、关 TE 或睡眠前必须等 TC，否则可能截断最后一帧（RM0390 §25.4.2）。
- **清除错误需要 SR→DR 序列**：本实验在主循环里先读 SR 判断错误，再读 DR 清除；
  不要只写 DR 或只读 DR 就以为清了 ORE/FE/NE/PE。
- **RDR 只有一个字节**：不读走就收下一个字节会 ORE；`'?'` 打印期间就是天然注入点。
- **ORE 与 RXNE=1**：RDR 里可能是前一条有效数据；011 选择丢弃（见上）。013 的 ring buffer 会解决
  “数据还在但没人取”的问题，014 的 DMA 进一步把搬移交给外设。
- **PE 必须有 PCE=1 才可能出现**；8N1 下 `uart_pe_count` 应恒 0，不要误报“PE 坏了”。
- **轮询时不睡眠**：主循环没有 `__WFI()`；调试器 halt 时收不到数据。不要把这误认为串口 TX 坏；
  看 `uart_rx_bytes`/`uart_last_byte` 是否在恢复运行后变化。
- **终端本地回显要关**：MCU 已经回显，终端再本地回显会看到两遍；终端速率必须 115200 8N1、无流控。
- **横幅只发一次**：先开终端再复位（或复位后重开串口）才能看到；错过横幅不是固件失败。
- **printf 的代价**：newlib stdio 会让固件 +约 4 KB，并带入 malloc/_sbrk 相关对象；
  stdout 已设无缓冲避免实际调用 malloc。链接期的 5 条 syscall 告警不影响本实验的打印路径。
- **没有校验/流控/行缓冲**：011 只做字节回显；`?` 是单字节命令；013 才引入缓冲。

## 应用层流程图

```text
上电 / 复位
  board_clock_init() -> clock_status   （180 MHz, PCLK1 45 MHz, PCLK2 90 MHz）
  GPIOB：PB0(LD1)/PB7(LD2)/PB14(LD3) 输出，全部熄灭
  clock_status != OK ?
      → LD3 亮，WFI 死等（clock_status 指出失败步骤）
      │
      ▼
  board_console_init()
      GPIOD PD8/PD9 AF7；USART3EN；BRR=round(PCLK1/baud)=0x187；
      CR2=0；CR3=0；清 SR/DR；CR1=UE，再 TE|RE；
      setvbuf(stdout, NULL, _IONBF, 0)
  计数器清零
  LD1 亮（ready）
  printf("exp011: USART3 polling echo ...")        ← newlib → _write → TXE 轮询
      │
      ▼
  for (;;)
    sr = USART3->SR
    ├─ sr & (PE|FE|NE|ORE)
    │    → 对应计数++；uart_error_bits |= sr & mask
    │    → 读 USART3->DR（SR 已读；清 RXNE 与错误标志；当前字节丢弃）
    │    → LD3 亮；continue
    ├─ !(sr & RXNE) → continue（忙等）
    └─ RXNE
         byte = USART3->DR & 0xFF
         uart_rx_bytes++；uart_last_byte = byte
         LD2 翻转
         board_console_putc(byte)       ← TXE 轮询 → USART3->DR
         uart_echo_bytes++
         byte == '?' ?
             → uart_stat_requests++；printf("STAT ...")   ← 可能阻塞数 ms → 可能 ORE
```

平台 console 模块内部（011 的 TX 路径）：

```text
printf() ──newlib──> _write(fd, buf, len)
                         │  每个 '\n' 前先发 '\r'
                         ▼
                  board_console_putc(c)
                         │  while (!(USART3->SR & TXE)) {}
                         ▼
                  USART3->DR = c
```

## 实现

| 文件 | 作用 |
|---|---|
| [`main.c`](main.c) | 轮询 RX（SR/DR）、错误计数、LED、回显、'?' 状态行 |
| [`CMakeLists.txt`](CMakeLists.txt) | target `exp011_uart_polling`、烧录入口、`.map/.bin/.hex` 产物 |
| [`board_console.h`](../../platform/stm32f446ze/console/board_console.h) | USART3 console API 与 `BOARD_CONSOLE_BAUD_HZ` |
| [`board_console.c`](../../platform/stm32f446ze/console/board_console.c) | PD8/PD9 + USART3 115200 配置、TX 轮询（硬件层；012 也链接） |
| [`board_console_stdio.c`](../../platform/stm32f446ze/console/board_console_stdio.c) | `_write` printf 重定向 + stdout 无缓冲（011 使用） |
| [`platform CMakeLists.txt`](../../platform/stm32f446ze/CMakeLists.txt) | `_console`（printf 层）与 `_console_hw`（硬件层）两个 INTERFACE 目标 |
| [`board_clock.{h,c}`](../../platform/stm32f446ze/clock/board_clock.c) | 005 的平台时钟，011 不改动 |

数据布局：

- 9 个 4 B 观测变量：`uart_rx_bytes`、`uart_echo_bytes`、`uart_stat_requests`、`uart_last_byte`、
  `uart_ore_count`、`uart_fe_count`、`uart_ne_count`、`uart_pe_count`、`uart_error_bits`；`clock_status` 1 个 4 B。
- 没有用户数据缓冲区；接收只有 USART3 的 RDR 一个字节，这是 011 的刻意基线。
- `.bss` 还包含 newlib stdio 的内部数据、`._user_heap_stack` 的最小堆栈保留；本实验不分配堆。
- 向量表 + `.data` + newlib stdio 占用的 Flash/RAM 见下表。

构建与烧录（E1 入口不变）：

```bash
cmake --preset stm32f446ze-debug
ninja -C build/debug flash_exp011_uart_polling   # 构建 + 烧录 + verify + reset
```

VS Code：F5 的 `experimentElf` 选择项已加入 `011 uart_polling`（见 `.vscode/launch.json`）。

固件占用（本机实测快照，Arm GNU Toolchain 15.3.Rel2）：

| 构建 | text | data | bss | RAM | ROM |
|---|---:|---:|---:|---:|---:|
| Debug `-Og -g3` | 6776 B | 96 B | 1944 B | 2040 B (1.56%) | 6884 B (1.31%) |
| Release `-O2` | 6532 B | 96 B | 1944 B | 2040 B (1.56%) | 6640 B (1.27%) |

- RAM = data + bss；ROM 取链接器 `--print-memory-usage` 的结果（含 `.isr_vector` 后 12 B 的对齐填充）。
  `arm-none-eabi-size` 的 text+data 为 6872 B / 6628 B，正好少这 12 B。
- 与 010（Debug 2796 B text / 2800 B ROM）相比 text 增加约 4 KB，来源是 newlib `printf`/stdio；
  这就是把 printf 重定向到串口的直接体积代价。
- 链接期出现 5 条 nano.specs syscall 告警：`_close`、`_fstat`、`_isatty`、`_lseek`、`_read`
  （`_write` 已由平台 console 实现，不再告警）。`stdout` 被设为无缓冲，没有堆缓冲区分配；
  这几条是 newlib 在被链接时的未实现桩，本实验的 printf 输出路径不使用它们，属已知虚警。

## 验证与故障注入

**默认验收**

1. **准备终端**：ST-Link USB 线接电脑（既供电又提供 VCP/调试）；Windows 设备管理器确认出现
   `STMicroelectronics STLink Virtual COM Port (COMx)`。串口终端设为 **115200、8N1、无流控**，
   **关闭本地回显**，打开 COMx；先开终端再按复位键（B2）。
2. **初始态**：看到横幅 `exp011: USART3 polling echo @115200 8N1; send '?' for stats`；
   LD1 绿色常亮；LD2/LD3 熄灭；调试器 watch 9 个 `uart_*` 变量均为 0，`clock_status == 0`。
3. **回显**：在终端逐个输入 `hello`（以及 `0x00`、`0xFF` 等二进制字节，如果终端支持）；
   每个字节原样返回；`uart_rx_bytes` 与 `uart_echo_bytes` 随输入递增且相等；`uart_last_byte` 等于最后
   收到的字节；LD2 每收一个正常字节翻转一次。
4. **状态命令**：输入 `?`；看到回显的 `?` 后跟一行
   `STAT rx=... echo=... stat=... ORE=0 FE=0 NE=0 PE=0 err=0x0`；
   `uart_stat_requests` 加 1；`rx`/`echo` 包含这个 `?`（以及终端发送的回车/换行字节，若终端发送）。
5. **寄存器**：用调试器或 `openocd` 读回：
   - `RCC->AHB1ENR` bit3 GPIODEN = 1；`RCC->APB1ENR` bit18 USART3EN = 1；
   - `GPIOD->MODER` bit[17:16]/[19:18] = `10`；`GPIOD->AFR[1]` 低字节 `0x77`；`OTYPER` bit8/9 = 0；
   - `USART3->BRR = 0x187`；`USART3->CR1 = 0x200C`；`CR2 = 0`；`CR3 = 0`；
   - 空闲时 `SR.TXE=1`、`SR.RXNE=0`；错误位全 0；`CR1` 所有中断使能为 0。
6. **吞吐/时序（可选 LA）**：PD8 在 ST morpho 上默认可达（SB7 ON）；LA 探头接 PD8 与 GND，
   空闲为高，单字节帧为 start(低) + 8 数据位 + stop(高)，位宽约 8.68–8.69 µs（1/115200），
   一帧约 86.8–86.9 µs；发送 `?` 的状态行是一串连续的 10-bit 帧。不要用 LA 探头去驱动 PD8/PD9。
7. **错误恢复**：把终端波特率改成 9600（与 115200 不匹配）后输入若干字节：MCU 不(正确)回显，
   `uart_fe_count` 增加（可能伴随 `uart_ne_count`），`uart_error_bits` 含 0x2/0x4，LD3 亮；把终端改回 115200 后
   新输入的字节恢复正常回显，但 LD3 保持亮、计数保持（直到复位）。复位后回到 0/灭。
8. **时钟失败**：在调试器把 `board_clock_init()` 的某项条件破坏（或临时改代码让 HSE 不 ready），
   复位后 LD3 亮、无横幅，`clock_status` 停在对应枚举值；恢复代码后正常。

**故障注入**

- **ORE（溢出）**：
  - 终端 115200 下输入 `?` 后立刻粘贴/发送一长串字节（> 几十个）。状态行打印约 7 ms，
    其间 RDR 里的一个字节还没被读走，下一字节就会置 ORE；`uart_ore_count` 增加、LD3 亮。
    查 `STAT` 时注意：错误可能发生在状态行输出期间，所以看到的可能是旧计数；再发一次 `?` 复核。
  - 或让调试器 halt 主循环，用终端发 ≥2 个字节，再继续运行；恢复后主循环会看到 ORE。
  - ORE 路径会丢弃 RDR 里的字节（见“为什么错误不停止”），恢复后新字节可正常回显。
- **FE（帧错误）**：终端改到错误波特率（如 9600）或从终端发 Break；接收器把停止位/break 判成帧错误，
  `uart_fe_count` 增加；不是硬件损坏。
- **NE（噪声）**：RX 线上的毛刺；用 VCP 时不建议在 PD9 上外加干扰（会与 ST-LINK TX 冲突）。
  可以在断开 ST-LINK 后改焊桥用外部信号注入；011 只记录，不尝试滤除。
- **PE（校验错误）**：本实验 8N1 的 `PCE=0`，不会出现 PE；若要验证，先改代码打开奇偶校验
  （`CR1.PCE=1`，并按终端设置 `M`/`PS`；8 数据 + 校验需 `M=1`），再观察 `uart_pe_count`；这属于“延伸”，不是 011 默认验收项。
- **不使能 RX 读取（模拟 012 的前置反例）**：暂停主循环/加长状态行，观察计数冻结还是 ORE 增加；
  说明“CPU 不读 DR”与“DMA/中断没服务”在 UART 上是同一类后果。
- **不要做的注入**：不要把 PD8/PD9 短接到 5 V/外部强驱动（板子为 3.3 V）；
  不要在默认焊桥下把 CH340 并到 PD8/PD9；不要把 `CR1.UE` 在发送中途清零（会截断当前字节）。

**延伸（不做）**：RXNE/TXE/TC 中断（012）、ring buffer（013）、行缓冲/协议解析（以后）、DMA 收发（014）、
校验/9 位/2 停止位、RTS/CTS 硬件流控、IDLE 检测收包、波特率自适应、超时/看门狗、
`scanf`/stdio 输入、为 printf 提供堆实现、字长/过采样调优、CH340 外部 UART 与焊桥改接。

## 验收记录

⬜ 待补（用户上板自行验收后填写）。

已完成的验证：Debug / Release 双配置编译通过，编译 0 告警（`-Wall -Wextra -Wpedantic`），
产物尺寸见“实现”一节；`main.c`、`board_console.c`、`board_console_stdio.c` 中 BRR、
CR1/CR2/CR3、AF7、中断使能、错误清除序列与 CMSIS 头文件和 RM0390 核对；Debug 产物中
`_write` 来自 `board_console_stdio.c`，`printf` 大小代价与链接期 5 条 syscall 虚警已确认；
完整 `platform_stm32f446ze_console`（含 printf 层）只被 011 链接，012 只链接
`platform_stm32f446ze_console_hw`，001–010 的构建闭包未变。未做：上板烧录、串口终端交互、
`?` 状态行验收、错误注入、LA 测量——均留待上板练习。

## 硬件连接

**011 只需要一块 NUCLEO-F446ZE + 一根接 ST-LINK 的 USB 线；不需要第二块板、电位器、LA 或 CH340。**

- **USB 线接 ST-LINK 侧 USB 口**（不是 User USB OTG CN13）：供电 + SWD 调试 + ST-Link VCP 共用。
- **串口终端**：COMx = ST-Link VCP，115200、8N1、无流控、本地回显关闭。启动后终端会看到横幅。
- **LED**：LD1（绿色，PB0）= console ready（常亮）；
  LD2（蓝色，PB7）= 每收到一个正常字节翻转；LD3（红色，PB14）= 任一 RX 错误出现后常亮。
- **USART3 引脚**：PD8 = TX、PD9 = RX，AF7；默认 SB5/SB6 ON 接 ST-LINK；
  SB7/SB4 默认 ON，同时引到 ST morpho，可用 LA 探 PD8（TX）与 GND，但不要外接驱动。
- **改 CH340 时**：先按 UM1974 §7.9/表 9/表 12 核对并处理焊桥（表 9 给出了 VCP 与 morpho 两种路由的焊桥组合），
  或改用另一个 USART；**不要**把 CH340 的 TX/RX 直接并到仍接着 ST-LINK 的 PD8/PD9 上。
- **LA（可选）**：CH0 → PD8（ST morpho），GND → 板 GND；测 8.68 µs/bit、10 bit≈86.8 µs 的帧；
  这验证的是 MCU 的 TX，不是 VCP 内部的 USB 串口转换延迟。
- **调试器**：同一个 ST-LINK USB 口；进入 main 后可 watch `uart_*`、`USART3->SR/BRR/CR1/CR2/CR3`、
  `GPIOD->MODER/AFR[1]`；011 不使用 `__WFI()`（除时钟失败），不会出现 003/004 的睡眠连接问题。

## 依据

- RM0390 §25.4.1（字符帧格式）、§25.4.2（发送器：TXE/TC、idle frame、关 USART 前等 TC）、
  §25.4.3（接收器：RXNE、ORE/FE/NE/PE、SR→DR 清除序列、break 作 FE 处理）、
  §25.4.4（16×/8× 波特率与 USARTDIV 编码）、§25.5（USART 中断）、
  §25.6.1（SR 位）、§25.6.2（DR 读写）、§25.6.3（BRR：DIV_Mantissa/DIV_Fraction）、
  §25.6.4（CR1：UE/TE/RE/M/PCE/OVER8/中断使能）、§25.6.5（CR2：STOP/CLKEN/CPOL/CPHA）、
  §25.6.6（CR3：DMAR/CTS/RTS）
- DS10693 Table 11（AF7：PD8=USART3_TX，PD9=USART3_RX）
- UM1974 §7.3（ST-LINK VCP）、§7.9 与 Table 9/Table 12（USART3 PD8/PD9，SB4–SB7 焊桥与默认状态）
- CMSIS `stm32f446xx.h`（`USART_SR_*`、`USART_CR1_*`、`USART_CR2_*`、`USART_CR3_*`、`RCC_*`、`GPIO*` 位宏）
- 平台 [`board_clock.h`](../../platform/stm32f446ze/clock/board_clock.h)（PCLK1=45 MHz 时钟基线）
- 010 README（CPU 睡眠/DMA 对照）、008/009 README（错误路径与看门狗留白的先例）

[RM0390](../../docs/mcu/STM32F446/reference_manual/rm0390-stm32f446xx-advanced-armbased-32bit-mcus-stmicroelectronics.pdf) ·
[DS10693](../../docs/mcu/STM32F446/datasheet/stm32f446mc.pdf) ·
[UM1974](../../docs/board/NUCLEO-F446ZE/user_manual/um1974-stm32-nucleo144-boards-mb1137-stmicroelectronics.pdf) ·
[MB1137](../../docs/board/NUCLEO-F446ZE/schematic/MB1137.pdf) ·
[stm32f446xx.h](../../third_party/STM32CubeF4/Drivers/CMSIS/Device/ST/STM32F4xx/Include/stm32f446xx.h)
