add_executable(
    exp008_dma_mem2mem
    main.c
)

target_link_libraries(
    exp008_dma_mem2mem
    PRIVATE
    platform_stm32f446ze
)

set_target_properties(
    exp008_dma_mem2mem
    PROPERTIES
    OUTPUT_NAME "exp008_dma_mem2mem"
    SUFFIX ".elf"
)

# 烧录入口：ninja -C build/debug flash_exp008_dma_mem2mem（E1.3 起分 debug/release 目录）
stm32f446ze_add_flash_target(exp008_dma_mem2mem)

# 固件产物（E1.2）：.map / .bin / .hex / size
embedded_add_firmware_artifacts(exp008_dma_mem2mem)
