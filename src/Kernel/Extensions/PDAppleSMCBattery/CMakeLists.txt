# the battery of the M4 MacBook Air, read from the SMC
add_kext_bundle(PDAppleSMCBattery.kext INFO_PLIST Info.plist KERNEL_PRIVATE
    BUNDLE_IDENTIFIER org.puredarwin.kext.PDAppleSMCBattery BUNDLE_VERSION 1.0.0)
set_property(TARGET PDAppleSMCBattery.kext PROPERTY OUTPUT_NAME PDAppleSMCBattery)
set_property(TARGET PDAppleSMCBattery.kext PROPERTY CXX_STANDARD 14)

target_sources(PDAppleSMCBattery.kext PRIVATE PDAppleSMCBattery.cpp ../PDAppleMTP/PDAppleSMC.cpp)
target_link_libraries(PDAppleSMCBattery.kext PRIVATE xnu_kernel_private_headers)

install(TARGETS PDAppleSMCBattery.kext DESTINATION System/Library/Extensions COMPONENT BaseSystem)
