# common/ 可复用公共件

> 上级：[根 README](../README.md)

**既不认识 MCU，也不认识 RTOS** 的纯逻辑 / 数据结构组件，跨实验、跨框架复用。

## 组件

| 组件 | 文件 | 状态 |
|---|---|---|
| fifo（环形缓冲） | [`fifo.h`](fifo.h) / [`fifo.c`](fifo.c) | ✅ 013 首个使用者；014 用 `fifo_consume` 配合 DMA |
| crc | — | ⬜ |
| utils（位操作 / 对齐 / 字节序 / 断言） | — | ⬜ |
| 协议解析（帧解析器） | — | ⬜ |
| 日志 / CLI 的纯逻辑部分 | — | ⬜ |

## fifo（013 落地，014 扩展）

`fifo_t` 是**单生产者/单消费者（SPSC）的字节环形缓冲**，首个使用者是实验 013；
实验 014 的 TX DMA 在读完一段连续 FIFO 存储后，用 `fifo_consume()` 批量推进 `tail`。

```c
void fifo_init(fifo_t *fifo, volatile uint8_t *buffer, uint32_t capacity);
uint32_t fifo_used(const fifo_t *fifo);   /* 已占用字节数（快照） */
uint32_t fifo_free(const fifo_t *fifo);   /* 剩余空间（快照） */
uint32_t fifo_push(fifo_t *fifo, uint8_t value);  /* 1 = 成功，0 = 满 */
uint32_t fifo_pop(fifo_t *fifo, uint8_t *value);  /* 1 = 成功，0 = 空 */
uint32_t fifo_consume(fifo_t *fifo, uint32_t count); /* 消费者跳过 count 字节，返回实际消费值 */
```

契约：

- **容量必须是 2 的幂**。`head`/`tail` 是单调递增的 `uint32_t`（自然回绕），
  `used = head - tail`，存储位置 = `index & (capacity - 1)`；不要把索引手动归零。
- 存储由调用者提供（通常是 `volatile uint8_t[]`），组件不使用 heap/malloc。
- **一个方向的生产者侧、消费者侧各自不能被并发进入**：`head` 只由生产者写，`tail` 只由
  消费者写。013 中 RX 是“USART3 ISR push / 主循环 pop”，TX 是“主循环 push / USART3
  ISR pop”，两个方向各自无锁。
- 014 的 RX 有两个事件入口（USART3 IDLE 与 DMA1 Stream1 TC），但二者被放在**同一个 NVIC
  优先级**，不会互相抢占，因此 `head` 仍只有一个串行执行者；TX 则由主循环 push、DMA TC
  ISR 通过 `fifo_consume()` 推进 `tail`。若将来让多个生产者/消费者上下文可以互相抢占，
  调用者必须自己加锁或重新串行化，不能直接复用无锁假设。
- `head`/`tail` 和存储都按 volatile 访问；调用者负责保证容量、索引类型和上下文假设。
- `fifo_used`/`fifo_free` 是瞬时快照，在另一侧并发运行时可能稍旧；不要用它们做需要
  多步原子性的协议判断。
- `fifo_push` 在满时返回 0，**不覆盖**已有数据；`fifo_pop` 在空时返回 0。
- `fifo_consume` 不读取/复制数据，只把 `tail` 向前推，用于“DMA 已经从存储里读走这批
  字节”的消费者；`count` 大于当前占用量时只消费实际字节并返回实际值。

完整用法和缓冲区语义见 [实验 013 README](../experiments/013_uart_ring_buffer/README.md)
与 [实验 014 README](../experiments/014_uart_dma/README.md)。

## 边界

- 不得 include 任何 vendor 头文件
- 不得依赖具体外设（板级依赖下沉 `platform/`）
- 不得依赖 RTOS API（需要 RTOS 的适配放 `frameworks/<fw>/`）
- 设计思想与 PAL 平台抽象的分层思想呼应
