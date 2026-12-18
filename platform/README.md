# platform/ 板级粘合层

> 上级：[根 README](../README.md)

vendor 代码（`third_party/`）与实验之间的板级粘合。**每块板只有一份**，所有实验共享：
时钟、linker、板级封装、printf 重定向、openocd 适配。

## 三层边界（各管各的）

- `common/`：**既不认识 MCU，也不认识 RTOS**
- `platform/<board>/`：**只负责硬件平台，不知道应用用哪个 RTOS**（RTOS 移植放 `frameworks/<fw>/port/`）
- `frameworks/`：框架专属配置与移植

## 平台列表

| 目录 | 板卡 |
|------|------|
| `stm32f446ze/` | NUCLEO-F446ZE |

当前 001–022 的硬件基础路线只需 NUCLEO-F446ZE；这一层先提供共享的时钟、startup、linker、console 和烧录/调试配置。`board` 级封装与跨板平台接口按 [ROADMAP](../ROADMAP.md) 在 L2/L3 之后的移植阶梯阶段再引入。

## 规则

- 新增板卡：`platform/<board>/` 新目录 + 顶层 `CMakeLists.txt` 登记
- 板级信息（引脚、时钟来源）以 `docs/board/` 官方资料为准
