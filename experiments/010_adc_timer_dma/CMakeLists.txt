add_executable(
    exp010_adc_timer_dma
    main.c
)

target_link_libraries(
    exp010_adc_timer_dma
    PRIVATE
    platform_stm32f446ze
)

set_target_properties(
    exp010_adc_timer_dma
    PROPERTIES
    OUTPUT_NAME "exp010_adc_timer_dma"
    SUFFIX ".elf"
)

# 烧录入口：ninja -C build/debug flash_exp010_adc_timer_dma（E1.3 起分 debug/release 目录）
stm32f446ze_add_flash_target(exp010_adc_timer_dma)

# 固件产物（E1.2）：.map / .bin / .hex / size
embedded_add_firmware_artifacts(exp010_adc_timer_dma)
