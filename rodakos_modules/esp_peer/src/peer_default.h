/*
 * SPDX-FileCopyrightText: 2026 RodakOS Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_peer.h"
#include "esp_peer_default.h"
#include "peer_dtls.h"
#include "peer_ice.h"
#include "peer_pal.h"
#include "peer_sctp.h"

#ifdef __cplusplus
extern "C" {
#endif

int peer_default_wait_event(esp_peer_handle_t handle, uint32_t timeout_ms);
int peer_default_get_paired_addr(esp_peer_handle_t handle, esp_peer_addr_t *addr);

#ifdef __cplusplus
}
#endif
