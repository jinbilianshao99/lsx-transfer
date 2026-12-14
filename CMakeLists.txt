cmake_minimum_required(VERSION 3.16)
project(lsx-transfer VERSION 1.3.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(MSVC)
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/utf-8>")
endif()

option(BUILD_GUI "Build the Qt 6 desktop application" ON)
set(UDT_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../udt4" CACHE PATH "UDT4 source tree used for HRUFT mode")
if(EXISTS "${UDT_ROOT}/src/udt.h")
    set(default_hruft ON)
else()
    set(default_hruft OFF)
endif()
option(ENABLE_HRUFT "Enable HRUFT-style UDT4 file transport" ${default_hruft})
option(LSX_RELEASE_CHECKS "Require a complete pinned distribution build" OFF)
option(LSX_ENABLE_LAN_TEST "Run a real two-process LAN discovery test (isolated network only)" OFF)
include(cmake/BuildOptions.cmake)
include(cmake/LiblsxConfig.cmake)

find_package(Threads REQUIRED)
include(cmake/SQLiteConfig.cmake)
if(WIN32)
    set(PLATFORM_LIBS ws2_32 iphlpapi bcrypt)
else()
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    set(PLATFORM_LIBS OpenSSL::Crypto pthread rt dl m)
endif()

add_library(lsx_transfer_core STATIC)
target_include_directories(lsx_transfer_core PUBLIC src)
target_link_libraries(lsx_transfer_core PUBLIC Threads::Threads PRIVATE liblsx lsx_transfer_sqlite ${PLATFORM_LIBS})
if(WIN32)
    target_compile_definitions(lsx_transfer_core PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0601)
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(lsx_transfer_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

target_sources(lsx_transfer_core PRIVATE src/core/Protocol.cpp src/core/Discovery.cpp src/core/TcpSocket.cpp
    src/core/Crypto.cpp src/core/Transfer.cpp src/core/Diagnostics.cpp src/core/Settings.cpp src/core/History.cpp)
if(ENABLE_HRUFT)
    if(NOT EXISTS "${UDT_ROOT}/src/udt.h")
        message(FATAL_ERROR "Set UDT_ROOT to the UDT4 source tree used by HRUFT")
    endif()
    include(cmake/UdtConfig.cmake)
    target_compile_definitions(lsx_transfer_core PUBLIC LSX_TRANSFER_WITH_UDT)
    target_sources(lsx_transfer_core PRIVATE src/core/UdtSocket.cpp)
    target_link_libraries(lsx_transfer_core PRIVATE udt_static)
endif()

if(LSX_RELEASE_CHECKS)
    # Check both source trees before compiling either dependency, including when
    # only a leaf target is requested and CMake does not rerun configuration.
    if(WIN32)
        add_dependencies(liblsx lsx-release-guard)
    else()
        add_dependencies(lsx_static lsx-release-guard)
    endif()
    add_dependencies(udt_static lsx-release-guard)
    add_dependencies(lsx_transfer_core lsx-release-guard)
endif()

add_executable(lsx-transfer-cli src/cli/main_cli.cpp)
target_compile_definitions(lsx-transfer-cli PRIVATE LSX_TRANSFER_VERSION="${PROJECT_VERSION}")
target_link_libraries(lsx-transfer-cli PRIVATE lsx_transfer_core)

if(BUILD_TESTING)
    add_executable(lsx-transfer-tests tests/test_main.cpp tests/test_protocol.cpp tests/test_network.cpp
        tests/test_crypto_roundtrip.cpp tests/test_transfer_loopback.cpp tests/test_history.cpp)
    target_include_directories(lsx-transfer-tests PRIVATE "${LIBLSX_ROOT}/tests")
    target_link_libraries(lsx-transfer-tests PRIVATE lsx_transfer_core)
    add_test(NAME protocol COMMAND lsx-transfer-tests test_protocol.cpp)
    add_test(NAME crypto COMMAND lsx-transfer-tests test_crypto_roundtrip.cpp)
    if(ENABLE_HRUFT)
        add_test(NAME transfer COMMAND lsx-transfer-tests test_transfer_loopback.cpp
            --exclude=Transfer.HruftFilesAndResume)
        add_test(NAME hruft COMMAND lsx-transfer-tests Transfer.HruftFilesAndResume)
        set_tests_properties(hruft PROPERTIES TIMEOUT 120 LABELS "loopback;hruft")
    else()
        add_test(NAME transfer COMMAND lsx-transfer-tests test_transfer_loopback.cpp)
    endif()
    add_test(NAME network COMMAND lsx-transfer-tests test_network.cpp)
    set_tests_properties(network PROPERTIES TIMEOUT 30 LABELS loopback)
    add_test(NAME package_manifest COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_packaging.cmake")
    if(NOT CMAKE_CROSSCOMPILING)
        # Runs the built CLI, so a cross-compiled tree cannot execute it.
        add_test(NAME cli_selftest COMMAND lsx-transfer-cli --selftest)
        set_tests_properties(cli_selftest PROPERTIES TIMEOUT 30)
        add_test(NAME build_contract COMMAND "${CMAKE_COMMAND}" "-DTEST_BINARY=$<TARGET_FILE:lsx-transfer-tests>"
            "-DTEST_GENERATOR=${CMAKE_GENERATOR}" "-DTEST_CC=${CMAKE_C_COMPILER}"
            "-DTEST_CXX=${CMAKE_CXX_COMPILER}" "-DTEST_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_build_contract.cmake")
        if(LSX_RELEASE_CHECKS OR LSX_ENABLE_LAN_TEST)
            find_package(Python3 REQUIRED COMPONENTS Interpreter)
        else()
            find_package(Python3 QUIET COMPONENTS Interpreter)
        endif()
        if(Python3_Interpreter_FOUND)
            add_test(NAME cli COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cli.py"
                $<TARGET_FILE:lsx-transfer-cli>)
            set_tests_properties(cli PROPERTIES TIMEOUT 60)
            if(LSX_ENABLE_LAN_TEST)
                message(WARNING "LAN discovery test enabled: sends real UDP broadcasts and multicast traffic")
                add_test(NAME discovery_lan COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/discovery_process.py" $<TARGET_FILE:lsx-transfer-cli>)
                set_tests_properties(discovery_lan PROPERTIES TIMEOUT 20 LABELS lan RUN_SERIAL TRUE)
            endif()
        else()
            message(WARNING "No Python3 interpreter: skipping CLI process tests")
        endif()
    elseif(LSX_ENABLE_LAN_TEST)
        message(FATAL_ERROR "LAN tests require a native build")
    endif()
    add_test(NAME history COMMAND lsx-transfer-tests test_history.cpp)
    set_tests_properties(protocol crypto history package_manifest PROPERTIES TIMEOUT 60)
    set_tests_properties(transfer PROPERTIES TIMEOUT 120 LABELS loopback)
endif()

if(MINGW)
    target_link_options(lsx-transfer-cli PRIVATE -municode -static)
    if(BUILD_TESTING)
        target_link_options(lsx-transfer-tests PRIVATE -static)
    endif()
endif()

if(BUILD_GUI)
    if(LSX_RELEASE_CHECKS AND WIN32)
        find_package(Qt6 6.12.0 EXACT REQUIRED COMPONENTS Widgets Test)
    elseif(LSX_RELEASE_CHECKS)
        find_package(Qt6 REQUIRED COMPONENTS Widgets Test)
    else()
        find_package(Qt6 REQUIRED COMPONENTS Widgets)
    endif()
    add_library(lsx_transfer_widgets STATIC src/gui/MainWindow.cpp src/gui/DeviceListWidget.cpp
        src/gui/TransferPanel.cpp src/gui/HistoryView.cpp src/gui/SystemClipboard.cpp)
    target_link_libraries(lsx_transfer_widgets PUBLIC Qt6::Widgets lsx_transfer_core)
    add_executable(lsx-transfer WIN32 src/gui/main_gui.cpp)
    target_link_libraries(lsx-transfer PRIVATE lsx_transfer_widgets)
    if(MINGW)
        set_target_properties(lsx-transfer PROPERTIES QT_NO_ENTRYPOINT ON)
        target_link_libraries(lsx-transfer PRIVATE shell32)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            target_link_options(lsx-transfer PRIVATE -static-libgcc -static-libstdc++)
        endif()
    endif()

    if(BUILD_TESTING)
        if(NOT TARGET Qt6::Test)
            find_package(Qt6 QUIET COMPONENTS Test)
        endif()
        if(TARGET Qt6::Test)
            add_executable(lsx-transfer-gui-test tests/test_gui.cpp)
            set_target_properties(lsx-transfer-gui-test PROPERTIES AUTOMOC ON)
            target_link_libraries(lsx-transfer-gui-test PRIVATE lsx_transfer_widgets Qt6::Test)
            if(MINGW AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
                target_link_options(lsx-transfer-gui-test PRIVATE -static-libgcc -static-libstdc++)
            endif()
            add_test(NAME gui COMMAND lsx-transfer-gui-test)
            set_tests_properties(gui PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60 LABELS loopback)
        else()
            message(WARNING "Qt6 Test not available: no GUI tests registered")
        endif()
    endif()
endif()

get_property(registered_tests DIRECTORY PROPERTY TESTS)
if(LSX_RELEASE_CHECKS)
    set(required_tests protocol crypto network transfer history hruft gui package_manifest)
    if(NOT CMAKE_CROSSCOMPILING)
        list(APPEND required_tests cli build_contract cli_selftest)
    endif()
    foreach(entry IN LISTS required_tests)
        if(NOT entry IN_LIST registered_tests)
            message(FATAL_ERROR "Missing release test: ${entry}")
        endif()
    endforeach()
endif()
set(features "GUI=${BUILD_GUI};HRUFT=${ENABLE_HRUFT};TESTING=${BUILD_TESTING};LAN_TEST=${LSX_ENABLE_LAN_TEST}")
message(STATUS "lsx-transfer: ${features}; release checks=${LSX_RELEASE_CHECKS}")
message(STATUS "Registered tests: ${registered_tests}")
string(CONCAT build_info
    "lsx-transfer=${PROJECT_VERSION}
release_checks=${LSX_RELEASE_CHECKS}
"
    "target=${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}
"
    "compiler=${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}
"
    "features=${features}
tests=${registered_tests}
"
    "liblsx=${liblsx_revision}
udt4=${udt4_revision}
"
    "Qt=${Qt6Core_VERSION}
OpenSSL=${OPENSSL_VERSION}
"
    "SQLite=${sqlite_source}
${sqlite_hashes}")

# Keep the timestamp unchanged when configuration is unchanged.
set(manifest "${CMAKE_CURRENT_BINARY_DIR}/build-manifest.txt")
file(GENERATE OUTPUT "${manifest}" CONTENT "${build_info}")
if(LSX_RELEASE_CHECKS AND WIN32)
    set(receipt_script "${CMAKE_CURRENT_SOURCE_DIR}/cmake/BuildReceipt.cmake")
    foreach(program IN ITEMS lsx-transfer lsx-transfer-cli)
        set_property(TARGET ${program} APPEND PROPERTY LINK_DEPENDS "${manifest}" "${receipt_script}")
        add_custom_command(TARGET ${program} POST_BUILD
            COMMAND "${CMAKE_COMMAND}" "-DBINARY=$<TARGET_FILE:${program}>"
                "-DMANIFEST=${manifest}" -P "${receipt_script}"
            COMMENT "Recording Windows release binary and build manifest digests"
            VERBATIM)
    endforeach()
endif()
