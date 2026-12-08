#pragma once

#include <esp_err.h>

esp_err_t esp_board_periph_ref_handle(const char* name, void** periph_handle);
esp_err_t esp_board_periph_unref_handle(const char* name);
esp_err_t esp_board_periph_get_handle(const char* name, void** periph_handle);
