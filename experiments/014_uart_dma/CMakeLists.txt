add_executable(
    exp014_uart_dma
    main.c
)

target_link_libraries(
    exp014_uart_dma
    PRIVATE
    common
    platform_stm32f446ze_console_hw
)

set_target_properties(
    exp014_uart_dma
    PROPERTIES
    OUTPUT_NAME "exp014_uart_dma"
    SUFFIX ".elf"
)

# 烧录入口：ninja -C build/debug flash_exp014_uart_dma（E1.3 起分 debug/release 目录）
stm32f446ze_add_flash_target(exp014_uart_dma)

# 固件产物（E1.2）：.map / .bin / .hex / size
embedded_add_firmware_artifacts(exp014_uart_dma)
