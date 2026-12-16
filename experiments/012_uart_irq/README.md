# 实验 012：uart 中断收发

> **前置：011（USART3/VCP、115200 8N1、字节回显与 '?' 状态契约）+ 004（NVIC/优先级）。**
> 012 新增的认知：**USART 中断向量、NVIC 使能与优先级、RXNEIE/TXEIE/TCIE、
> ISR 与主循环之间的交接、`__WFI()` 睡眠。**
> 011 让 CPU 在主循环里轮询 `USART3->SR`；012 把读/写 USART 的活交给
> `USART3_IRQHandler`，主循环在 `__WFI()` 里等事件。013 才会用 ring buffer
> 解除“单字节邮箱 / 单 TX job”的限制；014 再把搬运交给 DMA。

## 现象

黑盒行为规格：只描述外部可观察的行为，是写代码前的契约、烧录后的验收清单。

1. **初始态**：上电复位后 LD1 / LD2 / LD3 熄灭；`board_clock_init()` 成功后，
   平台的硬件层 `board_console_hw_init()` 配置 PD8/PD9（USART3_TX/RX，AF7）和
   115200 8N1；`USART3_IRQn` 优先级设为 1 并使能，`RXNEIE` 与 `PEIE` 打开，
   `TXEIE`/`TCIE` 平时关闭。LD1（绿色）常亮；串口终端（ST-Link VCP）显示横幅：
   `exp012: USART3 IRQ echo @115200 8N1; send '?' for stats`。
2. **中断接收**：每收到一个无硬件错误的字节，`USART3_IRQHandler` 读 `USART3->DR`
   并放进 **1 字节邮箱**；`uart_rx_bytes` 加 1，主循环被唤醒后取走该字节。
   如果邮箱已有未取走的字节，ISR 仍然必须读走 DR（否则硬件会置 ORE），
   新字节被丢弃并计入 `uart_rx_dropped`（软件丢弃，不覆盖邮箱里的旧字节）。
3. **中断回显**：主循环每处理一个字节，更新 `uart_last_byte`、翻转 LD2，
   启动一个 1 字节的 **TX job**（`TXEIE`）把该字节原样发回；主循环随后在 `__WFI()`
   中等到 `TC` 中断（`TCIE`）报告发送完成。横幅、回显和 STAT 行都由
   `USART3_IRQHandler` 写 `USART3->DR` 发出；主循环不轮询 TXE/RXNE。
4. **状态命令 '?'**：收到 0x3F 时先回显 '?'，随后用本地格式化函数（不使用
   printf/stdio）构造并发出一行状态：

   ```text
   STAT rx=<n> drop=<n> tx=<n> stat=<n> ORE=<n> FE=<n> NE=<n> PE=<n> err=0x<hex>
   ```

   状态行以 `\r\n` 开头和结尾，所以终端看到的是回显的 `?` 换行后再出现 STAT 行。
   `rx` = 进入邮箱的好字节数；`drop` = 因邮箱满被软件丢弃的好字节数；
   `tx` = TX ISR 已经写入 `USART3->DR` 的字节总数（横幅、回显、此前状态行），
   是**本次状态行发送之前**的快照，不包含这一行本身；`stat` = 已处理的 '?' 次数
   （自增后快照，所以第一次 '?' 显示 `stat=1`）；四个大写字段是硬件错误事件计数；
   `err` 是观察到的 `USART3->SR` 错误位累积掩码（PE=0x1、FE=0x2、NE=0x4、ORE=0x8）。
5. **硬件错误**：ISR 在 `SR` 中看到 ORE/FE/NE/PE 任一位 → 对应计数加 1，
   `uart_error_bits` 按位或入该标志，读 DR 丢弃当前字节并清 RXNE/错误标志，
   LD3（红色）点亮并保持；接收器继续运行。正常 115200 8N1 下四个计数恒为 0，
   LD3 熄灭。软件丢弃（`drop`）不是硬件错误：它不点亮 LD3，只增加 `drop`。
6. **CPU 睡眠**：主循环在“等 RX 字节”和“等一个 TX job 的 TC”时都执行 `__WFI()`；
   没有 `while (!(SR & RXNE))` / `while (!(SR & TXE))` 这样的轮询循环。
   调试器在空闲时暂停执行，PC 应停在 WFI 等待路径附近；收到字节或中断完成时
   USART3 中断把 CPU 唤醒。
7. **已知边界**：接收只有单字节邮箱，发送只有单个在途 job。主循环在处理一个
   字节的回显/状态行期间（睡着等待 TC），ISR 最多再收一个字节，之后的新字节
   进入 `drop`；如果中断被长时间屏蔽或被调试器 halt，接收器本身才会置 ORE，
   由 ISR 的错误分支计数。013 的 ring buffer 同时解决 RX 与 TX 的排队问题。
8. **时钟失败**：`board_clock_init()` 失败 → LD3 常亮，不初始化 console、不输出横幅，
   `clock_status` 给出失败步骤，主循环进入 `__WFI()` 死等（沿用 005–011 契约）。

第 1–4 条是正常路径；第 5 条是硬件错误路径；第 6 条是 CPU 睡眠态；第 7 条是已知限制；
第 8 条是时钟失败路径。

## 目的

核心一句话：**012 把 USART 从“CPU 盯着 SR”交给“中断驱动”：RXNE/ORE/FE/NE/PE 在
ISR 里处理，TXE/TC 驱动发送，主循环只在 `__WFI()` 里等事件，睡醒后做应用逻辑。**

```text
PC 终端 <--USB--> ST-Link VCP <--PD8/PD9--> USART3 (115200 8N1)
                                              |
                              +---------------+----------------+
                              |                                |
                     RXNE/ORE/FE/NE/PE                 TXE / TC
                              |                                |
                              v                                v
                   USART3_IRQHandler()               USART3_IRQHandler()
                   - 错误计数、丢弃当前字节            - 取下一个字节写 DR
                   - 好字节 -> 1 字节邮箱              - 最后一字节后 TXEIE->TCIE
                   - 置 rx_pending，唤醒主循环         - TC 清 tx_busy，唤醒主循环
                              |                                |
                              +--------------+-----------------+
                                             |
                                     主循环（WFI 睡眠）
                              wait_rx -> 取邮箱 -> 回显 TX job
                                     -> 若 '?' 构造 STAT -> TX job
```

### 对比 011：从“忙等”到“睡眠”

| 项 | 011 轮询 | 012 中断 |
|---|---|---|
| RX 由谁读 DR | 主循环轮询 SR/DR | `USART3_IRQHandler`（RXNEIE；ORE 也走 RXNEIE） |
| TX 由谁写 DR | `board_console_putc()` 轮询 TXE；printf `_write` | `USART3_IRQHandler`（TXEIE + TCIE） |
| CPU 空闲 | 100% 在 SR 上自旋 | `__WFI()` |
| 错误标志 | 主循环读 SR 后处理 | ISR 处理，`LD3` 在 ISR 里点亮 |
| 缓冲 | 只有硬件 RDR 一字节 | 1 字节软件邮箱 + 1 个在途 TX job |
| printf | 使用 newlib 重定向 | **不使用**，硬件层只有 UART 初始化和轮询 putc（未调用） |
| 下一个实验 | — | 013 ring buffer 解除单字节/单 job 限制 |

### 为什么 RXNEIE + PEIE，不打开 EIE

- **RXNEIE**：`RXNE` 和 `ORE` 共用这个使能位（RM0390 §25.5 Table 163）；接收字节或
  溢出都会进同一个 USART3 中断。FE/NE 在单缓冲模式下是和 RXNE 一起出现的，
  所以 RXNEIE 打开后 ISR 也能在读到字节的同时看到 FE/NE。
- **PEIE**：校验错误 `PE` 有自己的使能位（CR1.PEIE）；本实验是 8N1（PCE=0），
  正常永远不会产生 PE，打开它只是让错误路径完整。
- **EIE**：只用于 `DMAR=1` 的多缓冲/DMA 通信模式（CR3.EIE 的说明）；012 不用 DMA，
  所以 CR3.EIE 保持 0。不要把“所有错误都靠 EIE”当成 F4 的单缓冲行为。
- **一个向量**：RM0390 说所有这些事件共用 USART3 中断向量。ISR 顶部先看错误位，
  再看 RXNE，最后才处理 TXE/TC；一次 ISR 可能同时服务 RX 和 TX。
- **NVIC**：`USART3_IRQn` = 39，优先级设为 1；初始化期间先 `__disable_irq()`，
  配好 NVIC 和所有共享状态后再 `__enable_irq()`，避免中断在状态没准备好时进来。

### 为什么 TX 用 TXEIE + TCIE，且主循环等 TC

- **TXEIE**：`TXE=1` 表示 TDR 空，可以写下一个字节。横幅/STAT 可能有几十个字节，
  ISR 每次写一个字节，然后退出，等下一次 TXE 再写；主循环不需要知道中间过程。
- **TCIE**：写完最后一个字节时，TDR 空了但最后一帧可能还在移位寄存器里。
  TXE 不能证明“最后一帧已经出去”；`TC=1` 才是“发送完成”。
- **为什么等 TC 而不是 TXE**：012 只有单个 TX job，主循环要复用 `status_line`
  缓冲区，必须等这个 job 彻底结束才能安全覆盖它。等 TC 多花一个字符时间
  （约 86.9 µs），换来状态机简单、不会覆盖在途数据。013 有了 TX 缓冲/队列后
  可以改成更细的交接。
- **标志清除的坑**：`TC` 的清除序列是“读 SR，再写 DR”。ISR 如果一开始读到
  `TC=1`，随后写最后一个字节（这个写会清 TC），却仍拿**旧的** SR 值判断
  `TC`，就会误以为已完成。所以 ISR 在每次 TX 步骤前重新读 SR：写最后一个
  字节后先清 `TXEIE` 再开 `TCIE`，等真正的 TC 中断。
- **TXEIE 与 TCIE 互斥**：代码始终只开其中一个；最后一个字节入队后立刻
  `TXEIE=0, TCIE=1`，TC 中断里 `TCIE=0` 并清 `tx_busy`。这样不会多写一个字节，
  也不会有两个发送中断同时 pending。
- **为什么不用轮询 putc/printf**：`board_console_putc()` 和 `_write()` 都同步等 TXE；
  若同时启用 TXE 中断，两边会抢 `USART3->DR`/CR1。012 选择只走中断 TX，
  不链接 printf 层（见下）。

### 为什么只有一个字节邮箱和一个 TX job

- 这是刻意的“只加中断、不加缓冲”：先把 ISR 与主循环的交接（`rx_pending`、
  `rx_byte`、`tx_busy`）讲清楚。ISR 不阻塞、不 Sleep、不 printf、不等其他事件；
  只读寄存器、更新计数/标志、必要时点 LD3。
- 邮箱满时 ISR 仍要读 DR（清 RXNE），否则硬件会 ORE；它选择丢弃新字节并计数
  `uart_rx_dropped`。这和硬件 ORE（中断来不及读）是两件事：
  - `drop`：ISR 来得及读，但主循环还没取走旧字节（单字节邮箱满）；
  - `ORE`：CPU/ISR 没来得及读 DR，硬件覆盖/丢失数据。
- TX job 只有一个：主循环在发送期间必须等 `TC`，期间 ISR 仍会收字节（最多一字节
  进邮箱）。这不是高性能串口驱动，而是 013 之前的最小正确模型。

### 为什么 012 不用 printf，以及 console 的分层

- 011 的 `printf()` 走 newlib `_write()` → 轮询 `board_console_putc()`；那是**同步**发送，
  与 012 的 TX 中断互斥语义冲突。012 要展示的是中断 TX，因此完全绕开 stdio。
- 平台的 console 现在拆成两层：
  - `board_console_hw_init()`（`board_console.c`）：只做引脚/时钟/BRR/UE/TE/RE，
    不碰 stdio/堆；012 调用它。
  - `board_console_init()` + `_write()`（`board_console_stdio.c`）：硬件层 + stdout
    无缓冲 + printf 重定向；011 使用它。
- CMake 也分两个 INTERFACE 目标：`platform_stm32f446ze_console_hw`（012 链接）和
  `platform_stm32f446ze_console`（含 printf 层，011 链接）。012 的 ELF 里没有
  `printf`/`_write`/`malloc`/`_sbrk`，也不会把 newlib stdio 的 `_fstat/_isatty`
  告警带进来。
- 没有 `_write()` 的 LF→CRLF 转换后，012 自己用 `\r\n` 写横幅，状态行构造器也用
  显式 CRLF；这反而让“串口终端看到的是原始字节”这件事更直观。
- 状态行用手写的小函数（`line_append_str/u32/hex`）拼进 192 B 的静态缓冲区，
  无 printf、无 `snprintf`、无堆、无动态内存。字段顺序固定，便于串口助手 grep/对照。

### 共享状态与 WFI 细节

- 共享变量都是 `volatile`：ISR 写、主循环读（或反向）。Cortex-M4 上对齐的
  32 位读/写是原子的；但“字节 + pending 标志”是一个两步交接，所以主循环取邮箱时
  用一小段 PRIMASK 临界区（`__disable_irq()`/`__enable_irq()`）把两步合成原子操作。
- `uart_last_byte` 是主循环处理过的最后一个字节；`uart_rx_bytes` 是 ISR 接受进邮箱
  的字节数（可能比已处理的多一个，因为主循环正在处理前一个）。状态行在临界区
  里一次性快照全部计数，避免打印时数字“半新半旧”。
- **WFI 检查模式**：`检查 -> __disable_irq() -> 再检查 -> __WFI() -> __enable_irq()`；
  这样如果中断刚好在检查和 WFI 之间到达，`WFI` 不会错过唤醒而睡死（和 008/010 的
  半缓冲 WFI 写法同源）。在 `uart_tx_wait()` 里同样用它等 `tx_busy` 归零。
- ISR 和主循环都只操作 BSRR 来点/灭 LED，不对 ODR 做原子性被破坏的读改写。

### 错误路径

- 与 011 相同的原则：UART 错误可恢复，不会停止接收；本实验在 ISR 里清标志后继续。
  硬件错误丢弃当前字节，LD3 粘滞；软件 `drop` 不点亮 LD3。
- `ORE` 且 `RXNE=1` 时 RDR 里可能是上一条有效数据（RM0390 §25.4.3）；012 仍然选择丢弃，
  换取“错误期间不处理数据”的简单契约。更细的逐字节错误恢复留给以后。
- `PE` 在 8N1（PCE=0）下不会置位；`uart_pe_count` 仅为完整覆盖 SR 位图/未来开校验保留。
- 错误中断不是 EIE：ORE 走 RXNEIE，PE 走 PEIE，FE/NE 随 RXNE 进 ISR；CR3.EIE 保持 0。

## 关键寄存器与操作

| 寄存器/位 | 作用 | 本实验设置 |
|---|---|---|
| `RCC->AHB1ENR.GPIODEN` / `APB1ENR.USART3EN` | GPIOD/USART3 时钟 | 平台硬件层使能（与 011 同） |
| `GPIOD->MODER/AFR[1]` | PD8/PD9 复用 | `10` + AF7（USART3_TX/RX） |
| `USART3->BRR` | 波特率分频 | 391 = `0x187`（PCLK1=45 MHz，OVER8=0） |
| `USART3->CR1` | 使能与中断 | 空闲时 `UE=1,TE=1,RE=1,RXNEIE=1,PEIE=1`（`0x212C`）；`M=0,PCE=0,OVER8=0`；`TXEIE/TCIE` 由 TX job 动态开关 |
| `USART3->CR2` | 停止位/同步模式 | 0：1 stop、异步 |
| `USART3->CR3` | DMA/流控/错误中断 | 0：无 DMA/流控；`EIE=0`（仅 DMA 多缓冲才用） |
| `USART3->SR.RXNE` | 收到一个字节 | RXNEIE 使能；ISR 读 DR 清除 |
| `USART3->SR.ORE/FE/NE/PE` | 硬件错误标志 | ISR 检查/计数；读 SR 后读 DR 清除 |
| `USART3->SR.TXE` | TDR 空 | TXEIE 使能时 ISR 写下一个字节 |
| `USART3->SR.TC` | 最后一帧发送完成 | 最后一个字节入队后开 TCIE；ISR 清 TCIE |
| `USART3->DR` | 写 TDR / 读 RDR | ISR 写（TX）；ISR 读（RX）；主循环不直接碰 |
| `NVIC->ISER/ICPR/IP[39]` | USART3_IRQn=39 | 优先级 1；清 pending 后使能；初始化时屏蔽全局中断后配置 |
| `CR1.TXEIE` / `CR1.TCIE` | TX 中断使能 | 同一时刻只开一个：TXE 阶段开 TXEIE，最后字节后切 TCIE |
| `PRIMASK` / `__WFI()` | 临界区/睡眠 | 短临界区保护邮箱和计数快照；主循环/等 TX 完成时 WFI |

容易踩的坑：

- **ISR 里不能 printf/不能 WFI/不能等标志**：ISR 只做寄存器操作、计数、置标志；
  格式化与状态行缓冲区由主循环准备。011 的 printf 是同步轮询，和中断 TX 不能并存。
- **RXNEIE 同时覆盖 RXNE 和 ORE**（Table 163）；PE 用 PEIE；FE/NE 在单缓冲下随
  RXNE 出现；EIE 是给 `DMAR=1` 的，不是给本实验四个错误的“总开关”。
- **邮箱满时仍要读 DR**：否则硬件 RXNE 不清、下一字节会 ORE；012 读 DR 后把新字节
  计入 `drop`，不要覆盖邮箱里的旧字节。
- **TXE ≠ TC**：最后一个字节写入 DR 后 TXE 会先置位，但最后一帧还在移位寄存器；
  012 用 TCIE 等 TC，确保缓冲区/状态可复用。
- **TC 清除是 SR→DR**：ISR 顶部读 SR 后写 DR 会清 TC；不要拿顶部旧 SR 的 TC 判断
  最后一字节已经发完；TX 步骤前重新读 SR（本实验代码如此）。
- **TXEIE/TCIE 不要同时开**：同一时刻只让一个发送中断源有效，最后一个字节入队后
  `TXEIE=0, TCIE=1`；TC 中断里关 TCIE、清 `tx_busy`。
- **job 的缓冲生命周期**：`tx_ptr` 指向的 `status_line`/`echo_byte` 在 `tx_busy`
  清零前不能被主循环改写；因此主循环在 WFI 里等 TC 完成后再进入下一轮。
- **共享状态**：`rx_pending`/`rx_byte`/`tx_busy` 等用 `volatile`；邮箱的
  “拷贝 + 清 pending”用 PRIMASK 临界区；状态快照同时在临界区内完成。
- **WFI 不能和长期关中断一起用**：使用“关中断→检查→WFI→开中断”的窗口模式；
  若关着中断外面包 WFI 循环，ISR 永远不能运行，`tx_busy` 永远不会清零。
- **调试器 halt 会停 CPU/ISR**：此时 USART 外设仍在收，连着发 ≥2 字节会让硬件 ORE；
  这是注入 ORE 的方法，也会让“halt 时计数不涨”成为正常现象。
- **debug 时不要用 halt 看连续流**：halt 会让接收溢出；用断点/复位或在 PC 端放慢。
- **012 不链接 printf/stdio**：它只链接 `platform_stm32f446ze_console_hw`。
  不要调用 `board_console_putc()`/`printf()` 与中断 TX 同时使用——那会抢 TXE/DR。
- **8N1 无 PE**：`PCE=0` 时 PE 不会置位；PE 计数保留仅为完整性/以后开校验的对照。
  仅当改代码打开 PCE 并匹配终端时才可能观察 PE。
- **`drop` 不是错误**：它是单字节邮箱满的软件计数，不点 LD3；硬件 ORE 才点 LD3。
- **VCP 焊桥/终端**：同 011；默认 SB5/SB6/SB7/SB4 全 ON，PD8/PD9 同时连到 VCP 与
  morpho，不要同时外接 CH340/外部驱动器；终端本地回显关闭。
- **时钟基线**：BRR 由平台从 PCLK1=45 MHz 实时算出；改时钟树要重算。
- **中断优先级**：004 的 PRIORITY 知识；这里只有 USART3 一个中断，优先级 1。
  若以后加入 SysTick/DMA，要保证 USART3 的最坏 ISR 延迟仍小于一字节时间（约 87 µs）。

## 应用层流程图

```text
上电/复位
  board_clock_init() -> clock_status   （失败：LD3 亮，WFI 死等）
  GPIOB：PB0/PB7/PB14 输出，全灭
  __disable_irq()
  board_console_hw_init()               （PD8/PD9 AF7、USART3、BRR、UE/TE/RE）
  全部计数/标志清零；配置 NVIC(USART3_IRQn=39, priority=1)
  USART3->CR1 |= RXNEIE | PEIE；清 pending；NVIC 使能 USART3_IRQn
  __DSB(); __enable_irq()
  LD1 亮
  TX job(banner) → uart_tx_wait()       ← WFI，TXE/TC 中断喂字节并标完成
        │
        ▼
  for (;;)
    uart_wait_for_rx()                  ← WFI，直到 rx_pending != 0
    byte = uart_take_rx()               ← PRIMASK 内拷贝 + 清 rx_pending
    uart_last_byte = byte；LD2 翻转
    echo_byte = byte
    TX job(echo_byte, 1) → uart_tx_wait()
    byte == '?' ?
       → ++uart_stat_requests
       → 临界区快照计数 → 构造 status_line（显式 CRLF）
       → TX job(status_line, len) → uart_tx_wait()
        │
        └─ 回到 uart_wait_for_rx()
```

```text
USART3_IRQHandler()：
  sr = USART3->SR
  errors = sr & (PE|FE|NE|ORE)
  ├─ errors != 0
  │    对应 *_count++；uart_error_bits |= errors
  │    (void)USART3->DR         ← SR 已读；清 RXNE/错误；丢弃当前字节
  │    LD3 亮
  ├─ 否则 RXNE
  │    b = USART3->DR
  │    rx_pending == 0 ? rx_byte=b; rx_pending=1; uart_rx_bytes++
  │                     : uart_rx_dropped++      （邮箱满，读走丢弃）
  └─ TX
       TXEIE 有效且 SR.TXE → USART3->DR = *tx_ptr++; --tx_remaining;
                              ++uart_tx_bytes;
                              tx_remaining==0 ? 清 TXEIE、置 TCIE
       TCIE 有效且 SR.TC  → 清 TCIE；tx_busy=0（唤醒主循环）
```

## 实现

| 文件 | 作用 |
|---|---|
| [`main.c`](main.c) | 1 字节邮箱、单 TX job、USART3_IRQHandler、WFI 主循环、状态行构造 |
| [`CMakeLists.txt`](CMakeLists.txt) | target `exp012_uart_irq`、烧录入口、`.map/.bin/.hex` 产物 |
| [`board_console.h`](../../platform/stm32f446ze/console/board_console.h) | 硬件层/printf 层 API |
| [`board_console.c`](../../platform/stm32f446ze/console/board_console.c) | 012 链接的硬件层：PD8/PD9、USART3、BRR、轮询 putc（012 未调用） |
| [`board_console_stdio.c`](../../platform/stm32f446ze/console/board_console_stdio.c) | printf 层（011 使用；012 不链接） |
| [`platform CMakeLists.txt`](../../platform/stm32f446ze/CMakeLists.txt) | `_console_hw` 与 `_console` 两个 INTERFACE 目标 |
| [`board_clock.{h,c}`](../../platform/stm32f446ze/clock/board_clock.c) | 005 的平台时钟，012 不改动 |

数据布局（Debug 快照）：

- 10 个 4 B 观测计数：`uart_rx_bytes`、`uart_rx_dropped`、`uart_tx_bytes`、
  `uart_stat_requests`、`uart_last_byte`、`uart_ore_count`、`uart_fe_count`、
  `uart_ne_count`、`uart_pe_count`、`uart_error_bits`。
- 交接状态：`rx_pending` (4 B)、`rx_byte` (1 B)、`tx_ptr` (4 B)、`tx_remaining` (4 B)、
  `tx_busy` (4 B)、`echo_byte` (1 B)；`clock_status` (4 B)。
- 状态行静态缓冲 `status_line[192]`；横幅在常量区；没有用户堆、没有 stdio。

构建与烧录（E1 入口不变）：

```bash
cmake --preset stm32f446ze-debug
ninja -C build/debug flash_exp012_uart_irq   # 构建 + 烧录 + verify + reset
```

VS Code：F5 的 `experimentElf` 选择项已加入 `012 uart_irq`（见 `.vscode/launch.json`）。

固件占用（本机实测快照，Arm GNU Toolchain 15.3.Rel2）：

| 构建 | text | data | bss | RAM | ROM |
|---|---:|---:|---:|---:|---:|
| Debug `-Og -g3` | 3384 B | 4 B | 1828 B | 1832 B (1.40%) | 3388 B (0.65%) |
| Release `-O2` | 3936 B | 4 B | 1828 B | 1832 B (1.40%) | 3940 B (0.75%) |

- RAM = data + bss；ROM = text + data（本实验的 ROM 用量与链接器 `--print-memory-usage` 一致）。
- 012 不链接 printf/newlib stdio：Debug text 比 011（6776 B）少 3392 B（约 3.4 KB）；
  `.bss` 里仍有链接脚本保留的最小堆栈区 0x600 B。
- 链接期仍是与 001–010 相同的 4 条 nosys 基线虚警（`_close/_lseek/_read/_write`），
  没有 011 的 `_fstat/_isatty` 两条（因为没链接 stdio）；012 未调用 printf，也没有
  平台 console 的 `_write` 符号。

## 验证与故障注入

**默认验收**

1. **准备终端**：ST-Link USB 接电脑，设备管理器出现 `STMicroelectronics STLink Virtual COM Port (COMx)`；
   终端设 **115200、8N1、无流控、关闭本地回显**；先开终端再复位（B2）。
2. **初始态**：看到横幅 `exp012: USART3 IRQ echo @115200 8N1; send '?' for stats`；
   LD1 绿色常亮，LD2/LD3 熄灭；调试器 watch 计数全 0、`clock_status=0`。
   空闲时暂停调试器，PC 应停在 `__WFI()`（`uart_wait_for_rx` 内），而不是某个 SR 轮询循环。
3. **回显**：输入单个字符（例如 `a`、`0x00`、`0xFF`）：原样回显；LD2 翻转一次；
   `uart_rx_bytes` 和 `uart_tx_bytes` 增加（tx 还包含横幅等此前输出）；
   `uart_rx_dropped`/错误计数保持 0。
4. **状态命令**：复位后先发一个 `?`，终端应显示回显 `?`，CRLF 后出现：
   `STAT rx=1 drop=0 tx=60 stat=1 ORE=0 FE=0 NE=0 PE=0 err=0x0`
   （横幅 59 B + 回显的 `?` 1 B = 60；STAT 行本身不计入它自己打印的 tx 快照）。
   `uart_stat_requests` 为 1；STAT 字段语义见“现象”第 4 条。再发一个 `?`，
   `rx`/`stat` 递增，`tx` 增加（包含上一条 STAT 行和这次 echo）。
5. **寄存器**：读回以下状态：
   - `USART3->BRR = 0x187`；`CR2 = 0`；`CR3 = 0`；
   - 空闲时 `CR1 = 0x212C`（UE/TE/RE/RXNEIE/PEIE=1，TXEIE=TCIE=0）；
     发送期间 `CR1` 的 TXEIE/TCIE 恰有一个为 1；
   - `NVIC_SetPriority(USART3_IRQn, 1)` 生效、USART3 IRQ（39）已在 NVIC ISER 使能；
   - `SR.TXE=1`、`SR.TC=1`（空闲）、`RXNE=0`、错误位全 0。
6. **CPU 睡眠证明**：在 `uart_wait_for_rx()` 处下断点/暂停，确认 CPU 睡在 WFI；
   串口每来一字节，USART3 中断把它唤醒。与 011 对比：011 主循环永远有 SR 读操作，
   012 空闲时主循环不执行。
7. **TX job 内部**（调试器 watch）：发送横幅/STAT 时观察 `tx_remaining` 逐字节减少，
   `tx_ptr` 前进，`uart_tx_bytes` 增加；最后一个字节入队后 `TXEIE=0、TCIE=1`，
   TC 之后 `tx_busy=0`、`TCIE=0`。`rx_pending`/`tx_busy` 都应是 0/1 的瞬时标志。
8. **时钟失败**：临时让 HSE 不 ready（或改代码破坏某个时钟条件）复位：
   LD3 亮、无横幅、`clock_status` 指向失败步骤；恢复后正常。

**故障注入**

- **FE（帧错误）**：终端改到错误波特率（如 9600）输入若干字节 → ISR 读到 FE/可能 NE，
  `uart_fe_count`（及可能 `uart_ne_count`）增加，LD3 亮，字节丢弃且不回显；
  改回 115200 并复位后恢复。LD3 和计数粘滞到复位。
- **ORE（硬件溢出）**：让**CPU 停止执行**（调试器 halt 或临时关全局中断），同时用终端
  连续发 ≥2 个字节；USART 外设在 CPU 停住时仍接收，置 RXNE 再置 ORE。恢复 CPU 后
  USART3 中断进入错误分支，`uart_ore_count` 增加、LD3 亮；这说明 ORE 是“ISR 来不及读”
  的硬件事件，和单字节邮箱满的 `drop` 不同。
- **drop（软件丢弃）**：115200 下发送 `?` 后立刻粘贴/发送一长串字节。主循环处理 '?' 时
  在 WFI 中等待回显和 STAT 的 TX job（约几十到几百微秒～几毫秒），ISR 最多把后续
  一个字节放进邮箱，其余新字节都计入 `uart_rx_dropped`；不点 LD3。
  等终端安静后，再发 `?` 查看 `drop` 计数。这是 013 ring buffer 的直接动机。
- **NE（噪声）**：RX 线的毛刺；建议用外部信号/改焊桥注入，不要在 VCP 的 PD9 上硬驱动；
  011/012 只记录不滤除。
- **PE（校验错误）**：默认 8N1（PCE=0）不会产生 PE。若要验证，改代码打开 PCE 并匹配
  M/PS/终端设置（PEIE 已打开），观察 `uart_pe_count`；属于延伸，不是默认验收项。
- **验证状态行快照**：发送 '?' 期间继续输入，观察状态行中的数字与之后 '?' 的差异；
  快照语义是刻意的，不是丢数据。
- **不要做的注入**：不要把 PD8/PD9 短接到 5 V/外部强驱动；不要在默认焊桥下把 CH340
  并到 PD8/PD9；不要在 ISR 里调用 printf/WFI；不要在 TX job 未完成时改写其缓冲区；
  不要为了“看数据”长期 halt CPU（会制造 ORE）。

**延伸（不做）**：RX/TX ring buffer 与队列（013）、DMA 收发（014）、校验/9 位/2 stop、
RTS/CTS 流控、IDLE 检测、发送超时/重试、错误中断 EIE/DMA 多缓冲、低功耗 STOP 模式唤醒、
波特率动态修改、用 printf/事件驱动控制台统一中断 TX。

## 验收记录

⬜ 待补（用户上板自行验收后填写）。

已完成的验证：Debug / Release 双配置编译通过，编译 0 告警（`-Wall -Wextra -Wpedantic`），
本实验只链接 `platform_stm32f446ze_console_hw`，符号表无 `printf`/`_write`/`malloc`/`_sbrk`
（011 仍链接完整的 `platform_stm32f446ze_console`），产物尺寸见“实现”；USART3 中断向量
IRQ39 指向 `USART3_IRQHandler`（0x08000561，Thumb 位），`CR1` 位名/设置、
RXNEIE/PEIE/TXEIE/TCIE 语义、TC 清除序列与 RM0390 §25.5/Table 163 核对；
链接期 4 条 nosys 基线虚警与 001–010 一致。未做：上板烧录、终端回显/STAT 验收、
WFI 睡眠观测、ORE/FE/drop 故障注入——均留待上板练习。

## 硬件连接

**012 只需要一块 NUCLEO-F446ZE + 一根接 ST-LINK 的 USB 线；与 011 完全相同，不新增器件。**

- USB 接 ST-LINK 侧（不是 User USB OTG CN13）：供电 + SWD + VCP 共用。
- 串口终端：COMx = ST-Link VCP，115200 8N1、无流控、本地回显关闭。
- LED：LD1 绿色（PB0）= console ready；LD2 蓝色（PB7）= 主循环每处理一个字节翻转；
  LD3 红色（PB14）= 硬件 RX 错误（ORE/FE/NE/PE）出现后粘滞点亮（软件 drop 不亮）。
- USART3：PD8=TX、PD9=RX，AF7；默认 SB5/SB6 ON 接 ST-LINK，SB7/SB4 也 ON 同时引到
  ST morpho（可探 PD8；不要外接驱动）。换 CH340 前先按 UM1974 §7.9 处理焊桥。
- LA（可选）：CH0 → PD8（ST morpho），GND → 板 GND；看 8.68 µs/bit、10 bit≈86.9 µs 的帧；
  012 的空闲/发送时序与 011 相同，只是发送由 ISR 驱动。
- 调试器：同一 ST-LINK USB；watch `uart_*`、`USART3->SR/BRR/CR1`、`NVIC`、
  `rx_pending`、`tx_busy`、`tx_remaining`、`tx_ptr`。CPU 在 WFI 中，连接时若用
  `connect_assert_srst` 的 OpenOCD 配置，需按平台 README 的睡眠连接注意事项处理。

## 依据

- RM0390 §25.5 与 Table 163（USART 中断源与使能：RXNE/ORE→RXNEIE，PE→PEIE，
  FE/NE 仅多缓冲+DMA 模式走 EIE）、§25.4.2（TXE/TC 行为与发送完成）、
  §25.4.3（RXNE、ORE/FE/NE/PE、SR→DR 清除序列）、§25.6.1–25.6.6（SR/DR/BRR/CR1/CR2/CR3）
- PM0214 §3.11.12（WFI）、§4.3（NVIC）、§4.4.5（AIRCR/PRIGROUP）；Cortex-M4 Generic
  User Guide（WFI/wakeup）
- UM1974 §7.3、§7.9 与 Table 9/Table 12（ST-LINK VCP、USART3 PD8/PD9、焊桥）
- CMSIS `stm32f446xx.h`（`USART3_IRQn=39`、USART 位宏）、`core_cm4.h`（NVIC/WFI/PRIMASK 内建函数）
- 平台 [`board_console.h`](../../platform/stm32f446ze/console/board_console.h)（硬件层/printf 层接口）
- 011 README（VCP/115200/错误契约/console 模块）、004 README（NVIC/优先级）、010 README（WFI 检查模式）

[RM0390](../../docs/mcu/STM32F446/reference_manual/rm0390-stm32f446xx-advanced-armbased-32bit-mcus-stmicroelectronics.pdf) ·
[PM0214](../../docs/cortex_m/Cortex-M4/programming_manual/pm0214-stm32-cortexm4-mcus-and-mpus-programming-manual-stmicroelectronics.pdf) ·
[DUI0553](../../docs/cortex_m/Cortex-M4/generic_user_guide/DUI0553.pdf) ·
[UM1974](../../docs/board/NUCLEO-F446ZE/user_manual/um1974-stm32-nucleo144-boards-mb1137-stmicroelectronics.pdf) ·
[DS10693](../../docs/mcu/STM32F446/datasheet/stm32f446mc.pdf) ·
[stm32f446xx.h](../../third_party/STM32CubeF4/Drivers/CMSIS/Device/ST/STM32F4xx/Include/stm32f446xx.h)
