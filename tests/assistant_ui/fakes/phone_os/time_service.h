#pragma once
// The Settings main page needs the production time-zone declarations, which the shared
// tests/home_ui fake of this header lacks. settings_other_pages.cc defines the host values.
#include "../../../../components/rodakos_core/phone_os/time_service.h"
