# Initial cache for a distribution build. Use in a clean build tree with -C.
set(CMAKE_BUILD_TYPE Release CACHE STRING "")
set(BUILD_TESTING ON CACHE BOOL "")
set(BUILD_GUI ON CACHE BOOL "")
set(ENABLE_HRUFT ON CACHE BOOL "")
# A reused developer cache may have saved OFF. Never silently downgrade a
# release request, or inherit a previously enabled real LAN integration test.
set(LSX_RELEASE_CHECKS ON CACHE BOOL "Require a complete pinned distribution build" FORCE)
set(LSX_ENABLE_LAN_TEST OFF CACHE BOOL "No live discovery in a release preset" FORCE)
