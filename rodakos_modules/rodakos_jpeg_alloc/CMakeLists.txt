set(_rodak_jpeg_alloc_requires
    heap
)
set(_rodak_psram_targets esp32 esp32s2 esp32s3 esp32p4)
if(NOT DEFINED IDF_TARGET OR IDF_TARGET STREQUAL "" OR IDF_TARGET IN_LIST _rodak_psram_targets)
    list(APPEND _rodak_jpeg_alloc_requires esp_psram)
endif()
list(APPEND _rodak_jpeg_alloc_requires esp_new_jpeg)

idf_component_register(
    SRCS
        "phone_os/screen_jpeg_allocation.cc"
    INCLUDE_DIRS "." "phone_os"
    REQUIRES ${_rodak_jpeg_alloc_requires}
    WHOLE_ARCHIVE
)

target_link_options(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=jpeg_calloc"
    "-Wl,--wrap=jpeg_calloc_inner"
    "-Wl,--wrap=jpeg_calloc_align"
    "-Wl,--wrap=jpeg_calloc_align_inner"
)
