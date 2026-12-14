set(LIBLSX_ROOT "${PROJECT_SOURCE_DIR}/../liblsx" CACHE PATH "liblsx 0.8 source directory")
set(LIBLSX_LIBRARY "" CACHE FILEPATH "Optional prebuilt liblsx static archive for the target")
get_filename_component(LIBLSX_ROOT "${LIBLSX_ROOT}" ABSOLUTE)
include("${CMAKE_CURRENT_LIST_DIR}/ReleaseChecks.cmake")
if(NOT EXISTS "${LIBLSX_ROOT}/Include/DataTransfer/CommunicationFactory.h")
    message(FATAL_ERROR "Set LIBLSX_ROOT to a liblsx 0.8 source tree")
endif()
if(LIBLSX_LIBRARY)
    if(NOT EXISTS "${LIBLSX_LIBRARY}" OR IS_DIRECTORY "${LIBLSX_LIBRARY}")
        message(FATAL_ERROR "LIBLSX_LIBRARY must name a prebuilt static library for the target")
    endif()
    message(WARNING "Using an unverified external library. Match liblsx headers, compiler and target ABI.")
    add_library(liblsx STATIC IMPORTED)
    set_target_properties(liblsx PROPERTIES IMPORTED_LOCATION "${LIBLSX_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${LIBLSX_ROOT}/Include")
elseif(WIN32)
    # liblsx 0.8 的 Bus 等模块包含仅 Linux 可用的头文件。仅编译本应用使用的库模块。
    set(liblsx_sources
        Compress/Compress.cpp
        Config/ConfigStore.cpp
        Crypto/Aes.cpp
        Crypto/Hash.cpp
        DataTransfer/GlobalErrorMutex.cpp
        DataTransfer/UdpBroadcast.cpp
        DataTransfer/UdpClient.cpp
        DataTransfer/WinsockManager.cpp
        third_party/miniz/miniz.c
        third_party/miniz/miniz_tdef.c
        third_party/miniz/miniz_tinfl.c
        third_party/tiny-AES/aes.c
        third_party/tiny-AES/aes_variants.cpp)
    list(TRANSFORM liblsx_sources PREPEND "${LIBLSX_ROOT}/src/")
    add_library(liblsx STATIC ${liblsx_sources})
    target_include_directories(liblsx PUBLIC "${LIBLSX_ROOT}/Include" PRIVATE
        "${LIBLSX_ROOT}/Include/DataTransfer"
        "${LIBLSX_ROOT}/Include/third_party/miniz"
        "${LIBLSX_ROOT}/Include/third_party/tiny-AES")
    target_compile_definitions(liblsx PRIVATE
        WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0601
        MINIZ_NO_ARCHIVE_APIS MINIZ_NO_STDIO)
    target_link_libraries(liblsx PRIVATE ws2_32)
else()
    set(TARGET_TYPE static)
    set(ENABLE_TESTS OFF)
    set(BUILD_EXAMPLES OFF)
    if(POLICY CMP0077)
        cmake_policy(SET CMP0077 NEW)
        set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    endif()
    set(TARGET_TYPE static CACHE STRING "Build liblsx as a static library" FORCE)
    add_subdirectory("${LIBLSX_ROOT}" "${PROJECT_BINARY_DIR}/liblsx" EXCLUDE_FROM_ALL)
    if(NOT TARGET lsx_static)
        message(FATAL_ERROR "liblsx must provide lsx_static")
    endif()
    get_target_property(lsx_kind lsx_static TYPE)
    if(NOT lsx_kind STREQUAL "STATIC_LIBRARY")
        message(FATAL_ERROR "lsx_static must be a static library")
    endif()
    # liblsx 0.8 flattens every vendored include directory. In particular its
    # other architectures' sqlite3.h would shadow the selected SYSTEM provider.
    # Limit its public headers here, leaving its own private compile paths intact.
    set_property(TARGET lsx_static PROPERTY INTERFACE_INCLUDE_DIRECTORIES "${LIBLSX_ROOT}/Include")
    add_library(liblsx ALIAS lsx_static)
endif()
