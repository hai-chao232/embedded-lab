add_executable(
    exp012_uart_irq
    main.c
)

target_link_libraries(
    exp012_uart_irq
    PRIVATE
    platform_stm32f446ze_console_hw
)

set_target_properties(
    exp012_uart_irq
    PROPERTIES
    OUTPUT_NAME "exp012_uart_irq"
    SUFFIX ".elf"
)

# 烧录入口：ninja -C build/debug flash_exp012_uart_irq（E1.3 起分 debug/release 目录）
stm32f446ze_add_flash_target(exp012_uart_irq)

# 固件产物（E1.2）：.map / .bin / .hex / size
embedded_add_firmware_artifacts(exp012_uart_irq)
