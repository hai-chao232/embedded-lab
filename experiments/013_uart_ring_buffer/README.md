# 实验 013：uart ring buffer

> **前置：012（USART3 中断收发、NVIC、WFI、硬件错误处理）+ 011（UART 统计/回显契约）。**
> 013 新增的认知：**生产者/消费者环形缓冲、单生产者/单消费者（SPSC）无锁队列、
> 中断与主循环解耦、缓冲满时的背压与丢弃语义。**
> 011 用主循环轮询，012 用单字节邮箱 + 单 TX job，013 用 `common/fifo` 给 RX/TX 各加一个环；
> 014 再把搬运交给 DMA。`common/` 按 [README_1](../../README_1.md) 的约定，在 013 首次落地 `fifo`。

## 现象

黑盒行为规格：只描述外部可观察的行为，是写代码前的契约、烧录后的验收清单。

1. **初始态**：上电复位后 LD1 / LD2 / LD3 熄灭；`board_clock_init()` 成功后，
   平台的硬件层 `board_console_hw_init()` 配置 PD8/PD9（USART3_TX/RX，AF7）和 115200 8N1；
   软件初始化 RX FIFO（128 B）和 TX FIFO（256 B），NVIC 打开 `USART3_IRQn`（优先级 1）、
   `RXNEIE` 与 `PEIE`，`TXEIE`/`TCIE` 初始关闭。LD1（绿色）常亮；
   串口终端（ST-Link VCP）显示横幅：
   `exp013: USART3 ring buffer echo @115200 8N1; send '?' for stats`。
   横幅本身也被放进 TX FIFO，由 TXE 中断逐字节发出。
2. **接收缓冲**：ISR 每收到一个无硬件错误的字节，读 `USART3->DR` 并 `fifo_push(rx_fifo)`；
   成功后 `uart_rx_bytes` 加 1，主循环从 RX FIFO 按自己的节奏取走处理。
   如果 RX FIFO 已满，ISR 仍然必须读走 DR（否则硬件会置 ORE），新字节被丢弃并计入
   `uart_rx_dropped`；FIFO 里的旧字节保留。
3. **发送缓冲**：主循环把回显字节或完整的 '?' 响应 `fifo_push(tx_fifo)`，随后只负责
   打开 `TXEIE` 就返回；TXE 中断每次从 TX FIFO 取一个字节写 `USART3->DR`。
   TX FIFO 排空时 ISR 自动关闭 `TXEIE`，避免 TXE=1 触发中断风暴。主循环不为每个字节
   等待 TC；USART 一直保持使能，所以 013 不再使用 `TCIE`。
4. **缓冲满 / 背压**：如果 TX FIFO 已满，主循环在 `uart_tx_write()` 里临时进入 `__WFI()`，
   等 TXE 中断腾出空间再继续写入；它不忙等，也不丢弃要发送的字节。等待期间 RX 中断
   仍然把新收到的字节存进 RX FIFO（直到 RX FIFO 也满）。因此：
   - **TX 满**：反压主循环（等待），不丢 TX 数据；
   - **RX 满**：无法反压对端（没有流控），新字节软件丢弃并计入 `uart_rx_dropped`。
5. **状态命令 '?'**：主循环把该命令作为一次响应整体入队：
   先回显 '?'，再用 `\r\n` 换行，随后输出状态行：
   ```text
   STAT rx=<n> drop=<n> tx=<n> stat=<n> rxq=<n> txq=<n> ORE=<n> FE=<n> NE=<n> PE=<n> err=0x<hex>
   ```
   完整响应是 `?` + `\r\n` + 上面这一行 + `\r\n`，作为一个连续块进入 TX FIFO，
   所以终端看到的是回显的 `?` 换行后再出现 STAT 行。
   字段快照（在本次响应入队之前取得，见“实现”）：
   - `rx` = 进入 RX FIFO 的好字节数；`drop` = RX FIFO 满而被软件丢弃的好字节数；
   - `tx` = TX ISR 已写入 `USART3->DR` 的字节总数（横幅、回显、此前状态行）；
   - `stat` = 已构造的 '?' 响应数（自增后快照，第一次 '?' 显示 1）；
   - `rxq` = 当前 RX FIFO 占用字节数；`txq` = 当前 TX FIFO 占用字节数；
   - `ORE/FE/NE/PE` = 硬件错误事件计数；`err` = 观察到的 SR 错误位累积掩码
     （PE=0x1、FE=0x2、NE=0x4、ORE=0x8）。
   `tx`/`txq` 不包含这次响应；响应开头的回显 '?' 也在本次响应里。
6. **CPU 睡眠**：主循环在“等 RX FIFO 非空”和“TX FIFO 满、等 TXE 腾空间”时执行 `__WFI()`；
   没有 `while (!(SR & RXNE))` / `while (!(SR & TXE))` 轮询循环。
   处理一批 RX 字节时，主循环重复取字节并入队输出，不必等输出真正发完。
7. **硬件错误**：ISR 在 SR 中看到 ORE/FE/NE/PE 任一位 → 对应计数加 1，`uart_error_bits` 累积，
   读 DR 丢弃当前字节并清 RXNE/错误标志，LD3（红色）点亮并保持；接收器继续运行。
   正常 115200 8N1 下四个计数恒为 0，LD3 熄灭。软件 `drop` 不点亮 LD3。
8. **时钟失败**：`board_clock_init()` 失败 → LD3 常亮，不初始化 console、不输出横幅，
   `clock_status` 给出失败步骤，主循环进入 `__WFI()` 死等（沿用 005–012 契约）。

第 1–6 条是正常路径；第 7 条是硬件错误路径；第 8 条是时钟失败路径。

## 目的

核心一句话：**013 把 012 的“单字节邮箱 + 单 TX job”换成两条环形缓冲：RX 由 ISR 生产、
主循环消费；TX 由主循环生产、ISR 消费。只要缓冲没满，收发两侧互不等待；缓冲满时，
RX 侧丢弃并计数，TX 侧让主循环睡眠等待（背压），而不是忙等或丢数据。**

```text
PC 终端 <--USB--> ST-Link VCP <--PD8/PD9--> USART3 (115200 8N1)
                                                |
                 RXNE/ORE/FE/NE/PE              TXE
                       |                        |
                 USART3_IRQHandler  ------------+
                       |                        |
                fifo_push(rx_fifo)      fifo_pop(tx_fifo)
                       |                        |
                 +-----v-----+            +------^------+
                 |  RX FIFO  |            |   TX FIFO   |
                 |   128 B   |            |    256 B    |
                 +-----+-----+            +------+------+
                       |                        ^
                fifo_pop(rx_fifo)       fifo_push(tx_fifo)
                       |                        |
                       +------ 主循环（WFI）-----+
                        等 RX -> 取字节 -> 回显入队
                        '?' -> 构造 STAT 响应入队
```

### 对比 011 / 012 / 013

| 项 | 011 轮询 | 012 中断 + 单字节/单 job | 013 中断 + 环形缓冲 |
|---|---|---|---|
| RX 路径 | 主循环轮询 SR/DR | ISR -> 1 字节邮箱 -> 主循环 | ISR -> RX FIFO（128 B）-> 主循环 |
| TX 路径 | putc 轮询 TXE；printf 同步 | 主循环启动单 job，ISR 发；主循环等 TC | 主循环 -> TX FIFO（256 B）-> TXE ISR |
| 主循环被谁阻塞 | 所有等待都在轮询 | 每个字节等 TC；处理期间下一字节只能进邮箱 | 只在 TX FIFO 满时睡眠等空间；否则入队即返回 |
| 缓冲满时 | 硬件 ORE | 邮箱满 -> 软件 drop；TX 无队列 | RX 满 -> 软件 drop；TX 满 -> 睡眠反压 |
| CPU 空闲 | 忙等 | WFI | WFI |
| printf / stdio | 使用 newlib 重定向 | 不使用 | 不使用（txq 状态由手写格式化） |
| 下一个实验 | — | — | 014 DMA 收发 |

### 为什么把 FIFO 放到 common/

- `common/fifo.{h,c}` 只认识 `uint8_t` 缓冲、容量和读写索引，**不认识任何 MCU、外设或 RTOS**，
  也不 include 任何 vendor 头文件。它正好匹配 [common README](../../common/README.md) 的边界；
  [README_1](../../README_1.md) 也把 013 ring buffer 写成 common 的首个真实需求。
- 013 使用的接口很小：`fifo_init`、`fifo_used`、`fifo_free`、`fifo_push`、`fifo_pop`；
  common 后来为 014 的 TX DMA 消费补了 `fifo_consume()`（批量推进 `tail`，不复制数据）。
  调用者提供存储数组，FIFO 自己不分配内存（无 heap、无 malloc）。
- **单生产者/单消费者（SPSC）无锁设计**：
  - RX FIFO：生产者 = USART3 ISR（`fifo_push`），消费者 = 主循环（`fifo_pop`）；
  - TX FIFO：生产者 = 主循环（`fifo_push`），消费者 = USART3 ISR（`fifo_pop`）。
  - `head` 只由生产者写，`tail` 只由消费者写；两个方向各自是 SPSC，不需要关中断保护
    FIFO 索引，也不需要在 ISR 里加锁。若以后出现多个生产者/消费者，必须由调用者加锁。
- **容量必须是 2 的幂**：`head`/`tail` 是单调递增的 `uint32_t`（自然回绕），
  `used = head - tail`，存储索引 = `index & (capacity - 1)`。容量是 2 的幂时，
  `head`/`tail` 即使跨过 `0xFFFFFFFF`，差值仍是正确的相邻距离。
- **volatile**：调用者把存储声明为 `volatile uint8_t[]`；`buffer` 指针和 `head`/`tail`
  都用 volatile 访问，确保编译器和中断上下文不会重排/缓存跨上下文的数据。
- `fifo_used()`/`fifo_free()` 是“当下快照”，当另一侧同时运行时结果可能稍旧；
  它们用于观测和主循环自己的空间判断，不可当成原子事务。
- 首个使用者是 013；UART 的 ISR 绑定仍留在实验 `main.c`（和 012 一样，硬件相关部分在
  实验/main，纯逻辑在 common），等出现第二个真正的复用者再决定是否把 UART 驱动下沉到 platform。

### 为什么 RX 满就丢、TX 满就等

- UART 没有硬件流控（CR3=0，无 RTS/CTS），对端可以在任意时刻继续发；RX FIFO 满时没有
  办法让 PC “停一下”。ISR 不读 DR 会让硬件 ORE 并丢更多，所以仍读 DR，丢弃这个新字节并
  计入 `uart_rx_dropped`；已经排队的旧字节保留。要彻底避免，需要更大的 RX 缓冲（或 014 的
  DMA + 更大的存储，或以后的流控/协议层限速）。
- TX 是主循环自己产生的数据：没有理由丢。FIFO 满时主循环在 WFI 中睡到 ISR 腾出空间，
  然后继续写。**它不是在等 TC**，只是在等 TX FIFO 有空位；一旦最终字节都进 FIFO，主循环
  就回去处理 RX 了。
- 这两个语义不同：`drop` 是“RX 缓冲容量不足”；`ORE` 是“ISR 没及时读 DR（CPU/中断被
  延迟）”。`drop` 不亮 LD3，ORE/FE/NE/PE 才亮 LD3。

### 为什么不再需要 TCIE

- 012 只有一个 TX job，主循环要等 job 结束才能安全复用状态/缓冲区，所以用 TCIE 等 TC。
- 013 的 TX FIFO 由 ISR 独立排空；USART 从未被关闭，主循环也不需要知道“最后一帧是否已
  完全移出”才能复用缓冲区（响应构造缓冲区在入队后就空闲了，因为字节已复制进 FIFO）。
  因此只用 TXEIE 控制“还有没有待发送字节”；TC 标志仍然是硬件状态（调试器可见），只是本
  实验不使能 TCIE。若以后要在发送完最后一个字节后关 USART/TE 或进低功耗，仍需等 TC。
- TXEIE 只在 TX FIFO 非空时打开；ISR 在 `fifo_pop` 后看到 FIFO 空就关闭它，这样 TXE=1
  不会造成持续中断。

### 为什么不再用 printf

- 011 的 printf 经过 `_write` → 轮询 `board_console_putc`，是同步、逐字节等待的路径；
  012/013 要展示中断 + FIFO，继续使用它会混淆“谁在驱动 TX”。
- 013 继续只链接平台 console 的硬件层（`platform_stm32f446ze_console_hw`），不链接
  `board_console_stdio.c`/newlib stdio。横幅和 STAT 响应用本地小函数拼进静态缓冲区，
  显式写 `\r\n`，再整体 `uart_tx_write()` 入 TX FIFO。这样没有堆、没有 stdio 的体积代价，
  也保证日志是原始字节。
- 把 printf 接到 TX FIFO 上（`_write` 变成入队）是一个自然的后续扩展，但会引入阻塞/丢弃
  的语义选择，不属于 013 的认知点；先留作“延伸”。

### 共享数据的边界

- FIFO 的数据/索引用 `common/fifo` 的 SPSC 规则，**不需要**在每个字节周围关中断；
  `head`/`tail` 的 32 位读写是原子的，`buffer`/索引是 volatile。
- 主循环打开 TXEIE 的 CR1 读改写和 ISR 关闭 TXEIE 的读改写共享 CR1：主循环侧用一小段
  `__disable_irq()`/`__enable_irq()` 包住（`uart_tx_kick()`），ISR 侧不会被线程抢占，
  不需要再包。这样不会出现“主循环读 CR1、ISR 清 TXEIE、主循环写回旧值”的丢位问题。
- 状态快照在 PRIMASK 临界区内读全部计数和两个 FIFO 的 `used`，避免打印数字半新半旧；
  这是观测用的短临界区，不是 FIFO 数据路径所需的锁。
- 主循环和 ISR 都可能改变“是否需要 WFI”：检查条件 → `__disable_irq()` → 再检查 →
  `__WFI()` → `__enable_irq()`，关闭检查与睡眠之间的丢唤醒窗口（008/010/012 的同一模式）。
  在 TX 满的等待里，TXEIRQ/RXNEIRQ 都可能唤醒 CPU；醒来后重新检查 FIFO 空间即可。

### 容量与内存

- RX FIFO 128 B：115200 8N1 下约 11.1 ms 的线速数据；TX FIFO 256 B：足以容纳一条最长
  STAT 响应（实测最大约 157 B，见下）而不需要立刻反压主循环。
- `RESPONSE_LINE_SIZE = 192`：最长的完整响应（'?' + STATUS + CRLF）低于 160 B，
  留出余量；`_Static_assert` 检查 `TX_FIFO_SIZE >= RESPONSE_LINE_SIZE` 以及容量是 2 的幂。
- 没有 heap：FIFO 存储、响应缓冲和计数器都在 `.bss`，容量写在宏里，静态可审计。
- 动态调整容量时注意：状态里的 `rxq`/`txq` 最多按三位数设计；改到更大的容量要同步检查
  `RESPONSE_LINE_SIZE` 和三位数假设。

## 关键寄存器与操作

| 寄存器/位 | 作用 | 本实验设置 |
|---|---|---|
| `RCC->AHB1ENR.GPIODEN` / `APB1ENR.USART3EN` | GPIOD/USART3 时钟 | 平台硬件层使能（与 011/012 同） |
| `GPIOD->MODER/AFR[1]` | PD8/PD9 复用 | `10` + AF7（USART3_TX/RX） |
| `USART3->BRR` | 波特率分频 | 391 = `0x187`（PCLK1=45 MHz，OVER8=0） |
| `USART3->CR1` | 使能与中断 | 空闲时 `UE=1,TE=1,RE=1,RXNEIE=1,PEIE=1`（`0x212C`）；`TXEIE` 由 TX FIFO 是否非空动态开关；`TCIE=0`；`M=0,PCE=0,OVER8=0` |
| `USART3->CR2` | 停止位/同步模式 | 0：1 stop、异步 |
| `USART3->CR3` | DMA/流控/错误中断 | 0：无 DMA/流控；`EIE=0`（仅 DMA 多缓冲才用） |
| `USART3->SR.RXNE` | 收到一个字节 | RXNEIE 使能；ISR 读 DR 并 `fifo_push(rx_fifo)` |
| `USART3->SR.ORE/FE/NE/PE` | 硬件错误标志 | ISR 检查/计数；读 SR 后读 DR 清除；LD3 粘滞 |
| `USART3->SR.TXE` | TDR 空 | TXEIE 使能且 TX FIFO 非空时，ISR 写下一个字节 |
| `USART3->SR.TC` | 最后一帧发送完成 | 不使能 TCIE；本实验不需要等 TC |
| `USART3->DR` | 写 TDR / 读 RDR | ISR 读（RX）/写（TX）；主循环不直接访问 USART 寄存器 |
| `NVIC` / `USART3_IRQn=39` | 中断控制 | 优先级 1，清 pending 后使能；初始化时 PRIMASK 屏蔽后配置 |
| `PRIMASK` / `__WFI()` | 临界区/睡眠 | 只用于短临界区（TXEIE 设置、状态快照、邮箱检查）；主循环等待事件/空间时 WFI |
| `fifo_t.head` / `fifo_t.tail` | 软件环形索引 | 单调 `uint32_t`；`used = head - tail`；索引 `& (capacity-1)` |
| `rx_fifo` / `tx_fifo` | 软件缓冲 | RX 128 B / TX 256 B；无堆；容量为 2 的幂 |

容易踩的坑：

- **FIFO 容量必须是 2 的幂**：`common/fifo` 用 `& (capacity-1)` 取模；不是 2 的幂时
  索引会错位。013 用 `_Static_assert` 守住 128/256，改容量时别破坏这个约束。
- **不要自己把 `head`/`tail` 归零做“回绕”**：它们是自然回绕的单调索引；只要容量是 2 的幂，
  `head - tail`（`uint32_t` 算术）在跨 0 时仍然正确。手动把索引改回 0 会破坏占用计算。
- **SPSC 前提**：RX FIFO 只能 ISR push、主循环 pop；TX FIFO 只能主循环 push、ISR pop。
  如果以后在 ISR 里也 push TX 或在主循环里也 pop RX，必须加锁或重新设计，否则 `head`/`tail`
  的“单写者”假设被破坏。
- **RX FIFO 满仍然要读 DR**：否则硬件 RXNE 不清，下一个字节会 ORE；013 读 DR 后计入
  `uart_rx_dropped`，**不覆盖**FIFO 里已有的旧数据。
- **TX FIFO 满时不要忙等也不要丢数据**：主循环在 WFI 里等 TXE 中断释放空间；`TXEIE` 必须
  已打开，否则会永久睡死。013 在等待前先设置 TXEIE。
- **TXEIE 的 CR1 读改写是共享的**：主循环打开 TXEIE 时用 PRIMASK 包住；别去掉这层保护，
  否则 ISR 刚好在 LDR/STR 之间清位，主循环会把旧值写回。ISR 的 RMW 不会被主循环抢占。
- **TXEIE 要在 TX FIFO 空时关闭**：否则 TXE=1 会持续触发中断；013 在 ISR pop 后检查空。
- **不再等 TC 不代表 TC 没意义**：若以后关 USART/TE 或进低功耗，仍需按 RM0390 §25.4.2
  等最后一帧 TC；013 只是不关闭外设。
- **主循环的 WFI 检查模式**：不能“关着中断包一个 while(WFI)”；那样 ISR 永远没机会释放
  空间/清计数。只在检查与 WFI 之间屏蔽，用完马上恢复。
- **状态快照语义**：`tx`/`txq` 是本次响应入队前的值；回显 '?' 在本次响应中；
  `rxq`/`txq` 是瞬时值，取决于主循环和 ISR 的推进速度，不是固定值。
- **drop 与 ORE 不是一回事**：drop 是 RX FIFO 满的软件丢弃（不亮 LD3）；ORE 是 ISR 没及时
  读 DR 的硬件过载（亮 LD3）。想看 drop，用会放大 TX 输出的 '?' 洪泛或放慢主循环；
  想看 ORE，让 CPU/ISR 停止执行（调试器 halt）同时持续收字节。
- **调试器 halt 会停 ISR**：halt 时 USART 外设仍在收，连续 ≥2 字节会置 ORE；这是注入手段，
  也会让“halt 时计数/队列不推进”成为正常现象。不要用长期 halt 观察连续流。
- **8N1 下 PE 不会发生，EIE 不用于单缓冲错误**：RXNEIE 覆盖 RXNE/ORE，PEIE 覆盖 PE，
  FE/NE 随 RXNE；CR3.EIE 只在 DMA/多缓冲模式有意义（RM0390 §25.5）。
- **不使用 printf/stdio**：只链接硬件层 console 和 common；不要同时调用
  `board_console_putc()`/`printf()`，它们会绕过 FIFO/抢占 TXE。要接 printf 需要另做一层
  “_write -> TX FIFO”的适配（延伸）。
- **VCP 焊桥/终端**：默认 SB5/SB6 ON（VCP）、SB7/SB4 ON（morpho 也连通），不要同时外接
  CH340/外部驱动器；终端 115200 8N1、无流控、本地回显关闭。
- **时钟基线**：BRR 由平台从 PCLK1=45 MHz 实时算出；改时钟树要重算。
- **中断优先级**：004 的 NVIC 知识；目前只有 USART3 一个中断，优先级 1。以后加入 SysTick/DMA
  时，要保证 USART3 的最坏 ISR 延迟仍小于一字节时间（约 87 µs），否则硬件 ORE 会回来。

## 应用层流程图

```text
上电/复位
  board_clock_init() -> clock_status       （失败：LD3 亮，WFI 死等）
  GPIOB：PB0/PB7/PB14 输出，全部熄灭
  __disable_irq()
  board_console_hw_init()
  fifo_init(&rx_fifo, rx_storage, 128)
  fifo_init(&tx_fifo, tx_storage, 256)
  计数清零
  USART3->CR1 &= ~(TXEIE|TCIE)；|= RXNEIE|PEIE
  NVIC：USART3_IRQn=39，priority=1，清 pending，使能
  __DSB(); __enable_irq()
  LD1 亮
  uart_tx_write(banner)                    ← 入 TX FIFO，打开 TXEIE 后立即返回
  for (;;)
    uart_wait_for_rx()                     ← WFI；等 RX FIFO 非空
    while (fifo_pop(&rx_fifo, &byte))
      uart_last_byte = byte；LD2 翻转
      if byte == '?'
        ++uart_stat_requests
        build_stats_response()             ← 临界区快照；得到 "?" + CRLF + STAT + CRLF
        uart_tx_write(response, len)       ← 入 TX FIFO；满时在 WFI 里等空间
      else
        uart_tx_write(&byte, 1)            ← 入 TX FIFO
        │
        └─ 处理完 RX FIFO 后回到 WFI
```

```text
USART3_IRQHandler()：
  sr = USART3->SR
  errors = sr & (PE|FE|NE|ORE)
  ├─ errors != 0
  │    对应 *_count++；uart_error_bits |= errors
  │    (void)USART3->DR          ← SR 已读；清 RXNE/错误；丢弃当前字节
  │    LD3 亮
  ├─ 否则 RXNE
  │    b = USART3->DR
  │    fifo_push(&rx_fifo, b) 成功 ? ++uart_rx_bytes
  │                              : ++uart_rx_dropped（新字节丢弃，旧数据保留）
  └─ TXEIE && SR.TXE
       fifo_pop(&tx_fifo, &b) 成功 ? USART3->DR = b；++uart_tx_bytes
                                     : 无
       fifo_used(&tx_fifo) == 0 ? 清 TXEIE
```

```text
FIFO 两侧（common/fifo 的 SPSC 模型）：

RX：   USART3_IRQHandler (producer, head) --> [128 B ring] --> main (consumer, tail)
TX：   main (producer, head)              --> [256 B ring] --> USART3_IRQHandler (consumer, tail)
```

## 实现

| 文件 | 作用 |
|---|---|
| [`main.c`](main.c) | RX/TX FIFO 使用、USART3_IRQHandler、WFI 主循环、'?' 响应构造 |
| [`CMakeLists.txt`](CMakeLists.txt) | target `exp013_uart_ring_buffer`、链接 `common` 与 console 硬件层、烧录/产物 |
| [`fifo.h`](../../common/fifo.h) | common 的 SPSC 字节环形缓冲接口与契约 |
| [`fifo.c`](../../common/fifo.c) | `fifo_init/push/pop/used/free` 实现（无 MCU/RTOS 依赖） |
| [`common CMakeLists.txt`](../../common/CMakeLists.txt) | 把 `fifo.c` 纳入 common INTERFACE 库并继承告警基线 |
| [`board_console.h`](../../platform/stm32f446ze/console/board_console.h) | 平台 console 硬件层接口 |
| [`board_console.c`](../../platform/stm32f446ze/console/board_console.c) | PD8/PD9 + USART3 115200 配置（013 只使用 `board_console_hw_init`） |
| [`board_console_stdio.c`](../../platform/stm32f446ze/console/board_console_stdio.c) | 011 的 printf 层；013 不链接 |
| [`board_clock.{h,c}`](../../platform/stm32f446ze/clock/board_clock.c) | 005 的平台时钟，013 不改动 |

数据布局（Debug 快照）：

- RX FIFO 存储 128 B + `fifo_t` 16 B；TX FIFO 存储 256 B + `fifo_t` 16 B；
  `response_line[192]`；10 个 4 B 观测计数；`clock_status`。
- 没有 heap、没有 printf/stdio，也没有用户数据复制到堆；所有缓冲为静态对象。
- `.bss` 2220 B 含 FIFO 存储、响应缓冲、计数和链接脚本保留的最小堆栈区 0x600 B。

构建与烧录（E1 入口不变）：

```bash
cmake --preset stm32f446ze-debug
ninja -C build/debug flash_exp013_uart_ring_buffer   # 构建 + 烧录 + verify + reset
```

VS Code：F5 的 `experimentElf` 选择项已加入 `013 uart_ring_buffer`（见 `.vscode/launch.json`）。

固件占用（本机实测快照，Arm GNU Toolchain 15.3.Rel2）：

| 构建 | text | data | bss | RAM | ROM |
|---|---:|---:|---:|---:|---:|
| Debug `-Og -g3` | 3528 B | 4 B | 2220 B | 2224 B (1.70%) | 3532 B (0.67%) |
| Release `-O2` | 4124 B | 4 B | 2220 B | 2224 B (1.70%) | 4128 B (0.79%) |

- RAM = data + bss；ROM = text + data（与链接器 `--print-memory-usage` 一致）。
- 013 不链接 printf/stdio；相比 012（Debug 3384 B text / 1828 B bss），text 多 144 B、
  bss 多 392 B，主要来自 `fifo.c`、FIFO 存储（128 + 256 B）、`fifo_t` 两个控制块和
  192 B 响应/状态缓冲。
- 链接期仍是与 001–010 相同的 4 条 nosys 基线虚警（`_close/_lseek/_read/_write`），
  没有 011 的 `_fstat/_isatty` 两条；012/013 都没有平台 console 的 `_write` 符号。

## 验证与故障注入

**默认验收**

1. **准备终端**：ST-Link USB 接电脑，设备管理器出现 `STMicroelectronics STLink Virtual COM Port (COMx)`；
   终端设 **115200、8N1、无流控、关闭本地回显**；先开终端再复位（B2）。
2. **初始态**：看到横幅
   `exp013: USART3 ring buffer echo @115200 8N1; send '?' for stats`；
   LD1 亮、LD2/LD3 灭；调试器 watch 计数全 0、`clock_status=0`；空闲时 CPU 停在 WFI 路径。
3. **回显与队列**：输入单个字符（如 `a`、`0x00`、`0xFF`）：原样回显；LD2 翻转；
   `uart_rx_bytes`/`uart_tx_bytes` 增加；`uart_rx_dropped=0`。
   输入/输出很快时，调试器可观察 `rx_fifo.head`/`tail` 和 `tx_fifo.head`/`tail`
   （`head - tail` 分别为 rxq/txq）；队列空闲时两者相等。
4. **状态命令**：复位后等横幅完整显示、终端空闲，再只发一个 `?`，预期收到：
   ```text
   ?
   STAT rx=1 drop=0 tx=67 stat=1 rxq=0 txq=0 ORE=0 FE=0 NE=0 PE=0 err=0x0
   ```
   其中 `tx=67` 是横幅字节数（67 B），`?` 回显和 STAT 行本次都还未发出、不计入快照；
   `rxq=txq=0` 表示两条 FIFO 都空。若发得太早或队列里还有输出，`tx`/`txq` 会不同，
   这是正常的时间相关快照。等这次响应完全发完后再发一个 `?`，其 `tx` 应约为
   67 + 75（上一次完整响应长度），即约 142，`stat=2`、`rx=2`，其余计数按实际输入。
5. **寄存器**：读回：
   - `USART3->BRR = 0x187`；`CR2 = 0`；`CR3 = 0`；
   - 空闲无发送时 `CR1 = 0x212C`（UE/TE/RE/RXNEIE/PEIE=1，TXEIE/TCIE=0）；
     TX FIFO 非空时 `CR1.TXEIE=1`，排空后自动回 0；`TCIE` 始终 0；
   - `NVIC_SetPriority(USART3_IRQn, 1)` 生效、USART3 IRQ（39）使能；
   - `SR.TXE=1`、`SR.TC=1`（空闲）、空时 `RXNE=0`，错误位全 0。
6. **CPU 睡眠与反压**：在 `uart_wait_for_rx()` 或 TX 满等待处暂停，PC 应停在 `__WFI()`；
   TX 满时主循环睡在 TX 空间等待，但 USART3 ISR 仍会运行并释放空间/接收字节。
7. **FIFO 满/空**：
   - 发送 100 个普通字符（不含 '?'）的突发：RX/TX FIFO 吸收，全部回显，`uart_rx_dropped=0`。
     这是 012 单字节邮箱难以保证、013 明显改善的场景。
   - 连续发送 **256 个以上 '?'**（或同样输出放大的命令流）：每条 '?' 产生约 75–157 B
     输出，TX FIFO 很快满，主循环在 WFI 等空间，期间 RX FIFO 填满后新 '?' 被丢弃；
     等终端安静后，再发 `?` 应看到 `drop>0`、`rxq/txq` 可能仍高，LD3 仍应熄灭。
     如果发送工具每次只发一个字符或发得太慢，drop 可能保持 0；用连续发送/脚本更可靠。
   - TX 反压期间 `txq` 会接近 256，主循环睡眠但 ISR 仍在排空；随后全部已入队的 TX 字节
     都会完整发出（TX 侧不丢数据）。
8. **状态快照**：在一条 STAT 正在发送时输入新字符，下一次 STATUS 的 `rx/rxq` 会反映
   新到的数据；`tx`/`txq` 在构造下一响应时已包含上一响应的发送进度。`stat` 自增后再快照。
9. **时钟失败**：临时让 HSE 不 ready（或改代码破坏时钟条件）复位：LD3 亮、无横幅、
   `clock_status` 指向失败步骤；恢复后正常。

**故障注入**

- **FE（帧错误）/ NE（噪声）**：终端改到错误波特率（如 9600）发若干字节 → ISR 的硬件
  错误分支计数 FE/可能 NE、LD3 亮、字节丢弃；改回 115200 并复位后恢复。LD3/计数粘滞到复位。
- **ORE（硬件溢出）**：让 CPU/ISR 停止执行（调试器 halt 或临时关全局中断），同时连续发
  ≥2 个字节；USART 外设仍接收，置 RXNE 再置 ORE。恢复后 ISR 进入错误分支，`ORE` 计数、LD3 亮；
  RX FIFO 中已有的旧数据不受影响。这与 RX FIFO 满的 `drop` 是两个不同层的事件。
- **软件 drop（RX FIFO 满）**：按上面“连续发送 256+ 个 '?'”触发；`drop` 增加但不亮 LD3。
  用于观察“缓冲容量不足”与“没有流控”的代价。
- **RX/TX 队列边界**：临时把 `RX_FIFO_SIZE` 改成 16/32、`TX_FIFO_SIZE` 改成 64 等
  （必须保持 2 的幂，且 `TX_FIFO_SIZE >= RESPONSE_LINE_SIZE` 的 assert 会阻止过小 TX 配置；
  按需调整 assert/缓冲区后再实验），更容易看到 RX drop 与 TX 反压；改回 128/256 恢复。
- **FIFO 索引观测**：调试器 watch `rx_fifo.head`、`rx_fifo.tail`、`tx_fifo.head`、`tx_fifo.tail`
  和 `uart_rx_bytes`/`uart_tx_bytes`，检查 `head - tail` 与状态中的 `rxq`/`txq` 一致。
- **不要做的注入**：不要在 TX FIFO 未初始化/中断未打开时调用 `uart_tx_write`；
  不要在 ISR 里 printf/WFI/等待；不要在默认焊桥下把 CH340 并到 PD8/PD9；
  不要用长期 halt 观察连续流（会制造 ORE）；不要把 5 V/外部强驱动接到 PD8/PD9。
- **PE（校验错误）**：默认 8N1（PCE=0）下 PE 不可能产生；若要验证，改代码打开 PCE/PEIE
  并匹配终端，再观察 `uart_pe_count`；属于延伸，不是默认验收项。

**延伸（不做）**：014 DMA 收发、更深的 RX/TX 缓冲/流控、行缓冲与协议解析/CLI、
`printf` 经 `_write` 接到 TX FIFO、发送完成事件（TCIE）、低功耗 STOP 模式唤醒、
波特率动态修改、校验/9 位/2 stop、RTS/CTS 流控、错误恢复策略、host-side 单元测试入库。

## 验收记录

⬜ 待补（用户上板自行验收后填写）。

已完成的验证：Debug / Release 双配置编译通过，编译 0 告警（`-Wall -Wextra -Wpedantic`），
本实验链接 `common`（`fifo.c`）与 `platform_stm32f446ze_console_hw`，产物尺寸见“实现”；
符号表无 `printf`/`_write`/`malloc`/`_sbrk`，USART3 中断向量 IRQ39 指向
`USART3_IRQHandler`；`common/fifo` 另用主机 gcc 做了满/空/回绕/容量 1 的临时测试并通过
（测试文件未入库）；`CR1` 位名/中断使能、FIFO 容量 2 的幂约束、SPSC 索引与
`head - tail` 语义、TXEIE 动态开关与 `drop`/`ORE` 区分已与代码、RM0390 §25.5/Table 163 核对；
链接期 4 条 nosys 基线虚警与 001–010 一致。未做：上板烧录、终端回显/STAT 验收、
WFI/反压观测、drop/ORE/FE 故障注入——均留待上板练习。

## 硬件连接

**013 只需要一块 NUCLEO-F446ZE + 一根接 ST-LINK 的 USB 线；与 011/012 完全相同，不新增器件。**

- USB 接 ST-LINK 侧（不是 User USB OTG CN13）：供电 + SWD + VCP 共用。
- 串口终端：COMx = ST-Link VCP，115200 8N1、无流控、本地回显关闭。
- LED：LD1 绿色（PB0）= console ready；LD2 蓝色（PB7）= 主循环每处理一个 RX 字节翻转；
  LD3 红色（PB14）= 硬件 RX 错误（ORE/FE/NE/PE）出现后粘滞点亮（软件 drop/RX FIFO 满不亮）。
- USART3：PD8=TX、PD9=RX，AF7；默认 SB5/SB6 ON 接 ST-LINK，SB7/SB4 也 ON 同时引到
  ST morpho（可探 PD8；不要外接驱动）。换 CH340 前先按 UM1974 §7.9 处理焊桥。
- LA（可选）：CH0 → PD8（ST morpho），GND → 板 GND；看 8.68 µs/bit、10 bit≈86.9 µs 的帧；
  013 的物理时序与 011/012 相同，区别在 CPU/中断/缓冲的行为。
- 调试器：同一 ST-LINK USB；watch `uart_*`、`USART3->SR/BRR/CR1`、`NVIC`、
  `rx_fifo.head/tail`、`tx_fifo.head/tail`、`clock_status`。CPU 在 WFI 中，
  若用 `connect_assert_srst` 的 OpenOCD 配置，按平台 README 的睡眠连接注意事项处理。

## 依据

- RM0390 §25.5 与 Table 163（USART 中断源：RXNE/ORE→RXNEIE，PE→PEIE，FE/NE 在多缓冲模式
  走 EIE）、§25.4.2（TXE/TC 语义与发送完成）、§25.4.3（RXNE、ORE/FE/NE/PE、SR→DR 清除序列）、
  §25.6.1–25.6.6（SR/DR/BRR/CR1/CR2/CR3）
- PM0214 §3.11.12（WFI）、§4.3（NVIC）、§4.4.5（AIRCR/PRIGROUP）；Cortex-M4 Generic User Guide（WFI/wakeup）
- UM1974 §7.3、§7.9 与 Table 9/Table 12（ST-LINK VCP、USART3 PD8/PD9、焊桥）
- CMSIS `stm32f446xx.h`（`USART3_IRQn=39`、USART 位宏）、`core_cm4.h`（NVIC/WFI/PRIMASK 内建函数）
- common [`fifo.h`](../../common/fifo.h)/[`fifo.c`](../../common/fifo.c) 的 SPSC 契约；
  [common README](../../common/README.md)、[README_1](../../README_1.md)
- 012 README（中断/WFI/错误契约）、011 README（VCP/115200/STAT 与 printf 分层）、
  010 README（WFI 检查模式）、008 README（DMA 缓冲区背景）

[RM0390](../../docs/mcu/STM32F446/reference_manual/rm0390-stm32f446xx-advanced-armbased-32bit-mcus-stmicroelectronics.pdf) ·
[PM0214](../../docs/cortex_m/Cortex-M4/programming_manual/pm0214-stm32-cortexm4-mcus-and-mpus-programming-manual-stmicroelectronics.pdf) ·
[UM1974](../../docs/board/NUCLEO-F446ZE/user_manual/um1974-stm32-nucleo144-boards-mb1137-stmicroelectronics.pdf) ·
[DS10693](../../docs/mcu/STM32F446/datasheet/stm32f446mc.pdf) ·
[stm32f446xx.h](../../third_party/STM32CubeF4/Drivers/CMSIS/Device/ST/STM32F4xx/Include/stm32f446xx.h)
