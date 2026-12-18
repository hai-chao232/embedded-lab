# platform/stm32f446ze/ 板级粘合层

> 上级：[platform/](../README.md)

**每块板只有一份**，所有实验共享。定位：vendor 代码（third_party）与实验之间的粘合。
（平台层的三层边界见上级 [platform/README.md](../README.md)，此处不重复。）

## 规划内容

001–022 的硬件基础路线只使用下表的 clock / startup / linker / console；`board` 级封装与跨板接口推迟到 ROADMAP 的移植阶梯阶段。

| 模块 | 说明 | 状态 |
|------|------|:----:|
| clock | ST-LINK MCO 8 MHz → **HSE bypass** → PLL → SYSCLK 180 MHz（板载无独立 HSE 晶振），AHB /1、APB1 /4、APB2 /2 | ✅ `clock/board_clock.c` |
| startup | 从 CubeF4 选 startup_stm32f446xx.s（gcc 版） | ✅ |
| irq | NVIC 配置、中断向量管理（内核部分知识归 `docs/cortex_m/`） | ⬜ 后续按需 |
| board | LED/按键引脚定义等板级封装 | ⬜ 移植阶梯阶段 |
| linker script | STM32F446ZE 内存布局（512K Flash / 128K SRAM） | ✅ |
| printf 重定向 | retarget 到板载 ST-Link 虚拟串口（USART3，PD8/PD9） | ✅ `console/board_console_stdio.c`（011 printf 层） |

## 调试连接注意

003/004 进入 `__WFI()` 后 CPU 会睡眠。`stm32f4x.cfg` 的 `DBGMCU_CR.DBG_SLEEP` 是在 examine-end 才置位的；如果目标已经在 sleep 中，直接 examine 可能失败（`Examination failed` / `reset will not halt`）。因此 `openocd.cfg` 配置了 `connect_assert_srst`：连接时先拉低 SRST，examine 完成后再释放。若换用没有把 SRST 接到目标的调试器/板子，这一行需要重新评估。

## clock 模块（Clock checkpoint）

`clock/board_clock.h` + `clock/board_clock.c`，所有实验共享一份。头文件是时钟树的**唯一来源**：

```c
board_clock_status_t s = board_clock_init();   // HSE bypass 8 MHz -> PLL -> 180 MHz
/* 之后：board_clock_hclk_hz() / pclk1_hz() / pclk2_hz()
        board_clock_apb1_timer_hz() / apb2_timer_hz() */
```

| 项 | 值 | 备注 |
|---|---:|---|
| HSE | 8 MHz | ST-LINK MCO，**bypass**；板上无晶振，不能按 crystal 模式起振 |
| PLL | M=4 N=180 P=2 Q=7 | VCO 输入 2 MHz（推荐值），VCO 360 MHz，SYSCLK 180 MHz |
| SYSCLK / HCLK | 180 MHz | AHB /1 |
| PCLK1 / TIM7CLK | 45 / 90 MHz | APB1 /4，定时器时钟 ×2 |
| PCLK2 / APB2 TIMx | 90 / 180 MHz | APB2 /2 |
| Flash | 5 WS + PRFTEN + ICEN + DCEN | 150–180 MHz 在 VOS1 下要 5 个等待周期 |

边界与坑：

- **`SystemCoreClock` 是 HCLK**，不是 TIM 时钟。算 TIM7 / 006 PWM 用 `board_clock_apb1_timer_hz()`；
  ×2 规则只在 APB 分频 ≠1 时成立，APB /1 时定时器就是 PCLK 本身。
- **F446 的 `VOS` 只在 PLL 打开后生效**：PLL 关闭时稳压器被强制在 scale 3，`PWR_CSR.VOSRDY` 一直是 0。
  正确顺序是 写 `VOS=11` → 开 PLL → 等 `PLLRDY` → 等 `VOSRDY`；先等 `VOSRDY` 会超时。
  这条约束写在 HAL `stm32f4xx_hal_pwr_ex.c` 的注释里，005 第一次上板就是踩在它上面。
- **`PLLQ=7` 得 51.4 MHz ≠ 48 MHz**：USB FS 要另开 PLLSAI，留给 022。
- 初始化失败返回 `board_clock_status_t` 枚举，不死循环：调用方决定怎么暴露（005 用 LD3 常亮 + `clock_status`）。
- 幂等：先切回 HSI、关 PLL 再重建，所以可以从复位状态调用，也可以从 180 MHz 状态再调用一次。
- 001–004 不调用它，仍跑复位默认的 HSI 16 MHz（它们的忙等和 SysTick 都按 16 MHz 写的）；
  时钟升级从 005 开始，这是有意的分界。
- 用 `_Static_assert` 把 RM0390 的约束（VCO 输入 1–2 MHz、VCO 100–432 MHz、SYSCLK ≤180 MHz、PLLN/PLLQ
  范围、5 WS）变成编译期检查：改一个因子，整棵树和所有实验一起重算或一起编译失败。

## console 模块（011 / 012）

`console/board_console.h` + `console/board_console.c` + `console/board_console_stdio.c`，分两层：

| 层 | API / 文件 | 内容 |
|---|---|---|
| 硬件层 | `board_console_hw_init()`、`board_console_putc()` / `board_console.c` | PD8/PD9 AF7、USART3 时钟/BRR/UE/TE/RE；轮询 putc；不碰 stdio/堆 |
| printf 层 | `board_console_init()`、`_write()` / `board_console_stdio.c` | 硬件层 + stdout 无缓冲；`printf` → `_write` → putc，`\n` → CRLF |

- **硬件**：USART3（PD8 TX / PD9 RX，AF7）→ 板载 ST-Link VCP；115200 8N1。默认 SB5/SB6 ON（VCP）；
  SB7/SB4 默认也 ON，PD8/PD9 同时连到 ST morpho（便于 LA，但不要外接驱动器）。改用 CH340 前先按 UM1974 §7.9 改焊桥。
- **`board_console_hw_init()`**：使能 GPIOD/USART3 时钟，配置 PD8/PD9 与 BRR（由 `board_clock_pclk1_hz()` 实时计算），
  清 SR/DR，`CR1 = UE` 后再置 `TE|RE`。不含 stdio/堆，也不含 RX 中断；012 使用它。
- **`board_console_init()`**：调用硬件层，然后 `setvbuf(stdout, NULL, _IONBF, 0)`；011 使用。
  必须在 `board_clock_init()` 成功后、第一次 `printf()` 之前调用。
- **`board_console_putc()`**：轮询 TXE 后写 DR；不等待 TC（关 USART/进低功耗前才需要）。
- **`printf()`**：newlib `_write` 重定向到上述 putc，`\n` 展开为 CRLF；stdout 无缓冲，不依赖堆缓冲区。
- **RX**：不在 console 层。011 自己轮询 `USART3->SR/DR`；012 在自己的 `USART3_IRQHandler` 里做
  RXNE/TXE/TC 中断收发；013 在同一类 ISR 里用 `common/fifo` 做 RX/TX 环形缓冲；014 把 RX/TX
  搬运交给 DMA1 Stream1/Stream3（Channel 4），USART3 只用 IDLE 中断通知短突发，公共 FIFO 仍是
  主循环与中断/DMA 之间的缓冲。
- **CMake**：两个 INTERFACE 目标：`platform_stm32f446ze_console_hw`（仅硬件层，012 链接）与
  `platform_stm32f446ze_console`（硬件层 + printf 层，011 链接）。001–010 两者都不链接。
- **代价**：newlib stdio 使 011 Debug text 比 010 多约 4 KB；链接期 5 条 nosys syscall 告警
  （`_close/_fstat/_isatty/_lseek/_read`，`_write` 已实现）。012 只链接硬件层，无 stdio，
  Debug text 约 3.4 KB。详见 [011 README](../../experiments/011_uart_polling/README.md) 与
  [012 README](../../experiments/012_uart_irq/README.md)。
