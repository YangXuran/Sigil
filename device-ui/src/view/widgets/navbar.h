/* SPDX-License-Identifier: MIT */
#pragma once

#include "base_widget.h"
#include "base_viewmodel.h"
#include "icon_button.h"

#include <array>
#include <memory>

namespace app { class AssetManager; }

namespace view::widgets {

class NavBar : public BaseWidgets {
public:
    NavBar(lv_obj_t* parent, viewmodel::BaseViewModel& vm, app::AssetManager& assets);
    ~NavBar() override;
    void build() override;

private:
    void update_buttons();
    static void softkey_cb(lv_event_t* event);
    static void update_cb(lv_observer_t* observer, lv_subject_t* subject);

    viewmodel::BaseViewModel& view_model_;
    app::AssetManager& assets_;
    std::array<std::unique_ptr<IconButton>, viewmodel::BaseViewModel::kSoftKeyCount> buttons_;
    std::array<lv_observer_t*, viewmodel::BaseViewModel::kSoftKeyCount> observers_{};
};

} // namespace view::widgets
