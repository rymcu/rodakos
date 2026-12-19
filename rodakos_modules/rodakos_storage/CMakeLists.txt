set(_rodak_storage_srcs
    "rodakos_adapters/file_service.cc"
    "rodakos_adapters/file_directory.cc"
    "rodakos_adapters/file_path_lease.cc"
    "rodakos_adapters/file_writer.cc"
    "phone_os/ota_sd_recovery.cc"
    "phone_os/web_file_system_service.cc"
    "phone_os/web_access_guard.cc"
)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    foreach(_rodak_storage_leaf OTA_SD_RECOVERY WEB_FILES)
        if(NOT DEFINED CONFIG_RODAKOS_STORAGE_${_rodak_storage_leaf})
            message(FATAL_ERROR
                "rodakos_storage: CONFIG_RODAKOS_STORAGE_${_rodak_storage_leaf} is missing from "
                "the resolved sdkconfig")
        endif()
    endforeach()
    if(NOT CONFIG_RODAKOS_STORAGE_OTA_SD_RECOVERY)
        list(REMOVE_ITEM _rodak_storage_srcs "phone_os/ota_sd_recovery.cc")
    endif()
    if(NOT CONFIG_RODAKOS_STORAGE_WEB_FILES)
        list(REMOVE_ITEM _rodak_storage_srcs
            "phone_os/web_file_system_service.cc"
            "phone_os/web_access_guard.cc")
    endif()
endif()

idf_component_register(
    SRCS ${_rodak_storage_srcs}
    INCLUDE_DIRS "." "rodakos_adapters" "phone_os"
    REQUIRES
        rodakos_core
        rodakos_cloud
        rodak_ota_state
        fatfs
        sdmmc
        esp_http_server
        esp_http_client
        app_update
        bootloader_support
        esp_app_format
        mbedtls
        cjson
)

if(CMAKE_BUILD_EARLY_EXPANSION OR CONFIG_RODAKOS_STORAGE_WEB_FILES)
    target_add_binary_data(${COMPONENT_LIB} "phone_os/web_files_page.html" TEXT)
endif()
