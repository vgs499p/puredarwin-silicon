# CMakeLists.txt - what Mesa's Apple GPU drivers talk to, over PDAppleAGX
# Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MIT
include("${CMAKE_CURRENT_SOURCE_DIR}/../../fbsdkpi/fbsdkpi.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/../../fbsdkpi/drm/drm.cmake")

set(drmkmod "${PD_DRMKMOD_DIR}")
pd_drm_layout("${drmkmod}" drminc drmdefs drmopts)
pd_drm_core_includes("${drmkmod}" coreinc)

# the same linuxkpi directories add_fbsdkpi_driver gives its own objects
set(lkpiinc ${drminc}
    "${FBSDKPI_DIR}/pd/lkpi-override"
    "${FBSDKPI_DIR}/freebsd/linuxkpi/common/include"
    "${FBSDKPI_DIR}/freebsd/linuxkpi/dummy/include"
    "${FBSDKPI_DIR}/pd/fbsd-extra"
    "${FBSDKPI_DIR}/freebsd"
    "${FBSDKPI_DIR}/haiku/freebsd_iflib/compat")
set(lkpiopt "SHELL:-include ${FBSDKPI_DIR}/pd/fbsd-extra/pd_lkpi_pre.h"
    ${drmopts} -Werror=implicit-function-declaration)

set(core)
foreach(src IN LISTS PD_DRM_CORE_SOURCES)
    list(APPEND core "${drmkmod}/drivers/gpu/drm/${src}")
endforeach()
foreach(src IN LISTS PD_DRM_DMABUF_SOURCES)
    list(APPEND core "${drmkmod}/drivers/dma-buf/${src}")
endforeach()
foreach(src IN LISTS PD_DRM_VIDEO_SOURCES)
    list(APPEND core "${drmkmod}/drivers/video/${src}")
endforeach()
foreach(src IN LISTS PD_DRM_PD_SOURCES)
    list(APPEND core "${PD_DRM_DIR}/src/${src}")
endforeach()
_fbsdkpi_objects(PDDRMasahi_drm SOURCES ${core}
    INCLUDES ${lkpiinc} ${coreinc}
    DEFINITIONS FBSD_DRIVER=1 _XOPEN_SOURCE ${drmdefs}
        KBUILD_MODNAME=\"drm\" LINUXKPI_PARAM_PREFIX=drm_
    OPTIONS ${lkpiopt})

_fbsdkpi_objects(PDDRMasahi_drv SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/pd_asahi_drv.c"
    INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/include/uapi" "${drmkmod}/include/uapi/drm" ${lkpiinc} ${coreinc}
    DEFINITIONS FBSD_DRIVER=1 _XOPEN_SOURCE ${drmdefs}
        KBUILD_MODNAME=\"asahi\" LINUXKPI_PARAM_PREFIX=asahi_
    OPTIONS ${lkpiopt})

add_fbsdkpi_driver(PDDRMasahi
    CLASS PDDRMasahi
    BUNDLE_IDENTIFIER org.puredarwin.driver.PDDRMasahi
    INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist"
    LINUXKPI_DRM
    SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/glue.c"
    LKPI_INCLUDES ${drminc}
    LKPI_DEFINITIONS ${drmdefs} KBUILD_MODNAME=\"linuxkpi\"
    LKPI_OPTIONS ${drmopts}
    OBJECTS PDDRMasahi_drm PDDRMasahi_drv
    XNU_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/PDDRMasahi.cpp"
)
target_include_directories(PDDRMasahi.kext PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../fbsdkpi/drm/include")

# for QEMU, only with -DPD_AGX_FAKE=ON
if(PD_AGX_FAKE)
    add_subdirectory(tests/PDAGXFake)
endif()
