# 实验 014：uart DMA 收发

> **前置：008（DMA 流/通道、TC/错误标志）+ 013（`common/fifo`、TX FIFO 与 WFI 背压）+
> 012（USART3 中断/错误契约、WFI）+ 011（ST-Link VCP、115200、STAT 回显契约）。**
> 014 新增的认知：**USART3 的 DMA 请求映射、normal-mode RX DMA + 双缓冲 + IDLE/TC、
> TX FIFO 的存储直接由 DMA 搬运、DMA 与 USART 中断/主循环的边界。**
> [common/fifo](../../common/README.md) 在 013 落地，014 为“DMA 已经读走一批字节”的消费者
> 补了 `fifo_consume()`；FIFO 仍是纯逻辑、无 MCU/RTOS 依赖的组件。

## 现象

黑盒行为规格：只描述外部可观察的行为，是写代码前的契约、烧录后的验收清单。

1. **初始态**：上电复位后 LD1 / LD2 / LD3 熄灭；`board_clock_init()` 成功后，
   平台的 `board_console_hw_init()` 配置 PD8/PD9（USART3_TX/RX，AF7）和 115200 8N1。
   本实验初始化：
   - 软件 RX FIFO 256 B、TX FIFO 256 B；
   - DMA1 Stream 1（Channel 4，USART3_RX）和 Stream 3（Channel 4，USART3_TX）；
   - RX DMA 的 landing 区是两块 128 B 缓冲，交替使用；
   - `USART3->CR3 = 0x00C0`（DMAR + DMAT），`USART3->CR1 = 0x201C`
     （UE/TE/RE/IDLEIE；RXNEIE/PEIE/TXEIE/TCIE 全为 0）；
   - `USART3_IRQn`（IRQ39）、`DMA1_Stream1_IRQn`（IRQ12）、`DMA1_Stream3_IRQn`（IRQ14）
     全部使能，优先级都为 1。
   初始化完成后 LD1（绿色）常亮；串口终端（ST-Link VCP）显示横幅：
   `exp014: USART3 DMA echo @115200 8N1; send '?' for stats`。
   横幅（59 B）放进 TX FIFO，由 TX DMA 发送；主循环并不逐字节等它发完。
2. **RX 路径**：USART 每收到一个字节由 `RXNE` 产生 DMA 请求，DMA1 Stream 1 把
   `USART3->DR` 搬到当前 `rx_dma_buffer`，CPU 不再逐字节读 DR。
   - 一行短暂停顿后，USART 的 **IDLE** 中断触发：`USART3_IRQHandler` 清 IDLE，读取
     Stream 1 的 `NDTR`，把当前缓冲里“DMA 已写入但还没公布”的字节复制到 RX FIFO。
   - 当前缓冲写满 128 B 时，DMA1 Stream 1 的 **TC** 中断触发：先把 Stream 1 指到
     另一块 128 B 缓冲并重新使能，再把刚写完那块缓冲的剩余字节复制到 RX FIFO。
     **顺序是先切/重装 DMA，再复制**；旧缓冲要等新缓冲再次写满（115200 下约 11 ms）
     才会被 DMA 重用，而 128 B 复制远短于这个时间，因此不会复制到被 DMA 覆盖的数据。
   - RX FIFO 空间足够时，字节按到达顺序进入；空间不足时，新公布的字节丢弃并计入
     `uart_rx_dropped`，FIFO 里已有字节保留。RX FIFO 是 ISR/DMA 事件到主循环之间的
     解耦缓冲；主循环看到的只有 RX FIFO，不直接读 DMA landing 区。
   - 由于发布由 IDLE/TC 驱动，**主循环并不是每收到一个字节就跑一次**：短突发在 IDLE
     后成批处理，连续长流每 128 B 由 TC 触发一次；处理延迟属于正常 DMA 批处理，不是丢字节。
3. **TX 路径**：主循环把回显字节或完整 '?' 响应放进 TX FIFO；TX DMA 直接从 TX FIFO 的
   存储里取连续的一段（从 `tail` 到存储末尾，最多 256 B）写到 `USART3->DR`。
   - 一个连续段发完时，DMA1 Stream 3 的 TC 中断调用 `fifo_consume(chunk)` 推进 FIFO
     `tail`，`uart_tx_bytes += chunk`，若 FIFO 还有数据就立刻启动下一个连续段。
   - 正在搬运的段仍算 TX FIFO 占用（`tail` 只在 DMA TC 后推进），所以主循环不会覆盖
     DMA 还没读完的字节。跨过存储末尾时拆成两段，顺序不变。
   - 主循环只有在 TX FIFO 满时才等待；它进入 `__WFI()`，等 Stream 3 的 TC/错误中断
     腾出空间。没有逐字节 `TXEIE`，也没有 `TCIE`；USART 的 TXE/TC 状态位仍由硬件维护，
     但本实验不在它们上面开中断。
4. **缓冲满 / 背压**：
   - **TX 满**：主循环在 `uart_tx_write()` 的 WFI 中睡到 DMA TC 腾出空间，不丢已入队的
     TX 字节；DMA 与 RX 事件仍能运行。
   - **RX FIFO 满**：DMA 仍继续收（landing 缓冲还能接），但 `rx_dma_publish_*()` 在软件
     FIFO 满时丢弃新字节并计入 `drop`；本期没有流控，不能反压 PC。
   - **RX DMA 的 rearm 窗口**：TC 时切换缓冲和重装 DMA 只需几条寄存器写；USART 的
     RDR 和保持为 1 的 DMAR 仍可接住下一个字节。115200 下一个字节约 86.9 µs。
   - `drop` 是软件 FIFO 容量事件，不点亮 LD3；硬件 ORE/FE/NE/PE 或 DMA 错误才点 LD3。
5. **状态命令 '?'**：主循环把该命令作为一次响应整体入队：回显 '?'，随后 `\r\n`，
   再输出 STAT 行（现在多了 `dmaerr` 字段）：
   ```text
   STAT rx=<n> drop=<n> tx=<n> stat=<n> rxq=<n> txq=<n> ORE=<n> FE=<n> NE=<n> PE=<n> err=0x<hex> dmaerr=0x<hex>
   ```
   完整响应是 `?` + `\r\n` + STAT 行 + `\r\n`。最大值按 32 位十进制/十六进制字段计算约
   175 B（响应缓冲 192 B），干净状态下第一次 '?' 的完整响应是 86 B。

   字段快照在本次响应入队之前、PRIMASK 临界区内取得：
   - `rx` = **进入软件 RX FIFO 的字节数**；`drop` = RX FIFO 满时被软件丢弃的字节数；
     `rx` 不表示“DMA 已从 USART 搬了多少字节”，被软件丢掉的字节已经由 DMA 搬进 SRAM。
   - `tx` = **TX DMA 已完成（DMA TC）的字节数**，不含当前在搬运的段，也不含尚未入队的
     本次响应；它不等于“最后一帧已从 TX 引脚移出”，DMA TC 可能早于 USART 的最后一位。
   - `stat` = 已构造的 '?' 响应数（自增后快照，第一次显示 1）。
   - `rxq` = 当前 RX FIFO 占用字节数；`txq` = 当前 TX FIFO 占用字节数，
     **包含正在被 TX DMA 读取的段**，因此可能一次减去整个 chunk。
   - `ORE/FE/NE/PE` = 在 USART3 IDLE 中断里读 `USART3->SR` 时观察到的错误位次数；
     `err` = 这些观察到的 SR 错误位累积掩码（PE=0x1、FE=0x2、NE=0x4、ORE=0x8）。
     这是“IDLE 边界采样”的计数，不是逐字节错误计数；见第 7 条。
   - `dmaerr` = DMA 流错误的累积掩码，按位：
     `bit0 RX TEIF1`、`bit1 RX DMEIF1`、`bit2 RX FEIF1`、
     `bit3 TX TEIF3`、`bit4 TX DMEIF3`、`bit5 TX FEIF3`。
   `tx`/`txq` 不包含这次响应；响应开头的回显 '?' 在本次响应里。

   等横幅完整显示、没有别的输入、两条 FIFO 都排空后，发第一个 '?'，预期看到：
   ```text
   ?
   STAT rx=1 drop=0 tx=59 stat=1 rxq=0 txq=0 ORE=0 FE=0 NE=0 PE=0 err=0x0 dmaerr=0x0
   ```
   其中 `tx=59` 是横幅字节数（含首尾 CRLF 和中间文本）。如果发得太早或已有别的输出，
   `tx`/`txq` 会不同，这是正常的时间相关快照；等这个响应完全发完再发第二个 '?'，
   若其间没有别的输入/错误，下一份快照应为 `rx=2`、`tx=145`、`stat=2`（第一份响应 86 B）。
6. **CPU 睡眠**：主循环只在“等 RX FIFO 非空”和“TX FIFO 满、等 DMA 腾空间”时执行
   `__WFI()`；USART3 IDLE、DMA1 Stream1 TC、DMA1 Stream3 TC/错误中断都会唤醒 CPU。
   没有 `while (!(SR & RXNE))` / `while (!(SR & TXE))` 轮询。
7. **USART 线错误（IDLE 边界采样）**：USART3 中断只在 IDLE 时运行；处理时读 SR，若
   ORE/FE/NE/PE 置位则对应计数加 1、`uart_error_bits` 累积、LD3（红色）常亮，然后
   读 DR 清 IDLE 和错误标志。
   - 为不与 DMA 争抢 DR，本实验**不打开** `RXNEIE`、`PEIE` 或 `CR3.EIE`；错误只在
     IDLE 边界被观察，不是每个坏字节都中断一次。
   - 与 013 的关键差异：DMA 已经把收到的字节搬进缓冲，014 不会因为发现 FE/NE/PE/ORE
     就回滚/丢弃那个字节；坏字节可能仍被主循环回显。默认 8N1 正常波特率下四个计数为 0、
     LD3 熄灭。
   - DMA 接管后 CPU halt 通常不会像 013 那样制造 ORE（DMA 仍可能继续搬）；要注入 ORE
     需要让 DMA/RDR 路径停住。见“验证与故障注入”。
8. **DMA 流错误（致命）**：Stream 1 或 Stream 3 的 TE/DME/FE 中断置位对应 `dmaerr` 位，
   LD3 常亮，并停掉受影响方向：
   - RX DMA 错误：清 `CR1.IDLEIE`、`CR3.DMAR`，Stream 1 不再重装；
   - TX DMA 错误：清 `CR3.DMAT`，`uart_tx_write()` 通过检查 `uart_dma_error_bits` 退出
     等待/拒绝继续写入，而不是让主循环永远睡在满 FIFO 上。
   这两个错误都粘滞到复位；014 不做自动恢复。
9. **时钟失败**：`board_clock_init()` 失败 → LD3 常亮，不初始化 console、不输出横幅，
   `clock_status` 给出失败步骤，主循环进入 `__WFI()` 死等（沿用 005–013 契约）。

第 1–6 条是正常路径；第 7、8 条是错误路径；第 9 条是时钟失败路径。

## 目的

核心一句话：**014 把 013 中“USART 中断逐字节读/写 DR”的硬件搬运部分交给 DMA：
RX 由 DMA 把字节写进两块交替的 landing 缓冲，IDLE 负责短突发、TC 负责整块，再经
`common/fifo` 交给主循环；TX 由 DMA 直接从 TX FIFO 存储取连续段，TC 后批量推进 `tail`。
主循环仍然只在 RX FIFO 空或 TX FIFO 满时睡眠。**

```text
PC 终端 <--USB--> ST-Link VCP <--PD8/PD9--> USART3 (115200 8N1)
                                                 |
       RXNE / TXE 事件 -> DMA 请求线               | USART3 IDLE (CR1.IDLEIE) -> USART3_IRQHandler (IRQ39)
                 |                               |
      DMA1 Stream1 Ch4 (RX)              DMA1 Stream3 Ch4 (TX)
                 |                               ^
                 v                               |
      rx_dma_buffer[0][128]   <-- 交替 -->   rx_dma_buffer[1][128]
                 | IDLE / TC：ISR 复制已完成部分       | TX FIFO 存储里的连续段
                 v                               |
          rx_fifo[256]  --(fifo_pop)-->  main  --(fifo_push)-->  tx_fifo[256]
                 (ISR/DMA 事件生产)      echo / '?' 响应              (DMA 消费)
                                                 |
                                          USART3->DR -> PD8
```

### 对比 011 / 012 / 013 / 014

| 项 | 011 轮询 | 012 中断 + 邮箱/job | 013 中断 + 环缓冲 | 014 DMA + 环缓冲 |
|---|---|---|---|---|
| RX 路径 | 主循环轮询 DR | RXNE ISR -> 1 字节邮箱 -> 主循环 | RXNE ISR -> RX FIFO -> 主循环 | DMA -> 2×128 B landing -> IDLE/TC 复制 -> RX FIFO -> 主循环 |
| TX 路径 | putc 轮询 TXE；printf 同步 | 单 job，主循环等 TC | TX FIFO -> TXE ISR | TX FIFO 存储 -> DMA 连续段 -> TC 后 `fifo_consume` |
| 每字节 USART 中断 | 无（轮询） | RX/TX | RX/TX | **无**；USART3 只在 IDLE（及错误采样）运行 |
| 主循环被谁阻塞 | 所有等待都是轮询 | 每字节等 TC | 只在 TX FIFO 满时 WFI | 只在 TX FIFO 满时 WFI；等空间由 DMA TC 释放 |
| 缓冲满 | 硬件 ORE | 邮箱满 drop；无 TX 队列 | RX drop；TX 睡眠反压 | RX 软件 FIFO drop；TX 睡眠反压；DMA 侧继续搬 |
| 硬件错误语义 | 逐字节计数，坏字节丢弃 | 同 011 | 同 011 | **IDLE 边界采样**；坏字节不丢；DMA 错误致命停方向 |
| printf / stdio | 使用 newlib 重定向 | 不使用 | 不使用 | 不使用 |
| 下一个实验 | — | — | 014 DMA | 后续扩展（见“延伸”） |

### 为什么 RX 用 normal mode + IDLE + 两块缓冲，而不是 circular DMA

- 010 的 ADC 是固定节拍/固定长度的流，circular DMA + HC/TC 的两半交接很自然。
  UART 是**可变长度突发**：可能 1 字节，也可能 128 字节，PC 停顿的位置由用户决定。
  circular DMA 下 IDLE 只告诉你“当前 NDTR 对应某个写入位置”，还要处理和 HT/TC 的
  顺序、半缓冲交接和覆盖风险；本实验用“最多 128 B 的线性块 + IDLE 公布实际长度”
  把模型拆成更好解释的两部分。
- **双缓冲（2×128 B）**解决“rearm 或复制期间 DMA 停着”的问题：TC 时先切到另一块并
  把 Stream 1 重新使能，然后才复制已完成块。这样重建 DMA 的窗口只有几条寄存器写，
  复制 128 B 与 DMA 写另一块并行。另一块要 128 个字节（115200 下约 11 ms）才再次
  TC，远长于一次 SRAM 复制的微秒级时间。
- 仍然不做的部分：**RX 不是零拷贝**。DMA 负责 USART→landing buffer，ISR 仍需把
  landing 内容复制进 `common/fifo`，主循环再从 FIFO 取。这样换来了 013 现成的 SPSC
  队列、明确的软件 `drop` 语义，以及“只处理整块”的接口；下一步可以用“大 circular
  缓冲直接做软件环形队列”来消除这次复制。
- normal mode 下务必只在 `EN=0` 时写 `M0AR`/`NDTR`：`rx_dma_rearm()` 先清 EN 并等待
  硬件确认，再重装 `NDTR` 和缓冲指针，最后置 EN；没有在 DMA 运行中改 NDTR。
- `DMAR` 在连续接收期间保持为 1；TC 中断只是立即切换到下一块并重新使能 Stream 1，
  不是停止接收。RM0390 §25.4.13 的“在中断里清 DMAR”描述的是正常模式**结束**一次
  DMA 接收的流程；014 在 RX Stream 1 错误/停机时才清 DMAR，避免 rearm 窗口里丢掉已经
  pending 的 RXNE DMA 请求。若以后做一次性的 `receive N bytes` API，应按 RM 在 TC
  后清 DMAR 并停止接收。

### RX 的 IDLE/TC 细节

- `uart_rx_dma_current` 是当前 landing 缓冲下标（0/1），`uart_rx_dma_pos` 是当前
  缓冲已经从 0 公布的字节数；这两个变量只在 USART3 和 Stream 1 的中断里访问。
- **USART3 IDLE**：先读 SR（同时采样线错误），再读 DR 清 IDLE（以及错误标志）；
  读取当前 `NDTR`，`count = 128 - NDTR`（若 NDTR 在 0..128 之外则按 0 处理），
  把当前缓冲中 `pos..count-1` 发布到 RX FIFO。IDLE 发生时 DMA 可能仍在接收；
  本次发布只覆盖“此刻 NDTR 表示已经写进来的部分”，后续字节还要靠后续 IDLE/TC。
- **Stream 1 TC**：先记下已完成块的下标和已发布位置；清 Stream 1 中断标志；
  切换到另一块；`uart_rx_dma_pos = 0`；调用 `rx_dma_rearm()` 重装并重新使能；
  最后才把旧块剩余部分 `pos..127` 发布到 RX FIFO。顺序不能反过来：如果先复制再 rearm，
  复制期间的 DMA 停顿会更长；如果 rearm 到同一块再复制，DMA 会覆盖正在复制的数据，
  所以必须使用两块缓冲。
- IDLE 与 TC 可能在相邻时间发生：
  - IDLE 先：它可能看到 `NDTR=0`，按 `count=128` 发布整块；随后 TC 只切换缓冲、
    重置 `pos=0`，不会再重复发布 `pos..127`。
  - TC 先：切缓冲并 rearm；随后挂起的 IDLE 看到的是新缓冲的 NDTR，最多只会发布新缓冲
    已写入的字节；旧块已由 TC 处理完。
  - 两个处理函数同优先级，不能互相抢占，所以 `uart_rx_dma_*` 和 RX FIFO 的 `head`
    不会出现并发写。代码里用 `_Static_assert(UART_IRQ_PRIORITY == DMA_IRQ_PRIORITY, ...)`
    把这个假设固定住。
- IDLE 清标志需要 SR-读后 DR-读。真正线路空闲时 DMA 已读走最后一字节，RXNE 应为 0；
  但按 F4 的清除序列，若一个新的字节恰好在 SR 读取和 DR 读取之间到达，CPU 的 DR 读可能
  抢在 DMA 前取走它。这个窗口以几十个时钟周期计，ST 的 HAL 也采用同一个清除序列；
  014 记录为已知竞态，不额外加锁。
- **为什么不在 DMA 模式下打开 `CR3.EIE`/`PEIE`**：多缓冲下 EIE 可以报告错误，但清除
  FE/NE/ORE/PE 需要 SR→DR 读；DMA 也正在读 DR。再加一个 CPU 的 DR 读者会引入更复杂的
  字节归属问题。014 把线错误观察放在 IDLE 边界，优先保证 DMA 数据路径清晰；逐字节
  线错误和坏字节丢弃留给后续实验。

### TX 的 chunk 与 FIFO

- `tx_dma_start_if_idle()` 是“把 TX FIFO 的连续段交给 DMA”的唯一入口。它由主循环在
  每次 `fifo_push` 后调用，也由 Stream 3 TC 中断调用；内部用 PRIMASK 串行化
  “active 检查 → 取 `tail` → 重装 DMA → 置 active”。
- 连续段长度：
  ```text
  offset = tail & (TX_FIFO_SIZE - 1)
  chunk  = min(fifo_used(), TX_FIFO_SIZE - offset)
  ```
  `tail` 还没到达存储末尾时一次尽力搬完当前所有数据；跨末尾时先搬尾部，TC 后再搬头部。
- DMA TC 时：清标志；`fifo_consume(chunk)` 推进 `tail`；`uart_tx_bytes += chunk`；
  置 active=0；若 FIFO 还有数据，立即启动下一段。`uart_tx_bytes` 计数的是 DMA 已经
  写完的源字节，不是 USART 已经移出引脚的最后一位。
- 保持 `DMAT=1`；TC 后不关闭 USART。若没有更多数据，Stream 3 保持 disabled；主循环
  下一次 push 会重新启动。
- `fifo_consume()` 是消费者侧操作，不读数据、不复制，只推进 `tail`；DMA 读完一块后才
  调用，因此 `txq`/`fifo_used()` 在搬运期间仍把这块算作已占用。主循环不会覆盖它。
- 在置 `EN` 前有 `__DSB()`，让此前写入 TX FIFO 存储的字节对 DMA 总线可见。
- **TX DMA TC ≠ USART TC**：DMA TC 表示最后一个源字节已写入 `USART3->DR`；最后一位仍可能
  在移位寄存器里。因为 USART 不关闭，本实验不需要 TCIE 或等待 TC。若以后要关 USART/TE
  或进低功耗，仍需按 RM0390 §25.4.2 等真实 TC。
- DMA 错误时：Stream 3 清 EN、清 DMAT、记录 `dmaerr`、LD3 常亮；`uart_tx_write()` 的
  循环会看到 sticky 错误位并返回，避免主循环睡在满 TX FIFO 上永远不醒。

### common/fifo 在 014 中的角色

- 013 的两个 FIFO 继续使用：RX FIFO 是“USART IDLE/Stream1 TC 生产、主循环消费”，
  TX FIFO 是“主循环生产、Stream3 DMA TC 消费”。
- `fifo_consume(fifo, count)` 是 014 给 DMA 消费者补的 API：返回实际推进的字节数，
  不复制数据。它与 `fifo_pop` 的消费者规则一致：只由消费者侧调用。
- RX FIFO 有两个中断入口（USART3 IDLE、DMA1 Stream1 TC），不是两个可并发生产者：
  两者同 NVIC 优先级（都 1），不会互相抢占，所以 `head` 的写入仍是串行的。代码用
  静态断言固定这个条件；如果将来让它们可抢占，必须加锁或改成单一生产者上下文。
  `common/fifo` 的“SPSC 无锁”条件仍然成立，但“单生产者”在这里指串行执行的生产者侧。
- TX FIFO 的消费者是 Stream 3 的中断；主循环的 `uart_tx_write` 是唯一生产者。
  主循环的 `uart_wait_for_rx()` 只读 RX FIFO；不跨方向使用。
- 公共组件仍不认识 MCU/RTOS；014 的 DMA 配置和中断绑定留在实验 `main.c`，与 013
  把 UART 驱动绑定留在实验层的做法一致。

### 为什么没有 printf、HAL 和 USART 数据中断

- 014 仍只链接 `platform_stm32f446ze_console_hw`，不链接 newlib/stdio 的 `_write` 版本。
  横幅和 STAT 响应由本地小函数拼进 `response_line[192]`，再整体放进 TX FIFO；
  没有堆、没有 printf 阻塞路径。这样 USART3 数据的常规搬运由 DMA 完成（RX 仍有
  landing→RX FIFO 的 SRAM 复制），时序不再被同步 printf 模糊。
- 直接寄存器配置与 008/010 一致，使用 CMSIS 的位宏/内联 NVIC 函数，不引入 HAL。
- USART3 只保留 `IDLEIE`；`RXNEIE/TXEIE/TCIE/PEIE/EIE` 都关闭。DMA 的数据请求由
  `DMAR`/`DMAT` 驱动，CPU 处理的是 DMA TC、IDLE 和错误事件，而不是每个字节。
- 008 提供了 DMA 流/标志背景；010 提供了“外设 paced + DMA moved + CPU batched”的
  half/full 交接；013 提供了 FIFO 与 WFI 背压。014 的组合把 013 的字节级生产者/消费者
  换成 DMA 事件 + `common/fifo` 的分块接口。

### 缓冲区、状态长度与内存

| 存储 | 大小 | 作用 |
|---|---:|---|
| `rx_dma_buffer[2][RX_DMA_SIZE]` | 2 × 128 B | RX DMA 的交替 landing 区 |
| `rx_storage` | 256 B | common RX FIFO；IDLE/TC ISR 生产，主循环消费 |
| `tx_storage` | 256 B | common TX FIFO；主循环生产，TX DMA 消费 |
| `response_line` | 192 B | 一次 '?' 响应的完整拼接（echo + CRLF + STAT + CRLF） |
| `rx_fifo` / `tx_fifo` | 16 B/个结构 | FIFO 索引/容量/指针的控制块（4 个 4 B 成员） |

- 128 B 的 DMA 块在 115200 8N1 下约 128 × 10 / 115200 = 11.1 ms；两块 128 B
  给主循环/复制留出两个事件的缓冲。
- RX FIFO 256 B 正好容纳两块 DMA 数据，便于观察“DMA 事件生产、主循环消费”的差；
  TX FIFO 256 B 能容纳一个最长的 STAT 响应（192 B 响应缓冲，实际最长约 175 B）。
- 响应最长约 175 B（干净状态首次 86 B；第二次在第一条响应完全发完后 `tx=145`，
  因字段长度增加响应约 87 B）。`RESPONSE_LINE_SIZE` 必须 ≥176 B（静态断言）；
  本实验取 192 B，为后续字段/调试留余量。
- FIFO 容量必须是 2 的幂，RX/TX 都取 256；`RX_FIFO_SIZE >= RX_DMA_SIZE`、
  `TX_FIFO_SIZE >= RESPONSE_LINE_SIZE` 都有静态断言。`RX_DMA_SIZE` 需能装入 16 位
  NDTR，`CHSEL` 必须是 3 位字段。`UART_IRQ_PRIORITY == DMA_IRQ_PRIORITY` 也有静态断言。
- 真实尺寸见“实现”：Debug/Release 的 RAM 都是 2624 B（data+bss，2.00%），
  ROM 分别为 4432 B / 5156 B（0.85% / 0.98%），没有堆分配。

### 错误处理边界（与 013 的差异）

- **013**：RXNEIE/PEIE（EIE=0）的中断路径让每个坏字节都能在 ISR 里被计数，并读 DR
  丢弃该字节；DMA 没有参与数据搬运。
- **014**：数据字节由 DMA 从 `USART3->DR` 读出；CPU 只在 IDLE 时读 SR（观察错误）和
  读 DR（清 IDLE/错误）。这样保持 DMA 路径简单，但换来两个限制：错误计数是 IDLE 采样，
  且坏字节已经由 DMA 写入缓冲，不会被本实验丢弃。正常 8N1/115200 下默认验收不触发
  错误路径；故障注入的预期也按这个边界写。
- **软件 drop 与硬件错误**：RX FIFO 满导致 `drop`；ORE/FE/NE/PE 是 USART 硬件错误；
  DMA TE/DME/FE 是 DMA 流错误；三者分开计数/显示，不混为一谈。
- **DMA 错误是致命的**：不自动清 FIFO、不重试、不重新配置。LD3 常亮、`dmaerr`
  非 0 后按复位恢复；TX 错误时 `uart_tx_write` 会停止等待以避免死锁。
- **PE** 在 8N1（PCE=0）下不可能发生；默认验收只检查 PE=0，开启校验属于延伸。

### 已知限制与下一步

- RX 仍有 **DMA landing → software FIFO 的 SRAM 复制**；主循环不是完全零拷贝。
  真正的零拷贝可以把一块大 circular DMA 缓冲直接当 RX 环形队列，用 producer 索引
  （NDTR/HT/TC/IDLE）供主循环消费；代价是要严格处理环形回绕和覆盖检测。
- RX DMA 的 IDLE 清标志/线错误观察存在 F4 的 SR→DR 竞态（上文）；默认操作可以工作，
  但不是逐字节线错误处理方案。
- DMA 流错误、USART 线错误与软件 drop 的处理都较保守；没有错误恢复。
- 没有 RTS/CTS 流控；PC 能持续发，而 RX 软件 FIFO 满时只能 drop。
- 没有行缓冲/协议解析/命令调度；'?' 只是唯一特殊命令。
- 没有 TCIE；若需要“最后一位已发出”或低功耗关 USART，需要补 TC 等待/中断。
- 高波特率或更强的实时负载下，需重新评估 ISR 复制时间、DMA 优先级和缓冲大小；
  014 的 128 B/双缓冲按 115200 和当前主循环负载设计。
- 014 不做 DMA 错误注入自动化、host-side DMA 仿真或 RX 覆盖检测自动化。

## 关键寄存器与操作

以下寄存器值按本实验 115200、PCLK1=45 MHz 的默认配置；调试器在已知状态（等待 RX、
TX 空闲、无错误）下可对照。参考值只用于验收，调试器修改会改变状态。

| 外设/寄存器 | 014 设置/期望 | 说明 |
|---|---|---|
| `RCC->AHB1ENR` | `DMA1EN=1` | DMA1 时钟（读回等待后使用） |
| `USART3->BRR` | `0x0187`（391） | 115200 8N1，OVER8=0；继承自平台 console |
| `USART3->CR1` | `0x201C` | UE/TE/RE/IDLEIE=1；RXNEIE/PEIE/TXEIE/TCIE=0 |
| `USART3->CR3` | `0x00C0` | DMAR/DMAT=1；EIE/CTSIE=0；无硬件流控 |
| `USART3->CR2` | `0x0000` | 1 stop，异步，无时钟输出 |
| `USART3->SR` | 空闲时错误位 0、IDLE 被清；TXE/TC 由发送状态决定 | IDLE 经 SR→DR 清除；错误位在 IDLE 中断中被采样 |
| `DMA1_Stream1->CR` | `0x08000417`（EN=1 时） | CHSEL=4 RX、MINC、TCIE/TEIE/DMEIE；DIR=00、PINC=0、CIRC=0、HTIE=0、8 位 |
| `DMA1_Stream1->PAR` | `0x40004804`（`&USART3->DR`） | USART3 基址 0x40004800，DR 偏移 0x04 |
| `DMA1_Stream1->M0AR` | `&rx_dma_buffer[uart_rx_dma_current]` | 当前 RX landing 缓冲 |
| `DMA1_Stream1->NDTR` | 128（启动时）；收到数据后递减；TC 重装 | 当前剩余未搬字节 |
| `DMA1_Stream1->FCR` | `0x0080`（FEIE） | 直接模式；只使能 FIFO 错误中断位 |
| `DMA1_Stream3->CR` | `0x08000456`（空闲 EN=0）/`0x08000457`（搬运中） | CHSEL=4 TX、DIR=01、MINC、TCIE/TEIE/DMEIE；CIRC=0、HTIE=0、8 位 |
| `DMA1_Stream3->PAR` | `0x40004804` | USART3->DR |
| `DMA1_Stream3->M0AR` | `&tx_storage[offset]` | 当前连续段的 FIFO 存储地址 |
| `DMA1_Stream3->NDTR` | 当前连续段长度；空闲为 0 | TC 后重新装载 |
| `DMA1_Stream3->FCR` | `0x0080` | 直接模式；FIFO 错误中断使能位 |
| `DMA1->LISR` | Stream1: TCIF1/TEIF1/DMEIF1/FEIF1；Stream3: TCIF3/TEIF3/DMEIF3/FEIF3 | LISR 低流共享；HISR 不用（未用 Stream4-7） |
| `DMA1->LIFCR` | 写 1 清对应标志 | ISR 只清自己流的标志 |
| NVIC | `USART3_IRQn=39`、`DMA1_Stream1_IRQn=12`、`DMA1_Stream3_IRQn=14` | 全部优先级 1，均使能 |

HTIE 没有使能：半传事件可能把 HTIF1/HTIF3 置位，但不会产生中断；TC 处理时用
`CHTIF1/CHTIF3` 与其他标志一起清零。不要把“LISR 里出现 HTIF”误判成多了一次中断。

### DMA 请求映射与中断线

RM0390 Table 28（DMA1 request mapping）中相关项：

| 请求 | Stream 0 | Stream 1 | Stream 2 | Stream 3 | Stream 4 | Stream 5 | Stream 6 | Stream 7 |
|---|---|---|---|---|---|---|---|---|
| Channel 4 | UART5_RX | **USART3_RX** | UART4_RX | **USART3_TX** | UART4_TX | USART2_RX | USART2_TX | UART5_TX |
| Channel 7 | — | TIM6_UP | I2C2_RX | I2C2_RX | **USART3_TX** | DAC1 | DAC2 | I2C2_TX |

- 014 选择 USART3_RX = DMA1 Stream1 Channel4，USART3_TX = DMA1 Stream3 Channel4；
  USART3_TX 的另一个映射（Stream4 Channel7）不使用。两者都在 DMA1，只需要打开
  `RCC_AHB1ENR_DMA1EN`。
- USART3 的 RX DMA 请求在 `RXNE` 时产生，DMA 读 DR 清 RXNE；TX DMA 请求在 `TXE`
  时产生，DMA 写 DR 清 TXE。`DMAR`/`DMAT` 由 USART CR3 控制。
- DMA1 的 IRQ12/IRQ14/USART3 IRQ39 向量已在 Debug/Release ELF 中核对指向
  `DMA1_Stream1_IRQHandler`、`DMA1_Stream3_IRQHandler`、`USART3_IRQHandler`。

## 事件流程

```text
USART3 RXNE  ──(DMA 请求)──> DMA1 Stream1 写入 rx_dma_buffer[current]
                                        │
                  ┌─────────────────────┴─────────────────────┐
                  │ IDLE (IRQ39)                              │ TC (IRQ12)
                  ▼                                           ▼
       读 SR/DR 清 IDLE；采错误位             记录已完成块/pos；切 current；
       count = 128 - NDTR；                   重装 M0AR/NDTR 并置 EN；
       rx_dma_publish_current(count)          复制旧块剩余 -> RX FIFO
                  │                                           │
                  └──────────────────┬────────────────────────┘
                                     ▼
                          common RX FIFO (ISR 生产)
                                     │ fifo_pop (main)
                                     ▼
                          main: echo / '?' 响应
                                     │ fifo_push (main)
                                     ▼
                          common TX FIFO (main 生产)
                                     │ DMA 取连续段
                                     ▼
                  DMA1 Stream3 写 USART3->DR ──(TC, IRQ14)──> fifo_consume(chunk)
                                                               uart_tx_bytes += chunk
                                                               启动下一段（若有）
```

主循环中的睡眠/WFI 关系：

```text
main:
  while (RX FIFO 空)      { disable; if empty WFI; enable; }
  while (pop RX byte)     { echo 或构造 '?' 响应 -> push TX FIFO -> tx_dma_start_if_idle(); }
  若 TX FIFO 满:          disable; 若 error 位=0 且 free=0 WFI; enable;
  等 DMA TC 中断推进 tail 后继续。
```

`uart_wait_for_rx()` 和 `uart_tx_write()` 都在 PRIMASK 临界区里完成“再检查 + WFI”，
以关闭中断恰好发生的丢失唤醒窗口；这与 013 的等待模式相同。USART IDLE、DMA TC/DMA
错误、TX DMA TC 都是可唤醒源。

## 实现

- 目标：`exp014_uart_dma`；源文件 [main.c](main.c)，构建文件 [CMakeLists.txt](CMakeLists.txt)。
  链接 `common`（含新增的 `fifo_consume` 的 fifo.c）和
  `platform_stm32f446ze_console_hw`；不链接 stdio/printf 适配层。
- 运行环境：PCLK1=45 MHz、HSE 板载晶振、SWD/ST-LINK VCP；与 011–013 相同。
- 主要代码结构：
  - `build_stats_response()`：快照 + 手写 STAT 行；
  - `rx_dma_publish_from/current()`、`rx_dma_rearm()`、`USART3_IRQHandler`、
    `DMA1_Stream1_IRQHandler`：RX landing/IDLE/TC；
  - `tx_dma_start_if_idle()`、`uart_tx_write()`、`DMA1_Stream3_IRQHandler`：TX FIFO 到 DMA；
  - `uart_wait_for_rx()`：RX FIFO 的 WFI 等待；
  - `main()`：时钟/GPIO/LED、FIFO、DMA/USART/NVIC 初始化、横幅、主循环。
- 内存/尺寸（由 `arm-none-eabi-size` 实测）：

| 配置 | text | data | bss | RAM (data+bss) | ROM (text+data) |
|---|---:|---:|---:|---:|---:|
| Debug | 4428 B | 4 B | 2620 B | 2624 B / 2.00% | 4432 B / 0.85% |
| Release | 5152 B | 4 B | 2620 B | 2624 B / 2.00% | 5156 B / 0.98% |

- 编译使用 `-Wall -Wextra -Wpedantic`，两个配置均 **编译 0 告警**；链接仍有 4 条
  newlib-nano/nosys 基线虚警（`_close/_lseek/_read/_write`），与 001–013 的链接环境一致。
- 符号检查：Debug/Release 均无 `printf/_write/malloc/_sbrk`；存在 `fifo_consume`/
  `fifo_push`、三个 IRQ handler；向量表 IRQ12/14/39 已核对。
- 主机侧对 `common/fifo` 做了满/空/回绕/容量 1/`fifo_consume` 越界钳制的临时测试并通过
  （测试文件不入库）。
- 未做：真实板上烧录/串口验收/DMA 波形/故障注入；见“验证与故障注入”与“验收记录”。

## 验证与故障注入

### 默认验收

1. **烧录/连接**：
   ```bash
   ninja -C build/debug flash_exp014_uart_dma
   ```
   或 VS Code F5 选择 `014 uart_dma`。串口 COMx = ST-Link VCP，115200 8N1、无流控、
   关闭终端本地回显。USB 接 ST-LINK 侧，不接 User USB OTG。上电/复位后 LD1 亮，
   LD2/LD3 灭，终端显示 `exp014: USART3 DMA echo @115200 8N1; send '?' for stats`。
2. **寄存器/向量检查**（复位后等待横幅、TX 空闲时，调试器读）：
   - `USART3->BRR=0x187`、`CR2=0`、`CR1=0x201C`、`CR3=0x00C0`；
     SR 错误位 0，RXNE/IDLE 清；空闲时 TXE/TC 按发送器状态。
   - `DMA1_Stream1->CR=0x08000417`、`FCR=0x80`、`PAR=0x40004804`、`M0AR` 指向当前
     landing 缓冲、NDTR≤128；`DMA1_Stream3->CR=0x08000456`（空闲）、`FCR=0x80`、
     `PAR=0x40004804`、NDTR=0；LISR 无未清标志（TC/误差位均为 0）。
   - NVIC 三个 IRQ 使能、优先级 1；向量 IRQ12/14/39 指向各自 handler。
3. **首个 '?'**：等横幅完整显示后只发一个 `?`（不要带回车/换行），预期：
   ```text
   ?
   STAT rx=1 drop=0 tx=59 stat=1 rxq=0 txq=0 ORE=0 FE=0 NE=0 PE=0 err=0x0 dmaerr=0x0
   ```
   如果发早了/横幅还在发，`tx` 可能小于 59、`txq` 可能非 0；等响应完整发完后再发
   第二个 '?'，应看到 `rx=2 tx=145 stat=2`（若期间没有额外输入/错误）。注意 STAT 自身
   的长度会随 `tx`/错误计数位数变化。
4. **普通回显与 IDLE 批处理**：输入 `abc`（慢速逐字符）应逐字节回显；一次粘贴 100 个
   普通字符（中间无停顿）时，主循环可以先不处理，等线路空闲（IDLE）后成批回显；
   数据顺序应与输入一致。这体现“以 IDLE 作为突发边界”的 DMA 行为，不是丢字节。
5. **RX DMA TC / 双缓冲**：连续发送至少 129 个普通字符（中间不要长时间停顿，或用脚本
   连续发），在调试器中观察：
   - 当前缓冲填满前 `DMA1_Stream1->NDTR` 从 128 递减；
   - TC 发生后 `uart_rx_dma_current` 翻转 0↔1，`M0AR` 切到另一块缓冲，`NDTR` 重装；
   - `DMA1->LISR.TCIF1` 被清除；`uart_rx_bytes`/`rxq` 随发布增加；
   - 未出现硬件 ORE（SR 错误位 0）、LD3 熄灭。
   可发 129、256、300 字节三组，观察 TC 次数和缓冲切换顺序。
6. **TX DMA chunk / 背压**：看 `uart_tx_dma_active`、`uart_tx_dma_chunk`、
   `DMA1_Stream3->NDTR`、`tx_fifo.head/tail` 和 STAT 的 `txq`：
   - 空闲时起一个 '?' 响应，TX 可能先发一个很小/然后较大的连续段；TC 后 `txq` 按 chunk
     下降，`tx` 跳到对应完成字节数；FIFO 头尾单调变化；
   - 连续发送大量 '?'（例如 256 个）造成输出放大：TX FIFO 满后主循环应停在
     `uart_tx_write()` 的 `__WFI()`，DMA TC 不断释放空间；此时 RX FIFO 满后新 '?' 会
     计入 `drop`，但 LD3 不应因软件 drop 点亮。安静后发 '?' 查看 `drop>0`、`tx/txq`。
   - 这组主要看“TX 侧不丢已入队数据、TX 满时主循环睡眠、RX 满时软件 drop”。
7. **CPU 睡眠**：在 `uart_wait_for_rx()` 或 TX 满的 WFI 处暂停，PC 应停在 `__WFI()`；
   DMA 配置/中断仍工作。不要在默认配置下用“CPU halt 后发 2 字节”来期待 ORE；
   CPU halt 不一定会让 DMA 停，与 013 的注入前提不同。
8. **线错误（可选故障注入）**：
   - 把终端改到错误波特率（如 9600）或错误 stop/parity，再复位发若干字节。
     IDLE 中断读 SR 时应观察到 FE/NE（可能 ORE），`uart_fe_count`/`uart_ne_count`/
     `uart_error_bits` 增加，LD3 常亮；回复可能含乱码/坏字节（本实验不丢弃已 DMA 的字节）。
     改回 115200 并复位后计数/LD3 恢复。
   - 若发送工具让线路一直没有空闲，错误计数可能延迟到下一次 IDLE 才出现；这是采样边界。
9. **ORE 注入（可选，需要让 DMA 路径停住）**：只 halt CPU 通常不够，因为 DMA 仍可能继续跑。
   可在调试器里临时停 Stream1 的请求/搬运（例如清 Stream1 EN 与 USART3 CR3.DMAR），
   连续发至少 2 个字节，再恢复/产生 IDLE 让 USART3 中断运行，SR 应看到 ORE、LD3 亮；
   这是人为故障，完成后按复位。该注入会破坏当前 DMA 缓冲状态，不作为默认验收。
10. **DMA 流错误（可选/破坏性）**：本实验会检测并停受影响的流、置 `dmaerr` 位、
    点亮 LD3；没有自动恢复。不建议在默认验收中通过改 DMA 寄存器注入；如果做，必须
    记录 `dmaerr` 位、确认对应方向停止、然后复位。错误恢复属于延伸。
11. **时钟失败（可选，沿用 005–013）**：临时让 HSE 不 ready/破坏时钟条件复位，LD3 亮、
    无横幅、`clock_status` 指向失败步骤；恢复后正常。不要长期 halt CPU 跑连续流；
    不要外接强驱动 PD8/PD9；不要用默认焊桥并接 CH340。

### 调试器 watch 建议

- RX：`uart_rx_dma_current`、`uart_rx_dma_pos`、`DMA1_Stream1->NDTR/M0AR/CR`、
  `DMA1->LISR`、`uart_rx_bytes`、`uart_rx_dropped`、`rx_fifo.head/tail`。
- TX：`uart_tx_dma_active`、`uart_tx_dma_chunk`、`DMA1_Stream3->NDTR/M0AR/CR`、
  `uart_tx_bytes`、`tx_fifo.head/tail`。
- 错误/时钟：`uart_error_bits`、`uart_dma_error_bits`、`uart_ore_count`/
  `uart_fe_count`/`uart_ne_count`/`uart_pe_count`、`clock_status`、LD3 对应 GPIOB ODR。

### 延伸（不做）

circular DMA + IDLE 的零拷贝 RX 环形队列、DMA double-buffer mode、逐字节线错误中断
（PEIE/EIE）与坏字节丢弃、DMA 错误恢复/重试、DMA TX 错误后的安全重同步、RTS/CTS 流控、
`printf` 经 `_write` 接到 TX FIFO/DMA、TCIE/发送完成与低功耗关 USART、行缓冲/协议解析/
CLI、校验/9 位/2 stop、更高波特率时序、host-side DMA 仿真、DMA 故障注入自动化。

## 验收记录

⬜ 待补（用户上板自行验收后填写）。

已完成的验证：Debug / Release 双配置编译通过，编译 0 告警（`-Wall -Wextra -Wpedantic`），
本实验链接 `common`（`fifo.c`，含新增 `fifo_consume`）与
`platform_stm32f446ze_console_hw`；产物尺寸见“实现”；符号表无
`printf`/`_write`/`malloc`/`_sbrk`；向量表 IRQ12/IRQ14/IRQ39 指向
`DMA1_Stream1_IRQHandler`/`DMA1_Stream3_IRQHandler`/`USART3_IRQHandler`；
`common/fifo` 另用主机 gcc 做了满/空/回绕/容量 1/consume 钳制的临时测试并通过
（测试文件未入库）；DMA 映射、IRQ 号、USART/DMA 位名与
RM0390 Table 28/§25.4.13/§25.6.1/§25.6.6 已核对；链接期 4 条 nosys 基线虚警与
001–013 一致。未做：上板烧录、终端回显/STAT 验收、DMA TC/IDLE 观测、WFI/背压、
drop/FE/ORE/DMA 错误注入——均留待上板练习。014 的 ROADMAP 状态仍为 🟡。

## 硬件连接

**014 与 011–013 相同：一块 NUCLEO-F446ZE + 一根接 ST-LINK 的 USB 线；不新增器件。**

- USB 接 ST-LINK 侧（不是 User USB OTG CN13）：供电 + SWD + VCP 共用。
- 串口终端：COMx = ST-Link VCP，115200 8N1、无流控、本地回显关闭。
- USART3：PD8=TX、PD9=RX，AF7；默认 SB5/SB6 ON 接 ST-LINK，SB7/SB4 也 ON 同时引到
  ST morpho（可探 PD8；不要外接驱动）。换 CH340 前先按 UM1974 §7.9 处理焊桥。
- LED：LD1 绿色（PB0）= console ready；LD2 蓝色（PB7）= 主循环每处理一个 RX 字节
  翻转（不是每次 DMA 事件）；LD3 红色（PB14）= IDLE 边界采样到 USART 线错误或
  DMA 流错误后粘滞点亮（软件 `drop` 不亮）。
- DMA 没有外部引脚可探；在调试器看 `DMA1_Stream1/3` 寄存器、`uart_rx_dma_*`/
  `uart_tx_dma_*` 和 FIFO 索引；LA 仍可探 PD8 看 115200 的 TX 波形。
- 调试器：同一 ST-LINK USB；watch `uart_*`、`USART3->SR/BRR/CR1/CR3`、`DMA1`、
  `rx_fifo.head/tail`、`tx_fifo.head/tail`、`clock_status`。CPU 在 WFI 中时，
  若用 `connect_assert_srst` 的 OpenOCD 配置，按平台 README 的睡眠连接注意事项处理。

## 依据

- RM0390 §9.3.3/§9.3.4 与 Table 28（DMA 事务、通道选择和 DMA1 请求映射：
  USART3_RX=Stream1 Channel4、USART3_TX=Stream3 Channel4，另有 Stream4 Channel7 的
  USART3_TX 映射）；DMA 寄存器与 TC/HT/TE/DME/FE 标志（§9.5）
- RM0390 §25.4.13 与 Figure 297/298（USART DMA 发送/接收流程、DMAR/DMAT、DMA TC/错误）、
  §25.4.2/§25.4.3（TXE/TC、RXNE、ORE/FE/NE/PE、SR→DR 清除序列）、
  §25.5/Table 163（USART 中断源）、§25.6.1（SR 的 IDLE/错误位与清除）、
  §25.6.6（CR3 的 DMAR/DMAT/EIE）
- PM0214 §3.11.12（WFI）、§4.3（NVIC）、§4.4.5（AIRCR/PRIGROUP）；Cortex-M4
  Generic User Guide（WFI 唤醒/PRIMASK）
- UM1974 §7.3、§7.9 与 Table 9/Table 12（ST-LINK VCP、USART3 PD8/PD9、焊桥）；
  DS10693 Table 11（引脚复用）
- CMSIS [`stm32f446xx.h`](../../third_party/STM32CubeF4/Drivers/CMSIS/Device/ST/STM32F4xx/Include/stm32f446xx.h)
  的 USART/DMA 位宏、USART3 基址/DR 地址、IRQ 号和 NVIC 定义；
  `core_cm4.h`（NVIC/WFI/PRIMASK 内建函数）
- STM32CubeF4 示例
  [`UART_ReceptionToIdle_CircularDMA`](../../third_party/STM32CubeF4/Projects/STM32446E-Nucleo/Examples/UART/UART_ReceptionToIdle_CircularDMA/Src/main.c)
  （circular DMA + IDLE/TC 事件和双缓冲用户回调的参考实现；014 采用 normal-mode 段
  + 双 landing 缓冲，不照搬 HAL 回调）
- 008 README（DMA 流/通道/标志）、010 README（DMA 半/全传与生产者/消费者交接）、
  013 README（common FIFO、WFI、TX 背压、STAT 契约）、011/012 README（VCP、UART 中断、
  WFI、错误契约与 printf 分层）
- common [`fifo.h`](../../common/fifo.h)/[`fifo.c`](../../common/fifo.c) 的 SPSC 契约与
  新增 `fifo_consume`；[common README](../../common/README.md)、[README_1](../../README_1.md)

[RM0390](../../docs/mcu/STM32F446/reference_manual/rm0390-stm32f446xx-advanced-armbased-32bit-mcus-stmicroelectronics.pdf) ·
[PM0214](../../docs/cortex_m/Cortex-M4/programming_manual/pm0214-stm32-cortexm4-mcus-and-mpus-programming-manual-stmicroelectronics.pdf) ·
[UM1974](../../docs/board/NUCLEO-F446ZE/user_manual/um1974-stm32-nucleo144-boards-mb1137-stmicroelectronics.pdf) ·
[DS10693](../../docs/mcu/STM32F446/datasheet/stm32f446mc.pdf) ·
[stm32f446xx.h](../../third_party/STM32CubeF4/Drivers/CMSIS/Device/ST/STM32F4xx/Include/stm32f446xx.h)
