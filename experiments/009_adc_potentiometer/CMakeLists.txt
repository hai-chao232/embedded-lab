add_executable(
    exp009_adc_potentiometer
    main.c
)

target_link_libraries(
    exp009_adc_potentiometer
    PRIVATE
    platform_stm32f446ze
)

set_target_properties(
    exp009_adc_potentiometer
    PROPERTIES
    OUTPUT_NAME "exp009_adc_potentiometer"
    SUFFIX ".elf"
)

# 烧录入口：ninja -C build/debug flash_exp009_adc_potentiometer（E1.3 起分 debug/release 目录）
stm32f446ze_add_flash_target(exp009_adc_potentiometer)

# 固件产物（E1.2）：.map / .bin / .hex / size
embedded_add_firmware_artifacts(exp009_adc_potentiometer)
