if(NOT DEFINED BUILD_DIR OR NOT DEFINED QT_SDK_DIR OR NOT DEFINED QT_RUNTIME_DIR)
    message(FATAL_ERROR "Set BUILD_DIR, QT_SDK_DIR and QT_RUNTIME_DIR")
endif()
get_filename_component(BUILD_DIR "${BUILD_DIR}" ABSOLUTE)
set(output "${BUILD_DIR}/portable")
file(MAKE_DIRECTORY "${output}/platforms")
file(COPY "${BUILD_DIR}/lsx-transfer.exe" "${BUILD_DIR}/lsx-transfer-cli.exe"
    "${QT_SDK_DIR}/bin/Qt6Core.dll" "${QT_SDK_DIR}/bin/Qt6Gui.dll"
    "${QT_SDK_DIR}/bin/Qt6Widgets.dll" "${QT_RUNTIME_DIR}/libgcc_s_seh-1.dll"
    "${QT_RUNTIME_DIR}/libstdc++-6.dll" "${QT_RUNTIME_DIR}/libwinpthread-1.dll"
    "${CMAKE_CURRENT_LIST_DIR}/../README.md" "${CMAKE_CURRENT_LIST_DIR}/../LICENSE"
    "${CMAKE_CURRENT_LIST_DIR}/../THIRD_PARTY_NOTICES.md" DESTINATION "${output}")
file(COPY "${CMAKE_CURRENT_LIST_DIR}/../licenses" DESTINATION "${output}")
if(EXISTS "${QT_SDK_DIR}/sbom/qtbase-6.12.0.spdx")
    file(COPY "${QT_SDK_DIR}/sbom/qtbase-6.12.0.spdx"
        "${QT_SDK_DIR}/config_qtbase.opt" "${QT_SDK_DIR}/config_qtbase.summary"
        DESTINATION "${output}/licenses")
endif()
file(COPY "${QT_SDK_DIR}/plugins/platforms/qwindows.dll" DESTINATION "${output}/platforms")
message(STATUS "Windows portable directory: ${output}")
