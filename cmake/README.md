# cmake/ 工具链配置

> 上级：[根 README](../README.md)

交叉编译与构建模型的定义入口，放**工具链级**与**项目级构建策略**两类 CMake 配置；业务构建逻辑在各目录自己的 CMakeLists 中。
环境工具版本、新机器 bootstrap、CI 与静态分析见 [BUILD.md](../BUILD.md)。

## 与构建入口的分工

| 文件 | 职责 |
|------|------|
| `CMakeLists.txt`（根） | 构建根入口：登记实验列表、组织 common / platform / experiments |
| `CMakePresets.json` | preset 入口：VS Code CMake Tools 与命令行共用同一套构建逻辑 |
| `cmake/arm-none-eabi.cmake` | 交叉编译工具链文件：编译器 / binutils 定位、裸机 System Name、交叉查找路径规则 |
| `cmake/toolchain_check.cmake` | E2 工具链版本策略：`project()` 之后校验 Arm GNU Toolchain 基线（15.3.Rel2 / GCC 15.3.1），不匹配默认 configure 失败；可用 `EMBEDDED_ALLOW_UNTESTED_TOOLCHAIN=ON` 仅在本地临时放宽 |
| `cmake/warnings.cmake` | 项目级编译告警策略（E1.1 + E2）：定义 `embedded_warnings` INTERFACE 目标；基础 `-Wall/-Wextra/-Wpedantic`，E2 增加 `-Wshadow/-Wundef/-Wconversion`；`EMBEDDED_WARNINGS_AS_ERRORS` 控制是否加 `-Werror`（CI 固定 ON）。注意这是 target 级策略，`-Werror` 也会作用于 platform 引入的 CMSIS 源文件 |
| `cmake/firmware.cmake` | 项目级固件产物策略（E1.2）：定义 `embedded_add_firmware_artifacts(<target>)`，生成 `.map/.bin/.hex` 并打印 size；由各实验显式调用 |
| `cmake/build_type.cmake` | 项目级 Debug / Release 构建模型（E1.3）：默认 Debug、类型白名单校验、显式定义各类型 C/CXX/ASM 标志（Debug=-Og -g3，Release=-O2 -DNDEBUG）；配合 presets 的独立构建目录 |
