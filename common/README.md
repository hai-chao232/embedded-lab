# common/ 可复用公共件

> 上级：[根 README](../README.md)

**既不认识 MCU，也不认识 RTOS** 的纯逻辑 / 数据结构组件，跨实验、跨框架复用。

## 组件

| 组件 | 文件 | 状态 |
|---|---|---|
| fifo（环形缓冲） | [`fifo.h`](fifo.h) / [`fifo.c`](fifo.c) | ✅ 013 首个使用者 |
| crc | — | ⬜ |
| utils（位操作 / 对齐 / 字节序 / 断言） | — | ⬜ |
| 协议解析（帧解析器） | — | ⬜ |
| 日志 / CLI 的纯逻辑部分 | — | ⬜ |

## fifo（013 落地）

`fifo_t` 是**单生产者/单消费者（SPSC）的字节环形缓冲**，首个使用者是实验 013。

```c
void fifo_init(fifo_t *fifo, volatile uint8_t *buffer, uint32_t capacity);
uint32_t fifo_used(const fifo_t *fifo);   /* 已占用字节数（快照） */
uint32_t fifo_free(const fifo_t *fifo);   /* 剩余空间（快照） */
uint32_t fifo_push(fifo_t *fifo, uint8_t value);  /* 1 = 成功，0 = 满 */
uint32_t fifo_pop(fifo_t *fifo, uint8_t *value);  /* 1 = 成功，0 = 空 */
```

契约：

- **容量必须是 2 的幂**。`head`/`tail` 是单调递增的 `uint32_t`（自然回绕），
  `used = head - tail`，存储位置 = `index & (capacity - 1)`；不要把索引手动归零。
- 存储由调用者提供（通常是 `volatile uint8_t[]`），组件不使用 heap/malloc。
- **一个方向只能有一个生产者、一个消费者**：`head` 只由生产者写，`tail` 只由消费者写。
  013 中 RX 是“USART3 ISR push / 主循环 pop”，TX 是“主循环 push / USART3 ISR pop”；
  两个方向各自无锁。若同一方向有多个生产者或消费者，调用者必须自行加锁。
- `head`/`tail` 和存储都按 volatile 访问；调用者负责保证容量、索引类型和上下文假设。
- `fifo_used`/`fifo_free` 是瞬时快照，在另一侧并发运行时可能稍旧；不要用它们做需要
  多步原子性的协议判断。
- `fifo_push` 在满时返回 0，**不覆盖**已有数据；`fifo_pop` 在空时返回 0。

完整用法和 013 的缓冲区语义见 [实验 013 README](../experiments/013_uart_ring_buffer/README.md)。

## 边界

- 不得 include 任何 vendor 头文件
- 不得依赖具体外设（板级依赖下沉 `platform/`）
- 不得依赖 RTOS API（需要 RTOS 的适配放 `frameworks/<fw>/`）
- 设计思想与 PAL 平台抽象的分层思想呼应
