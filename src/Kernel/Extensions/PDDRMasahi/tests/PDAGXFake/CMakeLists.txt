# a GPU that draws nothing, to run PDDRMasahi and Mesa in QEMU: nix build .#kc.arm64.virt-agx-fake.release
add_kext_bundle(PDAGXFake.kext INFO_PLIST Info.plist KERNEL_PRIVATE
    BUNDLE_IDENTIFIER org.puredarwin.kext.PDAGXFake BUNDLE_VERSION 1.0.0)
set_property(TARGET PDAGXFake.kext PROPERTY OUTPUT_NAME PDAGXFake)
set_property(TARGET PDAGXFake.kext PROPERTY CXX_STANDARD 14)

target_sources(PDAGXFake.kext PRIVATE PDAGXFake.cpp)
target_link_libraries(PDAGXFake.kext PRIVATE xnu_kernel_private_headers)
