cmake_minimum_required(VERSION 3.20)

project(lugalos C ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

# Emits build/<target>/compile_commands.json -- editor tooling (clangd) has
# no other way to learn this project's real include paths, which are
# cross-compilation flags set below, not anything a default heuristic would
# guess. Without this, clangd falls back to guessing and gets nearly every
# header wrong; see the repo-root .clangd file for which build directory's
# database it's pointed at.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Determine Target Configuration (Default: RV32 NOMMU)
if(NOT DEFINED LUGALOS_TARGET)
    set(LUGALOS_TARGET "RV32_NOMMU" CACHE STRING "LugalOS target architecture (RV32_NOMMU, RV64_MMU, RP2350, K210)")
endif()

message(STATUS "Configuring LugalOS for target: ${LUGALOS_TARGET}")

# Default to a size-optimized build if the caller didn't request a specific
# one -- this is bare-metal/embedded code (RP2350 has limited flash), and an
# unset CMAKE_BUILD_TYPE previously meant no optimization flag at all
# (effectively -O0) regardless of what the caller intended (see A6/V6 in
# plan/2026-08-07_review_and_remediation.md: measured -Os at -17% text,
# -48% data on this codebase vs. the unoptimized default). Callers can still
# override with e.g. -DCMAKE_BUILD_TYPE=Debug.
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "MinSizeRel" CACHE STRING "Choose the build type." FORCE)
endif()

# Compiler & Linker Flags
set(COMMON_CFLAGS "-Wall -Wextra -Wformat-security -pedantic -ffreestanding -nostdlib -fno-builtin -fno-stack-protector -mcmodel=medany -ggdb")
set(COMMON_ASFLAGS "-ffreestanding -nostdlib -mcmodel=medany -ggdb")

set(KOBJ_SOURCES "")
if(LUGALOS_TARGET STREQUAL "RV32_NOMMU" OR LUGALOS_TARGET STREQUAL "RV64_MMU" OR LUGALOS_TARGET STREQUAL "VISIONFIVE2" OR LUGALOS_TARGET STREQUAL "ESP32C6")
    set(KOBJ_SOURCES kernel/kobj.c kernel/kobj_sched.c kernel/kobj_sys.c kernel/kobj_selftest.c kernel/kobj_utest.c
        kernel/uheap.c drivers/radio/osi_impl.c drivers/radio/uprintf.c drivers/radio/nvs_ram.c
        kernel/radio_osi_test.c)
    add_compile_definitions(CONFIG_KOBJ=1)
endif()
if(LUGALOS_TARGET STREQUAL "RV32_NOMMU")
    set(ARCH_MARCH "rv32imac_zicsr_zifencei")
    set(ARCH_MABI "ilp32")
    set(LINKER_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/linker/qemu-rv32.ld")
    add_compile_definitions(CONFIG_TARGET_RV32=1 CONFIG_NOMMU=1 CONFIG_MODE_M=1)
elseif(LUGALOS_TARGET STREQUAL "RV64_MMU")
    set(ARCH_MARCH "rv64gc_zicsr_zifencei")
    set(ARCH_MABI "lp64d")
    set(LINKER_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/linker/qemu-rv64.ld")
    add_compile_definitions(CONFIG_TARGET_RV64=1 CONFIG_MMU=1 CONFIG_MODE_S=1)
elseif(LUGALOS_TARGET STREQUAL "VISIONFIVE2")
    set(ARCH_MARCH "rv64imac_zba_zbb_zicsr_zifencei")
    set(ARCH_MABI "lp64")
    set(LINKER_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/linker/visionfive2.ld")
    add_compile_definitions(CONFIG_TARGET_RV64=1 CONFIG_MMU=1 CONFIG_MODE_S=1 CONFIG_SBI=1 CONFIG_BOARD_VISIONFIVE2=1)
elseif(LUGALOS_TARGET STREQUAL "RP2350")
    set(ARCH_MARCH "rv32imac_zicsr_zbs")
    set(ARCH_MABI "ilp32")
    set(LINKER_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/linker/rp2350.ld")
    add_compile_definitions(CONFIG_TARGET_RV32=1 CONFIG_NOMMU=1 CONFIG_MODE_M=1 CONFIG_BOARD_RP2350=1)
    # I7a, . One definition of
    # the flash map, reaching the compiler here and the linker below as
    # --defsym, so drivers/flashdisk.c and linker/rp2350.ld cannot disagree
    # about where the filesystem segment starts.
    # The RP2350-LCD-7 has 16 MB and a map of its own that builds on the common one.
    set(LUGALOS_FLASH_LAYOUT_FILE ${CMAKE_CURRENT_SOURCE_DIR}/cmake/flash_layout.cmake)
    if(DEFINED LUGALOS_BOARD_FILE AND LUGALOS_BOARD_FILE MATCHES "board-rp2350-terminal")
        set(LUGALOS_FLASH_LAYOUT_FILE ${CMAKE_CURRENT_SOURCE_DIR}/cmake/flash_layout_rp2350_terminal.cmake)
    endif()
    include(${LUGALOS_FLASH_LAYOUT_FILE})
    add_compile_definitions(
        LUGALOS_FLASHFS_BASE=${LUGALOS_FLASHFS_BASE}
        LUGALOS_FLASHFS_PHYS=${LUGALOS_FLASHFS_PHYS}
        LUGALOS_FLASHFS_SIZE=${LUGALOS_FLASHFS_SIZE}
        LUGALOS_IDENTITY_BASE=${LUGALOS_IDENTITY_BASE}
        LUGALOS_IDENTITY_PHYS=${LUGALOS_IDENTITY_PHYS}
        LUGALOS_IDENTITY_SIZE=${LUGALOS_IDENTITY_SIZE}
        LUGALOS_SLOT_A_PHYS=${LUGALOS_SLOT_A_PHYS}
        LUGALOS_SLOT_B_PHYS=${LUGALOS_SLOT_B_PHYS}
        LUGALOS_SLOT_SIZE=${LUGALOS_SLOT_SIZE}
        LUGALOS_SLOT_HDR_OFF=${LUGALOS_SLOT_HDR_OFF}
        LUGALOS_SLOT_SPAN=${LUGALOS_SLOT_SPAN}
        LUGALOS_BOOTREC_PHYS=${LUGALOS_BOOTREC_PHYS})
elseif(LUGALOS_TARGET STREQUAL "ESP32C6")
    # 45.4, . The C6's HP core is RV32IMAC (datasheet:
    # no F, no FPU), M and U with no S-mode (misa 0x40903105, read off this
    # silicon in 45.1), so the P4's recipe applies as it stands: CONFIG_MODE_M,
    # CONFIG_NOMMU, the generic RISC-V cross compiler (cmake/toolchain-
    # esp32c6.cmake), no IDF toolchain.
    set(ARCH_MARCH "rv32imac_zicsr_zifencei")
    set(ARCH_MABI "ilp32")
    set(LINKER_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/linker/esp32c6.ld")
    add_compile_definitions(CONFIG_TARGET_RV32=1 CONFIG_NOMMU=1 CONFIG_MODE_M=1
                            CONFIG_BOARD_ESP32C6=1 CONFIG_BOARD_ESP=1)
    # The flash map: one definition, reaching the boot code (where the OS image
    # is) here and tools/c6flash.py (the same numbers) through the manifest below.
    # the C6-MINI module (beside the P4s) has 4 MB, the C6-Zero 8 MB.
    if(LUGALOS_C6_MODULE STREQUAL "MINI")
        include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/flash_layout_esp32c6_mini.cmake)
    else()
        include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/flash_layout_esp32c6.cmake)
    endif()
    add_compile_definitions(
        LUGALOS_C6_FLASH_SIZE=${LUGALOS_C6_FLASH_SIZE}
        LUGALOS_C6_LOADER_BASE=${LUGALOS_C6_LOADER_BASE}
        LUGALOS_C6_LOADER_SIZE=${LUGALOS_C6_LOADER_SIZE}
        LUGALOS_C6_BOOTREC_BASE=${LUGALOS_C6_BOOTREC_BASE}
        LUGALOS_C6_SLOT_A_BASE=${LUGALOS_C6_SLOT_A_BASE}
        LUGALOS_C6_SLOT_B_BASE=${LUGALOS_C6_SLOT_B_BASE}
        LUGALOS_C6_SLOT_SIZE=${LUGALOS_C6_SLOT_SIZE}
        LUGALOS_C6_IDENTITY_BASE=${LUGALOS_C6_IDENTITY_BASE}
        LUGALOS_C6_IDENTITY_SIZE=${LUGALOS_C6_IDENTITY_SIZE})
elseif(LUGALOS_TARGET STREQUAL "ESP32P4")
    # E2, . The P4's HP cores are RV32IMAFC
    # (datasheet section 4.1.1.1), and we compile the IMAC subset: no float,
    # because nothing in this kernel uses one and a soft-float ABI keeps the
    # image and the trap frame the size they are on every other RV32 target;
    # no Zb, because revision <v3 silicon does not have it (E0 section 5) and
    # this board is v1.3. Same -march string tools/build_minimal_esp32p4.sh
    # proved on this exact chip in E1.
    #
    # CONFIG_MODE_M and CONFIG_NOMMU, like RP2350: the P4 implements M and U
    # with no S-mode, which E1 confirmed on silicon (misa = 0x40901125 -- U
    # set, S clear).
    set(ARCH_MARCH "rv32imac_zicsr_zifencei")
    set(ARCH_MABI "ilp32")
    set(LINKER_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/linker/esp32p4.ld")
    add_compile_definitions(CONFIG_TARGET_RV32=1 CONFIG_NOMMU=1 CONFIG_MODE_M=1 CONFIG_BOARD_ESP32P4=1 CONFIG_BOARD_ESP=1)

    # the flash map, on the same principle as RP2350's above -- one
    # definition, reaching the driver as compile definitions and the flashing
    # step below as generated arguments, so drivers/flash_esp32p4.c and the
    # esptool invocation cannot disagree about where the segment is.
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/flash_layout_esp32p4.cmake)
    add_compile_definitions(
        LUGALOS_P4_FLASH_SIZE=${LUGALOS_P4_FLASH_SIZE}
        LUGALOS_P4_FLASHFS_BASE=${LUGALOS_P4_FLASHFS_BASE}
        LUGALOS_P4_FLASHFS_SIZE=${LUGALOS_P4_FLASHFS_SIZE}
        LUGALOS_P4_FLASH_WRITABLE_FLOOR=${LUGALOS_P4_FLASH_WRITABLE_FLOOR}
        LUGALOS_P4_IDENTITY_BASE=${LUGALOS_P4_IDENTITY_BASE}
        # The update slots and boot records (drivers/ota_esp32p4.c, the loader
        # arch/riscv/esp32p4/loader.c), and where a boot the loader did not
        # start maps the execute-in-place half from
        # (arch/riscv/common/xip_esp32p4.c) -- one definition reaching all of
        # them, for the reason above.
        LUGALOS_P4_OSIMAGE_BASE=${LUGALOS_P4_OSIMAGE_BASE}
        LUGALOS_P4_OSIMAGE_SIZE=${LUGALOS_P4_OSIMAGE_SIZE}
        LUGALOS_P4_SLOT_A_BASE=${LUGALOS_P4_SLOT_A_BASE}
        LUGALOS_P4_SLOT_B_BASE=${LUGALOS_P4_SLOT_B_BASE}
        LUGALOS_P4_SLOT_SIZE=${LUGALOS_P4_SLOT_SIZE}
        LUGALOS_P4_BOOTREC_BASE=${LUGALOS_P4_BOOTREC_BASE}
        LUGALOS_P4_BOOTLOADER_BASE=${LUGALOS_P4_BOOTLOADER_BASE})

elseif(LUGALOS_TARGET STREQUAL "K210")
    set(ARCH_MARCH "rv64gc_zicsr_zifencei")
    set(ARCH_MABI "lp64d")
    set(LINKER_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/linker/qemu-rv64.ld")
    add_compile_definitions(CONFIG_TARGET_RV64=1 CONFIG_MMU=1 CONFIG_MODE_S=1 CONFIG_BOARD_K210=1)
else()
    message(FATAL_ERROR "Unknown LUGALOS_TARGET: ${LUGALOS_TARGET}")
endif()

# Append rather than overwrite: CMAKE_C_FLAGS/CMAKE_ASM_FLAGS may already
# carry caller-supplied flags (-DCMAKE_C_FLAGS=..., a CMake preset, etc.),
# which an unconditional set() here used to silently discard.
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} ${COMMON_CFLAGS} -march=${ARCH_MARCH} -mabi=${ARCH_MABI}")
set(CMAKE_ASM_FLAGS "${CMAKE_ASM_FLAGS} ${COMMON_ASFLAGS} -march=${ARCH_MARCH} -mabi=${ARCH_MABI}")
# No -T here: user programs (below) link against a different script, and two
# -T options on one command line is not a well-defined way to override one.
# Each target names the script it wants.
set(CMAKE_EXE_LINKER_FLAGS "-nostdlib -Wl,--gc-sections")

# Include Directories
include_directories(
    ${CMAKE_CURRENT_BINARY_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/arch/riscv/include
    ${CMAKE_CURRENT_SOURCE_DIR}/kernel/include
    ${CMAKE_CURRENT_SOURCE_DIR}/drivers/include
    ${CMAKE_CURRENT_SOURCE_DIR}/fs/include
    ${CMAKE_CURRENT_SOURCE_DIR}/net/include
    ${CMAKE_CURRENT_SOURCE_DIR}/libc/include
    ${CMAKE_CURRENT_SOURCE_DIR}/user/lisp/include
    ${CMAKE_CURRENT_SOURCE_DIR}/user/chibicc/include
    ${CMAKE_CURRENT_SOURCE_DIR}/user/ed/include
    ${CMAKE_CURRENT_SOURCE_DIR}/user/chess/include
    ${CMAKE_CURRENT_SOURCE_DIR}/user/zmachine
    ${CMAKE_CURRENT_SOURCE_DIR}/user/moonbase/include
    ${CMAKE_CURRENT_SOURCE_DIR}/user/ceres/include
)

# UBSan only makes sense on QEMU targets (bare metal has no abort/printf runtime)
if(LUGALOS_TARGET STREQUAL "RP2350" OR LUGALOS_TARGET STREQUAL "ESP32P4" OR LUGALOS_TARGET STREQUAL "ESP32C6" OR LUGALOS_TARGET STREQUAL "VISIONFIVE2" OR LUGALOS_TARGET STREQUAL "K210")
    option(ENABLE_SANITIZERS "Enable UBSan runtime sanitizers for bug catching" OFF)
else()
    option(ENABLE_SANITIZERS "Enable UBSan runtime sanitizers for bug catching" ON)
endif()

if(ENABLE_SANITIZERS)
    add_compile_options(-fsanitize=undefined -fno-sanitize-recover=all)

    # -fno-sanitize-recover=all makes the compiler treat the UBSan handler as
    # noreturn; if the handler merely logs and returns (the historical
    # behavior here), execution falls through into whatever the compiler
    # assumed was unreachable. UBSAN_PANIC makes the handlers actually halt,
    # so a fault is a deterministic stop instead of silently-continuing
    # corruption -- this is what lets the QEMU test runner detect faults at
    # all instead of them being swallowed mid-test.
    option(UBSAN_PANIC "Halt the system on UBSan fault instead of only logging" ON)
    if(UBSAN_PANIC)
        add_compile_definitions(CONFIG_UBSAN_PANIC=1)
    endif()
endif()

# The board: what the hardware is (cmake/lugalos_layers.cmake). One
# LUGALOS_TARGET can have several -- a bare Pico 2, the Pico-Clock-Green
# baseboard wiring the same pins to other parts, the RP2350-LCD-7. A preset
# names one with LUGALOS_BOARD_FILE; without one, the target's default. The
# K210 has no board file, so config generation is skipped there.
if(NOT DEFINED LUGALOS_BOARD_FILE)
    if(LUGALOS_TARGET STREQUAL "RV32_NOMMU")
        set(LUGALOS_BOARD_FILE "${CMAKE_CURRENT_SOURCE_DIR}/cmake/board-rv32-nommu.cmake")
    elseif(LUGALOS_TARGET STREQUAL "RV64_MMU")
        set(LUGALOS_BOARD_FILE "${CMAKE_CURRENT_SOURCE_DIR}/cmake/board-rv64-mmu.cmake")
    elseif(LUGALOS_TARGET STREQUAL "VISIONFIVE2")
        set(LUGALOS_BOARD_FILE "${CMAKE_CURRENT_SOURCE_DIR}/cmake/board-visionfive2.cmake")
    elseif(LUGALOS_TARGET STREQUAL "RP2350")
        set(LUGALOS_BOARD_FILE "${CMAKE_CURRENT_SOURCE_DIR}/cmake/board-rp2350.cmake")
    elseif(LUGALOS_TARGET STREQUAL "ESP32P4")
        set(LUGALOS_BOARD_FILE "${CMAKE_CURRENT_SOURCE_DIR}/cmake/board-esp32p4-nano.cmake")
    elseif(LUGALOS_TARGET STREQUAL "ESP32C6")
        set(LUGALOS_BOARD_FILE "${CMAKE_CURRENT_SOURCE_DIR}/cmake/board-esp32c6-zero.cmake")
    endif()
endif()

# The profile: what the node is for (cmake/lugalos_layers.cmake). A preset
# names one; without one, the target's usual persona.
if(NOT DEFINED LUGALOS_PROFILE)
    if(LUGALOS_TARGET STREQUAL "RV32_NOMMU" OR LUGALOS_TARGET STREQUAL "RV64_MMU" OR LUGALOS_TARGET STREQUAL "VISIONFIVE2")
        set(LUGALOS_PROFILE qemu)
    elseif(LUGALOS_TARGET STREQUAL "RP2350")
        set(LUGALOS_PROFILE chess)
    elseif(LUGALOS_TARGET STREQUAL "ESP32P4")
        set(LUGALOS_PROFILE workstation)
    elseif(LUGALOS_TARGET STREQUAL "ESP32C6")
        set(LUGALOS_PROFILE sensor)
    endif()
endif()

# Board and profile, read here so their choices decide the source list below,
# and again by cmake/gen_config.cmake for the generated header. Every
# LUGALOS_ENABLE_* except SMP comes from one of the two: the board names the
# drivers for its hardware, the profile the software. A -D on the command line
# does not override them; a different profile does.
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/lugalos_layers.cmake)
if(DEFINED LUGALOS_BOARD_FILE)
    set(LUGALOS_PROFILE_FILE ${CMAKE_CURRENT_SOURCE_DIR}/cmake/profile-${LUGALOS_PROFILE}.cmake)
    if(NOT EXISTS ${LUGALOS_PROFILE_FILE})
        message(FATAL_ERROR "LUGALOS_PROFILE=${LUGALOS_PROFILE}: no ${LUGALOS_PROFILE_FILE}")
    endif()
    lugalos_read_layers(${LUGALOS_BOARD_FILE} ${LUGALOS_PROFILE_FILE})
    message(STATUS "LugalOS: board ${LUGALOS_BOARD_FILE}, profile ${LUGALOS_PROFILE}")
endif()

# A dev image carries the self-tests, stress tests and demo commands the test
# suites drive; a release image (-DLUGALOS_DEV=OFF) leaves them out.
option(LUGALOS_DEV "Build the self-tests, stress tests and demo commands" ON)

# Endpoints this preset folds (66.7): their serve() runs in the caller's
# context, with no task of their own. A comma-separated list of endpoint
# names, e.g. "i2c" or "uart,blk,i2c"; empty folds nothing. A property of the
# preset, never of a driver (doc/history/adr/008_folded_endpoints.md).
set(LUGALOS_FOLD "" CACHE STRING "Endpoints to fold, comma-separated (e.g. i2c,uart)")

# A measurement, not a configuration: cap the page allocator at this many
# pages, to run a board on the heap a smaller chip would leave (66.10: an
# ESP32-C3's budget on a C6). 0 is no cap.
set(LUGALOS_HEAP_CAP_PAGES "0" CACHE STRING "Cap the heap at this many pages (0: no cap)")

# Feature flags, all set by the layers above and baked into lugalos_config.h
# below, so C code gates uniformly with #if CONFIG_ENABLE_CC on every target.
#
# Software, chosen by the profile:
#   LUGALOS_ENABLE_CC                the in-kernel C compiler (cc, chibicc)
#   LUGALOS_ENABLE_ED                the ed line editor
#   LUGALOS_ENABLE_CHESS             the chess engine
#   LUGALOS_ENABLE_ZMACHINE          the Z-machine v3 interpreter (user/zmachine); the
#                                    game itself is data, staged to /sd0/games/
#   LUGALOS_ENABLE_MOONBASE          Moonbase Lambda (user/moonbase), for the P4s' PSRAM and RGB565
#   LUGALOS_ENABLE_CERES             Ceres Alpha (user/ceres), likewise (SCROLLER is its old name)
#   LUGALOS_ENABLE_RIBBON_ANIMATION  the ribbon's window slide animation
#
# Drivers, chosen by the board for the hardware it carries:
#   LUGALOS_ENABLE_SPISD             SD card over SPI1 (RP2350). spisd_rp2350.c stubs itself
#                                    when off, so fs/vfs_server.c needs no matching #if.
#   LUGALOS_ENABLE_SDMMC             SD card on the SD/MMC host (ESP32-P4), stubbed the same way
#   LUGALOS_ENABLE_ST7735            the ST7735 TFT canvas (RP2350)
#   LUGALOS_ENABLE_TM1638            the TM1638 7-segment/keypad/LEDs (RP2350), its own flag:
#                                    useful without the display
#   LUGALOS_ENABLE_PICO_CLOCK_GREEN  the Pico-Clock-Green SM16106/SM5166P LED matrix and LDR
#   LUGALOS_ENABLE_DCF77             the DCF-77 longwave receiver (Pico-Clock-Green)
#   LUGALOS_ENABLE_GPS               a GPS module's pulse per second, the transfer standard
#                                    for calibrating the DCF-77 path
#
# And one build choice of the preset's own: LUGALOS_ENABLE_SMP, waking a
# second hart, behind a build-time gate that is OFF by default.
#
# The gate is the point, not a formality. Every board persona in this tree
# boots on one hart today, and a regression in second-hart bring-up must not
# be able to put that at risk -- the same reasoning built this
# mechanism for. With it off, arch/riscv/common/entry.S parks secondary harts
# exactly as it did before existed.
option(LUGALOS_ENABLE_SMP "Wake secondary harts (SMP multi-core support)" OFF)

# --- U-mode user programs ------
#
# Separately linked binaries, loaded from the filesystem and run in U-mode by
# arch/riscv/common/elf.c. They are built here rather than checked in because
# they are target-specific (RV32 vs RV64, ilp32 vs lp64d), and the filesystem
# image they ship in is generated per build anyway.
#
# The flags are the position-independence contract that linker/user.ld
# documents:
#   -mcmodel=medany                 PC-relative code and data (from COMMON_CFLAGS)
#   -mno-relax / -Wl,--no-relax     keep the linker from rewriting those into
#                                   gp-relative accesses; nothing sets gp here
#   -msmall-data-limit=0            ...and keep globals out of .sdata, which is
#                                   what gp-relative addressing exists for
#   -fno-jump-tables                a switch table is absolute addresses in .rodata
#   -fno-sanitize=all               UBSan calls land in the *kernel's* runtime
#
# A program that violates any of this does not fault mysteriously at run time:
# it either fails to link, or trips one of user.ld's ASSERTs by name.
set(USER_LINKER_SCRIPT ${CMAKE_CURRENT_SOURCE_DIR}/linker/user.ld)
set(USER_PROGRAMS uhello uisolate uspin uargs uchan ubig uwx uvfs)
set(USER_PROG_STAGED "")

foreach(uprog ${USER_PROGRAMS})
    add_executable(${uprog}.elf user/progs/${uprog}.c)
    target_compile_options(${uprog}.elf PRIVATE
        -fno-sanitize=all -Os -mno-relax -msmall-data-limit=0
        -fno-jump-tables -fno-common -fno-tree-loop-distribute-patterns)
    target_include_directories(${uprog}.elf PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/user/progs)
    target_link_options(${uprog}.elf PRIVATE
        -T${USER_LINKER_SCRIPT} -nostdlib -static -Wl,--no-relax -Wl,--build-id=none)
    set_target_properties(${uprog}.elf PROPERTIES LINK_DEPENDS ${USER_LINKER_SCRIPT})
    # Stripped: the loader reads the program headers out of the file, and an
    # unstripped binary is mostly debug sections that would be embedded
    # verbatim into the kernel's flash image.
    add_custom_command(TARGET ${uprog}.elf POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} --strip-all $<TARGET_FILE:${uprog}.elf>
                ${CMAKE_CURRENT_BINARY_DIR}/${uprog}.stripped
        COMMENT "Stripping user program ${uprog}.elf")
    list(APPEND USER_PROG_STAGED ${uprog})
endforeach()

# Large multi-page U-mode programs using user/libc + linker/user_large.ld.
set(USER_LARGE_LINKER_SCRIPT ${CMAKE_CURRENT_SOURCE_DIR}/linker/user_large.ld)
set(ULIBC_SOURCES
    user/libc/crt0.S
    user/libc/setjmp.S
    user/libc/ulibc.c
    user/libc/div64.c
    libc/string.c)

add_executable(ulibctest.elf user/progs/ulibctest.c ${ULIBC_SOURCES})
target_compile_options(ulibctest.elf PRIVATE
    -fno-sanitize=all -Os -mno-relax -msmall-data-limit=0
    -fno-jump-tables -fno-common -fno-tree-loop-distribute-patterns)
target_include_directories(ulibctest.elf PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/user/libc/include
    ${CMAKE_CURRENT_SOURCE_DIR}/libc/include
    ${CMAKE_CURRENT_SOURCE_DIR}/user/progs)
target_link_options(ulibctest.elf PRIVATE
    -T${USER_LARGE_LINKER_SCRIPT} -nostdlib -static -Wl,--no-relax -Wl,--build-id=none)
set_target_properties(ulibctest.elf PROPERTIES LINK_DEPENDS ${USER_LARGE_LINKER_SCRIPT})
add_custom_command(TARGET ulibctest.elf POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} --strip-all $<TARGET_FILE:ulibctest.elf>
            ${CMAKE_CURRENT_BINARY_DIR}/ulibctest.stripped
    COMMENT "Stripping user program ulibctest.elf")
list(APPEND USER_PROG_STAGED ulibctest)

# MicroPython U-mode ELF (mpy.elf)
set(MPY_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/micropython)
set(MPY_GENHDR_OUT ${CMAKE_CURRENT_BINARY_DIR}/mpy_genhdr)
file(GLOB MPY_PY_SOURCES CONFIGURE_DEPENDS "${MPY_DIR}/py/*.c")
file(GLOB MPY_LIBM_SOURCES CONFIGURE_DEPENDS "${MPY_DIR}/lib/libm/*.c")
list(REMOVE_ITEM MPY_LIBM_SOURCES "${MPY_DIR}/lib/libm/thumb_vfp_sqrtf.c")
set(MPY_FROZEN_C ${MPY_GENHDR_OUT}/mpy_frozen_content.c)
file(GLOB MPY_FROZEN_PY CONFIGURE_DEPENDS
    "${MPY_DIR}/extmod/asyncio/*.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/user/mpy/frozen/*.py")
add_custom_command(
    OUTPUT ${MPY_FROZEN_C}
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_mpy_frozen.py
            --mpy-dir=${MPY_DIR}
            --frozen-dir=${CMAKE_CURRENT_SOURCE_DIR}/user/mpy/frozen
            --out=${MPY_FROZEN_C}
    DEPENDS ${MPY_FROZEN_PY}
            ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_mpy_frozen.py
    COMMENT "Generating MicroPython frozen stdlib")

set(MPY_SOURCES
    ${MPY_PY_SOURCES}
    ${MPY_LIBM_SOURCES}
    ${MPY_DIR}/shared/runtime/gchelper_generic.c
    ${MPY_DIR}/shared/runtime/pyexec.c
    ${MPY_DIR}/shared/runtime/stdout_helpers.c
    ${MPY_DIR}/shared/readline/readline.c
    ${MPY_DIR}/extmod/modasyncio.c
    ${MPY_DIR}/extmod/modbinascii.c
    ${MPY_DIR}/extmod/modheapq.c
    ${MPY_DIR}/extmod/modjson.c
    ${MPY_DIR}/extmod/modrandom.c
    ${MPY_DIR}/extmod/modselect.c
    ${MPY_DIR}/extmod/modtime.c
    ${CMAKE_CURRENT_SOURCE_DIR}/user/mpy/mphalport.c
    ${CMAKE_CURRENT_SOURCE_DIR}/user/mpy/modlugal.c
    ${CMAKE_CURRENT_SOURCE_DIR}/user/mpy/modos_lugal.c
    ${CMAKE_CURRENT_SOURCE_DIR}/user/mpy/modsocket_lugal.c
    ${CMAKE_CURRENT_SOURCE_DIR}/user/mpy/modmachine_lugal.c
    ${CMAKE_CURRENT_SOURCE_DIR}/user/mpy/main.c)
set(MPY_GENHDR_FILES
    ${MPY_GENHDR_OUT}/genhdr/mpversion.h
    ${MPY_GENHDR_OUT}/genhdr/qstrdefs.generated.h
    ${MPY_GENHDR_OUT}/genhdr/moduledefs.h
    ${MPY_GENHDR_OUT}/genhdr/root_pointers.h)
set(MPY_INCLUDES
    ${CMAKE_CURRENT_SOURCE_DIR}/user/mpy
    ${MPY_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/user/libc/include
    ${CMAKE_CURRENT_SOURCE_DIR}/libc/include
    ${CMAKE_CURRENT_SOURCE_DIR}/user/progs)

# Extract exact arch/abi flags from CMAKE_C_FLAGS for preprocessor qstr pass
separate_arguments(MPY_GLOBAL_CFLAGS UNIX_COMMAND "${CMAKE_C_FLAGS}")
set(MPY_GEN_CFLAGS "")
foreach(_f ${MPY_GLOBAL_CFLAGS})
    if(_f MATCHES "^-march=" OR _f MATCHES "^-mabi=" OR _f MATCHES "^-mcmodel=")
        list(APPEND MPY_GEN_CFLAGS --cflag=${_f})
    endif()
endforeach()
set(MPY_GEN_INCS "")
foreach(_i ${MPY_INCLUDES})
    list(APPEND MPY_GEN_INCS --inc=${_i})
endforeach()

add_custom_command(
    OUTPUT ${MPY_GENHDR_FILES}
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_mpy_hdrs.py
            --cc=${CMAKE_C_COMPILER}
            --mpy-dir=${MPY_DIR}
            --out-dir=${MPY_GENHDR_OUT}
            ${MPY_GEN_CFLAGS}
            ${MPY_GEN_INCS}
            ${MPY_SOURCES}
    DEPENDS ${MPY_SOURCES}
            ${CMAKE_CURRENT_SOURCE_DIR}/user/mpy/mpconfigport.h
            ${CMAKE_CURRENT_SOURCE_DIR}/user/mpy/qstrdefsport.h
            ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_mpy_hdrs.py
    COMMENT "Generating MicroPython headers (qstr/moduledefs/root_pointers)")
add_custom_target(mpy_genhdr DEPENDS ${MPY_GENHDR_FILES})

add_executable(mpy.elf ${MPY_SOURCES} ${MPY_FROZEN_C} ${ULIBC_SOURCES})
add_dependencies(mpy.elf mpy_genhdr)
set(MPY_NOFP_FLAGS "")
if(ARCH_MARCH MATCHES "^rv64gc")
    set(MPY_NOFP_FLAGS -march=rv64imac -mabi=lp64)
endif()
target_compile_options(mpy.elf PRIVATE
    ${MPY_NOFP_FLAGS}
    -fno-sanitize=all -Os -mno-relax -msmall-data-limit=0
    -fno-jump-tables -fno-common -fno-tree-loop-distribute-patterns
    -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function
    -Wno-missing-field-initializers -Wno-implicit-fallthrough
    -Wno-cast-function-type -Wno-pedantic)
target_include_directories(mpy.elf PRIVATE
    ${MPY_INCLUDES}
    ${MPY_GENHDR_OUT})
set(USER_MPY_LINKER_SCRIPT ${CMAKE_CURRENT_SOURCE_DIR}/linker/user_mpy.ld)
target_link_options(mpy.elf PRIVATE
    ${MPY_NOFP_FLAGS}
    -T${USER_MPY_LINKER_SCRIPT} -nostdlib -static -Wl,-q -Wl,--no-relax -Wl,--build-id=none)
target_link_libraries(mpy.elf PRIVATE -lgcc)
set_target_properties(mpy.elf PROPERTIES LINK_DEPENDS ${USER_MPY_LINKER_SCRIPT})
add_custom_command(TARGET mpy.elf POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} --strip-all $<TARGET_FILE:mpy.elf>
            ${CMAKE_CURRENT_BINARY_DIR}/mpy.stripped
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/pack_pie_relocs.py
            $<TARGET_FILE:mpy.elf> ${CMAKE_CURRENT_BINARY_DIR}/mpy.stripped
    COMMENT "Stripping and packing relocations for mpy.elf")
list(APPEND USER_PROG_STAGED mpy)

# Generate Embedded Flash FAT32 image (flash_fs.c)
#
# Built from a staging directory rather than straight from tools/sd_root, so
# the generated user programs ship alongside the checked-in sources without
# either being written into the source tree.
set(SD_STAGE ${CMAKE_CURRENT_BINARY_DIR}/sd_root)
set(SD_STAGE_COMMANDS
    COMMAND ${CMAKE_COMMAND} -E rm -rf ${SD_STAGE}
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/tools/sd_root ${SD_STAGE})
# Staged into system/bin/, which is where the shell's search path looks (C1,
# ). Putting them at the volume root would
# still work when named by full path, but then nothing on any volume would be
# reachable by bare name and the convention would exist only on paper.
list(APPEND SD_STAGE_COMMANDS
    COMMAND ${CMAKE_COMMAND} -E make_directory ${SD_STAGE}/system/bin)
# The malformed ELF tests/runner.py's B12 case execs from /sd0. Generated, not
# checked in: `*.bin` in .gitignore means a checked-in copy never reached a
# fresh clone (tools/gen_badelf.py has the history).
list(APPEND SD_STAGE_COMMANDS
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_badelf.py ${SD_STAGE}/badelf.bin)
foreach(uprog ${USER_PROG_STAGED})
    list(APPEND SD_STAGE_COMMANDS
        COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_CURRENT_BINARY_DIR}/${uprog}.stripped
                ${SD_STAGE}/system/bin/${uprog}.elf)
endforeach()

list(APPEND SD_STAGE_COMMANDS
    COMMAND ${CMAKE_COMMAND} -E make_directory ${SD_STAGE}/fonts
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_CURRENT_SOURCE_DIR}/tools/fonts/NotoSerif-Regular.ttf
            ${SD_STAGE}/fonts/NotoSerif-Regular.ttf
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_CURRENT_SOURCE_DIR}/tools/fonts/Jomolhari-Regular.ttf
            ${SD_STAGE}/fonts/Jomolhari-Regular.ttf
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_CURRENT_SOURCE_DIR}/tools/fonts/NotoSansMath-Regular.ttf
            ${SD_STAGE}/fonts/NotoSansMath-Regular.ttf)

# Symbolic Computer Algebra System (CAS) library
list(APPEND SD_STAGE_COMMANDS
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/cas ${SD_STAGE}/cas)

# user/zmachine: shippable story files, built from the MIT ZIL sources in
# user/zmachine/games/<slug>/src (see each directory's README for the
# provenance chain; rebuild with games/<slug>/build.sh). /sd0/games/ is
# the directory for future titles the same way.  On-card names are plain
# 8.3 (ZORK1.Z3 ... ZORK3.Z3): the volume carries no long-filename
# entries, and a name like zork1-mit.z3 would arrive truncated to
# ZORK1-MI.Z3 anyway -- worse, silently, since the truncation happens in
# the image writer.
list(APPEND SD_STAGE_COMMANDS
    COMMAND ${CMAKE_COMMAND} -E make_directory ${SD_STAGE}/games
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_CURRENT_SOURCE_DIR}/user/zmachine/games/zork1/zork1-mit.z3
            ${SD_STAGE}/games/zork1.z3
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_CURRENT_SOURCE_DIR}/user/zmachine/games/zork2/zork2-mit.z3
            ${SD_STAGE}/games/zork2.z3
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_CURRENT_SOURCE_DIR}/user/zmachine/games/zork3/zork3-mit.z3
            ${SD_STAGE}/games/zork3.z3)

# The staged files are inputs, so editing one has to rebuild the image.
# Without this, changing init.lisp left the flash image holding the previous
# copy and no build step disagreed -- which surfaces as unrelated 9P transport
# tests failing on content that "should" match, because they compare what the
# image serves against what the source now says. CONFIGURE_DEPENDS so that
# adding a file re-runs the glob rather than needing a manual re-configure.
file(GLOB_RECURSE SD_ROOT_FILES CONFIGURE_DEPENDS
     ${CMAKE_CURRENT_SOURCE_DIR}/tools/sd_root/*)
file(GLOB_RECURSE CAS_FILES CONFIGURE_DEPENDS
     ${CMAKE_CURRENT_SOURCE_DIR}/cas/*)
set(STORY_FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/user/zmachine/games/zork1/zork1-mit.z3
    ${CMAKE_CURRENT_SOURCE_DIR}/user/zmachine/games/zork2/zork2-mit.z3
    ${CMAKE_CURRENT_SOURCE_DIR}/user/zmachine/games/zork3/zork3-mit.z3)

if(LUGALOS_ENABLE_MOONBASE AND (LUGALOS_TARGET STREQUAL "ESP32P4" OR LUGALOS_TARGET STREQUAL "VISIONFIVE2"))
    list(APPEND SD_STAGE_COMMANDS
        COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/user/moonbase/tools/pack_assets.py
                --sprites ${CMAKE_CURRENT_SOURCE_DIR}/user/moonbase/src/moon_sprites.c
                --textures ${CMAKE_CURRENT_SOURCE_DIR}/user/moonbase/src/moon_textures.c
                --out ${SD_STAGE}/games/moonbase.pak)
    set(MOONBASE_PAK_DEPS
        ${CMAKE_CURRENT_SOURCE_DIR}/user/moonbase/tools/pack_assets.py
        ${CMAKE_CURRENT_SOURCE_DIR}/user/moonbase/src/moon_sprites.c
        ${CMAKE_CURRENT_SOURCE_DIR}/user/moonbase/src/moon_textures.c)
else()
    set(MOONBASE_PAK_DEPS "")
endif()

# two forms of the same
# image, and which one is built is the whole point of the milestone.
#
#   RP2350  -- a raw flashfs.bin, flashed to its own region as flashfs.uf2.
#              Nothing of it is linked into lugalos.elf, which is what takes
#              the OS image from ~982 KB to ~470 KB and lets the filesystem be
#              updated without touching the OS (and vice versa).
#   QEMU    -- the embedded C array, as before. There is no flash map to place
#              a segment in on those targets, and for a ROMdisk inside a
#              hosted image, embedding is right rather than a compromise.
if(LUGALOS_TARGET STREQUAL "RP2350")
    set(FLASH_FS_OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/flashfs.bin)
    set(FLASH_FS_SOURCE "")
    set(FLASH_FS_COMMENT "Generating flashfs.bin (its own flash segment, not linked in)")
elseif(LUGALOS_TARGET STREQUAL "ESP32P4" OR LUGALOS_TARGET STREQUAL "ESP32C6")
    # E2,  (and 45.4 for the C6): built as a raw image, and linked
    # into nothing, because there is nowhere to put it yet.
    #
    # The QEMU form below is a 512 KB C array. This kernel is delivered by
    # `esptool load-ram` into 512 KB of L2MEM (linker/esp32p4.ld), so
    # embedding it is not a size trade-off here -- the image would not fit at
    # all, and could not be loaded. The RP2350 form needs a flash map, which
    # is E6's work.
    #
    # So the file is produced and left on disk: drivers/flashdisk.c reports a
    # zero-length image, /flash0 stays unmounted, and E6 has the artifact
    # ready the moment it has an address to write it to.
    set(FLASH_FS_OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/flashfs.bin)
    set(FLASH_FS_SOURCE "")
    set(FLASH_FS_COMMENT "Generating flashfs.bin (nowhere to put it until E6; not linked in)")
else()
    set(FLASH_FS_OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/flash_fs.c)
    set(FLASH_FS_SOURCE ${CMAKE_CURRENT_BINARY_DIR}/flash_fs.c)
    set(FLASH_FS_COMMENT "Generating embedded Flash FAT32 image flash_fs.c")
endif()

add_custom_command(
    OUTPUT ${FLASH_FS_OUTPUT}
    ${SD_STAGE_COMMANDS}
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/create_flash_fs.py ${FLASH_FS_OUTPUT} ${SD_STAGE}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/create_flash_fs.py ${CMAKE_CURRENT_SOURCE_DIR}/tools/create_sd_image.py
            ${SD_ROOT_FILES}
            ${CAS_FILES}
            ${STORY_FILES}
            ${MOONBASE_PAK_DEPS}
            ${CMAKE_CURRENT_SOURCE_DIR}/tools/fonts/NotoSerif-Regular.ttf
            ${CMAKE_CURRENT_SOURCE_DIR}/tools/fonts/Jomolhari-Regular.ttf
            ${CMAKE_CURRENT_SOURCE_DIR}/tools/fonts/NotoSansMath-Regular.ttf
            uhello.elf uisolate.elf uspin.elf uargs.elf uchan.elf ubig.elf uwx.elf uvfs.elf ulibctest.elf mpy.elf
    COMMENT "${FLASH_FS_COMMENT}"
)

# On RP2350 the image is not a source file, so nothing would build it without
# a target that depends on it. lugalos.elf is made to depend on this below.
if(LUGALOS_TARGET STREQUAL "RP2350" OR LUGALOS_TARGET STREQUAL "ESP32P4")
    add_custom_target(flashfs_image DEPENDS ${FLASH_FS_OUTPUT})
endif()

# Build-id header, regenerated (write-if-changed) before every build so it
# tracks commits without a re-configure. See cmake/gen_build_id.cmake.
#
# the OBJECT_DEPENDS fix below
# (fs/vfs_server.c PROPERTIES OBJECT_DEPENDS ${LUGALOS_BUILD_ID_HEADER})
# turned out not to fully close the staleness gap it was written to close --
# found recurring again, months later, on a build that had nothing to do
# with vfs_server.c itself. Root cause: OBJECT_DEPENDS only tells ninja "this
# object depends on this *file*"; it does not tell ninja *what produces that
# file*, since add_custom_target() (used below) has no OUTPUT of its own for
# CMake to wire in. Ninja was therefore free to check vfs_server.c.o against
# whatever mtime lugalos_build_id.h already happened to have -- possibly
# *before* this run's regeneration had touched it -- rather than being forced
# to run the regeneration first. `touch fs/vfs_server.c` before rebuilding
# masked the symptom every time it was tried (a real recompile always picks
# up the current header content off disk regardless of ninja's dependency
# graph), which is exactly why it looked fixed each time.
#
# Fixed properly this time with a real producer/consumer edge: an
# add_custom_command(OUTPUT ...) actually tells CMake "this command produces
# this file," which is what makes OBJECT_DEPENDS below wire in a real
# ordering edge, not just an mtime comparison against an orphan path. The
# SYMBOLIC _always_rebuild marker is the standard CMake+Ninja idiom for
# "always considered out of date" (Ninja otherwise assumes any OUTPUT that
# already exists on disk, with no changed input, needs no rework) -- an empty
# command with no real output file, marked SYMBOLIC so its own "existence"
# is never mtime-checked, only ever treated as permanently dirty.
add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/_always_rebuild
    COMMAND ${CMAKE_COMMAND} -E true)
set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/_always_rebuild PROPERTIES SYMBOLIC 1)

set(LUGALOS_BUILD_ID_HEADER ${CMAKE_CURRENT_BINARY_DIR}/lugalos_build_id.h)
execute_process(COMMAND ${CMAKE_COMMAND}
    -DSRC=${CMAKE_CURRENT_SOURCE_DIR} -DOUT=${LUGALOS_BUILD_ID_HEADER}
    -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/gen_build_id.cmake)
add_custom_command(OUTPUT ${LUGALOS_BUILD_ID_HEADER}
    COMMAND ${CMAKE_COMMAND}
        -DSRC=${CMAKE_CURRENT_SOURCE_DIR} -DOUT=${LUGALOS_BUILD_ID_HEADER}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/gen_build_id.cmake
    DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/_always_rebuild
    COMMENT "Refreshing build id")
add_custom_target(lugalos_build_id ALL DEPENDS ${LUGALOS_BUILD_ID_HEADER})

# fs/vfs_server.c embeds LUGALOS_BUILD_ID (served as /proc/buildid) -- without
# this, ninja has no ordering edge between "regenerate the header" and
# "compile the one file that includes it" (add_dependencies() below only
# orders the custom target before the final *link*, not before individual
# compiles), so vfs_server.c.o could be compiled from the *previous* run's
# header content while this run's freshly-regenerated header sits on disk
# unused until the next build. Found by hand: tests/hw/flash.py's --verify
# reported a build-id mismatch on three consecutive real flashes even
# though the board visibly had the new firmware (a working heartbeat LED
# that could not have existed in the old build) -- `touch fs/vfs_server.c`
# and rebuilding made the mismatch vanish, confirming a stale object, not a
# bad flash. OBJECT_DEPENDS is the property that actually closes this: it
# forces both the ordering and the rebuild-on-change ninja would otherwise
# only get by accident of GCC's own header-scanning already having seen a
# newer mtime by the time it ran.
set_source_files_properties(fs/vfs_server.c PROPERTIES OBJECT_DEPENDS ${LUGALOS_BUILD_ID_HEADER})
# libc's word loops must not be turned back into calls to themselves.
# -fno-builtin does not prevent that; this does (the user programs above pass
# the same flag for the same reason).
set_source_files_properties(libc/string.c PROPERTIES COMPILE_OPTIONS -fno-tree-loop-distribute-patterns)
# The vendored crypto files hold much more than the kernel calls (Monocypher's
# Argon2, EdDSA, BLAKE2b and Elligator): one section per function and object,
# so --gc-sections keeps only what kernel/crypto.c reaches.
set_source_files_properties(
    third_party/crypto/monocypher/monocypher.c
    third_party/crypto/monocypher/monocypher-ed25519.c
    third_party/crypto/p256-m/p256-m.c
    PROPERTIES COMPILE_OPTIONS "-ffunction-sections;-fdata-sections")
# The reader's text sizes: three faces generated, two used by a build (its
# panel's scale), so one section each and the third collected.
set_source_files_properties(drivers/font_serif_faces.c PROPERTIES COMPILE_OPTIONS "-fdata-sections")
set_source_files_properties(drivers/md_render.c drivers/file_dialog.c drivers/writer_doc.c drivers/writer_vault.c drivers/writer_view.c PROPERTIES COMPILE_OPTIONS "-ffunction-sections")

# Per-board config header: platform
# defaults and, where the board has real GPIO pins, a pin map -- generated
# write-if-changed before every build, same shape as lugalos_build_id above.
# The board's name, from its board file (cmake/board-esp32c6-mini.cmake ->
# "esp32c6-mini"): what an update image names as the board it is for, and
# what a node compares it with before it accepts one (kernel/ota.c).
if(DEFINED LUGALOS_BOARD_FILE)
    get_filename_component(LUGALOS_BOARD_ID "${LUGALOS_BOARD_FILE}" NAME_WE)
    string(REGEX REPLACE "^board-" "" LUGALOS_BOARD_ID "${LUGALOS_BOARD_ID}")
else()
    set(LUGALOS_BOARD_ID "${LUGALOS_TARGET}")
endif()
add_compile_definitions(LUGALOS_BOARD_ID="${LUGALOS_BOARD_ID}")

# the P4's L2 cache size has to
# reach the linker as well as the C code.
#
# The board file is handed to cmake/gen_config.cmake as a *script*, not
# include()d, so its CONFIG_* values do not exist in this scope -- they only
# ever become the generated header. This one is needed at link time too,
# because the cache is carved out of the top of L2MEM and the RAM region must
# stop where it begins. So the board file is included here as well, purely to
# read that number.
#
# What this buys: a MEMORY block cannot reference a symbol, so RAM's LENGTH in
# linker/esp32p4.ld is still a literal -- but the ASSERT beside it can check
# that literal against the configured cache size. A disagreement becomes a
# link error instead of a heap whose top bytes accept stores and then lose
# them, which is E7 and cost a session to find.
if(LUGALOS_TARGET STREQUAL "ESP32P4" AND DEFINED LUGALOS_BOARD_FILE)
    if(NOT DEFINED CONFIG_L2_CACHE_KB)
        message(FATAL_ERROR "${LUGALOS_BOARD_FILE} does not set CONFIG_L2_CACHE_KB; "
                            "linker/esp32p4.ld needs it to place the RAM region")
    endif()
    math(EXPR LUGALOS_P4_L2_CACHE_BYTES "${CONFIG_L2_CACHE_KB} * 1024")
    add_link_options(-Wl,--defsym=CONFIG_L2_CACHE_BYTES=${LUGALOS_P4_L2_CACHE_BYTES})
    # where LOWRAM and RAM sit in
    # L2MEM depends on the silicon revision -- v3.x moved the L2 cache to the
    # bottom and the ROM's data to the top. linker/esp32p4.ld INCLUDEs
    # esp32p4_memory.ld; this puts the right one where it will find it.
    if(NOT DEFINED CONFIG_ESP32P4_REV)
        set(CONFIG_ESP32P4_REV 103)
    endif()
    if(CONFIG_ESP32P4_REV GREATER_EQUAL 300)
        set(_p4_mem rev3)
    else()
        set(_p4_mem rev1)
    endif()
    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/linker/esp32p4_memory_${_p4_mem}.ld
                   ${CMAKE_CURRENT_BINARY_DIR}/esp32p4_memory.ld COPYONLY)
    add_link_options(-Wl,-L${CMAKE_CURRENT_BINARY_DIR})
endif()

if(DEFINED LUGALOS_BOARD_FILE)
    set(LUGALOS_CONFIG_HEADER ${CMAKE_CURRENT_BINARY_DIR}/lugalos_config.h)
    execute_process(COMMAND ${CMAKE_COMMAND}
        -DBOARD=${LUGALOS_BOARD_FILE} -DPROFILE=${LUGALOS_PROFILE_FILE} -DOUT=${LUGALOS_CONFIG_HEADER}
        -DDEV=${LUGALOS_DEV} -DFOLD=${LUGALOS_FOLD} -DHEAP_CAP_PAGES=${LUGALOS_HEAP_CAP_PAGES} -DENABLE_CERES=${LUGALOS_ENABLE_CERES}
        -DENABLE_CC=${LUGALOS_ENABLE_CC} -DENABLE_ED=${LUGALOS_ENABLE_ED} -DENABLE_SMP=${LUGALOS_ENABLE_SMP}
        -DENABLE_ST7735=${LUGALOS_ENABLE_ST7735} -DENABLE_TM1638=${LUGALOS_ENABLE_TM1638}
        -DENABLE_CHESS=${LUGALOS_ENABLE_CHESS} -DENABLE_ZMACHINE=${LUGALOS_ENABLE_ZMACHINE} -DENABLE_SPISD=${LUGALOS_ENABLE_SPISD} -DENABLE_SDMMC=${LUGALOS_ENABLE_SDMMC}
        -DENABLE_PICO_CLOCK_GREEN=${LUGALOS_ENABLE_PICO_CLOCK_GREEN}
        -DENABLE_DCF77=${LUGALOS_ENABLE_DCF77}
        -DENABLE_GPS=${LUGALOS_ENABLE_GPS}
        -DENABLE_RIBBON_ANIMATION=${LUGALOS_ENABLE_RIBBON_ANIMATION}
        -DENABLE_MOONBASE=${LUGALOS_ENABLE_MOONBASE}
        -DENABLE_SCROLLER=${LUGALOS_ENABLE_SCROLLER}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/gen_config.cmake)
    # add_custom_command(OUTPUT ...), not a bare add_custom_target(COMMAND ...)
    # -- the same distinction lugalos_build_id.h above already depends on, and
    # for the same reason. A target that merely *runs* the generator declares
    # no producer/consumer edge on the file it writes, so OBJECT_DEPENDS below
    # would have nothing real to hang an ordering edge from, and
    # add_dependencies(lugalos.elf lugalos_config) only orders the target
    # before the final *link*, never before an individual compile.
    #
    # Found 2026-08-22 while board-scaling CONFIG_BALLOC_ARENA_PAGES (§1.1,
    # ): editing only cmake/board-*.cmake
    # and rebuilding produced a binary whose kernel/balloc.c.obj had been
    # compiled against the *previous* config -- the boot log reported the old
    # 64 KB arena while build/rv32/lugalos_config.h on disk already said 4
    # pages. A second, otherwise-identical `cmake --build` fixed it. This is
    # exactly the stale-object failure the build-id block above records
    # ("a build-id mismatch on three consecutive real flashes"), which was
    # fixed there and left unfixed here.
    #
    # Worse here than there, too: the build id is a cosmetic string, while
    # this header carries the board's pin map and its memory sizing. A stale
    # object means a flashed image driving the wrong GPIOs, or sizing an
    # allocator against a heap that is not the one it got.
    add_custom_command(OUTPUT ${LUGALOS_CONFIG_HEADER}
        COMMAND ${CMAKE_COMMAND}
            -DBOARD=${LUGALOS_BOARD_FILE} -DPROFILE=${LUGALOS_PROFILE_FILE} -DOUT=${LUGALOS_CONFIG_HEADER}
            -DDEV=${LUGALOS_DEV} -DFOLD=${LUGALOS_FOLD} -DHEAP_CAP_PAGES=${LUGALOS_HEAP_CAP_PAGES} -DENABLE_CERES=${LUGALOS_ENABLE_CERES}
            -DENABLE_CC=${LUGALOS_ENABLE_CC} -DENABLE_ED=${LUGALOS_ENABLE_ED} -DENABLE_SMP=${LUGALOS_ENABLE_SMP}
            -DENABLE_ST7735=${LUGALOS_ENABLE_ST7735} -DENABLE_TM1638=${LUGALOS_ENABLE_TM1638}
            -DENABLE_CHESS=${LUGALOS_ENABLE_CHESS} -DENABLE_ZMACHINE=${LUGALOS_ENABLE_ZMACHINE} -DENABLE_SPISD=${LUGALOS_ENABLE_SPISD} -DENABLE_SDMMC=${LUGALOS_ENABLE_SDMMC}
            -DENABLE_PICO_CLOCK_GREEN=${LUGALOS_ENABLE_PICO_CLOCK_GREEN}
            -DENABLE_DCF77=${LUGALOS_ENABLE_DCF77}
            -DENABLE_GPS=${LUGALOS_ENABLE_GPS}
            -DENABLE_RIBBON_ANIMATION=${LUGALOS_ENABLE_RIBBON_ANIMATION}
            -DENABLE_MOONBASE=${LUGALOS_ENABLE_MOONBASE}
            -DENABLE_SCROLLER=${LUGALOS_ENABLE_SCROLLER}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/gen_config.cmake
        DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/_always_rebuild
                ${LUGALOS_BOARD_FILE}
                ${LUGALOS_PROFILE_FILE}
                ${CMAKE_CURRENT_SOURCE_DIR}/cmake/lugalos_layers.cmake
                ${CMAKE_CURRENT_SOURCE_DIR}/cmake/gen_config.cmake
        COMMENT "Refreshing board config")
    add_custom_target(lugalos_config ALL DEPENDS ${LUGALOS_CONFIG_HEADER})
endif()

# Core Sources
set(SOURCES
    kernel/main.c
    kernel/hart.c
    kernel/lock.c
    kernel/smp.c
    kernel/printk.c
    kernel/klog.c
    kernel/klogd.c
    kernel/console.c
    # each canvas window's event ring (kernel/event.h).
    kernel/winevent.c
    kernel/apps.c
    kernel/settings.c
    drivers/icons.c
    drivers/view.c
    # the close protocol for canvas windows: ask, then the alert.
    drivers/winclose.c
    drivers/icons_data.c
    kernel/vterm.c
    kernel/device.c
    kernel/board.c
    kernel/chan.c
    kernel/chan_selftest.c
    kernel/sysreg.c
    kernel/stress.c
    kernel/palloc.c
    kernel/scratch.c
    kernel/balloc.c
    kernel/meminfo.c
    kernel/umode_probe.c
    kernel/path.c
    kernel/uaccess.c
    kernel/ticker.c
    kernel/time.c
    kernel/discipline.c
    kernel/timezone.c
    # N1: SHA-256/HMAC-SHA-256 for the
    # 9P Tauth gate. Target-independent and built everywhere, including the
    # QEMU targets that will never have a network cable -- an auth exchange's
    # fiddly part is its arithmetic, and arithmetic should not be debugged by
    # flashing (same argument as drivers/dcf77_decode.c above).
    kernel/sha256.c
    # Phase 52.6: SHA-1, HKDF, X25519, ChaCha20-Poly1305 and P-256 for signed
    # images, TLS and protected 9P sessions; built everywhere for the same
    # reason as sha256.c. The curve and cipher code is vendored (see
    # third_party/crypto/*/ORIGIN.md and doc/about.md).
    kernel/crypto.c
    kernel/crypto_selftest.c
    kernel/zlib.c
    # what an agent's tool call may not do (kernel/ea.c)
    kernel/privilege.c
    third_party/crypto/monocypher/monocypher.c
    third_party/crypto/monocypher/monocypher-ed25519.c
    third_party/crypto/p256-m/p256-m.c
    # R3/R4: who this node is -- a
    # name and a MAC of its own. Above every wire on purpose: put
    # the MAC inside a driver, and the design went with the part.
    kernel/identity.c
    kernel/setup.c
    kernel/boardinfo.c
    kernel/setup_button.c
    kernel/status_led.c
    kernel/svchost.c
    kernel/der.c
    kernel/sha512.c
    kernel/rsa.c
    kernel/x509.c
    kernel/tls_cert.c
    kernel/status_led_pattern.c
    kernel/setup_ap.c
    # N1: the nonce source for that gate, plus the measurement that says
    # whether the ring oscillator behind it is worth trusting.
    kernel/random.c
    # the identity record
    # -- magic, version, CRC32, typed fields -- and its block_dev_t seam.
    # Target-independent like sha256.c/random.c above: a parser and a CRC
    # should not be debugged by flashing a board.
    kernel/idstore.c
    # the CRC-32 idstore.c used to
    # keep to itself, now shared with LLP's serial binding.
    kernel/crc32.c
    # LLP, the link protocol between two LugalOS nodes on one board (a
    # P4 and its C6): framing, the serial binding, the HELLO/credit state
    # machine. Built everywhere and host-tested (tests/host/llp_host.c) --
    # a protocol's state machine should not be debugged by flashing.
    kernel/llp.c
    kernel/ipc.c
    kernel/devirq.c
    kernel/sched.c
    # kernel-owned semaphores, mutexes, queues,
    # event groups and timers for a confined runtime. QEMU only until a board
    # needs them: the tables are ~7 KB of .bss, which RP2350's heap cannot spare.
    ${KOBJ_SOURCES}
    kernel/shell.c
    kernel/ea.c
    kernel/line_editor.c
    kernel/editor.c
    # one parser for every text input's keys, and the clipboard.
    kernel/keyseq.c
    # the window manager's Cmd keys, one table for every input path.
    kernel/wmkeys.c
    kernel/clipboard.c
    # the screen to a PBM file.
    kernel/screenshot.c
    # a relative pointer (a USB mouse) made absolute for the console.
    kernel/pointer.c
    # UI sounds (the on-screen keyboard's click).
    drivers/ui_sound.c
    kernel/power.c
    kernel/ubsan.c

    arch/riscv/common/entry.S
    arch/riscv/common/switch.S
    arch/riscv/common/umode.S
    arch/riscv/common/umode.c
    arch/riscv/common/mem_domain.c

    arch/riscv/common/trap.c
    arch/riscv/common/pmp_probe.c
    arch/riscv/common/elf.c
    drivers/ramdisk.c
    # text on a 1-bpp framebuffer, and its font. Portable, so on every
    # target: the RP2350-LCD-7 draws with it, and QEMU tests it (36.6).
    drivers/fbtext.c
    drivers/font8x16.c
    # the terminal emulator on top of it, and its `vtselftest`.
    drivers/vtterm.c
    # the screen around it -- the menu bar, the framed tile, and later
    # the layouts -- and 37.1a's drawing at any pixel, which Lisp's canvas
    # extends in 37.3.
    drivers/screen.c
    drivers/canvas1.c
    drivers/font_serif.c
    drivers/font_noto_mono.c
    drivers/font_noto_serif.c
    drivers/font_math.c
    drivers/latex_layout.c
    drivers/ugui.c
    drivers/ttf.c
    drivers/ttf_ot.c
    drivers/ttf_cache.c
    drivers/md_render.c
    drivers/ui_fs.c
    drivers/file_dialog.c
    drivers/reader_view.c
    drivers/writer_doc.c
    drivers/writer_vault.c
    drivers/writer_view.c
    drivers/launcher_view.c
    drivers/osk.c
    # `uxbench`: the ribbon's interactions timed from input to glass.
    drivers/uxbench.c
    # `viewtest`: a view of its own type, for the view framework's tests.
    drivers/viewtest.c
    # `ui-` windows for Lisp programs (76.2): a view whose picture Lisp describes.
    drivers/lispui_view.c
    drivers/hal_chan.c
    # the Settings app (77.1), a view of its own.
    drivers/settings_view.c
    # display.warmth's ink and paper colours, given to whichever panel there is.
    drivers/paper.c
    # the launcher's Shortcuts face: its list, file and defaults (77.2).
    drivers/shortcuts.c
    drivers/ribbon.c
    # the same screen in RAM, for Lisp's canvas where there is no panel.
    drivers/ramscreen.c
    # USB's CRC5/CRC16, portable so `usbselftest` checks them on QEMU
    # before the PIO-USB engine puts them on a wire.
    drivers/usb_crc.c
    # a boot keyboard above the transaction interface -- descriptor
    # parsing and report diffing, checked on QEMU by `usbkbdselftest`.
    drivers/usbkbd.c
    # enumeration, the hub, the boot keyboard and its console input
    # above any transaction port (drivers/usbkbd_task.h); empty but for the
    # reports where no board declares a port.
    drivers/usbkbd_host.c
    # a GT911 touch controller, polled; empty unless the board file
    # declares one (CONFIG_TOUCH_GT911).
    drivers/touch_gt911.c
    # one finger's contacts into gestures, in millimetres (portable).
    drivers/gesture.c
    # D1: the DCF-77 frame decoder is
    # target-independent -- it consumes timestamped samples, never a register
    # -- so it is built and self-tested on every target, including the QEMU
    # ones that will never have a radio attached. That is the point: the frame
    # logic is the fiddly part and it should not be debugged by flashing.
    drivers/dcf77_decode.c
    # C3: same reasoning, same shape --
    # the menu state machine takes key events and returns screen descriptions,
    # so it builds and self-tests on targets with neither buttons nor a panel.
    drivers/pico_clock_ui.c
    drivers/flashdisk.c
    # The driver-as-task serve loop, shared by every driver that runs as a
    # task. Built for every
    # target: the pattern has no board-specific content, which is the whole
    # reason it could be extracted.
    drivers/driver_task.c
    # The I2C bus: the controller, the task that owns it and the one generic
    # transfer every device on it uses (category E,
    # ). Separate from i2c_rtc.c since phase
    # 30 -- it used to be part of the RTC driver, which is why a pressure
    # sensor had to include a clock's header to reach the bus.
    drivers/i2c_bus.c
    drivers/i2c_rtc.c
    drivers/at24c32.c
    drivers/eeprom_script.c
    drivers/gpio.c
    drivers/adc.c
    drivers/loopback_net.c
    drivers/uart_net.c
    # SLIP on its own, so LLP does not need a UART driver to get it.
    drivers/slip.c
    drivers/usb_cdc.c
    # Empty on RP2350 -- see the flash-fs block above; the image is its own
    # flash segment there, not a translation unit.
    ${FLASH_FS_SOURCE}
    fs/fat32.c
    fs/vfs_server.c
    fs/vfs_ufd.c
    fs/9p.c
    fs/p9_protect.c
    fs/p9_link.c
    fs/gemtext.c
    fs/markdown.c
    fs/epub.c
    fs/latex_math.c

    # R1: the frame-source seam below
    # the IP stack. Built for every target, like fs/ above -- a board with no
    # interface registers none, and the registry is then empty rather than
    # absent, which is what lets `net` and /proc/devices answer "no network"
    # instead of not existing.
    net/netif.c
    # R2: the stack itself -- ARP, IPv4, ICMP, UDP. Built for every target for
    # the same reason kernel/sha256.c is: the fiddly part of a protocol is its
    # arithmetic, and arithmetic should not be debugged by flashing.
    net/stack.c
    net/arp.c
    net/ipv4.c
    net/icmp.c
    net/udp.c
    # R3: server-side TCP. An accepted connection is a p9_link_t, so
    # everything built above a byte stream works over it unchanged.
    net/tcp.c
    net/net_chan.c
    # R6: the SNTP client. Built everywhere for the same reason the layers
    # under it are -- the fixed-point and epoch arithmetic is the fiddly part,
    # and arithmetic should not be debugged by flashing.
    net/ntp.c
    net/dhcp.c
    net/ntp_server.c
    # Q1: the MQTT 3.1.1
    # client. Built for every target for the same reason the SNTP client
    # above is -- the byte counting and the Remaining Length varint are the
    # fiddly part, and `mqtt selftest` exercises them with no network at all.
    net/mqtt.c
    # Q5: the task that turns the client above into an appliance. Built
    # everywhere because its sources are registered rather than compiled in,
    # so a QEMU target exercises the whole publish/reconnect/will machinery
    # with a synthetic source and no sensor.
    net/mqttd.c
    # Phase 53: Spartan network client and sandboxed daemon
    net/spartan.c
    # Phase 58: DNS client, HTTP/1.1 transport and LLM engine
    net/dns.c
    net/http.c
    # 52.11: WebSocket framing, shared by the admin web server and the phase 62.12 client
    net/websocket.c
    net/httpd.c
    net/tls.c
    # 52.12: the setup access point's address server and DNS responder
    net/dhcpd.c
    net/mdnsd.c
    net/llm.c
    net/ssh.c
    net/ssh_cli.c
    net/git.c
    net/git_pack.c
    net/git_cli.c
    # P3: timestamped GPIO
    # edge capture. Built for every target because the ring is portable and is
    # where the off-by-one lives; the interrupt half compiles away on anything
    # that is not RP2350.
    drivers/edgecap.c
    # Q4: the BMP280/BME280
    # environment sensors. Built for every target because the datasheet's
    # fixed-point compensation is the fiddly part and `sensor selftest`
    # exercises it with no sensor present; the bus access underneath goes
    # through i2c_xfer(), which is already a stub where there is no
    # controller. Deliberately NOT in the -fno-jump-tables list below: it has
    # no UATTR code, since it rides the shared i2c task rather than being one.
    drivers/bme280.c
    # I2C register and command helpers.
    drivers/i2c_reg.c
    drivers/sensor.c
    drivers/bme680.c
    drivers/ccs811.c
    drivers/sgp30.c
    drivers/scd4x.c
    drivers/tlv493d.c
    drivers/mmc5983.c
    drivers/rm3100.c
    drivers/lcd2004.c
    drivers/cardkb2.c
    drivers/cardkb2_keys.c
    drivers/tsl2561.c
    drivers/tsl2591.c
    drivers/mics6814.c
    drivers/mhz19b.c
    drivers/hdc1080.c
    drivers/mcp9808.c
    drivers/tmp117.c
    drivers/ina226.c
    drivers/battery.c
    drivers/charger.c
    drivers/bmi270.c
    drivers/bmi270_config.c
    kernel/imath.c
    kernel/orient.c
    drivers/sensor_hub.c
    fs/p9_chan.c
    libc/string.c
    # the exhaustive check behind libc's word loops (`memselftest`).
    kernel/memselftest.c
    # review: the printf engine's integer and string forms.
    kernel/fmtselftest.c
    # the bulk page zone's checks (`zonetest`).
    kernel/zonetest.c
    user/lisp/lisp.c
)

# The setup page, inside the image (52.12): an unclaimed node serves it whatever its filesystems hold. Only a
# board that offers network claiming carries it.
if(CONFIG_NETWORK_CLAIM)
    add_custom_command(
        OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/setup_page.c
        COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_page.py
                ${CMAKE_CURRENT_BINARY_DIR}/setup_page.c
                ${CMAKE_CURRENT_SOURCE_DIR}/tools/web/setup.html g_setup_page
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_page.py
                ${CMAKE_CURRENT_SOURCE_DIR}/tools/web/setup.html
        COMMENT "Embedding the setup page"
    )
    list(APPEND SOURCES ${CMAKE_CURRENT_BINARY_DIR}/setup_page.c)
endif()

# The admin page, inside the image and gzip-compressed (net/httpd.c serves it to every browser): it is
# updated with the firmware, which a copy on /flash0 or /sd0 is not.
add_custom_command(
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/admin_page.c
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_page.py --gzip
            ${CMAKE_CURRENT_BINARY_DIR}/admin_page.c
            ${CMAKE_CURRENT_SOURCE_DIR}/tools/sd_root/www/admin.html g_admin_page_gz
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_page.py
            ${CMAKE_CURRENT_SOURCE_DIR}/tools/sd_root/www/admin.html
    COMMENT "Embedding the admin page (gzip)"
)
list(APPEND SOURCES ${CMAKE_CURRENT_BINARY_DIR}/admin_page.c)

# The character-LCD dashboard, as Lisp source in flash: a board with no filesystem (the C6) runs it with
# `clcd dash`. Flash only; no RAM.
add_custom_command(
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/clcd_dash_lisp.c
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_page.py
            ${CMAKE_CURRENT_BINARY_DIR}/clcd_dash_lisp.c
            ${CMAKE_CURRENT_SOURCE_DIR}/tools/sd_root/demos/clcd_dash.lisp g_clcd_dash_lisp
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_page.py
            ${CMAKE_CURRENT_SOURCE_DIR}/tools/sd_root/demos/clcd_dash.lisp
    COMMENT "Embedding the character-LCD dashboard"
)
list(APPEND SOURCES ${CMAKE_CURRENT_BINARY_DIR}/clcd_dash_lisp.c)

# Optional subsystems (F1/F2, ): each is a
# self-contained leaf with exactly one outside touchpoint, gated to match in
# lisp.c/shell.c via the CONFIG_ENABLE_CC/CONFIG_ENABLE_ED generated defines.
if(LUGALOS_ENABLE_CC)
    list(APPEND SOURCES
        user/chibicc/main.c
        user/chibicc/pools.c
        user/chibicc/preprocess.c
        user/chibicc/tokenize.c
        user/chibicc/parse.c
        user/chibicc/codegen.c)
endif()
if(LUGALOS_ENABLE_ED)
    list(APPEND SOURCES user/ed/ed.c)
endif()
if(LUGALOS_ENABLE_CHESS)
    # H4: engine core is portable (builds on
    # every target, not just RP2350) so it's testable fast on QEMU before
    # ever touching real hardware; chess_ui.c's interactive TM1638/ST7735
    # game loop is itself internally guarded to RP2350 + those two flags,
    # same file either way -- chess_selftest() (no hardware dependency)
    # always builds.
    list(APPEND SOURCES
        user/chess/src/chess_platform.c
        user/chess/src/bitboard.c
        user/chess/src/position.c
        user/chess/src/movegen.c
        user/chess/src/zobrist.c
        user/chess/src/evaluation.c
        user/chess/src/tt.c
        user/chess/src/search.c
        user/chess/src/perft.c
        user/chess/src/pgn.c
        user/chess/src/chess_ui.c)
endif()
if(LUGALOS_ENABLE_ZMACHINE)
    # Interpreter core only -- host_main.c is the host harness's libc entry
    # point and never belongs in a firmware build.
    list(APPEND SOURCES
        user/zmachine/zmem.c
        user/zmachine/zvm.c
        user/zmachine/ztext.c
        user/zmachine/zparse.c
        user/zmachine/zsave.c
        user/zmachine/zfront.c
        user/zmachine/zmap.c
        user/zmachine/zwrap.c)
endif()
if(NOT LUGALOS_TARGET STREQUAL "ESP32P4" AND NOT LUGALOS_TARGET STREQUAL "VISIONFIVE2")
    # the reader's other text sizes (77.1, tools/gen_serif_faces.py); omitted on SD/TTF boards
    list(APPEND SOURCES drivers/font_serif_faces.c)
endif()
if(LUGALOS_ENABLE_MOONBASE)
    add_compile_definitions(MOONBASE_EXTERNAL_ASSETS=1)
    list(APPEND SOURCES
        user/moonbase/src/platform_p4.c
        user/moonbase/src/moon_fixed.c
        user/moonbase/src/moon_font8x16.c
        user/moonbase/src/moon_blitter.c
        user/moonbase/src/moon_grid.c
        user/moonbase/src/moon_assets_sd.c
        user/moonbase/src/moon_structures.c
        user/moonbase/src/moon_resources.c
        user/moonbase/src/moon_starship.c
        user/moonbase/src/moon_ui.c
        user/moonbase/src/moon_ambient.c
        user/moonbase/src/moon_cyber.c
        user/moonbase/src/moon_bench.c
        user/moonbase/src/moon_game.c)
    # One section per function so the linker drops what a target never calls
    # (the XIP image is size-bound on the Tab5).
    set_source_files_properties(
        user/moonbase/src/platform_p4.c user/moonbase/src/moon_fixed.c
        user/moonbase/src/moon_font8x16.c user/moonbase/src/moon_blitter.c
        user/moonbase/src/moon_grid.c user/moonbase/src/moon_assets_sd.c
        user/moonbase/src/moon_structures.c
        user/moonbase/src/moon_resources.c user/moonbase/src/moon_starship.c
        user/moonbase/src/moon_ui.c user/moonbase/src/moon_ambient.c
        user/moonbase/src/moon_cyber.c
        user/moonbase/src/moon_bench.c user/moonbase/src/moon_game.c
        PROPERTIES COMPILE_OPTIONS -ffunction-sections)
endif()
if(LUGALOS_ENABLE_CERES OR LUGALOS_ENABLE_SCROLLER)
    list(APPEND SOURCES
        user/ceres/src/platform_p4.c
        user/ceres/src/ceres_fixed.c
        user/ceres/src/ceres_font8x16.c
        user/ceres/src/ceres_blitter.c
        user/ceres/src/ceres_sprites.c
        user/ceres/src/ceres_textures.c
        user/ceres/src/ceres_terrain.c
        user/ceres/src/ceres_entities.c
        user/ceres/src/ceres_sound.c
        user/ceres/src/ceres_ambient.c
        user/ceres/src/ceres_cyber.c
        user/ceres/src/ceres_storage.c
        user/ceres/src/ceres_game.c)
    set_source_files_properties(
        user/ceres/src/platform_p4.c
        user/ceres/src/ceres_fixed.c
        user/ceres/src/ceres_font8x16.c
        user/ceres/src/ceres_blitter.c
        user/ceres/src/ceres_sprites.c
        user/ceres/src/ceres_textures.c
        user/ceres/src/ceres_terrain.c
        user/ceres/src/ceres_entities.c
        user/ceres/src/ceres_sound.c
        user/ceres/src/ceres_ambient.c
        user/ceres/src/ceres_cyber.c
        user/ceres/src/ceres_storage.c
        user/ceres/src/ceres_game.c
        PROPERTIES COMPILE_OPTIONS -ffunction-sections)
endif()

if(LUGALOS_TARGET STREQUAL "RP2350")
    set(SOURCES arch/riscv/rp2350/boot_header.S ${SOURCES} drivers/uart_rp2350.c drivers/spisd_rp2350.c arch/riscv/rp2350/bootrom.c)
    # updating the node's own image over its namespace (kernel/ota.c) into the
    # A/B slot the bootrom did not boot from (drivers/ota_rp2350.c).
    list(APPEND SOURCES drivers/ota_rp2350.c kernel/ota.c kernel/ota_image.c kernel/ota_sig.c)
    add_compile_definitions(CONFIG_OTA=1)
    # LLP toward a radio on UART0, on a board whose file names the rate
    # (CONFIG_LLP_UART_BAUD: the terminal's header H7 and a C6 beside it).
    if(DEFINED CONFIG_LLP_UART_BAUD)
        list(APPEND SOURCES kernel/llp_node.c)
    endif()
    # H1/H2: independently toggleable, per H3
    # -- the TM1638 keypad/7-segment/LEDs are useful without the display
    # attached at all, so they don't share a flag.
    if(LUGALOS_ENABLE_ST7735)
        list(APPEND SOURCES drivers/st7735_rp2350.c)
    endif()
    if(LUGALOS_ENABLE_TM1638)
        list(APPEND SOURCES drivers/tm1638_rp2350.c)
    endif()
    # L2: Pico-Clock-Green persona only
    # (LUGALOS_ENABLE_PICO_CLOCK_GREEN defaults OFF -- see the option() above).
    if(LUGALOS_ENABLE_PICO_CLOCK_GREEN)
        list(APPEND SOURCES drivers/pico_clock_green_rp2350.c)
        # C2: the font is all .rodata and
        # has no hardware in it, but it has no other consumer either, so it
        # follows the display flag rather than becoming a target-wide source.
        list(APPEND SOURCES drivers/pico_clock_font.c)
        list(APPEND SOURCES drivers/pico_clock_app.c)
    endif()
    # D2: independent of the display
    # flag above -- the receiver is a separate module on separate pins, and
    # the probe diagnostic is most useful with the display *not* running.
    if(LUGALOS_ENABLE_DCF77)
        list(APPEND SOURCES drivers/dcf77_rp2350.c)
        list(APPEND SOURCES drivers/dcf77_service.c)
        # P0: the measurement
        # instrument. Built with the receiver, started only where the board
        # file sets CONFIG_DCF77_P0_LOG.
        list(APPEND SOURCES drivers/dcf77_p0log.c)
    endif()
    # P3b: the GPS/PPS transfer standard. Its own flag rather than DCF77's --
    # a board could want one without the other, and the calibration is the
    # only thing that wants both.
    if(LUGALOS_ENABLE_GPS)
        list(APPEND SOURCES drivers/gps_pps_rp2350.c)
    endif()
    # N5: the gateway's UART1 downlink
    # to a chess or clock board. Guarded by the board file defining its pins
    # rather than by a feature flag of its own -- the driver is meaningless
    # without a pin map, and the pin map is what says the wire exists.
    #
    # An Ethernet driver used to sit beside it here (the W5500, N4) and was
    # removed with the part; R4 puts an ENC28J60 back on the same
    # SPI0 pins, under the same guard-by-pin-map rule.
    list(APPEND SOURCES drivers/uart1_link_rp2350.c drivers/enc28j60_rp2350.c)
    # same guard-by-pin-map rule,
    # keyed on the board declaring a PIO-USB port (CONFIG_PIOUSB_DP_GPIO).
    list(APPEND SOURCES drivers/boardprobe_rp2350.c)
    # clk_sys read back and measured (`clocks`), on every RP2350 persona.
    list(APPEND SOURCES drivers/clocks_rp2350.c)
    # the RP2350-LCD-7's RGB panel; guard-by-pin-map (CONFIG_LCD_*).
    # the terminal on it is drivers/lcdterm.c's, portable; stubs where
    # no panel is declared (LCDTERM_PRESENT, drivers/lcdterm.h).
    list(APPEND SOURCES drivers/lcd7_rp2350.c drivers/lcdterm.c)
    # the PIO-USB host engine on core 1; guard-by-pin-map again
    # (CONFIG_PIOUSB_DP_GPIO), stubs elsewhere.
    list(APPEND SOURCES drivers/piousb_rp2350.c)
    # the `kbd` task on top of it (U-mode, .kbdtext).
    list(APPEND SOURCES drivers/usbkbd_rp2350.c)
    # R5: the CYW43439 wireless
    # bus, same guard-by-pin-map rule -- meaningless without GP23/24/25/29
    # wired, which only the wifi/clock persona board files declare.
    list(APPEND SOURCES drivers/cyw43_rp2350.c)

    # The wireless firmware itself. The chip has no flash, so all three
    # blobs ride in our image and are uploaded over gSPI at every boot.
    # Only the personas that actually wire the chip pay the ~227 KB:
    # generated unconditionally would put it in the chess and gateway
    # images too, for a part they do not have.
    # The board file is normally only read by gen_config.cmake in its own
    # `cmake -P` process, so its CONFIG_* values are not variables here.
    # Read it into this scope purely to answer one question: does this
    # persona wire a wireless chip at all?
    if(DEFINED CONFIG_WL_CS_GPIO)
        add_custom_command(
            OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/cyw43_fw.c
            COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_cyw43_fw.py
                    ${CMAKE_CURRENT_BINARY_DIR}/cyw43_fw.c
                    ${CMAKE_CURRENT_SOURCE_DIR}/firmware/cyw43
            DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_cyw43_fw.py
                    ${CMAKE_CURRENT_SOURCE_DIR}/firmware/cyw43/43439A0.bin
                    ${CMAKE_CURRENT_SOURCE_DIR}/firmware/cyw43/43439A0_clm.bin
                    ${CMAKE_CURRENT_SOURCE_DIR}/firmware/cyw43/nvram_rp2040.bin
            COMMENT "Embedding CYW43439 wireless firmware"
        )
        list(APPEND SOURCES ${CMAKE_CURRENT_BINARY_DIR}/cyw43_fw.c)
    endif()
    # the identity store's
    # RP2350 backend -- OTP CHIPID for the UID, the reserved flash sector for
    # the record, and the bootrom write path underneath it. The QEMU analogue
    # is drivers/virtio_blk_id.c in the branch below; exactly one of the two
    # is ever built, which is what lets both define identity_store_device()
    # strongly over kernel/identity.c's weak default.
    list(APPEND SOURCES drivers/flash_rp2350.c drivers/idstore_rp2350.c)
    # empty unless the board file names a PSRAM.
    list(APPEND SOURCES drivers/psram_rp2350.c)
    # XIP cache clean/invalidate by address (H1), used by the bulk zone.
    list(APPEND SOURCES drivers/xip_cache_rp2350.c)
elseif(LUGALOS_TARGET STREQUAL "ESP32P4")
    # E2, . One driver, and the shortness of
    # this list is the milestone: no block device, no netif, no identity
    # backend, no display. A board with none of those registers none of them,
    # and /proc/devices then says "no block device" rather than the kernel
    # having to know.
    #
    # kernel/identity.c's weak identity_store_device() is what is left
    # standing here. On RP2350 drivers/idstore_rp2350.c overrides it and on
    # QEMU drivers/virtio_blk_id.c does; this board has neither yet, so the
    # weak default answers and the node's name and MAC come from the derived
    # CONFIG_NODE_SEED. E6 is where the flash gives it something better.
    list(APPEND SOURCES drivers/uart_esp32p4.c drivers/flash_esp32p4.c)
    # the boot-time flash
    # mapping. Lives in .boot.text (L2MEM) because it is what makes the flash
    # window exist -- see the file's own header.
    list(APPEND SOURCES arch/riscv/common/xip_esp32p4.c)
    # the clock tree, read back
    # from its own registers. Read-only at 34.1 and the place the PLL switch
    # lands in 34.3-34.5 -- the code that changes these clocks and the code
    # that reports them belong in one file.
    list(APPEND SOURCES arch/riscv/common/clk_esp32p4.c)
    # the brown-out detector, armed to reset the chip on a supply dip.
    list(APPEND SOURCES arch/riscv/common/bod_esp32p4.c)
    # the second HP core. Its own
    # file rather than kernel/smp.c's, because that file's SMP paths are
    # RP2350's bootrom handshake and QEMU's release-from-a-spin-loop, and this
    # board's is neither -- a stall register, a reset bit and a ROM call.
    list(APPEND SOURCES arch/riscv/common/smp_esp32p4.c)
    # the EMAC. Built only for this
    # board, because its registers are this chip's and nobody else's -- the
    # category A rule in plan/hardware_seams.md §1. At Z1 it registers no
    # netif and serves nothing; it exists so that `emac scan` can prove the
    # PHY is there before Z2 builds descriptor rings against it.
    list(APPEND SOURCES drivers/emac_esp32p4.c)
    # the factory MAC and a real
    # board_unique_id(), read from eFuse. Without it this board derives a
    # locally-administered MAC from a build seed, which two boards flashed
    # from one build would share.
    list(APPEND SOURCES drivers/efuse_esp32p4.c)
    # the SD/MMC host, and with it this
    # board's first block device. Built only here -- the registers are this
    # chip's, and the RP2350's SD card is a different peripheral entirely
    # (SPI mode over a PL022, drivers/spisd_rp2350.c). Like that file it is
    # not gated out when the feature is off; it stubs itself internally, so
    # fs/vfs_server.c and kernel/board.c need no matching #if.
    list(APPEND SOURCES drivers/sdmmc_esp32p4.c)
    # the same controller's slot 1,
    # SDIO toward the board's ESP32-C6.
    list(APPEND SOURCES drivers/sdio_esp32p4.c)
    # the identity record in one flash sector (drivers/idstore_esp32p4.c).
    list(APPEND SOURCES drivers/idstore_esp32p4.c)
    # LLP's host role over that slot: wlan0 through the board's C6.
    list(APPEND SOURCES kernel/llp_node.c)
    # the in-package PSRAM. Same
    # guard-by-board-file rule as the RP2350's (CONFIG_PSRAM_BYTES); an empty
    # unit on a board file without one.
    list(APPEND SOURCES drivers/psram_esp32p4.c)
    # the MIPI-DSI host and the LCD-7B's EK79007 panel. Empty unit
    # unless the board file names the panel (CONFIG_DSI_LCD_RST_GPIO).
    list(APPEND SOURCES drivers/dsi_esp32p4.c)
    list(APPEND SOURCES drivers/ppa_esp32p4.c)
    # the panel terminal (portable since 47.6) on that panel.
    list(APPEND SOURCES drivers/lcdterm.c)
    # the OTG HS controller as a USB host, a port for
    # drivers/usbkbd_host.c. Empty unit unless the board file asks for it
    # (CONFIG_USBHOST_DWC2).
    list(APPEND SOURCES drivers/usbhost_esp32p4.c)
    # Audio hardware driver & diagnostic verification (ES8311, ES8388, I2S0, PA).
    list(APPEND SOURCES drivers/audio_esp32p4.c drivers/audiotest_esp32p4.c)
    # updating the node's own image over its namespace (kernel/ota.c) into
    # the slot the loader did not boot.
    list(APPEND SOURCES drivers/ota_esp32p4.c kernel/ota.c kernel/ota_image.c kernel/ota_sig.c)
    add_compile_definitions(CONFIG_OTA=1)
elseif(LUGALOS_TARGET STREQUAL "ESP32C6")
    # 45.4, . One driver again: the console, on the
    # USB-Serial/JTAG peripheral. No block device and no display -- the same stated
    # emptiness as the P4's E2: a board with none of those registers none of them.
    # the identity store, one flash sector (drivers/idstore_esp32c6.c).
    list(APPEND SOURCES drivers/usbjtag_esp32c6.c drivers/idstore_esp32c6.c drivers/wdt_esp32c6.c)
    # its flash, written while executing from it, and updates through the
    # namespace (kernel/ota.c) into the slot the loader did not boot.
    list(APPEND SOURCES drivers/flash_esp32c6.c drivers/ota_esp32c6.c kernel/ota.c kernel/ota_image.c kernel/ota_sig.c)
    add_compile_definitions(CONFIG_OTA=1)
    # the hardware watchdog (drivers/wdt_esp32c6.c).
    # the board's one WS2812 (GPIO8) through the RMT pulse generator.
    list(APPEND SOURCES drivers/ws2812.c drivers/ws2812_esp32c6.c)
    # the Wi-Fi radio. The kernel half is always built (it says so when there
    # is no blob); the rest only with an ESP-IDF tree to take headers and archives
    # from (cmake/radio_esp32c6.cmake).
    list(APPEND SOURCES kernel/radio_c6.c kernel/radio_intr.c kernel/radio_netif_c6.c)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/radio_esp32c6.cmake)
    if(LUGALOS_RADIO_C6)
        add_compile_definitions(CONFIG_RADIO_C6=1)
        # this build links code it cannot audit, and says so (kernel/include/kernel/taint.h).
        add_compile_definitions(CONFIG_TAINT_BLOB=1)
        set(RADIO_C6_SOURCES drivers/radio/esp32c6_osi_table.c drivers/radio/radio_main.c
            drivers/radio/radio_libc.c drivers/radio/plat_esp32c6.c drivers/radio/radio_supp_os.c drivers/radio/radio_netif.c)
        list(APPEND SOURCES ${RADIO_C6_SOURCES} ${LUGALOS_RADIO_IDF_SOURCES} ${LUGALOS_RADIO_SUP_SOURCES} ${LUGALOS_RADIO_PMU_SOURCES})
        # IDF's headers as system headers, so only *our* warnings count.
        set(_radio_opts "")
        foreach(_d IN LISTS LUGALOS_RADIO_INC)
            list(APPEND _radio_opts "-isystem" "${_d}")
        endforeach()
        # U-mode code: no UBSan handlers (they are kernel text), no jump tables.
        set_source_files_properties(${RADIO_C6_SOURCES} ${LUGALOS_RADIO_IDF_SOURCES}
            PROPERTIES COMPILE_OPTIONS "-std=gnu11;-fbuiltin;-fno-jump-tables;-fno-sanitize=undefined;${_radio_opts}"
                       COMPILE_DEFINITIONS "${LUGALOS_RADIO_DEFS}")
        set(_sup_opts "")
        foreach(_d IN LISTS LUGALOS_RADIO_SUP_INC)
            list(APPEND _sup_opts "-isystem" "${_d}")
        endforeach()
        set_source_files_properties(${LUGALOS_RADIO_SUP_SOURCES} PROPERTIES
            COMPILE_OPTIONS "-w;-std=gnu11;-fbuiltin;-fno-jump-tables;-fno-sanitize=undefined;-include;${CMAKE_CURRENT_SOURCE_DIR}/drivers/radio/radio_redirect.h;${_radio_opts};${_sup_opts}"
            COMPILE_DEFINITIONS "${LUGALOS_RADIO_DEFS};${LUGALOS_RADIO_SUP_DEFS}")
        set_source_files_properties(${LUGALOS_RADIO_PMU_SOURCES} ${LUGALOS_RADIO_IDF_SOURCES} PROPERTIES COMPILE_OPTIONS "-w;-std=gnu11;-fno-jump-tables;-fno-sanitize=undefined;${_radio_opts}")
    endif()
    # The boot-time flash mapping and watchdogs, in .boot.text (SRAM): it is what
    # makes the flash window exist, so it cannot live in it.
    list(APPEND SOURCES arch/riscv/common/xip_esp32c6.c)
    # the C6 as a host's network card: LLP over the USB port shared with the
    # console (drivers/usbjtag_esp32c6.c), or over SDIO to a P4 on a module
    # that has one (drivers/sdio_slave_esp32c6.c, empty without CONFIG_SDIO_SLAVE).
    list(APPEND SOURCES kernel/llp_node.c drivers/sdio_slave_esp32c6.c)
elseif(LUGALOS_TARGET STREQUAL "VISIONFIVE2")
    list(APPEND SOURCES drivers/uart_16550.c arch/riscv/common/sbi.c drivers/sdmmc_jh7110.c drivers/emac_jh7110.c drivers/pcie_jh7110.c drivers/nvme.c drivers/idstore_nvme.c drivers/xhci_jh7110.c drivers/hdmi_jh7110.c drivers/dc8200_jh7110.c kernel/cursor.c drivers/lcdterm.c drivers/audio_jh7110.c kernel/gemm.c)
else()
    # QEMU targets: VirtIO block device + 16550 UART + VirtIO console (9P link, A3)
    list(APPEND SOURCES drivers/uart_16550.c drivers/virtio_blk.c drivers/virtio_console.c)
    # an LLP node over the
    # virtio-console -- two guests, one as the radio bridging its virtio-net,
    # one as the host with wlan0. QEMU-only until a board has a channel (49.3).
    list(APPEND SOURCES kernel/llp_node.c)
    # the second virtio-blk
    # device, dedicated to the identity store -- QEMU's analogue of I7's
    # RP2350 flash sector (§3.1: "QEMU has no silicon to bind to").
    list(APPEND SOURCES drivers/virtio_blk_id.c)
    # R1: the first netif. QEMU-only by construction -- it is a virtio-mmio
    # device, and the RP2350 has no virtio anything. This is the interface the
    # IP stack is developed and tested against before R4 fits real silicon.
    list(APPEND SOURCES drivers/virtio_net.c drivers/virtio_rng.c)
endif()

# Architecture-specific memory management source
if(LUGALOS_TARGET MATCHES "RV32_NOMMU" OR LUGALOS_TARGET STREQUAL "RP2350" OR LUGALOS_TARGET STREQUAL "ESP32P4" OR LUGALOS_TARGET STREQUAL "ESP32C6")
    list(APPEND SOURCES arch/riscv/rv32_nommu/vmm.c)
else()
    list(APPEND SOURCES arch/riscv/rv64_mmu/vmm.c)
endif()

# -fno-jump-tables for every
# driver file with UATTR-tagged U-mode code (kernel/shell.c's own probes
# are small enough to have never triggered this, but every driver's
# dispatch loop is squarely at risk). user/progs/${uprog}.elf's own
# COMMON_CFLAGS comment already names the reason ("a switch table is
# absolute addresses in .rodata") for a different motivation
# (position-independence); the same fact bites UATTR code for its own
# reason -- a switch (or, found on real hardware in U-mode, an
# if/else chain GCC's switch-conversion pass reconstructs into a table
# just the same) compiles into a jump table stored in ordinary .rodata,
# outside the .utext/.st7735text page the U-mode domain actually grants,
# so the indirect jump through it takes a load access fault. Applied to
# the whole file rather than only the UATTR functions within it -- CMake
# has no finer granularity than a translation unit, and the cost (a
# marginally larger, marginally slower jump table-free dispatch for any
# *other* switch in these same files) is immaterial next to what a silent
# jump table would risk again elsewhere in the same file later.
set_source_files_properties(
    drivers/uart_rp2350.c
    drivers/tm1638_rp2350.c
    # i2c_bus.c, not i2c_rtc.c: the U-mode half lives with the bus,
    # and the RTC driver has no UATTR code left at all.
    drivers/i2c_bus.c
    drivers/st7735_rp2350.c
    drivers/spisd_rp2350.c
    drivers/usb_cdc.c
    drivers/pico_clock_green_rp2350.c
    drivers/pico_clock_font.c
    kernel/umode_probe.c
    kernel/kobj_utest.c
    kernel/radio_osi_test.c
    # the screen terminal's U-mode path (drivers/lcdterm_attr.h).
    # vtterm.c's parser is exactly the switch-heavy code this list exists for.
    drivers/lcd7_rp2350.c
    drivers/vtterm.c
    drivers/fbtext.c
    drivers/screen.c
    drivers/canvas1.c
    drivers/ribbon.c
    # not U-mode, but the same hazard from the other side -- the USB
    # engine runs on core 1 from RAM and must never read flash, where a jump
    # table's .rodata would be.
    drivers/piousb_rp2350.c
    # the kbd task's U-mode code.
    drivers/usbkbd.c
    drivers/usbkbd_host.c
    drivers/usbkbd_rp2350.c
    PROPERTIES COMPILE_OPTIONS -fno-jump-tables)

# the radio shim is U-mode code: placed in its own domain's text by
# linker/qemu-rv*.ld, so it may not call into the kernel -- which includes the
# UBSan handlers every other file here is instrumented with.
set_source_files_properties(
    kernel/uheap.c drivers/radio/osi_impl.c drivers/radio/uprintf.c drivers/radio/nvs_ram.c
    PROPERTIES COMPILE_OPTIONS "-fno-jump-tables;-fno-sanitize=undefined")
# ...and its one piece of writable state goes in the domain's data region, not in the kernel's .bss.
set_source_files_properties(drivers/radio/osi_impl.c
    PROPERTIES COMPILE_DEFINITIONS "RADIO_DATA=__attribute__((section(\".udata_kobj\")))")

# Every object, not an enumerated subset: lugalos_config.h is reached
# transitively (kernel/palloc.h and kernel/balloc.h both include it, and most
# of the tree includes one of those), so a hand-maintained list would go stale
# silently -- which is the failure this edge exists to prevent in the first
# place. Costs nothing when the config is unchanged: gen_config.cmake is
# write-if-changed, so the header's mtime does not move and ninja rebuilds
# nothing.
#
# Set last, after every list(APPEND SOURCES ...) above has run, and folded
# together with fs/vfs_server.c's pre-existing build-id dependency rather than
# overwriting it -- OBJECT_DEPENDS is a single property, so a second
# set_source_files_properties() on the same file would silently replace the
# first and reintroduce the stale-build-id bug this file already fixed once.
if(DEFINED LUGALOS_BOARD_FILE)
    set_source_files_properties(${SOURCES}
        PROPERTIES OBJECT_DEPENDS ${LUGALOS_CONFIG_HEADER})
    set_source_files_properties(fs/vfs_server.c
        PROPERTIES OBJECT_DEPENDS "${LUGALOS_CONFIG_HEADER};${LUGALOS_BUILD_ID_HEADER}")
    if(LUGALOS_TARGET STREQUAL "RP2350")
        set_source_files_properties(arch/riscv/rp2350/boot_header.S drivers/ota_rp2350.c
            PROPERTIES OBJECT_DEPENDS "${LUGALOS_CONFIG_HEADER};${LUGALOS_BUILD_ID_HEADER}")
    endif()
    if(LUGALOS_TARGET STREQUAL "ESP32P4")
        set_source_files_properties(drivers/ota_esp32p4.c
            PROPERTIES OBJECT_DEPENDS "${LUGALOS_CONFIG_HEADER};${LUGALOS_BUILD_ID_HEADER}")
    endif()
    if(LUGALOS_TARGET STREQUAL "ESP32C6")
        set_source_files_properties(drivers/ota_esp32c6.c
            PROPERTIES OBJECT_DEPENDS "${LUGALOS_CONFIG_HEADER};${LUGALOS_BUILD_ID_HEADER}")
    endif()
endif()

# `sizereport`: where static RAM went,
# per source file, and what that leaves for the heap.
#
# A companion to the ASSERT in linker/rp2350.ld rather than a substitute. The
# linker floor catches a regression; this one attributes it. Not part of `all`
# -- it is a question you ask, not a step every build pays for.
#
#     cmake --build build/rp2350-chess --target sizereport
#     cmake --build build/rp2350-chess --target sizecheck    # fails if it grew
#
# `sizecheck` compares against tools/ram_baselines/<build dir>.json; re-baseline
# with `python3 tools/sizereport.py <elf> --update <baseline>` (or `--all
# --update` for every preset) when growth is intended, so the new numbers land
# in a reviewable diff. tests/runner.py checks every preset built (66.1).
get_filename_component(_build_stem "${CMAKE_BINARY_DIR}" NAME)
set(LUGALOS_SIZE_BASELINE
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/ram_baselines/${_build_stem}.json)

add_custom_target(sizereport
    COMMAND ${CMAKE_COMMAND} -E echo "== static RAM, ${_build_stem} =="
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/sizereport.py
            $<TARGET_FILE:lugalos.elf> --nm ${CMAKE_NM}
    DEPENDS lugalos.elf
    USES_TERMINAL)

add_custom_target(sizecheck
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/sizereport.py
            $<TARGET_FILE:lugalos.elf> --nm ${CMAKE_NM}
            --check ${LUGALOS_SIZE_BASELINE}
    DEPENDS lugalos.elf
    USES_TERMINAL)

# Every build with an LLP node says so (kernel/llp_node.c: its shell commands, /proc/llp).
if("kernel/llp_node.c" IN_LIST SOURCES)
    add_compile_definitions(CONFIG_LLP=1)
endif()

# Executable Output
add_executable(lugalos.elf ${SOURCES})
add_dependencies(lugalos.elf lugalos_build_id)
if(DEFINED LUGALOS_BOARD_FILE)
    add_dependencies(lugalos.elf lugalos_config)
endif()

# Relink when the linker script changes. CMake does not infer this, so an
# edit to the memory layout silently produced a stale binary -- which cost a
# confusing debugging round when a 2 MB alignment appeared not to take effect.
set_target_properties(lugalos.elf PROPERTIES LINK_DEPENDS
    "${LINKER_SCRIPT};${CMAKE_CURRENT_BINARY_DIR}/lugalos_bulk.ld;${CMAKE_CURRENT_BINARY_DIR}/lugalos_text.ld;${CMAKE_CURRENT_BINARY_DIR}/lugalos_rodata.ld;${CMAKE_CURRENT_BINARY_DIR}/lugalos_ramcode.ld")
# -L: linker/rp2350.ld INCLUDEs the generated lugalos_bulk.ld (38.4).
target_link_options(lugalos.elf PRIVATE -T${LINKER_SCRIPT} -L${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(lugalos.elf PRIVATE gcc)
if(LUGALOS_TARGET STREQUAL "ESP32C6" AND LUGALOS_RADIO_C6)
    # The blob's archives, and the chip-ROM symbol scripts its references resolve
    # through (cmake/radio_esp32c6.cmake). A group: the archives call each other.
    target_link_options(lugalos.elf PRIVATE ${LUGALOS_RADIO_ROM_LD})
    target_link_libraries(lugalos.elf PRIVATE -Wl,--start-group ${LUGALOS_RADIO_ARCHIVES} -Wl,--end-group)
endif()

# I7a §3.3: the same four numbers the compiler got, handed to the linker so
# its ASSERTs check the real boundaries rather than a second copy of them.
# --defsym rather than a generated .ld fragment: the values are plain
# integers, and one mechanism is easier to keep honest than two.
if(LUGALOS_TARGET STREQUAL "RP2350")
    # One list, because linker/rp2350.ld's ASSERTs reference these symbols
    # unconditionally and *every* image built from that script therefore needs
    # them -- including minimal_rp2350.elf, the standalone hardware test, which
    # is how this was found (an undefined-symbol link error, not a wrong
    # address).
    # Core 1's stack (linker/rp2350.ld) is needed by the SMP scheduler and by the
    # PIO-USB host engine, and by nothing else: a persona with neither gives
    # its 16 KB back to the heap.
    if(LUGALOS_ENABLE_SMP OR DEFINED CONFIG_PIOUSB_DP_GPIO)
        set(LUGALOS_STACK1_SIZE 16384)
    else()
        set(LUGALOS_STACK1_SIZE 0)
    endif()
    set(LUGALOS_FLASH_MAP_DEFSYMS
        -Wl,--defsym=__slot_size=${LUGALOS_SLOT_SIZE}
        -Wl,--defsym=__stack1_size=${LUGALOS_STACK1_SIZE})
    target_link_options(lugalos.elf PRIVATE ${LUGALOS_FLASH_MAP_DEFSYMS})
    # .ramfunc puts executable code inside .data (see linker/rp2350.ld for
    # why it lives there), so that PT_LOAD is genuinely RWX and ld says so.
    #
    # This is NOT the same situation as the one linker/rp2350.ld annotates
    # `.binary_info (READONLY)` to fix. There, the W was an accident of how GCC
    # emits an explicitly-sectioned const, and taking it back out made the
    # image honest. Here both flags are intended and neither can be dropped:
    # the code is loaded into RAM at boot (so the segment must be writable) and
    # then executed from RAM while flash is unreadable (so it must be
    # executable). On a NOMMU M-mode target whose MEMORY block already declares
    # RAM as `rwx`, an RWX segment is an accurate description rather than a
    # defect. The Pico SDK passes this same flag for the same reason
    # (pico_standard_link/CMakeLists.txt's RWX_WARNING).
    #
    # The cost, stated so it is a decision and not a habit: a *future*
    # accidental RWX segment on this target will no longer be reported. Scoped
    # to this one link for that reason.
    target_link_options(lugalos.elf PRIVATE -Wl,--no-warn-rwx-segments)
    # The filesystem image is no longer a source file, so only an explicit
    # dependency builds it -- and it has to exist before the POST_BUILD step
    # below turns it into flashfs.uf2.
    add_dependencies(lugalos.elf flashfs_image)
endif()

if(LUGALOS_TARGET STREQUAL "ESP32P4")
    # The image is loaded into RAM and executed from RAM, so its one loadable
    # segment carries .text, .rodata and .data together and is genuinely RWX.
    # ld says so, correctly, and there is nothing to fix: linker/esp32p4.ld's
    # RAM region is declared `rwx` because that is what L2MEM is, and this
    # kernel has no MMU and no second region to split code away into. Same
    # situation and same disposition as the RP2350 block above -- and the same
    # stated cost: a *future* accidental RWX segment on this target will not be
    # reported, which is why the flag is scoped to this one link.
    target_link_options(lugalos.elf PRIVATE -Wl,--no-warn-rwx-segments)

    # Same reason as the RP2350 line above -- flashfs.bin is not a source
    # file here either, so without this nothing builds it.
    add_dependencies(lugalos.elf flashfs_image)

    # the flash address the image belongs at, written into the build
    # directory rather than typed into a command.
    #
    # This is the same discipline cmake/flash_layout.cmake exists for on
    # RP2350 -- one definition of where a segment lives -- carried across a
    # boundary CMake cannot reach: the flashing step is a separate program run
    # by a person, minutes or days later. A number retyped there is a number
    # that can disagree with the one the kernel was compiled against, and the
    # symptom would be a filesystem that mounts as garbage.
    #
    # tools/p4flash.py reads this file rather than taking an address argument,
    # so the only way to flash to the wrong place is to edit the layout and
    # rebuild -- which also rebuilds the kernel that reads it.
    file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/flashfs.addr
         CONTENT "${LUGALOS_P4_FLASHFS_BASE} ${LUGALOS_P4_FLASHFS_SIZE}\n")

    # the whole map, as one manifest, for the same reason flashfs.addr
    # existed -- tools/p4flash.py reads it rather than taking addresses on
    # the command line, so the only way to flash to the wrong place is to
    # edit the layout and rebuild, which also rebuilds the kernel that reads
    # it.
    #
    # Columns: name, base, reserved size, artifact. `exact` says whether the
    # artifact must fill its region (the filesystem image must, or the tail
    # of the region is stale) or merely fit inside it (code segments).
    file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/flash_segments.txt
         CONTENT
"boot ${LUGALOS_P4_BOOTLOADER_BASE} ${LUGALOS_P4_BOOTLOADER_SIZE} lugalos-loader.img fit
fs ${LUGALOS_P4_FLASHFS_BASE} ${LUGALOS_P4_FLASHFS_SIZE} flashfs.bin exact
")
    # The slots and boot records, for tools/p4flash.py and tools/lota.py (the
    # C6's manifest, below, has the same shape). `board` and `chip` are what
    # an update image names; `rev` is the silicon revision the build is for.
    if(NOT DEFINED CONFIG_ESP32P4_REV)
        set(CONFIG_ESP32P4_REV 103)
    endif()
    file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/flash.manifest
         CONTENT
"flash 0x0 ${LUGALOS_P4_FLASH_SIZE} -
loader ${LUGALOS_P4_BOOTLOADER_BASE} ${LUGALOS_P4_BOOTLOADER_SIZE} lugalos-loader.img
bootrec ${LUGALOS_P4_BOOTREC_BASE} ${LUGALOS_P4_BOOTREC_SIZE} -
slot_a ${LUGALOS_P4_SLOT_A_BASE} ${LUGALOS_P4_SLOT_SIZE} lugalos-ota.img
slot_b ${LUGALOS_P4_SLOT_B_BASE} ${LUGALOS_P4_SLOT_SIZE} -
osimage ${LUGALOS_P4_OSIMAGE_BASE} ${LUGALOS_P4_OSIMAGE_SIZE} lugalos-xip.bin
parts 0x1000 0x20000 -
board ${LUGALOS_BOARD_ID} esp32p4
rev ${CONFIG_ESP32P4_REV}
")
    # The loader (arch/riscv/esp32p4/loader.c): its own small image, the one
    # the boot ROM loads from 0x2000. tools/p4flash.py turns it into the ROM's
    # format, as it does the kernel's RAM half before updates.
    add_executable(lugalos-loader.elf arch/riscv/esp32p4/loader_entry.S arch/riscv/esp32p4/loader.c kernel/ota_image.c)
    target_compile_options(lugalos-loader.elf PRIVATE -Os -fno-jump-tables)
    target_link_options(lugalos-loader.elf PRIVATE -T${CMAKE_CURRENT_SOURCE_DIR}/linker/esp32p4_loader.ld
                        -L${CMAKE_CURRENT_BINARY_DIR} -Wl,--defsym=CONFIG_L2_CACHE_BYTES=${LUGALOS_P4_L2_CACHE_BYTES}
                        -nostdlib -static -Wl,--no-relax -Wl,--build-id=none -Wl,--no-warn-rwx-segments)
    set_target_properties(lugalos-loader.elf PROPERTIES LINK_DEPENDS
                          "${CMAKE_CURRENT_SOURCE_DIR}/linker/esp32p4_loader.ld;${CMAKE_CURRENT_BINARY_DIR}/esp32p4_memory.ld")
    add_dependencies(lugalos.elf lugalos-loader.elf)
endif()

# The C6's flash manifest, for tools/c6run.py, tools/c6flash.py and
# tools/lota.py. One definition of the map (cmake/flash_layout_esp32c6*.cmake),
# read by the tools rather than retyped on a command line -- the same
# discipline as the P4's flash.manifest. Columns: name, base, reserved size,
# artifact. `osimage` is slot A's XIP half, where c6run's RAM-loaded kernel
# finds its flash half; `parts` gives where an image's two parts sit in a slot
# (drivers/include/drivers/ota_esp32c6.h); `board` and `chip` are what the
# image header names.
if(LUGALOS_TARGET STREQUAL "ESP32C6")
    math(EXPR _c6_osimage "${LUGALOS_C6_SLOT_A_BASE} + 0x20000" OUTPUT_FORMAT HEXADECIMAL)
    math(EXPR _c6_ossize "${LUGALOS_C6_SLOT_SIZE} - 0x20000" OUTPUT_FORMAT HEXADECIMAL)
    file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/flash.manifest
         CONTENT "flash 0x0 ${LUGALOS_C6_FLASH_SIZE} -
loader ${LUGALOS_C6_LOADER_BASE} ${LUGALOS_C6_LOADER_SIZE} lugalos-loader.img
bootrec ${LUGALOS_C6_BOOTREC_BASE} 0x2000 -
slot_a ${LUGALOS_C6_SLOT_A_BASE} ${LUGALOS_C6_SLOT_SIZE} lugalos-ota.img
slot_b ${LUGALOS_C6_SLOT_B_BASE} ${LUGALOS_C6_SLOT_SIZE} -
osimage ${_c6_osimage} ${_c6_ossize} lugalos-xip.bin
parts 0x1000 0x20000 -
board ${LUGALOS_BOARD_ID} esp32c6
")
    # The loader (arch/riscv/esp32c6/loader.c): its own small image, the one the
    # boot ROM loads from offset 0. tools/c6flash.py turns it into the ROM's
    # format, as it does the kernel's RAM half.
    add_executable(lugalos-loader.elf arch/riscv/esp32c6/loader_entry.S arch/riscv/esp32c6/loader.c kernel/ota_image.c)
    target_compile_options(lugalos-loader.elf PRIVATE -Os -fno-jump-tables)
    target_link_options(lugalos-loader.elf PRIVATE -T${CMAKE_CURRENT_SOURCE_DIR}/linker/esp32c6_loader.ld
                        -nostdlib -static -Wl,--no-relax -Wl,--build-id=none -Wl,--no-warn-rwx-segments)
    set_target_properties(lugalos-loader.elf PROPERTIES LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/linker/esp32c6_loader.ld)
    add_dependencies(lugalos.elf lugalos-loader.elf)
endif()

# UF2 converter: official uf2conv.py with RP2350 RISC-V family support
set(UF2CONV_PY python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/uf2conv.py)


# The POST_BUILD block below is not RP2350-only -- the QEMU targets run it too
# and emit a lugalos.uf2 nobody flashes -- so the flash map, which only exists
# on RP2350, needs a default here and the second UF2 needs to be conditional.
# Same command-list shape as SD_STAGE_COMMANDS above, for the same reason: a
# POST_BUILD cannot carry an if() inside itself.
if(NOT DEFINED LUGALOS_FLASH_BASE)
    set(LUGALOS_FLASH_BASE 0x10000000)
endif()

# ...and the one target that must not run the converter at all. The QEMU
# builds emit a lugalos.uf2 nobody flashes, which is harmless because nothing
# on those targets is flashed. The ESP32-P4 is different: it has real flash
# and a real image format coming in E6, so a file called lugalos.uf2 carrying
# an RP2350 family id would be an artifact that looks flashable and is not.
#
# There is deliberately no ESP32-P4 image artifact in its place either.
# tools/p4run.py takes the ELF and regenerates the load image every time,
# because E1's worst afternoon was spent re-delivering a stale one -- leaving
# a build-time image lying around is exactly what made that possible.
#
# A command list rather than an if(): POST_BUILD cannot carry one, the same
# constraint SD_STAGE_COMMANDS above works around.
if(LUGALOS_TARGET STREQUAL "ESP32P4" OR LUGALOS_TARGET STREQUAL "ESP32C6" OR LUGALOS_TARGET STREQUAL "VISIONFIVE2")
    set(UF2_COMMANDS COMMAND ${CMAKE_COMMAND} -E true)
else()
    set(UF2_COMMANDS COMMAND ${UF2CONV_PY} --family rp2350_riscv --base ${LUGALOS_FLASH_BASE} lugalos.bin -o lugalos.uf2)
    if(LUGALOS_TARGET STREQUAL "RP2350")
        # RP2350-E10: an A2 bootrom drops a drag-and-drop download into a partition
        # without this leading block (tools/uf2_e10.py).
        list(APPEND UF2_COMMANDS COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/uf2_e10.py
             lugalos.uf2 ${LUGALOS_E10_SECTOR_PHYS})
    endif()
endif()
# flashfs.uf2 gets its own producer rule rather than riding lugalos.elf's
# POST_BUILD, and the difference is not cosmetic: a POST_BUILD only runs when
# its target relinks, so changing a file under tools/sd_root regenerated
# flashfs.bin and left flashfs.uf2 stale -- the build would happily hand you
# an old filesystem to flash. Caught by I7a's own independence check on
# hardware (a marker file that never appeared in /flash0), which is exactly
# the sort of thing that verify item exists to catch. A real OUTPUT/DEPENDS
# edge makes ninja rebuild the UF2 whenever the image changes, and ALL makes
# it part of an ordinary build rather than something only lugalos.elf drags in.
if(LUGALOS_TARGET STREQUAL "RP2350")
    # UF2 addresses are flash storage addresses behind the XIP base, not the
    # runtime windows the kernel reads the filesystem through.
    math(EXPR LUGALOS_FLASHFS_UF2_BASE "${LUGALOS_FLASH_BASE} + ${LUGALOS_FLASHFS_PHYS}" OUTPUT_FORMAT HEXADECIMAL)
    # The board and chip an update image names (tools/lota.py reads it).
    file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/flash.manifest
         CONTENT "board ${LUGALOS_BOARD_ID} rp2350\n")
    # The partition table, written once per board (tools/rp2350_ptable.py).
    add_custom_command(
        OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/ptable.uf2
        COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/rp2350_ptable.py --layout ${LUGALOS_FLASH_LAYOUT_FILE} ${CMAKE_CURRENT_BINARY_DIR}/ptable.uf2
        DEPENDS ${LUGALOS_FLASH_LAYOUT_FILE} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/flash_layout.cmake ${CMAKE_CURRENT_SOURCE_DIR}/tools/rp2350_ptable.py
        COMMENT "Generating ptable.uf2 (the A/B partition table)"
    )
    add_custom_target(ptable_uf2 ALL DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/ptable.uf2)
    add_custom_command(
        OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/flashfs.uf2
        COMMAND ${UF2CONV_PY} --family RP2XXX_ABSOLUTE --base ${LUGALOS_FLASHFS_UF2_BASE} flashfs.bin -o flashfs.uf2
        DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/flashfs.bin
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
        COMMENT "Generating flashfs.uf2 (the filesystem segment, flashed on its own)"
    )
    add_custom_target(flashfs_uf2 ALL DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/flashfs.uf2)
endif()

# on the P4 the image now has
# two halves that live 255 MB apart in the address space -- .text/.rodata in
# the flash XIP window at 0x40000000, .utext/.data in L2MEM at 0x4ff40000.
#
# A single `objcopy -O binary` spans from the lowest section to the highest and
# pads the gap, which here produced a **267 MB** lugalos.bin of almost entirely
# zeroes. That is not a size annoyance, it is a wrong artifact: nothing can
# flash it and nothing should try.
#
# So the two halves are extracted separately, by section, and each goes where
# it belongs -- lugalos-xip.bin to LUGALOS_P4_OSIMAGE_BASE in flash (U2), and
# the RAM half delivered as it always was. `--gap-fill 0` keeps the extraction
# honest about padding between the sections it does keep.
if(LUGALOS_TARGET STREQUAL "ESP32P4")
    set(RAW_BIN_COMMANDS
        # The flash half: raw, written at LUGALOS_P4_OSIMAGE_BASE and mapped
        # 1:1 into the XIP window by arch/riscv/common/xip_esp32p4.c.
        COMMAND ${CMAKE_OBJCOPY} -O binary -j .text -j .rodata --gap-fill 0
                lugalos.elf lugalos-xip.bin
        # The RAM half, as an ELF rather than a raw binary, because the ROM's
        # second-stage image has a format (segments with load addresses and a
        # checksum) and `esptool elf2image` is what produces it. Removing the
        # flash sections is what stops that image from also carrying 249 KB
        # the ROM would try to write into a flash-mapped window.
        #
        # This step emits one warning, and it is the intended behaviour being
        # reported rather than a problem:
        #
        #   objcopy: lugalos.elf: warning: empty loadable segment detected
        #            at vaddr=0x40000000, is this intentional?
        #
        # Yes. Removing .text and .rodata empties the PT_LOAD that covered
        # them, and objcopy drops it -- `readelf -l lugalos-ram.elf` shows no
        # segment at 0x40000000, which is exactly what the ROM must not be
        # given. There is no flag meaning "yes, intentional", and the
        # alternatives are worse: `-j` keep-only warns about three segments
        # instead of one, and filtering the message would hide the day it
        # says a different address. So it stands, explained, as the one
        # place this tree's zero-warning rule is knowingly bent.
        COMMAND ${CMAKE_OBJCOPY} -R .text -R .rodata --strip-all
                lugalos.elf lugalos-ram.elf)
    # (.ramfunc is RAM-resident and therefore kept: removing only the two
    #  flash sections is what makes that automatic. U3.)
elseif(LUGALOS_TARGET STREQUAL "ESP32C6")
    # 45.4.2: the same two-halves split as the P4's, for the same reason -- the flash
    # window at 0x42000000 and SRAM at 0x40800000 are 8 MB apart, and a single
    # `objcopy -O binary` would pad the gap. See the P4 block above for the
    # (intended) "empty loadable segment" warning this extraction can emit.
    # Also emit lugalos-app.elf (without the 32-byte .xip_pad at 0x42000000)
    # and convert it into a single-file ESP-IDF 0xE9 application image
    # (lugalos-c6-app.bin) with esp_app_desc_t at file offset 0x20.
    set(RAW_BIN_COMMANDS
        COMMAND ${CMAKE_OBJCOPY} -O binary -j .xip_pad -j .radio_text -j .text -j .rodata --gap-fill 0
                lugalos.elf lugalos-xip.bin
        COMMAND ${CMAKE_OBJCOPY} -R .xip_pad -R .radio_text -R .text -R .rodata --strip-all
                lugalos.elf lugalos-ram.elf
        COMMAND ${CMAKE_OBJCOPY} -R .xip_pad --strip-all
                lugalos.elf lugalos-app.elf
        COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/lota.py app-image ${CMAKE_CURRENT_BINARY_DIR}
                -o ${CMAKE_CURRENT_BINARY_DIR}/lugalos-c6-app.bin)
else()
    set(RAW_BIN_COMMANDS
        COMMAND ${CMAKE_OBJCOPY} -O binary lugalos.elf lugalos.bin)
endif()

# on a persona whose
# core 1 is the PIO-USB engine, the build fails if anything reachable from
# core1_main could touch flash -- the engine keeps running while core 0 has XIP
# off, so that is a hang waiting for a flash write. Checked on the compiled
# code, every build, rather than by a test that has to catch it in the act.
if(DEFINED CONFIG_PIOUSB_DP_GPIO)
    set(CORE1_RAM_COMMANDS COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_core1_ram.py lugalos.elf ${CMAKE_OBJDUMP})
else()
    set(CORE1_RAM_COMMANDS COMMAND ${CMAKE_COMMAND} -E true)
endif()
# the same idea for the PMP-confined U-mode tasks -- everything reachable
# from a task's U-mode entry must stay inside its own text section, or it
# faults the first time that path runs (tools/check_umode_text.py).
set(UMODE_TEXT_PAIRS "")
if(DEFINED CONFIG_LCD_PCLK_GPIO)
    list(APPEND UMODE_TEXT_PAIRS lcdterm_umode_body .lcdtermtext)
endif()
if(DEFINED CONFIG_PIOUSB_DP_GPIO)
    list(APPEND UMODE_TEXT_PAIRS kbd_umode_body .kbdtext)
endif()
if(UMODE_TEXT_PAIRS)
    set(UMODE_TEXT_COMMANDS COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_umode_text.py lugalos.elf ${CMAKE_OBJDUMP} ${UMODE_TEXT_PAIRS})
else()
    set(UMODE_TEXT_COMMANDS COMMAND ${CMAKE_COMMAND} -E true)
endif()

# Generate Raw Binary, Disassembly, Shared SD Disk Image, and UF2 Firmware
add_custom_command(TARGET lugalos.elf POST_BUILD
    ${RAW_BIN_COMMANDS}
    ${CORE1_RAM_COMMANDS}
    ${UMODE_TEXT_COMMANDS}
    COMMAND ${CMAKE_OBJDUMP} -d -S lugalos.elf > lugalos.asm
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_SOURCE_DIR}/build"
    # Per build directory, NOT shared across targets. The image carries the
    # user programs, and those are target-specific -- an RV32 binary on an RV64
    # kernel is not a portability question, it is a different instruction set.
    # One shared image meant whichever target built last decided what every
    # other target's tests loaded. It stayed hidden for a long time because a
    # simple program survives being the wrong ISA; uargs, which dereferences
    # pointers, does not, and faults on a 32-bit address sign-extended to 64.
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/create_sd_image.py ${CMAKE_CURRENT_BINARY_DIR}/lugalos_sd.img ${SD_STAGE} --if-stale
    ${UF2_COMMANDS}
    # flashfs.uf2 is deliberately NOT built here -- see its own rule above.
    # And note what no build emits at all: any UF2 covering
    # LUGALOS_IDENTITY_BASE. A device's identity is minted by the device, and
    # the flash host must never need to hold it (§3.3).
    COMMENT "Generated the raw image(s), lugalos.asm, lugalos.uf2, and this target's lugalos_sd.img"
)

if(LUGALOS_TARGET STREQUAL "RP2350")
    # kernel/hart.c for the same reason LUGALOS_FLASH_MAP_DEFSYMS is shared
    # above: both boot paths reference g_harts by name since S0
    # (kernel/include/kernel/hart.h), so *every* image built from them needs
    # it -- including this standalone hardware test, which is again how it
    # was found (an undefined-symbol link error, not a wrong address).
    add_executable(minimal_rp2350.elf arch/riscv/rp2350/boot_header.S tools/minimal_rp2350.c arch/riscv/common/entry.S kernel/hart.c)
    target_link_options(minimal_rp2350.elf PRIVATE -T${LINKER_SCRIPT} ${LUGALOS_FLASH_MAP_DEFSYMS})
    set_target_properties(minimal_rp2350.elf PROPERTIES COMPILE_FLAGS "-Dminimal_main=kernel_main")
    add_custom_command(TARGET minimal_rp2350.elf POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} -O binary minimal_rp2350.elf minimal_rp2350.bin
        COMMAND ${UF2CONV_PY} --family rp2350_riscv --base 0x10000000 minimal_rp2350.bin -o minimal_rp2350.uf2
        COMMENT "Generated minimal_rp2350.uf2 standalone hardware test"
    )
endif()


# Automated Test Suite Target
enable_testing()
add_test(NAME LugalOS_Suite COMMAND python3 ${CMAKE_SOURCE_DIR}/tests/runner.py)

add_custom_target(test-all
    COMMAND python3 ${CMAKE_SOURCE_DIR}/tests/runner.py
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    COMMENT "Running LugalOS Automated Test Suite"
)


