include(CTest)
if(LSX_ENABLE_LAN_TEST AND NOT BUILD_TESTING)
    message(FATAL_ERROR "LSX_ENABLE_LAN_TEST requires BUILD_TESTING=ON; disable LAN tests or enable testing")
endif()
if(NOT BUILD_TESTING)
    # Reusing a build directory must also retire the old CTest inventory,
    # especially a previously enabled real LAN test. Register no tests.
    enable_testing()
endif()

# CMake accepts 1, TRUE, YES, etc.; the portable packager expects ON/OFF.
# Normalize the project view only, leaving the user's cache untouched.
foreach(flag IN ITEMS LSX_RELEASE_CHECKS BUILD_GUI ENABLE_HRUFT BUILD_TESTING LSX_ENABLE_LAN_TEST)
    if(${flag})
        set(${flag} ON)
    else()
        set(${flag} OFF)
    endif()
endforeach()
