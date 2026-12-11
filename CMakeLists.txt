cmake_minimum_required(VERSION 3.20)
project(ServiciosRadioDrive VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
add_compile_options(/utf-8 /W3 /EHsc)

if(NOT DEFINED SRD_BUILD)
    set(SRD_BUILD 0)
endif()
set(SRD_FULL_VERSION "${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}.${SRD_BUILD}")

find_package(CURL CONFIG REQUIRED)
find_package(wxWidgets CONFIG REQUIRED)

add_library(srd_core STATIC
    src/core/vfs.cpp
    src/core/parse.cpp
    src/core/config.cpp
    src/core/provider_curl.cpp
    src/core/cloud.cpp
    src/core/ipc_client.cpp
)
target_include_directories(srd_core PUBLIC src third_party)
target_link_libraries(srd_core PUBLIC CURL::libcurl)
target_link_libraries(srd_core PRIVATE crypt32)
target_compile_definitions(srd_core PRIVATE SRD_VERSION="${SRD_FULL_VERSION}" SRD_BUILD=${SRD_BUILD})

add_executable(ServiciosRadioDriveService
    src/service/service_main.cpp
    src/service/rclone_mount.cpp
)
set_target_properties(ServiciosRadioDriveService PROPERTIES OUTPUT_NAME ServiciosRadioDriveRclonePruebaService)
target_link_libraries(ServiciosRadioDriveService PRIVATE srd_core advapi32 shell32)

add_executable(ServiciosRadioDriveAdmin WIN32
    src/admin/admin_main.cpp
)
set_target_properties(ServiciosRadioDriveAdmin PROPERTIES OUTPUT_NAME ServiciosRadioDriveRclonePruebaAdmin)
target_link_options(ServiciosRadioDriveAdmin PRIVATE "/MANIFESTUAC:level='requireAdministrator' uiAccess='false'")
target_link_libraries(ServiciosRadioDriveAdmin PRIVATE srd_core wx::core wx::base advapi32 shell32 ws2_32)
target_compile_definitions(ServiciosRadioDriveAdmin PRIVATE SRD_VERSION="${SRD_FULL_VERSION}" SRD_BUILD=${SRD_BUILD})

add_executable(ServiciosRadioDriveShare WIN32
    src/share/share_main.cpp
)
set_target_properties(ServiciosRadioDriveShare PROPERTIES OUTPUT_NAME ServiciosRadioDriveRclonePruebaShare)
target_link_libraries(ServiciosRadioDriveShare PRIVATE srd_core wx::core wx::base advapi32 shell32)

add_executable(srd_selftest tests/selftest.cpp src/core/vfs.cpp src/core/parse.cpp src/core/config.cpp src/core/provider_curl.cpp src/core/cloud.cpp)
target_include_directories(srd_selftest PRIVATE src third_party)
target_link_libraries(srd_selftest PRIVATE CURL::libcurl crypt32)
