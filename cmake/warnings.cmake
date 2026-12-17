# ---------------------------------------------------------------------------
# 项目级编译告警策略（E1.1）
#
# 为什么是独立的 INTERFACE 目标，而不是塞进 platform：
#   - 告警策略属于"项目代码质量约束"，不属于某一块板；
#   - 任何 target 都能复用它（实验、将来的 host 侧测试、第二块板）；
#   - E2 的 -Werror 开关和更严格告警策略都在这里集中定义。
#
# 为什么由 platform 传递，而不是每个实验自己 link：
#   - 实验只链接 platform 就自动继承，不会出现"新实验忘了加一行，
#     基线静默失效"的情况；
#   - 想给某个 target 局部放宽时，在该 target 上追加覆盖选项即可，
#     例如 target_compile_options(<tgt> PRIVATE -Wno-pedantic)。
#     GCC 后出现的选项覆盖先出现的，所以无需改动本文件。
#     注意：不存在"不链接 platform 就关掉告警"这种退出方式——
#     不链接 platform 会同时失去 -mcpu、startup、linker script，target 根本构建不出来。
#
# 为什么带 COMPILE_LANGUAGE：
#   - 这三个选项只对 C/C++ 有意义，不必传给汇编（startup_stm32f446xx.s）。
# ---------------------------------------------------------------------------

option(EMBEDDED_WARNINGS_AS_ERRORS
    "Treat C/C++ compiler warnings as errors (CI passes ON explicitly)"
    OFF)

add_library(embedded_warnings INTERFACE)

target_compile_options(
    embedded_warnings
    INTERFACE
    $<$<COMPILE_LANGUAGE:C,CXX>:-Wall>
    $<$<COMPILE_LANGUAGE:C,CXX>:-Wextra>
    $<$<COMPILE_LANGUAGE:C,CXX>:-Wpedantic>
    # E2 逐项评估后纳入的策略告警。当前 14 个实验（GCC 15.3.1，Debug/Release）
    # 在加入这三项后仍为 0 编译告警；以后新增代码也必须接受这些检查。
    # -Wconversion 对寄存器/字节级代码可能较严格，确有必要时可在单个 target
    # 上局部关闭，而不是全局关掉。
    $<$<COMPILE_LANGUAGE:C,CXX>:-Wshadow>
    $<$<COMPILE_LANGUAGE:C,CXX>:-Wundef>
    $<$<COMPILE_LANGUAGE:C,CXX>:-Wconversion>
)

# E2 评估结论（2026-12）：在当前仓库上，ARM GNU Toolchain 15.3.Rel2 的
# GCC 15.3.1 对以上告警没有产生告警，因此在 CI 启用 -Werror。
# 本地默认只显示 warning、不把它升级为 error：工具链已被精确锁定，日常试验
# 更希望先看到完整告警列表；需要本地严格模式时可显式传
#   -DEMBEDDED_WARNINGS_AS_ERRORS=ON
# CI 固定传 ON，保证“警告不会被带入主干”。
#
# 注意作用域：embedded_warnings 是 target 级策略，-Werror 也会作用于 platform
# 目标中参与编译的第三方 CMSIS 源文件（当前是 system_stm32f4xx.c），并不只限
# 实验目录里的源码。当前固定工具链/CubeF4 下为 0 告警；将来升级若厂商源码出现
# 告警，应在那个源文件上局部放宽，而不是全局关闭 -Werror。
#
# 链接阶段 newlib-nano/nosys 的 _close/_lseek/_read/_write 等提示是库/链接层
# 基线告警，不受编译器的 -Werror 影响；不要把两者混在一起。
if(EMBEDDED_WARNINGS_AS_ERRORS)
    target_compile_options(embedded_warnings INTERFACE
        $<$<COMPILE_LANGUAGE:C,CXX>:-Werror>)
endif()
