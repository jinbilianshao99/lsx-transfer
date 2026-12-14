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

# Build a tiny, private SQLite stand-in. Exercise the Windows version policy
# with the native C compiler; neither a Windows SDK nor a real database is used.
if(TEST_GENERATOR MATCHES "^(Ninja|Unix Makefiles)$")
    string(RANDOM LENGTH 12 suffix)
    set(root "${CMAKE_CURRENT_BINARY_DIR}/sqlite-config-${suffix}")
    file(MAKE_DIRECTORY "${root}")
    file(WRITE "${root}/CMakeLists.txt" [=[
cmake_minimum_required(VERSION 3.16)
project(SQLiteFixture C)
add_library(Threads::Threads INTERFACE IMPORTED)
set(LSX_RELEASE_CHECKS ON)
set(WIN32 TRUE)
set(CMAKE_SYSTEM_NAME Windows)
include("${SQLITE_CONFIG}")
file(WRITE "${CMAKE_BINARY_DIR}/hashes" "${sqlite_hashes}")
]=])
    set(version "#define SQLITE_VERSION_NUMBER 3055000\n")
    file(WRITE "${root}/sqlite3.c" "${version}int fixture;\n")
    file(WRITE "${root}/sqlite3.h" "${version}")
    execute_process(COMMAND "${CMAKE_COMMAND}" -S "${root}" -B "${root}/build" -G "${TEST_GENERATOR}"
        "-DCMAKE_MAKE_PROGRAM=${TEST_MAKE_PROGRAM}" "-DCMAKE_C_COMPILER=${TEST_CC}"
        "-DSQLITE_CONFIG=${CMAKE_CURRENT_LIST_DIR}/../cmake/SQLiteConfig.cmake"
        "-DSQLITE_AMALGAMATION_DIR=${root}" RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "SQLite fixture configuration failed")
    endif()
    # Ensure each update is newer than the build graph on coarse filesystems.
    execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 1)
    file(APPEND "${root}/sqlite3.c" "int changed;\n")
    execute_process(COMMAND "${CMAKE_COMMAND}" --build "${root}/build" RESULT_VARIABLE result)
    file(SHA256 "${root}/sqlite3.c" digest)
    file(READ "${root}/build/hashes" hashes)
    if(NOT result EQUAL 0 OR NOT hashes MATCHES "sqlite3[.]c=${digest}")
        message(FATAL_ERROR "SQLite source hash not refreshed on rebuild")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 1)
    file(WRITE "${root}/sqlite3.h" "#define SQLITE_VERSION_NUMBER 3054000\n")
    execute_process(COMMAND "${CMAKE_COMMAND}" --build "${root}/build" RESULT_VARIABLE result
        OUTPUT_VARIABLE log ERROR_VARIABLE log)
    if(result EQUAL 0 OR NOT log MATCHES "Windows release requires SQLite")
        message(FATAL_ERROR "Expected rejection of a changed SQLite header, got: ${log}")
    endif()
    file(REMOVE_RECURSE "${root}")
endif()

# A synthetic test named "discovery_lan" is just a no-op. We only inspect the
# generated inventory, never register or run the real network program here.
if(TEST_GENERATOR MATCHES "^(Ninja|Unix Makefiles)$")
    string(RANDOM LENGTH 12 suffix)
    set(root "${CMAKE_CURRENT_BINARY_DIR}/build-options-${suffix}")
    file(MAKE_DIRECTORY "${root}")
    file(WRITE "${root}/CMakeLists.txt" [=[
cmake_minimum_required(VERSION 3.16)
project(OptionsFixture C)
set(LSX_RELEASE_CHECKS YES)
include("${MODULES}/BuildOptions.cmake")
if(NOT LSX_RELEASE_CHECKS STREQUAL "ON")
    message(FATAL_ERROR "Cannot package a release manifest spelled ${LSX_RELEASE_CHECKS}")
endif()
if(BUILD_TESTING AND LSX_ENABLE_LAN_TEST)
    add_test(NAME discovery_lan COMMAND "${CMAKE_COMMAND}" -E true)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(LSX_RELEASE_CHECKS OFF)
    set(LIBLSX_ROOT "${CMAKE_SOURCE_DIR}/liblsx" CACHE PATH "")
    include("${MODULES}/LiblsxConfig.cmake")
    add_library(probe STATIC probe.c)
    target_link_libraries(probe PRIVATE liblsx)
    target_include_directories(probe SYSTEM PRIVATE "${CMAKE_SOURCE_DIR}/selected")
endif()
]=])
    file(WRITE "${root}/liblsx/CMakeLists.txt" [=[
add_library(lsx_static STATIC fixture.c)
target_include_directories(lsx_static PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/Include"
    "${CMAKE_CURRENT_SOURCE_DIR}/other-arch")
]=])
    file(WRITE "${root}/liblsx/Include/DataTransfer/CommunicationFactory.h" "")
    file(WRITE "${root}/liblsx/fixture.c" "int fixture;\n")
    file(WRITE "${root}/liblsx/other-arch/sqlite3.h" "#error Wrong SQLite provider\n")
    file(WRITE "${root}/selected/sqlite3.h" "#define SELECTED 1\n")
    file(WRITE "${root}/probe.c" "#include <sqlite3.h>\nint probe = SELECTED;\n")
    foreach(state IN ITEMS ON OFF)
        execute_process(COMMAND "${CMAKE_COMMAND}" -S "${root}" -B "${root}/build" -G "${TEST_GENERATOR}"
            "-DCMAKE_MAKE_PROGRAM=${TEST_MAKE_PROGRAM}" "-DCMAKE_C_COMPILER=${TEST_CC}"
            "-DMODULES=${CMAKE_CURRENT_LIST_DIR}/../cmake" "-DBUILD_TESTING=${state}"
            "-DLSX_ENABLE_LAN_TEST=${state}" RESULT_VARIABLE result)
        if(NOT result EQUAL 0)
            message(FATAL_ERROR "Could not configure test inventory")
        endif()
        file(READ "${root}/build/CTestTestfile.cmake" inventory)
        if((state AND NOT inventory MATCHES "discovery_lan") OR
           (NOT state AND inventory MATCHES "discovery_lan"))
            message(FATAL_ERROR "Stale test list after setting BUILD_TESTING=${state}")
        endif()
    endforeach()
    execute_process(COMMAND "${CMAKE_COMMAND}" --build "${root}/build" RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "The selected SQLite headers must win over unrelated SDK headers")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" -S "${root}" -B "${root}/build"
        -DBUILD_TESTING=OFF -DLSX_ENABLE_LAN_TEST=ON
        RESULT_VARIABLE result OUTPUT_VARIABLE log ERROR_VARIABLE log)
    if(result EQUAL 0 OR NOT log MATCHES "LSX_ENABLE_LAN_TEST requires BUILD_TESTING")
        message(FATAL_ERROR "Cannot claim LAN testing with tests disabled: ${log}")
    endif()
    file(REMOVE_RECURSE "${root}")
endif()

# Neither an archive name nor an ar-only try_compile proves an ABI match.
# The synthetic SDK has valid declarations but no usable library or pinned C source.
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux" AND TEST_GENERATOR MATCHES "^(Ninja|Unix Makefiles)$")
    string(RANDOM LENGTH 12 suffix)
    set(root "${CMAKE_CURRENT_BINARY_DIR}/sqlite-link-${suffix}")
    set(sdk "${root}/Include/SQL/SQLite3/sqlite3-arm32")
    file(WRITE "${sdk}/lib/libsqlite3.a" "not a library")
    file(WRITE "${sdk}/include/sqlite3.h" [=[
#define SQLITE_OPEN_READWRITE 2
#define SQLITE_OPEN_CREATE 4
struct sqlite3;
int sqlite3_open_v2(const char*, sqlite3**, int, const char*);
int sqlite3_close(sqlite3*);
]=])
    file(WRITE "${sdk}/include/sqlite3.c" "#define SQLITE_VERSION_NUMBER 3048000\n")
    file(WRITE "${root}/CMakeLists.txt" [=[
cmake_minimum_required(VERSION 3.16)
project(SQLiteLinkFixture C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_SYSTEM_PROCESSOR armv7l)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(LIBLSX_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
add_library(Threads::Threads INTERFACE IMPORTED)
include("${MODULES}/SQLiteConfig.cmake")
]=])
    foreach(mode IN ITEMS bundled unverified)
        if(mode STREQUAL "bundled")
            set(provider "")
            set(expected "SQLite link check failed")
        else()
            set(provider "-DSQLITE_AMALGAMATION_DIR=${sdk}/include")
            set(expected "pinned SQLite 3.48.0")
        endif()
        execute_process(COMMAND "${CMAKE_COMMAND}" -S "${root}" -B "${root}/${mode}" -G "${TEST_GENERATOR}"
            "-DCMAKE_MAKE_PROGRAM=${TEST_MAKE_PROGRAM}" "-DCMAKE_C_COMPILER=${TEST_CC}"
            "-DCMAKE_CXX_COMPILER=${TEST_CXX}" "-DMODULES=${CMAKE_CURRENT_LIST_DIR}/../cmake"
            -DLSX_RELEASE_CHECKS=ON ${provider} RESULT_VARIABLE result OUTPUT_VARIABLE log ERROR_VARIABLE log)
        string(REGEX REPLACE "[ \t\r\n]+" " " log "${log}")
        if(result EQUAL 0 OR NOT log MATCHES "${expected}")
            message(FATAL_ERROR "SQLite fixture ${mode} did not reject incompatible input: ${log}")
        endif()
    endforeach()
    file(REMOVE_RECURSE "${root}")
endif()

function(check_toolchain)
    set(CMAKE_TRY_COMPILE_PLATFORM_VARIABLES existing)
    include("${CMAKE_CURRENT_LIST_DIR}/../cmake/toolchain-mingw.cmake")
    if(NOT "MINGW_ROOT" IN_LIST CMAKE_TRY_COMPILE_PLATFORM_VARIABLES OR
            NOT "existing" IN_LIST CMAKE_TRY_COMPILE_PLATFORM_VARIABLES)
        message(FATAL_ERROR "Compiler probes must preserve the MinGW toolchain root")
    endif()
endfunction()
check_toolchain()
