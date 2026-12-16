add_executable(
    exp013_uart_ring_buffer
    main.c
)

target_link_libraries(
    exp013_uart_ring_buffer
    PRIVATE
    common
    platform_stm32f446ze_console_hw
)

set_target_properties(
    exp013_uart_ring_buffer
    PROPERTIES
    OUTPUT_NAME "exp013_uart_ring_buffer"
    SUFFIX ".elf"
)

# 烧录入口：ninja -C build/debug flash_exp013_uart_ring_buffer（E1.3 起分 debug/release 目录）
stm32f446ze_add_flash_target(exp013_uart_ring_buffer)

# 固件产物（E1.2）：.map / .bin / .hex / size
embedded_add_firmware_artifacts(exp013_uart_ring_buffer)
