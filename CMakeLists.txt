cmake_minimum_required(VERSION 3.22)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/package/plugin.json" manifest)
string(JSON version GET "${manifest}" version)
string(JSON plugin_id GET "${manifest}" id)
string(JSON qt_version GET "${manifest}" runtime qtVersion)
project(WinShunDownload VERSION ${version} LANGUAGES CXX RC)
if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Use an x64 MSVC developer shell.")
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
add_compile_definitions(NOMINMAX UNICODE _UNICODE WIN32_LEAN_AND_MEAN WINVER=0x0A00 _WIN32_WINNT=0x0A00)
add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/utf-8;/permissive-;/Zc:__cplusplus;/W4>")
find_package(Qt6 ${qt_version} EXACT REQUIRED COMPONENTS Core Network)
include(CTest)

set(WINSHUN_DOWNLOAD_CHROME_ID "" CACHE STRING "Chrome Web Store extension ID")
set(WINSHUN_DOWNLOAD_EDGE_ID "" CACHE STRING "Edge Add-ons extension ID")
foreach(id IN ITEMS "${WINSHUN_DOWNLOAD_CHROME_ID}" "${WINSHUN_DOWNLOAD_EDGE_ID}")
    string(LENGTH "${id}" length)
    if(NOT "${id}" STREQUAL "" AND (NOT length EQUAL 32 OR NOT "${id}" MATCHES "^[a-p]+$"))
        message(FATAL_ERROR "Invalid extension ID")
    endif()
endforeach()
configure_file(src/BrowserIds.h.in BrowserIds.h @ONLY)
configure_file(resources/download.rc.in download.rc @ONLY)
add_executable(WinShunBrowser src/NativeHost.cpp)
target_include_directories(WinShunBrowser PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(WinShunBrowser PRIVATE crypt32)
set_target_properties(WinShunBrowser PROPERTIES AUTOMOC OFF MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

qt_add_executable(WinShunDownload
    src/main.cpp src/Proxy.cpp src/Http.cpp src/Transfer.cpp src/DownloadTask.cpp src/GitHub.cpp src/ProgressPopup.cpp
    src/DownloadTray.cpp src/BrowserBridge.cpp src/BrowserSetup.cpp src/Protocol.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/download.rc")
target_include_directories(WinShunDownload PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_definitions(WinShunDownload PRIVATE QT_NO_CAST_FROM_ASCII QT_NO_URL_CAST_FROM_STRING)
target_link_libraries(WinShunDownload PRIVATE Qt6::Core Qt6::Network winhttp crypt32 bcrypt advapi32 user32 gdi32 shell32)
set_target_properties(WinShunDownload PROPERTIES WIN32_EXECUTABLE FALSE)

set(stage "${CMAKE_CURRENT_BINARY_DIR}/${plugin_id}")
set(out "${CMAKE_CURRENT_SOURCE_DIR}/dist")
set(browser_files manifest.json icon16.png icon32.png icon48.png icon128.png Phosphor-LICENSE.txt
    worker.js handoff.js bridge.js connection.js media.js popup.html popup.js popup.css)
set(bundle ${browser_files})
list(TRANSFORM bundle PREPEND "browser/")
set(licenses LICENSE THIRD-PARTY.md licenses/GPL-3.0-only.txt licenses/LGPL-3.0-only.txt)
add_custom_target(stage_plugin ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory "${stage}/tls" "${stage}/licenses"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/package" "${stage}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/README.md"
        "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE" "${CMAKE_CURRENT_SOURCE_DIR}/THIRD-PARTY.md"
        "$<TARGET_FILE:WinShunBrowser>" "$<TARGET_FILE:WinShunDownload>" "${stage}/"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/licenses" "${stage}/licenses"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:Qt6::QSchannelBackendPlugin>" "${stage}/tls/"
    DEPENDS WinShunDownload WinShunBrowser VERBATIM)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/package/browser/manifest.json" browser_manifest)
string(JSON browser_version GET "${browser_manifest}" version)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS package/plugin.json package/browser/manifest.json)
add_custom_target(pack
    COMMAND ${CMAKE_COMMAND} -E make_directory "${out}"
    COMMAND ${CMAKE_COMMAND} -E chdir "${stage}" ${CMAKE_COMMAND} -E tar cf
        "${out}/${plugin_id}-${PROJECT_VERSION}.wsplugin" --format=zip
        plugin.json README.md WinShunDownload.exe WinShunBrowser.exe
        tls/$<TARGET_FILE_NAME:Qt6::QSchannelBackendPlugin> ${bundle} ${licenses}
    COMMAND ${CMAKE_COMMAND} -E chdir "${stage}/browser" ${CMAKE_COMMAND} -E tar cf
        "${out}/WinShun-Download-Browser-${browser_version}.zip" --format=zip ${browser_files}
    DEPENDS stage_plugin VERBATIM)

if(BUILD_TESTING)
    find_package(Qt6 ${qt_version} EXACT REQUIRED COMPONENTS Test)
    find_program(NODE NAMES node.exe node REQUIRED)
    qt_add_executable(tst_downloadplugin tests/tst_downloadplugin.cpp)
    target_include_directories(tst_downloadplugin PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_compile_definitions(tst_downloadplugin PRIVATE WINSHUN_DOWNLOAD_DIR="${stage}")
    target_link_libraries(tst_downloadplugin PRIVATE Qt6::Network Qt6::Test crypt32 shell32 user32)
    add_dependencies(tst_downloadplugin stage_plugin)
    add_test(NAME download_plugin COMMAND tst_downloadplugin)
    add_test(NAME download_connect COMMAND "${NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/download-connect.mjs")
    qt_add_executable(tst_github tests/tst_github.cpp src/GitHub.cpp)
    target_include_directories(tst_github PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(tst_github PRIVATE Qt6::Core Qt6::Network Qt6::Test)
    add_test(NAME download_github COMMAND tst_github)
    set_tests_properties(download_plugin download_github PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()
