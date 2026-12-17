# ---------------------------------------------------------------------------
# E2：ARM GNU Toolchain 版本策略（configure 阶段校验）
#
# CMake toolchain 文件负责“找得到工具链”，本文件负责“是不是我们测试过的
# 那一版”。两者分开，是因为 CMAKE_C_COMPILER 要到 project() 之后才会被
# CMake 解析成实际路径；toolchain 文件执行得太早，拿不到可靠的版本输出。
#
# 版本策略：
#   - 精确锁定 Arm GNU Toolchain 15.3.Rel2（GCC 15.3.1）；
#   - 默认发现不一致就 configure 失败（fail fast），避免“悄悄换编译器”；
#   - 想试新工具链时可以显式传 -DEMBEDDED_ALLOW_UNTESTED_TOOLCHAIN=ON，
#     此时降级为 WARNING，方便本地试验；CI 不打开这个逃生门。
#
# 升级工具链时，需要同步更新：
#   1. 本文件的 EMBEDDED_ARM_TOOLCHAIN_BASELINE / EMBEDDED_ARM_GCC_BASELINE；
#   2. .github/workflows/ci.yml 的下载版本与 SHA256；
#   3. BUILD.md 的版本表。
# 忘记同步时，CI 的版本校验或下载校验会失败并指出问题。
# ---------------------------------------------------------------------------

set(EMBEDDED_ARM_TOOLCHAIN_BASELINE "15.3.Rel2")
set(EMBEDDED_ARM_GCC_BASELINE "15.3.1")

option(EMBEDDED_ALLOW_UNTESTED_TOOLCHAIN
    "Allow configure/build with an ARM toolchain other than the E2 baseline"
    OFF)

if(NOT CMAKE_C_COMPILER_ID STREQUAL "GNU")
    message(FATAL_ERROR
        "toolchain_check.cmake: expected a GNU C compiler, got "
        "'${CMAKE_C_COMPILER_ID}' from '${CMAKE_C_COMPILER}'.\n"
        "Use the arm-none-eabi toolchain via the stm32f446ze presets."
    )
endif()

execute_process(
    COMMAND "${CMAKE_C_COMPILER}" --version
    RESULT_VARIABLE _arm_version_result
    OUTPUT_VARIABLE _arm_version_output
    ERROR_VARIABLE _arm_version_error
    OUTPUT_STRIP_TRAILING_WHITESPACE
)

if(NOT _arm_version_result STREQUAL "0")
    message(FATAL_ERROR
        "toolchain_check.cmake: '${CMAKE_C_COMPILER} --version' failed "
        "(result: ${_arm_version_result}).\n${_arm_version_error}"
    )
endif()

string(REGEX REPLACE "[\r\n].*" "" _arm_version_first_line
       "${_arm_version_output}")

string(FIND "${_arm_version_first_line}"
       "Arm GNU Toolchain ${EMBEDDED_ARM_TOOLCHAIN_BASELINE}" _release_pos)
string(FIND "${_arm_version_first_line}"
       "${EMBEDDED_ARM_GCC_BASELINE}" _gcc_pos)

if((_release_pos EQUAL -1) OR (_gcc_pos EQUAL -1))
    set(_toolchain_mismatch_message
        "ARM toolchain is outside the E2 baseline.\n"
        "  expected: Arm GNU Toolchain ${EMBEDDED_ARM_TOOLCHAIN_BASELINE} "
        "(GCC ${EMBEDDED_ARM_GCC_BASELINE})\n"
        "  actual:   ${_arm_version_first_line}\n"
        "Install the pinned toolchain (see BUILD.md), or pass "
        "-DEMBEDDED_ALLOW_UNTESTED_TOOLCHAIN=ON only while experimenting "
        "with a new toolchain."
    )

    if(EMBEDDED_ALLOW_UNTESTED_TOOLCHAIN)
        message(WARNING "${_toolchain_mismatch_message}")
    else()
        message(FATAL_ERROR "${_toolchain_mismatch_message}")
    endif()
else()
    message(STATUS
        "ARM toolchain baseline confirmed: "
        "Arm GNU Toolchain ${EMBEDDED_ARM_TOOLCHAIN_BASELINE} "
        "(GCC ${EMBEDDED_ARM_GCC_BASELINE})"
    )
endif()
