# Match the linked executable to the manifest. This catches stale files; it is
# not a signature or an assertion that the tests ran.
cmake_minimum_required(VERSION 3.16)
function(lsx_receipt binary manifest output)
    file(SHA256 "${binary}" binary_hash)
    file(SHA256 "${manifest}" manifest_hash)
    set(${output} "binary=${binary_hash}\nmanifest=${manifest_hash}\n" PARENT_SCOPE)
endfunction()

if(CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
    lsx_receipt("${BINARY}" "${MANIFEST}" receipt)
    file(WRITE "${BINARY}.receipt" "${receipt}")
endif()
