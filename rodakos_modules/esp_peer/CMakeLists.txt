set(COMPONENT_SRCS
    "src/peer_pal.c"
    "src/peer_stun.c"
    "src/peer_sdp.c"
    "src/peer_ice.c"
    "src/peer_dtls.c"
    "src/peer_sctp.c"
    "src/peer_default.c"
    "src/esp_peer.c"
)

set(_peer_priv_requires
    mbedtls
    esp_netif
    esp_timer
    esp_hw_support
    lwip
    heap
)
set(_peer_psram_targets esp32 esp32s2 esp32s3 esp32p4)
if(NOT DEFINED IDF_TARGET OR IDF_TARGET STREQUAL "" OR IDF_TARGET IN_LIST _peer_psram_targets)
    list(APPEND _peer_priv_requires esp_psram)
endif()

idf_component_register(
    INCLUDE_DIRS "./include"
    PRIV_INCLUDE_DIRS "./src"
    SRCS ${COMPONENT_SRCS}
    PRIV_REQUIRES ${_peer_priv_requires}
)
