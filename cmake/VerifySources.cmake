# Shared between configuration and incremental distribution builds.
cmake_minimum_required(VERSION 3.16)
function(lsx_verify_checkout name directory expected)
    get_filename_component(root "${directory}" REALPATH)
    if(NOT EXISTS "${root}/.git")
        message(FATAL_ERROR "${name}: release builds require a clean Git checkout at ${expected}")
    endif()
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${root}" rev-parse HEAD
        RESULT_VARIABLE status OUTPUT_VARIABLE actual OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT status EQUAL 0 OR NOT "${actual}" STREQUAL "${expected}")
        message(FATAL_ERROR "${name}: expected ${expected}, got ${actual}")
    endif()
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${root}" status --porcelain
        --untracked-files=all --ignored --ignore-submodules=none
        RESULT_VARIABLE status OUTPUT_VARIABLE dirty)
    if(NOT status EQUAL 0 OR dirty)
        message(FATAL_ERROR "${name}: dirty source tree; use a clean checkout and an external build directory")
    endif()
    set(${name}_revision "${actual}" PARENT_SCOPE)
endfunction()

lsx_verify_checkout(liblsx "${LIBLSX_ROOT}" a091ef2703b88e1ece39c1fbe5f6525401fff139)
lsx_verify_checkout(udt4 "${UDT_ROOT}" 82e1832dca04260a0539861ecebafe19cb2a3c93)
