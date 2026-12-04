#pragma once

// Factory reset erases the whole default `nvs` partition at the next boot, before any service
// opens it. That includes the WiFi PHY calibration, which the driver redoes on its next start.
// `ota_state`, the application images and the SD card are not touched.

// Stores the one-shot request. Returns false if it could not be committed.
bool RequestFactoryResetOnNextBoot();

// Runs from app_main right after nvs_flash_init() and before any other NVS reader. If a
// request is stored, it erases the default NVS partition and initialises it again empty.
void RunPendingFactoryReset();
