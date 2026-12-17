# scripts/ 辅助脚本

> 上级：[根 README](../README.md)

烧录、调试、仪器辅助和静态分析的自动化入口。脚本不依赖实验具体内容：通过参数传 elf / 串口设备等，不写死实验路径。

## flash.sh

```bash
bash scripts/flash.sh <openocd.cfg> <firmware.elf>
```

把 ELF 烧进板子、校验并复位。CMake 的 `flash_<target>` 就是调用它，手工调试时也可以直接跑。

- openocd 默认从 PATH 找，可用 `OPENOCD=/path/to/openocd` 覆盖。
- Windows 需要 Git Bash 或 MSYS2 的 bash；WSL 的 bash 不行（它按 Linux 路径解释 `C:/...`）。
- 脚本必须是 LF 行尾，规则在仓库根 `.gitattributes`（`*.sh text eol=lf`）。

## static_analysis.py

```bash
python -m pip install -r requirements-ci.txt
python scripts/static_analysis.py
```

用固定版本的 Cppcheck（经 `cppcheck-wheel` 打包）分析 `common/`、`platform/stm32f446ze/`、
`experiments/` 下的自有 C 代码；忽略 `third_party` CMSIS 头文件中的误报。
这是 CI 的静态分析入口；建议在独立 Python 虚拟环境中安装依赖，避免影响日常 CMake/Ninja。

- 只做静态检查，不运行程序，不替代编译、测试或上板验收。
- 必须先把 `third_party/STM32CubeF4` submodule 拉全，否则脚本会报缺失 include 目录。
- 版本、参数、已知限制见 [BUILD.md](../BUILD.md)。
