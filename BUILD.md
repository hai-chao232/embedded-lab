# 环境、构建与调试（E2 可复现基线）

> 上级：[根 README](README.md)

这份文档是 E2 的第一版“环境、构建、调试、产物分析”可复现说明。它回答三件事：

1. 要装哪些工具，**具体到哪个版本**；
2. 换一台新机器时，**按什么顺序把仓库从零构建出来**；
3. CI 和本地各负责验证什么，哪些事情仍需人工上板。

它不替代各实验 README 的“现象/验收”章节。

## 版本基线（E2）

| 用途 | 工具 | 版本 | 谁负责锁定/校验 |
|---|---|---|---|
| ARM 交叉编译 | **Arm GNU Toolchain** | **15.3.Rel2**（GCC 15.3.1） | CMake configure 校验；CI 下载归档并用 SHA256 校验 |
| 配置构建 | CMake | **4.4.3**（最低要求 3.21） | CI 通过 `requirements-build.txt` 精确安装；`cmake_minimum_required` 保证最低版本 |
| 执行编译 | Ninja | **1.13.2** | CI 通过 `requirements-build.txt` 精确安装 |
| 静态分析 | `cppcheck-wheel` | **1.5.1**（内含 Cppcheck 2.17.1） | CI 通过 `requirements-static-analysis.txt` 精确安装 |
| CI/工具脚本 | Python | **3.12** | CI 由 `actions/setup-python` 提供；本地仅用于工具链安装/静态分析时可自备 |
| 烧录/调试 | xPack OpenOCD | **0.12.0-7** | 仅本机 F5/烧录使用，不参与 CI 构建 |
| 调试/分析 | GDB / objdump / size | 随 Arm GNU Toolchain 15.3.Rel2 | 由同一工具链提供 |
| 第三方代码 | STM32CubeF4 | Git submodule 固定提交 | `git submodule update --init --recursive` |

补充：

- **Arm GNU Toolchain 是精确版本要求**：配置时校验 `--version`，不匹配默认直接失败；
- **CMake/Ninja 的本地版本**：CMake ≥3.21 都允许 configure；E2 实测基线是 CMake 4.4.3 + Ninja 1.13.2，CI 固定使用这两个版本；
- **Python 不是固件构建依赖**：正常 configure/build 不需要 Python；它只用于 CI 安装工具和可选静态分析；
- **OpenOCD** 只在烧录/调试时使用，CI 不要求它存在。

## 锁定点在哪里

| 锁定对象 | 位置 | 说明 |
|---|---|---|
| ARM 工具链期望版本 | [cmake/toolchain_check.cmake](cmake/toolchain_check.cmake) | configure 时检查，默认不一致即 `FATAL_ERROR` |
| ARM 工具链下载版本与 SHA256 | [.github/workflows/ci.yml](.github/workflows/ci.yml) | CI 下载官方 Linux x86_64 归档，先比对 SHA256 再解压 |
| CMake / Ninja 版本 | [requirements-build.txt](requirements-build.txt) | CI 构建 job 用 Python 精确安装 |
| Cppcheck 版本 | [requirements-static-analysis.txt](requirements-static-analysis.txt) | CI 静态分析 job 用 Python 精确安装 |
| 编译器适配和告警策略 | [cmake/warnings.cmake](cmake/warnings.cmake) | 基础告警 + `-Wshadow` / `-Wundef` / `-Wconversion`；本地 `-Werror` 由选项控制，CI 固定开启 |
| 构建类型与目录 | [CMakePresets.json](CMakePresets.json) | Debug=`build/debug`，Release=`build/release`；两条命令与 VS Code 共用 |
| third_party 版本 | [.gitmodules](.gitmodules) | STM32CubeF4 为 submodule，必须递归初始化 |
| 机器相关的调试器路径 | [.vscode/launch.json](.vscode/launch.json) | 含开发机的 OpenOCD/GDB 绝对路径；换机时需要本地修改，**不在 CI 构建链里** |

工具链归档来源和校验：

```text
https://gitlab.arm.com/api/v4/projects/tooling%2Fgnu-toolchains-for-arm/packages/generic/gnu-toolchain/15.3.rel2/arm-gnu-toolchain-15.3.rel2-x86_64-arm-none-eabi.tar.xz
同 URL 追加 .sha256asc 可取得官方校验值
```

当前 CI 锁定的归档 SHA256：

```text
463df9665c246fa13bab2102115bbf83440661b6eb70b44f3dfd4712ca30037a
```

如果上游重新上传同一个版本号但文件内容变化，SHA256 检查会失败。这是有意的：
**宁可让 CI 红掉，也不要无声地换掉编译结果。**

## 新机器从零构建

以下流程以 Windows 为主；Linux/CI 的等价步骤见下一节。命令都在仓库根目录执行。

### 1. 安装工具

1. **Arm GNU Toolchain 15.3.Rel2**
   - 从 Arm 官方下载页下载 15.3.Rel2 的 `arm-none-eabi` 包并安装/解压。
   - 把其 `bin/` 加入系统 `PATH`。
   - 打开新终端验证：
     ```powershell
     arm-none-eabi-gcc --version
     ```
     第一行应包含 `Arm GNU Toolchain 15.3.Rel2` 和 `15.3.1`。
2. **CMake 4.4.3 + Ninja 1.13.2**
   - 安装官方 CMake 和 Ninja，确保 `cmake`、`ninja` 在 `PATH` 中；或使用 Python 3.12 环境安装
     `requirements-build.txt` 中的精确版本（若装进虚拟环境，记得把该环境的 `Scripts`/`bin`
     目录加入 `PATH`）。
   - `cmake --version` 至少 3.21；建议与 E2 基线 4.4.3 一致。
3. **OpenOCD（烧录/F5 调试）**
   - 安装 xPack OpenOCD 0.12.0-7（或把现有 OpenOCD 加入 `PATH`）。
   - `flash_<target>` 通过 [scripts/flash.sh](scripts/flash.sh) 调用 `openocd`；
     Windows 上需要 Git Bash 或 MSYS2 的 bash，且可用 `OPENOCD` 环境变量指定可执行文件。
4. **Git / ST-Link 驱动 / VS Code 扩展**
   - Git 需支持 submodule；VS Code 需要 Cortex-Debug 扩展（调试用）。
   - USB 接 ST-LINK，确认 ST-Link VCP 串口和 SWD 可用。
5. **Python 3.12（可选）**
   - 仅在需要运行 CI 等价工具安装、`cppcheck` 静态分析时安装；正常构建固件不需要。

安装后至少确认：

```powershell
git --version
arm-none-eabi-gcc --version
cmake --version
ninja --version
openocd --version    # 仅烧录/调试需要
```

### 2. 获取代码与子模块

```powershell
git clone git@github.com:hai-chao232/embedded-lab.git
cd embedded-lab
git submodule update --init --recursive
```

GitHub 上已有 CI；也可以先看 [.github/workflows/ci.yml](.github/workflows/ci.yml) 的构建步骤，了解 CI 会在什么环境执行什么命令。

### 3. 配置与构建

```powershell
cmake --preset stm32f446ze-debug
cmake --build --preset debug

cmake --preset stm32f446ze-release
cmake --build --preset release
```

预期的关键输出：

- configure 阶段出现：
  ```text
  ARM toolchain baseline confirmed: Arm GNU Toolchain 15.3.Rel2 (GCC 15.3.1)
  -- Build type: Debug   （或 Release）
  ```
- 构建成功后，Debug/Release 各产生 **15 个 ELF**：
  - 14 个实验各 1 个；
  - 007 是双板实验，额外有 `exp007_pwm_source.elf`。
- 编译阶段为 0 告警；链接阶段的 `_close/_lseek/_read/_write` 等 nosys 提示属于 newlib-nano 基线，不是项目代码编译告警。
- 可用下面的命令检查第一阶段 15 个 ELF 是否齐全（Windows 用 Git Bash/MSYS2）：
  ```powershell
  bash scripts/verify_firmware_artifacts.sh build/debug
  ```
- 本地调试时想模拟 CI 的“告警即失败”：
  ```powershell
  cmake --preset stm32f446ze-debug -DEMBEDDED_WARNINGS_AS_ERRORS=ON
  cmake --build --preset debug
  ```

### 4. 调试与烧录

- 第一次按 F5 前检查 [.vscode/launch.json](.vscode/launch.json) 的三个机器相关路径：
  `serverpath`、`gdbPath`、`objdumpPath`。当前仓库提交的是主开发机的 `D:/app/...` 路径；
  换机器时把它们改成本机安装位置。只改本机路径时，不要把这类个人路径当成共享配置提交。
- 烧录示例：
  ```powershell
  ninja -C build/debug flash_exp001_gpio_output
  ```
- [.vscode/tasks.json](.vscode/tasks.json) 的 `build-debug` 与命令行共用 `cmake --build --preset debug`，不会另造一套构建逻辑。
- 产物位于 `build/<config>/experiments/<实验>/`：
  - `.elf`：调试器/烧录器使用；
  - `.bin`、`.hex`：裸机和烧录格式；
  - `.map`：链接布局、符号和 GCC 回收记录；
  - 链接结束时自动打印 Berkeley `size` 与 `--print-memory-usage` 报告。
- 手工分析示例：
  ```powershell
  arm-none-eabi-size build/debug/experiments/014_uart_dma/exp014_uart_dma.elf
  arm-none-eabi-objdump -h build/debug/experiments/014_uart_dma/exp014_uart_dma.elf
  ```

## 静态分析与本机工具

静态分析使用 `cppcheck-wheel`，版本由 [requirements-static-analysis.txt](requirements-static-analysis.txt) 锁定。建议放在独立 Python 虚拟环境，避免影响日常使用的 CMake/Ninja：

```powershell
python -m venv .venv-ci
.\.venv-ci\Scripts\python.exe -m pip install -r requirements-static-analysis.txt
.\.venv-ci\Scripts\python.exe scripts\static_analysis.py
```

Linux/macOS 对应：

```bash
python3 -m venv .venv-ci
.venv-ci/bin/python -m pip install -r requirements-static-analysis.txt
.venv-ci/bin/python scripts/static_analysis.py
```

脚本 [scripts/static_analysis.py](scripts/static_analysis.py) 的边界：

- 只分析 `common/`、`platform/stm32f446ze/`、`experiments/` 下的自有 C 源码；
- 忽略 `third_party/` 内 CMSIS 头文件的误报；
- 使用 `STM32F446xx`、`HSE_VALUE=8000000U` 和 GNU 编译器宏，让 CMSIS 选择正确的编译器适配头；
- 只做静态检查，不运行程序，不替代编译、测试或上板验收。

CI 的静态分析 job 执行同一脚本；脚本使用的固定版本在 CI 日志中打印。

## CI 做什么

[.github/workflows/ci.yml](.github/workflows/ci.yml) 在 `ubuntu-24.04` 的干净临时机器上运行：

1. **Build (Debug)** 与 **Build (Release)** 两个矩阵 job：
   - checkout（含递归 submodule）；
   - 安装 Python 3.12、`requirements-build.txt` 中精确版本的 CMake/Ninja；
   - 下载 Arm GNU Toolchain 15.3.Rel2 Linux x86_64 归档并校验 SHA256；
   - 校验编译器、CMake、Ninja 版本；
   - `cmake --preset ... -DEMBEDDED_WARNINGS_AS_ERRORS=ON`；
   - `cmake --build --preset debug|release`；
   - 用 `scripts/verify_firmware_artifacts.sh` 校验第一阶段 15 个 ELF 齐全；
   - 打印生成的 ELF 列表。
2. **Static analysis (Cppcheck)**：
   - 同样的干净 checkout/submodule；
   - 安装 `requirements-static-analysis.txt` 中精确版本的 Cppcheck 并校验版本；
   - 运行 `python scripts/static_analysis.py`。

告警作用域：`embedded_warnings` 是 target 级策略，`-Werror` 也会作用于 platform 目标中
参与编译的第三方 CMSIS 源文件（当前是 `system_stm32f4xx.c`），并不只限实验目录里的源码。
当前固定工具链/CubeF4 下为 0 告警；将来升级若厂商源码出现告警，应在该源文件上局部放宽，
而不是全局关闭 `-Werror`。

触发条件：push 到 `main`、任意 pull request、以及手动 `workflow_dispatch`。

CI **不做**：

- 不烧录、不连接开发板、不运行板级实验；
- 不能证明 LED/USART/DMA 等硬件现象正确；
- 不能替代各实验 README 的上板验收记录。

首次启用 CI 后，GitHub 仓库 Actions 页面应同时看到 Build(Debug)、Build(Release) 和静态分析三个 check。

**E2 首次验证（2026-12-17）**：[run 49987513342](https://github.com/hai-chao232/embedded-lab/actions/runs/49987513342)
的三个 job 全部成功：Debug 与 Release 均完成全量 configure/build，Cppcheck 静态分析通过。

## 日常命令速查

```text
# 配置（首次或 CMakeLists/预设变化后）
cmake --preset stm32f446ze-debug
cmake --preset stm32f446ze-release

# 构建全部实验
cmake --build --preset debug
cmake --build --preset release

# 只构建/烧录一个目标
ninja -C build/debug <target>
ninja -C build/debug flash_<target>

# 本地严格告警（= CI 编译策略）
cmake --preset stm32f446ze-debug -DEMBEDDED_WARNINGS_AS_ERRORS=ON
cmake --build --preset debug

# 可选静态分析
python scripts/static_analysis.py
```

## 升级工具或修改策略

1. 先在新工具链/新主机工具下本地完成 Debug/Release 全量构建，记录告警；
2. 若升级 Arm GNU Toolchain：
   - 修改 [cmake/toolchain_check.cmake](cmake/toolchain_check.cmake) 的版本基线；
   - 修改 [.github/workflows/ci.yml](.github/workflows/ci.yml) 的下载版本与 SHA256；
   - 更新本页版本表；
3. 若升级 CMake/Ninja/Cppcheck：分别修改 [requirements-build.txt](requirements-build.txt) /
   [requirements-static-analysis.txt](requirements-static-analysis.txt)，确保 CI 版本断言同步；
4. 若改变告警策略：修改 [cmake/warnings.cmake](cmake/warnings.cmake)，在本机与 CI 上分别验证；
5. 若新增/重命名第一阶段固件目标：更新 [scripts/verify_firmware_artifacts.sh](scripts/verify_firmware_artifacts.sh)
   中的期望 ELF 清单；
6. 提交后看 CI 三个 job 全部通过，再更新 ROADMAP/相关实验 README。

临时尝试未测试的工具链时，可用：

```powershell
cmake --preset stm32f446ze-debug -DEMBEDDED_ALLOW_UNTESTED_TOOLCHAIN=ON
```

这会把版本不符降级为警告；**CI 不打开此选项**，主干仍只接受测试过的工具链。

## 常见问题

- **configure 报 ARM toolchain 不在基线内**  
  安装 Arm GNU Toolchain 15.3.Rel2 并把 `bin/` 放回 PATH；仅临时试验时才用
  `-DEMBEDDED_ALLOW_UNTESTED_TOOLCHAIN=ON`。
- **找不到 CMSIS / startup / STM32CubeF4**  
  先执行 `git submodule update --init --recursive`。
- **F5 能找到 ELF，却起不来 OpenOCD/GDB**  
  检查 [.vscode/launch.json](.vscode/launch.json) 的 `serverpath`、`gdbPath`、`objdumpPath`。
- **`flash_<target>` 在 Windows 上失败**  
  需要 Git Bash 或 MSYS2 bash；单次可设 `OPENOCD` 环境变量指向 OpenOCD 可执行文件。
- **编译通过但 CI 红色**  
  看失败 job 的版本校验/configure/build 日志；CI 使用固定工具链与 `-Werror`，本地默认可能不启用 `-Werror`。
- **链接阶段出现 `_close/_lseek/_read/_write is not implemented`**  
  这是 newlib-nano/nosys 的基线提示，与项目源码告警分开；当前 CI 仍会通过。
- **CI 不能验证板级行为**  
  正确；请按各实验 README 的验收步骤在真实 NUCLEO-F446ZE 上验证。
