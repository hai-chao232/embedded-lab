# 007 is a two-board experiment. Two firmware targets, one experiment directory:
#   exp007_timer_capture : board A, TIM2_CH1/PA0 input capture (the experiment)
#   exp007_pwm_source    : board B, TIM3_CH3/PB0 fixed 50% source (test fixture)
# The source is not a second cognitive point; it exists because 006's breathing
# envelope has no edges at 0%/100% duty, which breaks period measurement.
# See README "为什么不能直接用 006 当频率源".

add_executable(
    exp007_timer_capture
    main.c
)

target_link_libraries(
    exp007_timer_capture
    PRIVATE
    platform_stm32f446ze
)

set_target_properties(
    exp007_timer_capture
    PROPERTIES
    OUTPUT_NAME "exp007_timer_capture"
    SUFFIX ".elf"
)

# 烧录入口：ninja -C build/debug flash_exp007_timer_capture（板 A）
stm32f446ze_add_flash_target(exp007_timer_capture)

# 固件产物（E1.2）：.map / .bin / .hex / size
embedded_add_firmware_artifacts(exp007_timer_capture)


add_executable(
    exp007_pwm_source
    pwm_source.c
)

target_link_libraries(
    exp007_pwm_source
    PRIVATE
    platform_stm32f446ze
)

set_target_properties(
    exp007_pwm_source
    PROPERTIES
    OUTPUT_NAME "exp007_pwm_source"
    SUFFIX ".elf"
)

# 烧录入口：ninja -C build/debug flash_exp007_pwm_source（板 B）
stm32f446ze_add_flash_target(exp007_pwm_source)

embedded_add_firmware_artifacts(exp007_pwm_source)
