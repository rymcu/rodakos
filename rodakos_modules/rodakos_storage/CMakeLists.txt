idf_component_register(
    SRCS
        "rodakos_adapters/file_service.cc"
        "rodakos_adapters/file_directory.cc"
        "rodakos_adapters/file_path_lease.cc"
        "rodakos_adapters/file_writer.cc"
        "phone_os/ota_sd_recovery.cc"
        "phone_os/web_file_system_service.cc"
        "phone_os/web_access_guard.cc"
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

target_add_binary_data(${COMPONENT_LIB} "phone_os/web_files_page.html" TEXT)
