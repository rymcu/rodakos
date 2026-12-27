#pragma once

#include "phone_os/standard_product_runner.h"

namespace rodakos {

const rodak::ProductSystemOps& QemuSmokeSystemOps();
int RunQemuSmokeHeadlessRodakOs(const rodak::StandardProductSpec& spec);

}  // namespace rodakos
