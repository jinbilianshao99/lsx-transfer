# SQLite 3.48.0: source SHA3 from https://sqlite.org/releaselog/3_48_0.html ;
# header SHA256 also matches the pinned liblsx arm32 header byte for byte.
cmake_minimum_required(VERSION 3.16)
file(SHA3_256 "${SQLITE_AMALGAMATION_DIR}/sqlite3.c" source_digest)
file(SHA256 "${SQLITE_AMALGAMATION_DIR}/sqlite3.h" header_digest)
if(NOT source_digest STREQUAL "522bd9492526147d12fc8521028eb960557353d8f08c2035f15ac737d4b91e21"
   OR NOT header_digest STREQUAL "78d2dbfa4ebd6146f26ceb735702685af0e77b83ad3df69e4904786924c6899c")
    message(FATAL_ERROR "ARM32 Linux release requires the pinned SQLite 3.48.0 sqlite3.c and sqlite3.h; "
        "see https://sqlite.org/2025/sqlite-amalgamation-3480000.zip")
endif()
