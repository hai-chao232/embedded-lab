add_executable(
    exp011_uart_polling
    main.c
)

target_link_libraries(
    exp011_uart_polling
    PRIVATE
    platform_stm32f446ze_console
)

set_target_properties(
    exp011_uart_polling
    PROPERTIES
    OUTPUT_NAME "exp011_uart_polling"
    SUFFIX ".elf"
)

# 烧录入口：ninja -C build/debug flash_exp011_uart_polling（E1.3 起分 debug/release 目录）
stm32f446ze_add_flash_target(exp011_uart_polling)

# 固件产物（E1.2）：.map / .bin / .hex / size
embedded_add_firmware_artifacts(exp011_uart_polling)
