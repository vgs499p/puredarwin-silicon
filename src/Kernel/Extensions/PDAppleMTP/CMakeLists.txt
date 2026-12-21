# the internal keyboard and trackpad of the M4 MacBook Air: MTP coprocessor (RTKit), DART and dockchannel HID
add_kext_bundle(PDAppleMTP.kext INFO_PLIST Info.plist KERNEL_PRIVATE
    BUNDLE_IDENTIFIER org.puredarwin.kext.PDAppleMTP BUNDLE_VERSION 1.0.0)
set_property(TARGET PDAppleMTP.kext PROPERTY OUTPUT_NAME PDAppleMTP)
set_property(TARGET PDAppleMTP.kext PROPERTY CXX_STANDARD 14)

target_sources(PDAppleMTP.kext PRIVATE PDAppleMTP.cpp PDAppleMTPHID.cpp
    PDAppleSMC.cpp
    ../PDAppleSPITopcase/PDTopcaseTrackpad.cpp)
target_include_directories(PDAppleMTP.kext PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../IOHIDFamily/IOHIDSystem
    ${CMAKE_CURRENT_SOURCE_DIR}/../IOHIDFamily/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../IOHIDFamily/IOHIDFamily
    ${CMAKE_CURRENT_SOURCE_DIR}/../IOHIDFamily
)
target_link_libraries(PDAppleMTP.kext PRIVATE xnu_kernel_private_headers)
target_compile_options(PDAppleMTP.kext PRIVATE
    "SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/../IOHIDFamily/include/pd_hid_compat.h")

install(TARGETS PDAppleMTP.kext DESTINATION System/Library/Extensions COMPONENT BaseSystem)
