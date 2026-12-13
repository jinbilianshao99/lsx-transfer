cmake_minimum_required(VERSION 3.16)
# File-list test only. No executables are launched, and no desktop is needed.
string(RANDOM LENGTH 12 suffix)
set(root "${CMAKE_CURRENT_BINARY_DIR}/package-fixture-${suffix}")
set(sdk "${root}/qt")
file(MAKE_DIRECTORY "${root}/build" "${sdk}/bin" "${sdk}/plugins/platforms" "${root}/runtime")
foreach(file IN ITEMS build/lsx-transfer.exe build/lsx-transfer-cli.exe
        qt/bin/Qt6Core.dll qt/bin/Qt6Gui.dll qt/bin/Qt6Widgets.dll qt/plugins/platforms/qwindows.dll
        runtime/libgcc_s_seh-1.dll runtime/libstdc++-6.dll runtime/libwinpthread-1.dll)
    file(WRITE "${root}/${file}" "fixture")
endforeach()
function(package dev expected)
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DBUILD_DIR=${root}/build" "-DQT_SDK_DIR=${sdk}"
        "-DQT_RUNTIME_DIR=${root}/runtime" "-DLSX_DEVELOPMENT_PACKAGE=${dev}"
        -P "${CMAKE_CURRENT_LIST_DIR}/../cmake/package-windows.cmake"
        RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
    # CMake wraps its own message text at 79 columns, which can split a phrase.
    string(REGEX REPLACE "[ \t\r\n]+" " " err "${err}")
    if(expected)
        if(rc EQUAL 0 OR NOT err MATCHES "${expected}")
            message(FATAL_ERROR "Expected refusal: ${expected}, got ${rc}: ${out} ${err}")
        endif()
    elseif(NOT rc EQUAL 0)
        message(FATAL_ERROR "${out} ${err}")
    endif()
endfunction()
package(OFF "Missing Qt SDK release record")
package(ON "")
set(dir "${root}/build/portable-dev")
if(NOT EXISTS "${dir}/libstdc++-6.dll" OR NOT EXISTS "${dir}/SHA256SUMS")
    message(FATAL_ERROR "Missing GCC runtime or checksums")
endif()
file(WRITE "${root}/runtime/libc++.dll" "fixture")
file(WRITE "${root}/runtime/libunwind.dll" "fixture")
package(ON "already exists")
if(EXISTS "${dir}/libc++.dll" OR NOT EXISTS "${dir}/libstdc++-6.dll")
    message(FATAL_ERROR "Previous package was modified")
endif()
file(RENAME "${dir}" "${root}/saved")
package(ON "")
if(NOT EXISTS "${dir}/libc++.dll" OR EXISTS "${dir}/libstdc++-6.dll")
    message(FATAL_ERROR "Stale runtime files in LLVM package")
endif()

# The release gate below was previously never reached: every case above is a
# development package, which returns before the manifest and PE checks.
function(release_package expected)
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DBUILD_DIR=${root}/build" "-DQT_SDK_DIR=${sdk}"
        "-DQT_RUNTIME_DIR=${root}/runtime" "-DLSX_DEVELOPMENT_PACKAGE=OFF"
        "-DPE_OBJDUMP=${CMAKE_COMMAND}"
        -P "${CMAKE_CURRENT_LIST_DIR}/../cmake/package-windows.cmake"
        RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
    string(REGEX REPLACE "[ \t\r\n]+" " " err "${err}")
    if(rc EQUAL 0 OR NOT err MATCHES "${expected}")
        message(FATAL_ERROR "Expected release refusal: ${expected}, got ${rc}: ${out} ${err}")
    endif()
endfunction()
file(RENAME "${dir}" "${root}/saved-release")
file(MAKE_DIRECTORY "${sdk}/sbom")
foreach(record IN ITEMS sbom/qtbase-6.12.0.spdx config_qtbase.opt config_qtbase.summary)
    file(WRITE "${sdk}/${record}" "fixture")
endforeach()
set(manifest "${root}/build/build-manifest.txt")
file(WRITE "${manifest}" "release_checks=ON\ntarget=Windows-x86_64\nQt=6.12.0\n")
# No manifest at all, then a manifest that does not certify release checks.
file(REMOVE "${manifest}")
release_package("Use a Windows release build")
file(WRITE "${manifest}" "release_checks=OFF\ntarget=Windows-x86_64\nQt=6.12.0\n")
release_package("Use a Windows release build")
file(WRITE "${manifest}" "release_checks=ON\ntarget=Linux-x86_64\nQt=6.12.0\n")
release_package("Use a Windows release build")
file(WRITE "${manifest}" "release_checks=ON\ntarget=Windows-x86_64\nQt=6.8.0\n")
release_package("Use a Windows release build")
# Certified manifest: the gate must reach PE import verification.
file(WRITE "${manifest}" "release_checks=ON\ntarget=Windows-x86_64\nQt=6.12.0\n")
release_package("Cannot verify PE imports")
file(REMOVE_RECURSE "${root}")
