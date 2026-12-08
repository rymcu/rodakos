#pragma once

namespace rodakos {

// Screenless RodakOS runtime entry point for headless AIoT DevKit boards.
int RunHeadlessRodakOs();

}  // namespace rodakos

using rodakos::RunHeadlessRodakOs;
