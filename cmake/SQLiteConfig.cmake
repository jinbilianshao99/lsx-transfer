set(SQLITE_AMALGAMATION_DIR "" CACHE PATH "Directory containing sqlite3.c and sqlite3.h")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
        set(sqlite_arch x86)
    elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm|armv[5-8].*)$")
        set(sqlite_arch arm32)
    elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
        set(sqlite_arch arm64)
    endif()
    set(sqlite_dir "${LIBLSX_ROOT}/Include/SQL/SQLite3/sqlite3-${sqlite_arch}")
endif()
# Probe the actual link, not only the processor name or the archive format.
# Force an executable even when the toolchain defaults to static try-compiles:
# the CLI and tests are executables, and an ar-only probe hides ABI mismatches.
function(lsx_check_sqlite_link)
    set(CMAKE_TRY_COMPILE_TARGET_TYPE EXECUTABLE)
    if(CMAKE_BUILD_TYPE)
        set(CMAKE_TRY_COMPILE_CONFIGURATION "${CMAKE_BUILD_TYPE}")
    endif()
    set(probe "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/lsx-sqlite-check.cpp")
    file(WRITE "${probe}" [=[
#include <sqlite3.h>
int main() {
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(":memory:", &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr))
        return 1;
    return sqlite3_close(db);
}
]=])
    try_compile(sqlite_links "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/lsx-sqlite-link"
        "${probe}"
        LINK_LIBRARIES lsx_transfer_sqlite Threads::Threads ${CMAKE_DL_LIBS} m
        OUTPUT_VARIABLE link_log)
    if(NOT sqlite_links)
        message(FATAL_ERROR
            "SQLite link check failed for ${CMAKE_SYSTEM_PROCESSOR} using ${sqlite_dir}/lib/libsqlite3.a. "
            "Check the target ABI (including ARM hard/soft float) and SDK linker flags. "
            "Rebuild SQLite with this toolchain by setting "
            "-DSQLITE_AMALGAMATION_DIR=/path/to/sqlite-amalgamation-3480000 "
            "(ARM32 release: pinned SQLite 3.48.0). Linker output:\n${link_log}")
    endif()
endfunction()

if(SQLITE_AMALGAMATION_DIR)
    foreach(file IN ITEMS sqlite3.c sqlite3.h)
        if(NOT EXISTS "${SQLITE_AMALGAMATION_DIR}/${file}")
            message(FATAL_ERROR "SQLITE_AMALGAMATION_DIR requires both sqlite3.c and sqlite3.h (missing ${file})")
        endif()
        # Version checks and the build manifest must follow incremental rebuilds.
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${SQLITE_AMALGAMATION_DIR}/${file}")
        file(SHA256 "${SQLITE_AMALGAMATION_DIR}/${file}" digest)
        string(APPEND sqlite_hashes "${file}=${digest}\n")
        if(LSX_RELEASE_CHECKS AND WIN32)
            file(STRINGS "${SQLITE_AMALGAMATION_DIR}/${file}" version
                REGEX "^#define SQLITE_VERSION_NUMBER[ \t]+3055000[ \t]*$" LIMIT_COUNT 1)
            if(NOT version)
                message(FATAL_ERROR "Windows release requires SQLite 3.55.0 (${file})")
            endif()
        endif()
    endforeach()
    set(sqlite_source "amalgamation")
    add_library(lsx_transfer_sqlite STATIC "${SQLITE_AMALGAMATION_DIR}/sqlite3.c")
    target_include_directories(lsx_transfer_sqlite SYSTEM PUBLIC "${SQLITE_AMALGAMATION_DIR}")
    target_compile_definitions(lsx_transfer_sqlite PRIVATE SQLITE_OMIT_LOAD_EXTENSION)
    target_link_libraries(lsx_transfer_sqlite PRIVATE Threads::Threads)
    if(LSX_RELEASE_CHECKS AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND sqlite_arch STREQUAL "arm32")
        set(verify_sqlite "${CMAKE_CURRENT_LIST_DIR}/VerifyArmSQLite.cmake")
        include("${verify_sqlite}")
        # Verify again before incremental builds, even if timestamps were preserved.
        add_custom_target(lsx-arm-sqlite-guard
            COMMAND "${CMAKE_COMMAND}" "-DSQLITE_AMALGAMATION_DIR=${SQLITE_AMALGAMATION_DIR}"
                    -P "${verify_sqlite}" VERBATIM)
        add_dependencies(lsx_transfer_sqlite lsx-arm-sqlite-guard)
        set(sqlite_source "amalgamation:arm32:3.48.0")
    endif()
elseif(sqlite_arch AND EXISTS "${sqlite_dir}/lib/libsqlite3.a" AND EXISTS "${sqlite_dir}/include/sqlite3.h")
    set(sqlite_source "bundled:${sqlite_arch}")
    foreach(file IN ITEMS lib/libsqlite3.a include/sqlite3.h)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${sqlite_dir}/${file}")
        file(SHA256 "${sqlite_dir}/${file}" digest)
        get_filename_component(name "${file}" NAME)
        string(APPEND sqlite_hashes "${name}=${digest}\n")
    endforeach()
    add_library(lsx_transfer_sqlite STATIC IMPORTED)
    set_target_properties(lsx_transfer_sqlite PROPERTIES
        IMPORTED_LOCATION "${sqlite_dir}/lib/libsqlite3.a"
        INTERFACE_INCLUDE_DIRECTORIES "${sqlite_dir}/include")
    lsx_check_sqlite_link()
else()
    find_package(SQLite3 QUIET)
    if(NOT SQLite3_FOUND)
        message(FATAL_ERROR "Need SQLite development headers/library, matching bundled liblsx SQLite, or -DSQLITE_AMALGAMATION_DIR=/path/to/sqlite3-sources")
    endif()
    set(sqlite_source "system:${SQLite3_VERSION}")
    # CMake 3.16 cannot alias a non-GLOBAL imported target.
    add_library(lsx_transfer_sqlite INTERFACE)
    target_link_libraries(lsx_transfer_sqlite INTERFACE SQLite::SQLite3)
endif()
if(LSX_RELEASE_CHECKS)
    if(WIN32 AND NOT SQLITE_AMALGAMATION_DIR)
        message(FATAL_ERROR "Windows release requires SQLITE_AMALGAMATION_DIR")
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT sqlite_source MATCHES "^bundled:"
           AND NOT sqlite_source STREQUAL "amalgamation:arm32:3.48.0")
        message(FATAL_ERROR "Linux release requires liblsx bundled SQLite for the target")
    endif()
endif()
message(STATUS "SQLite provider: ${sqlite_source}")
