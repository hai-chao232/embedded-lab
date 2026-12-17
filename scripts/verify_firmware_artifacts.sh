#!/usr/bin/env bash
# ---------------------------------------------------------------------------
# scripts/verify_firmware_artifacts.sh —— 校验第一阶段固件 ELF 集合
#
# 用法：
#   bash scripts/verify_firmware_artifacts.sh build/debug
#   bash scripts/verify_firmware_artifacts.sh build/release
#
# CI 的 Build (Debug) / Build (Release) job 在构建后调用本脚本。E2 第一阶段
# 有 14 个实验，其中 007 有 timer_capture 和 pwm_source 两个 ELF，共 15 个。
#
# 按文件名清单检查而不是只数数量：即使删掉一个实验、又新增了另一个 target，
# 总数碰巧仍是 15 也能被发现。清单只保证第一阶段基线，后续阶段新增的额外 ELF
# 不会让本检查失败；如果要把新实验也纳入回归守护，把路径追加到 expected_elfs。
# ---------------------------------------------------------------------------
set -euo pipefail

prog=$(basename "$0")

die() {
    printf '%s: %s\n' "$prog" "$*" >&2
    exit 1
}

if [ "$#" -ne 1 ]; then
    printf 'usage: %s <build-dir>\n' "$prog" >&2
    exit 2
fi

build_dir=${1%/}
[ -d "$build_dir" ] || die "build directory not found: $build_dir"

expected_elfs=(
    "experiments/001_gpio_output/exp001_gpio_output.elf"
    "experiments/002_gpio_input/exp002_gpio_input.elf"
    "experiments/003_exti/exp003_exti.elf"
    "experiments/004_nvic/exp004_nvic.elf"
    "experiments/005_timer_tick/exp005_timer_tick.elf"
    "experiments/006_timer_pwm/exp006_timer_pwm.elf"
    "experiments/007_timer_capture/exp007_timer_capture.elf"
    "experiments/007_timer_capture/exp007_pwm_source.elf"
    "experiments/008_dma_mem2mem/exp008_dma_mem2mem.elf"
    "experiments/009_adc_potentiometer/exp009_adc_potentiometer.elf"
    "experiments/010_adc_timer_dma/exp010_adc_timer_dma.elf"
    "experiments/011_uart_polling/exp011_uart_polling.elf"
    "experiments/012_uart_irq/exp012_uart_irq.elf"
    "experiments/013_uart_ring_buffer/exp013_uart_ring_buffer.elf"
    "experiments/014_uart_dma/exp014_uart_dma.elf"
)

missing=0
for elf in "${expected_elfs[@]}"; do
    if [ ! -f "${build_dir}/${elf}" ]; then
        printf '%s: missing ELF: %s\n' "$prog" "${build_dir}/${elf}" >&2
        missing=1
    fi
done

if [ "$missing" -ne 0 ]; then
    die "phase-one firmware set is incomplete"
fi

printf '%s: verified %d phase-one ELF files in %s\n' \
    "$prog" "${#expected_elfs[@]}" "$build_dir"
