# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 The PureDarwin Project
# Built only when PUREDARWIN_AGX_START names the folder with the Rust half, from build-rust.sh.
add_kext_bundle(PDAppleAGXStart.kext INFO_PLIST Info.plist KERNEL_PRIVATE
    BUNDLE_IDENTIFIER org.puredarwin.kext.PDAppleAGXStart BUNDLE_VERSION 1.0.0)
set_property(TARGET PDAppleAGXStart.kext PROPERTY OUTPUT_NAME PDAppleAGXStart)
set_property(TARGET PDAppleAGXStart.kext PROPERTY CXX_STANDARD 14)

target_sources(PDAppleAGXStart.kext PRIVATE PDAppleAGXStart.cpp)
target_include_directories(PDAppleAGXStart.kext PRIVATE ${PUREDARWIN_SOURCE_DIR}/src/Kernel/Extensions/PDAppleAGX)
# as build-rust.sh does for the other half: the kernel does not save these registers for its own threads
target_compile_options(PDAppleAGXStart.kext PRIVATE -mgeneral-regs-only)
target_link_libraries(PDAppleAGXStart.kext PRIVATE xnu_kernel_private_headers)
target_link_options(PDAppleAGXStart.kext PRIVATE ${PUREDARWIN_AGX_START}/libagxstart.a LINKER:-dead_strip)

install(TARGETS PDAppleAGXStart.kext DESTINATION System/Library/Extensions COMPONENT BaseSystem)
