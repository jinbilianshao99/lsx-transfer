cmake_minimum_required(VERSION 3.16)
# Model a developer cache without reconfiguring or mutating the current build.
set(LSX_RELEASE_CHECKS OFF CACHE BOOL "")
set(LSX_ENABLE_LAN_TEST ON CACHE BOOL "")
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/release.cmake")
if(NOT LSX_RELEASE_CHECKS OR LSX_ENABLE_LAN_TEST)
    message(FATAL_ERROR "Release preset inherited development settings")
endif()

function(check_result expected)
    execute_process(COMMAND "${TEST_BINARY}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 10)
    if(NOT "${result}" STREQUAL "${expected}")
        message(FATAL_ERROR "Test filter ${ARGN}: expected ${expected}, got ${result}. ${out} ${err}")
    endif()
endfunction()
# Always specify a single known offline case; never fall back to the full suite.
check_result(0 Protocol.Roundtrip)
check_result(2 Protocol.Roundtrip --exclude=Protocol.Roundtripp)
check_result(2 Protocol.Roundtrip --exclude=)
check_result(2 Protocol.Roundtrip --exclude=Protocol.Roundtrip)
