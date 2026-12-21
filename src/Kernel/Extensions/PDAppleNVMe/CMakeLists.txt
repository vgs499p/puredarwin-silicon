# the internal SSD of the M4 MacBook Air, read-only
add_kext_bundle(PDAppleNVMe.kext INFO_PLIST Info.plist KERNEL_PRIVATE
    BUNDLE_IDENTIFIER org.puredarwin.kext.PDAppleNVMe BUNDLE_VERSION 1.0.0)
set_property(TARGET PDAppleNVMe.kext PROPERTY OUTPUT_NAME PDAppleNVMe)
set_property(TARGET PDAppleNVMe.kext PROPERTY CXX_STANDARD 14)

target_sources(PDAppleNVMe.kext PRIVATE PDAppleNVMe.cpp PDAppleANS.cpp)
target_include_directories(PDAppleNVMe.kext PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../IOStorageFamily/include)
target_link_libraries(PDAppleNVMe.kext PRIVATE xnu_kernel_private_headers)

install(TARGETS PDAppleNVMe.kext DESTINATION System/Library/Extensions COMPONENT BaseSystem)
