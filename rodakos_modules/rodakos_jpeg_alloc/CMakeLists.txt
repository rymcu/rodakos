idf_component_register(
    SRCS
        "phone_os/screen_jpeg_allocation.cc"
    INCLUDE_DIRS "." "phone_os"
    REQUIRES
        heap
        esp_psram
        esp_new_jpeg
    WHOLE_ARCHIVE
)

target_link_options(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=jpeg_calloc"
    "-Wl,--wrap=jpeg_calloc_inner"
    "-Wl,--wrap=jpeg_calloc_align"
    "-Wl,--wrap=jpeg_calloc_align_inner"
)
