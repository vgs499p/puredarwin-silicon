# the internal PCIe bus of the M4 MacBook Air: its Wi-Fi chip, as an interface of IO80211Family
add_kext_bundle(PDApplePCIe.kext INFO_PLIST Info.plist KERNEL_PRIVATE
    BUNDLE_IDENTIFIER org.puredarwin.kext.PDApplePCIe BUNDLE_VERSION 1.0.0)
set_property(TARGET PDApplePCIe.kext PROPERTY OUTPUT_NAME PDApplePCIe)
set_property(TARGET PDApplePCIe.kext PROPERTY CXX_STANDARD 14)

target_sources(PDApplePCIe.kext PRIVATE PDApplePCIe.cpp PDAPCIePort.cpp PDBCMChip.cpp
    PDAPCIeDART.cpp PDBCMRings.cpp PDBCMWiFi.cpp PDAppleWiFi.cpp ../PDAppleMTP/PDAppleSMC.cpp)
target_include_directories(PDApplePCIe.kext PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../IO80211Family
    ${CMAKE_CURRENT_BINARY_DIR}/../IO80211Family/shim-include)
add_dependencies(PDApplePCIe.kext IO80211Family.kext)
target_link_libraries(PDApplePCIe.kext PRIVATE xnu_kernel_private_headers)

install(TARGETS PDApplePCIe.kext DESTINATION System/Library/Extensions COMPONENT BaseSystem)
