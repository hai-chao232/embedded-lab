# 实验 008：dma mem2mem 搬运

> **前置：005（时钟基线 + 中断模型）**，不依赖 006/007——那两个实验的验收状态不阻塞本实验。
> 时钟基线不变：HSE bypass 8 MHz → PLL → SYSCLK 180 MHz。DMA 挂在 AHB1，
> 直接以总线主机身份访问 SRAM，不经过 APB，也没有"定时器 ×2"那类换算。
> 008 新增的认知只有一个：**DMA 流本身**（CR / NDTR / PAR / M0AR / FCR / LISR / LIFCR）。

## 现象

黑盒行为规格：只描述外部可观察的行为，是写代码前的契约、烧录后的验收清单。

1. **初始态**：上电复位后 LD1 / LD3 均熄灭；时钟初始化、src 填充图案、DMA 配置完成后，
   DMA2 Stream 0 把 **256 个 32 位字（1024 字节）**从 `src[]` 搬到 `dst[]`。
2. **搬运完成**：传输完成中断置 `dma_done = 1`；CPU 醒来逐字校验，全部一致则
   `verify_ok = 1`、**LD1 常亮**；任一不一致则 `verify_ok = 0`、**LD3 常亮**，
   `verify_mismatches` / `first_bad_index` 给出差异数量与首个差异下标。
3. **搬运期间 CPU 零参与**：从 `EN = 1` 到 `TCIF0`，CPU 不执行任何一条针对数据的
   读写指令，主循环在 `__WFI()` 等待。验证手段：调试器在 EN 置位后立刻 halt 内核，
   `DMA2_Stream0->NDTR` 仍在递减、`dst[]` 仍在被填充（见"验证"第 4 条）。
4. **错误可见**：总线错误 / FIFO 错误任一发生，`dma_error_flags` 记录标志快照，
   LD3 常亮，不进入校验。正常路径该值恒 0。DMEIF（直接模式错误）在 mem2mem 里
   不会产生，`DMEIE` 保留为防御性使能。
5. **时钟失败路径**：`board_clock_init()` 失败时 LD3 常亮、DMA 不启动，
   `clock_status` 给出失败步骤（沿用 005/006/007 契约）。

第 1–2 条必须成立；第 3 条是本实验的核心命题；第 4–5 条是失败路径。

## 目的

核心一句话：**008 把"批量数据的每一次读写"从 CPU 手里拿走——006/007 交出去的是单个事件，008 交出去的是一整块数据。**

沿用前面建立的框架：中断（003/004/005）让硬件替 CPU **等事件**，但响应动作仍是 CPU 执行指令；
006/007 把**单个动作**（产生边沿、锁存时间戳）变成硬件行为。008 再进一步：

```text
CPU 的活：填 src 图案 → 配置流 → 写 EN=1 → 睡觉 → 被 TCIF0 叫醒 → 逐字校验
DMA 的活：读 src[i] → 写 dst[i] → 两边地址 +4 → NDTR -1，重复 256 次
          全程零 CPU 指令，EN 由硬件在结束时自动清零
```

"搬运"和"校验"刻意分给两个主人：DMA 搬，CPU 查。校验循环是普通 CPU 代码，
这正好让"哪些指令是 CPU 的、哪些不是"在代码结构上一目了然。

### 为什么是 mem2mem，为什么是 DMA2

- **mem2mem 是 DMA 的最小形态**：没有外设请求线、没有循环模式、软件置 EN 立即开始。
  认知点可以只落在流配置本身。外设请求（010 ADC、014 UART）和循环模式（010）
  是后面才加的那一层——和 005 选 TIM7、006 才加通道是同一个节奏。
- **只有 DMA2 能做 mem2mem**（RM0390 §9.3.7，原文："Only the DMA2 controller is
  able to perform memory-to-memory transfers"）。原因是 DMA2 的外设端口可以
  主机化访问内存总线；DMA1 不行，配置再对也搬不了。控制器选择没有自由度。
- **"内存"是角色不是芯片种类**：mem2mem 两端都是"给地址就能读写"的存储。
  本实验两端都在 SRAM1（`0x20000000`，链接脚本的 RAM 区）。Flash 读侧也算
  memory 端，但 Flash 写需要擦除时序，不能当普通目的端。启动代码确实会用 CPU
  指令把 `.data` 初值从 Flash 拷到 RAM（本固件 `.data` 只有 4 B 的
  `SystemCoreClock`，这个对照在本实验里是概念性的）；008 真正交给 DMA 的
  是 `src[]` 的 1 KB。

### 三层认知增量

- **外设/寄存器层**：DMA 流五件套 + 标志。
  - `RCC->AHB1ENR.DMA2EN` 开时钟（注意是 **AHB1**，不是 APB1）；
  - `PAR` = 源地址、`M0AR` = 目的地址（mem2mem 里"外设端口"读的是内存，
    所以 PAR 放 src——这个名字容易误导，写清楚）；
  - `NDTR = 256`：**单位是数据项不是字节**（RM0390 §9.3.11），PSIZE=word 时
    256 项 = 1024 字节；
  - `CR`：DIR=10（mem2mem）、PSIZE=MSIZE=10（字；字段值 `10` 才是 32 位）、
    MINC=PINC=1（双端递增）、TCIE/TEIE/DMEIE=1；CIRC=0（mem2mem 禁用循环，§9.3.7）；
  - `FCR`：DMDIS=1——mem2mem 不允许直接模式，RM0390 §9.5.10 说硬件会在
    DIR=10 且 EN=1 时**自动**把 DMDIS 置 1；软件写 1 是显式声明/确定性，
    不是"不写就报错"。FEIE 在 **FCR** 里，不在 CR（TEIE/DMEIE 才在 CR）；
  - `LISR` 读标志、`LIFCR` **写 1 清**（和 TIM 的 rc_w0 相反，这是新习惯）；
  - `EN` 置位即开始，**传输结束硬件自动清 EN**（§9.5.5），正常完成后无需软件清。
  - 验证：调试器 watch `NDTR / LISR / CR.EN`，内存窗口看 `dst[]`。
- **架构层**：第二个总线主机。
  - DMA 不是"更快的 memcpy"，是**另一个能独立访问总线的主机**：CPU halt 住它照搬；
  - CPU 与 DMA 共享 SRAM 带宽，总线矩阵仲裁——本实验数据量小看不出竞争，
    但"两个主机"的概念从这里建立，010 的环形 DMA + CPU 读缓冲会用到；
  - 中断的角色退回 003 的形态：**通知完成**，不承载搬运动作。ISR 只记标志，
    校验在 main——和 007"硬件锁存、CPU 算频率"同构。
  - 验证：halt 内核看 NDTR 照减（现象第 3 条）。
- **时钟/物理层**：DMA 在 AHB1，时钟门控位置与定时器不同；数据通路不经过
  PLL 换算，180 MHz 基线只是保持平台一致。无新增时钟认知。

刻意不做：外设请求（010/014）、循环/双缓冲模式（010）、半传输中断（013 的
ring buffer 再讲）、burst/FIFO 阈值调优、DMA1 对照（它做不了 mem2mem，对照无意义）。
单实验单认知点。

工程线：008 不新增工程设施，复用 E1 构建/烧录入口与 platform clock。

## 关键寄存器与操作

| 寄存器/位 | 作用 | 本实验设置 |
|---|---|---|
| `RCC->AHB1ENR.DMA2EN` | DMA2 时钟（**AHB1**） | 1 |
| `DMA2_Stream0->PAR` | "外设端"地址 = 源 | `(uint32_t)src` |
| `DMA2_Stream0->M0AR` | 内存端地址 = 目的 | `(uint32_t)dst` |
| `DMA2_Stream0->NDTR` | 数据项数（非字节） | 256 |
| `DMA_SxCR.DIR` | 方向 | `10` mem2mem |
| `DMA_SxCR.PSIZE / MSIZE` | 两端数据宽度 | `10` 字（32 位） |
| `DMA_SxCR.PINC / MINC` | 地址递增 | 1 / 1（每项 +4） |
| `DMA_SxCR.CIRC` | 循环模式 | 0（mem2mem 禁用） |
| `DMA_SxCR.TCIE / TEIE / DMEIE` | 完成/总线错误中断（DMEIE 防御性） | 1 / 1 / 1 |
| `DMA_SxFCR.DMDIS` | 直接模式禁用 | 1（mem2mem 下硬件也会自动置 1） |
| `DMA_SxFCR.FEIE` | FIFO 错误中断（**在 FCR**） | 1 |
| `DMA_SxFCR.FTH` | FIFO 阈值 | `00` 1/4（字/字单次传输合法） |
| `DMA_SxCR.EN` | 启动；结束硬件自动清 | 软件置 1 |
| `DMA2->LISR` | 流 0–3 标志（TCIF0 等） | 只读 |
| `DMA2->LIFCR` | 清标志，**写 1 清** | CTCIF0 等 |
| `NVIC_EnableIRQ(DMA2_Stream0_IRQn)` | IRQ56 → ISER1 bit24 | 优先级 1 |

> 位域取值提醒：`PSIZE`/`MSIZE` 的 `01` 是半字、`10` 才是字；`FTH` 的 `00` 是 1/4、
> `01` 才是 1/2（FCR 复位值 0x21 里就是 01，但整寄存器写 `DMDIS|FEIE` 会把它改成 00）。

容易踩的坑：

- **FEIE 在 FCR，不在 CR**：TEIE/DMEIE 在 CR，FEIE 在 FCR——三个错误中断使能
  分居两个寄存器，CMSIS 宏名分别是 `DMA_SxCR_TEIE` / `DMA_SxFCR_FEIE`。
  写错寄存器编译就报错（本实验第一版就撞了这个，编译器直接指出）。
- **PSIZE/MSIZE 的编码**：`01` 是半字，`10` 才是字。CMSIS 的
  `DMA_SxCR_PSIZE_1` / `MSIZE_1` 宏把字段置成 `10`，不要被 `_1` 后缀
  误导成"01"；照 `01` 配置只会搬 512 B，`first_bad_index` 会是 128。
- **FTH 的编码**：`00` 是 1/4，`01` 才是 1/2。FCR 复位值 0x21 里是 01，但
  整寄存器写 `DMDIS|FEIE` 会把它改成 00；单次传输下 1/4 合法，不影响功能。
- **mem2mem 不允许直接模式**：不是"DMDIS=0 会置 FEIF 拒绝配置"，而是硬件在
  DIR=10、EN=1 时自动把 DMDIS 置 1（RM0390 §9.5.10）。所以 DMDIS 写 0
  不是有效的故障注入，搬运会照常完成。
- **NDTR 单位是项**：PSIZE=word 时写 256 搬 1024 字节；想要"搬 N 字节"的直觉
  会在半字/字节宽度下翻车。本实验两端同宽，无 packing。
- **LIFCR 写 1 清**：与 TIM 的 SR（rc_w0，写 0 清）方向相反。从定时器实验过来
  的手感在这里是错的；写 `LIFCR = CTCIF0` 才是清，写 0 无效。
- **EN 不用软件清**：传输完成或总线错误时硬件自动清 EN（§9.5.5）。
  但重配置前仍要主动清 EN 并读到 0——这是 RM0390 §9.3.18 第 1 步，
  也是本实验 `main.c` 在清标志前做的事（调试器重载场景）。
- **WFI 与完成标志的竞态**：`while (!dma_done) __WFI();` 的“检查为 0 → WFI”
  之间如果正好被 DMA 中断打断，ISR 置位后返回，WFI 会在没有 pending 中断的
  情况下睡死；本实验在 check/WFI 外套了 `__disable_irq()/__enable_irq()`，
  WFI 对 masked pending IRQ 仍会唤醒，窗口因此关闭。
- **PAR 名字误导**：mem2mem 没有外设，但源地址仍写进 PAR（"外设端口"在
  DMA2 上被复用为内存读端口）。M0AR 才是目的。
- **CCM RAM 不可达**：`0x10000000` 的 CCM 只有 CPU 能直接访问，DMA 够不到。
  本固件数组全在 SRAM1（链接脚本只用了 `0x20000000` 区），不会踩到；
  将来若把缓冲放进 CCM 会静默搬不动，这是 F4 的经典坑，先记在这里。

## 应用层流程图

```text
前置：board_clock_init() → 180 MHz（失败：LD3 常亮 + WFI 死等）

初始化：
  GPIOB：PB0 / PB14 普通输出，熄灭
  src[i] = 0xA5A50000 | i（CPU 填充，256 字）
  RCC->AHB1ENR |= DMA2EN；回读
  Stream0：EN 清 0 并等待（§9.3.18，调试器重载场景）
  DMA2->LIFCR 清流 0 旧标志
  Stream0：PAR=src；M0AR=dst；NDTR=256
           CR：DIR=10，PSIZE=MSIZE=10，MINC=PINC=1，TCIE/TEIE/DMEIE=1
           FCR：DMDIS=1，FEIE=1，FTH=1/4（00）
  NVIC_EnableIRQ(DMA2_Stream0_IRQn)；__DSB()；__enable_irq()
        │
        ▼
  CR |= EN                           ← 搬运立即开始，无请求线
  while (!dma_done) { __WFI(); }     ← CPU 睡觉，DMA 独立搬 256 次
                                       （check/WFI 关中断，防丢唤醒）

DMA2_Stream0_IRQHandler：             ← 仅一次（完成或错误）
  错误标志？→ 快照 dma_error_flags，LIFCR 清，dma_done=1
  TCIF0？  → LIFCR 清，dma_done=1

main 醒来：
  dma_error_flags != 0 → LD3 常亮，死等
  否则逐字校验 dst[i] == 0xA5A50000|i（CPU 的活）
  全对 → verify_ok=1，LD1 常亮
  有错 → LD3 常亮，first_bad_index / verify_mismatches 可查
  while (1) { __WFI(); }             ← 一次性实验，完成后空闲
```

## 实现

| 文件 | 作用 |
|---|---|
| [`main.c`](main.c) | DMA2 Stream 0 mem2mem + 完成中断 + CPU 逐字校验；LD1 成功 / LD3 失败 |
| [`CMakeLists.txt`](CMakeLists.txt) | target `exp008_dma_mem2mem`、烧录入口、`.map/.bin/.hex` 产物 |
| [`board_clock.{h,c}`](../../platform/stm32f446ze/clock/board_clock.c) | 平台时钟，008 不改动 |

数据布局：`src[256]` 和 `dst[256]` 都是零初始化全局 → `.bss`（各 1 KB），启动
代码先清零；`src` 随后由 `pattern_fill()` 用 CPU 指令填图案。注意 `.data` 只有
4 B 的 `SystemCoreClock`，所以本实验**没有**"启动代码从 Flash 拷 1 KB 到 SRAM"
的对照；真正的对照是"CPU 填 `src` / 校验"与"DMA 搬 1 KB"。`dst` 是 `volatile`，
保证 CPU 校验时读到 DMA 写入的真实值。图案 `0xA5A50000 | i` 让每个字自带位置
指纹：地址错、递增卡住、搬一半，都会表现为具体的首个差异下标。

构建与烧录（E1 入口不变）：

```bash
cmake --preset stm32f446ze-debug
ninja -C build/debug flash_exp008_dma_mem2mem   # 构建 + 烧录 + verify + reset
```

固件占用（本机实测快照，Arm GNU Toolchain 15.3.Rel2）：

| 构建 | text | data | bss | RAM | ROM |
|---|---:|---:|---:|---:|---:|
| Debug `-Og -g3` | 2108 B | 4 B | 3636 B | 3640 B (2.78%) | 2112 B (0.40%) |
| Release `-O2` | 1868 B | 4 B | 3640 B | 3648 B (2.78%) | 1872 B (0.36%) |

RAM 比 005–007 大约 2 KB，是 `src[256]` / `dst[256]` 两块 1 KB 数组（都在
`.bss`）所致；`.data` 仍只有 4 B（`SystemCoreClock`），没有新增 Flash 初值。
链接期 4 条 nano.specs syscall 虚警同前。

## 验证与故障注入

**调试器 watch**

- `dma_done` / `dma_error_flags` / `verify_ok` / `verify_mismatches` / `first_bad_index`；
- `DMA2_Stream0->NDTR`：256 → 0；`CR.EN`：1 → 0（硬件自动清）；
- `DMA2->LISR`：TCIF0 置位后被 ISR 清掉；
- 内存窗口：`dst[]` 从全 0 变成 `0xA5A50000, 0xA5A50001, ...`。

**默认验收**

1. 烧录后 LD1 常亮、LD3 灭；`verify_ok = 1`、`verify_mismatches = 0`、
   `dma_error_flags = 0`。
2. 内存窗口逐字核对 `dst[i] == 0xA5A50000 | i`（i = 0..255），首尾各抽查几个。
3. `NDTR` 终值 0、`CR.EN` 终值 0——后者证明"硬件自动清 EN"不是文档传说。
4. **核心验证：halt 住 CPU 搬运照走**。在 `CR |= EN` 之后、`dma_done` 置位之前
   用调试器暂停内核（仓库未设 DBGMCU 冻结位，halt 时 DMA 照常运行），
   观察 `NDTR` 继续递减、`dst[]` 继续被填充；恢复后校验照常通过。
   这一条把"第二个总线主机"从文字变成现象。
   注：1024 字节搬运只需微秒级，手动 halt 很难卡进窗口——可临时把 `DMA_WORDS`
   改大（如 8192：两数组共 64 KB；16384 会被 `_Static_assert` 直接拦下，
   两数组 128 KB 已超出 SRAM1 预算），或改用断点+单步制造窗口，验收记录里写明手段。
5. 改 `DMA_WORDS`（如 64 / 1024）重新烧录：搬运量按值变化，校验仍全对。

**故障注入**

- **关 MINC**（写 0）：DMA 反复写 `dst[0]`，最后一次写入的是
  `src[255] = 0xA5A500FF`，`dst[1..]` 保持 0；所以
  `first_bad_index = 0`、`verify_mismatches = 256`。地址递增的作用一目了然。
- **关 PINC**：反复读 `src[0]`，dst 全是 `0xA5A50000`；`first_bad_index = 1`、
  `verify_mismatches = 255`。
- **NDTR 改 128**：只搬前半，`first_bad_index = 128`、`verify_mismatches = 128`。
- **PAR 改非法地址**（如 `0x10000000` CCM）：DMA 读不到源，TEIF 置位、
  `dma_error_flags` 非 0、LD3 亮——这是真正能走到错误路径的注入。
- **DMDIS 写 0**（直接模式）：**不是**故障注入——RM0390 §9.5.10 说 mem2mem +
  EN=1 时硬件会自动把 DMDIS 置 1，搬运照常，LD1 亮。保留这条是为了说明
  "mem2mem 不允许直接模式"是硬件兜底，不是软件必须写 1 才能工作。
- **把 dst 换成 CCM 地址**（`0x10000000` 区，需链接脚本配合，选做）：
  DMA 访问不到，TEIF 置位或数据不动——F4 经典坑的受控复现。

**延伸（不做）**：半传输中断（HTIE）+ 双缓冲是 013 ring buffer 的前置；
burst + FIFO 阈值调优属于性能主题；DMA1 外设搬运在 010/014 出现。

## 验收记录

⬜ 待补（用户上板自行验收后填写）。

已完成的验证：Debug / Release 双配置编译通过，编译 0 告警（`-Wall -Wextra -Wpedantic`），
产物尺寸见"实现"一节；关键寄存器位名/位域取值（PSIZE/MSIZE、FTH、DMDIS 等）按
CMSIS 头文件与 RM0390 核对。本次修订同时修正了初稿中 PSIZE/FTH 的位域取值、
DMDIS 的硬件行为与 MINC 故障注入的预期。未做：上板烧录、halt 验证、故障注入——
均留待上板练习。

## 硬件连接

**008 不新增硬件、不接线**：纯片内实验，只用板载 LD1 / LD3 和调试器。

- LD1（绿色）→ PB0，高电平 → ON：校验通过指示
- LD3（红色）→ PB14，高电平 → ON：时钟失败 / DMA 错误 / 校验失败指示
- SWD 调试器：watch 变量与内存窗口是本实验的主要观测手段（无 LA 需求）

不使用按键、第二块板、LA。

## 依据

- RM0390 §9.3.7（mem2mem：仅 DMA2、禁循环/直接模式、EN 即启动）、
  §9.3.11（数据宽度与 NDTR 单位）、§9.3.16（Flow controller：mem2mem 恒为
  DMA 流控，PFCTRL 硬件强制 0）、§9.3.18（流配置顺序：EN=0 才能改配置）、
  §9.3.19（错误管理：TEIF/FEIF/DMEIF 的触发条件）、§9.5.5（DMA_SxCR：EN 硬件
  自动清零条件）、§9.5.10（DMA_SxFCR：mem2mem + EN=1 时 DMDIS 由硬件置 1；
  FEIE 位位置）、§9.4（DMA 中断：LISR/LIFCR 标志与写 1 清）
- RM0390 §6（RCC：DMA2EN 在 AHB1ENR）
- 仓库链接脚本 `platform/stm32f446ze/linker/STM32F446ZE.ld`（RAM = 0x20000000 / 128 KB，
  .data / .bss 布局）
- CMSIS `stm32f446xx.h`（DMA2_Stream0_IRQn = 56、关键位宏逐一核对）
- 005/006/007 README（时钟失败契约、"硬件干活 / CPU 通知与校验"框架）

[RM0390](../../docs/mcu/STM32F446/reference_manual/rm0390-stm32f446xx-advanced-armbased-32bit-mcus-stmicroelectronics.pdf) ·
[UM1974](../../docs/board/NUCLEO-F446ZE/user_manual/um1974-stm32-nucleo144-boards-mb1137-stmicroelectronics.pdf)
