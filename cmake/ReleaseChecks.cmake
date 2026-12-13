# Keep normal development builds usable with a source archive or a custom SDK.
# Release builds must instead use the exact clean revisions in THIRD_PARTY_NOTICES.
if(LSX_RELEASE_CHECKS)
    if(NOT ENABLE_HRUFT OR NOT BUILD_GUI OR NOT BUILD_TESTING)
        message(FATAL_ERROR "Release requires BUILD_GUI=ON, ENABLE_HRUFT=ON and BUILD_TESTING=ON")
    endif()
    if(NOT CMAKE_BUILD_TYPE STREQUAL "Release" OR CMAKE_CONFIGURATION_TYPES)
        message(FATAL_ERROR "Use a clean, single-config Release build (for example, Ninja)")
    endif()
    if(LIBLSX_LIBRARY)
        message(FATAL_ERROR "Release builds compile liblsx from source; unset LIBLSX_LIBRARY")
    endif()
    find_package(Git REQUIRED)
    include("${CMAKE_CURRENT_LIST_DIR}/VerifySources.cmake")
    add_custom_target(lsx-release-guard
        COMMAND "${CMAKE_COMMAND}" "-DGIT_EXECUTABLE=${GIT_EXECUTABLE}"
            "-DLIBLSX_ROOT=${LIBLSX_ROOT}" "-DUDT_ROOT=${UDT_ROOT}"
            -P "${CMAKE_CURRENT_LIST_DIR}/VerifySources.cmake"
        COMMENT "Rechecking pinned liblsx and UDT4 checkouts"
        VERBATIM)
else()
    set(liblsx_revision "development (not pinned)")
    set(udt4_revision "development (not pinned)")
endif()
