# the Type-C ports of the M4 MacBook Air as USB 2 hosts; the xhci itself is RavynXHCIPort
add_kext_bundle(PDAppleUSB.kext INFO_PLIST Info.plist KERNEL_PRIVATE
    BUNDLE_IDENTIFIER org.puredarwin.kext.PDAppleUSB BUNDLE_VERSION 1.0.0)
set_property(TARGET PDAppleUSB.kext PROPERTY OUTPUT_NAME PDAppleUSB)
set_property(TARGET PDAppleUSB.kext PROPERTY CXX_STANDARD 14)

target_sources(PDAppleUSB.kext PRIVATE PDAppleUSB.cpp PDTypeC.cpp)
target_link_libraries(PDAppleUSB.kext PRIVATE xnu_kernel_private_headers)

install(TARGETS PDAppleUSB.kext DESTINATION System/Library/Extensions COMPONENT BaseSystem)
