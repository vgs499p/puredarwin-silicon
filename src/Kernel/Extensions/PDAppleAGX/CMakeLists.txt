# the GPU of the M4 MacBook Air: the boot loader's handoff, identification and firmware start, no rendering yet
add_kext_bundle(PDAppleAGX.kext INFO_PLIST Info.plist KERNEL_PRIVATE
    BUNDLE_IDENTIFIER org.puredarwin.kext.PDAppleAGX BUNDLE_VERSION 1.0.0)
set_property(TARGET PDAppleAGX.kext PROPERTY OUTPUT_NAME PDAppleAGX)
set_property(TARGET PDAppleAGX.kext PROPERTY CXX_STANDARD 14)

target_sources(PDAppleAGX.kext PRIVATE PDAppleAGX.cpp PDAGXDevice.cpp PDAGXFirmware.cpp PDAGXSpace.cpp PDAGXAddOn.cpp PDAGXClient.cpp PDFDT.cpp)
target_link_libraries(PDAppleAGX.kext PRIVATE xnu_kernel_private_headers)

install(TARGETS PDAppleAGX.kext DESTINATION System/Library/Extensions COMPONENT BaseSystem)
