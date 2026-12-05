/* SPDX-License-Identifier: MIT */
#include "screen_manager.h"
#include "flipper_screen.h"

namespace app {

ScreenManager::ScreenManager(viewmodel::BaseViewModel& vm, AssetManager& assets)
    : view_model_(vm), assets_(assets) {}

ScreenManager::~ScreenManager() = default;

void ScreenManager::start()
{
    if (current_screen_) return;
    current_screen_ = std::make_unique<screen::FlipperScreen>(view_model_, assets_);
    if (current_screen_->root()) {
        lv_screen_load(current_screen_->root());
    }
}

} // namespace app
