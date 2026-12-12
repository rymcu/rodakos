#pragma once

#include "phone_os/standard_product_runner.h"
#include "phone_os/user_app.h"

namespace rodak {

// Standard / Hybrid Tier 1 product entry point executing through rodak::Run() + AppActorLoop.
int RunStandardProduct(const UserAppDescriptor& descriptor,
                       void* user_state,
                       ComposeStandardFn compose_fn,
                       const StandardProductSpec& spec,
                       const StandardDisplayHooks* display_hooks = nullptr);

}  // namespace rodak

namespace rodakos {
using rodak::RunStandardProduct;
}  // namespace rodakos
