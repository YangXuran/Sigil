/* SPDX-License-Identifier: MIT */
#include "flipper_screen.h"

#include "asset_manager.h"
#include "screen_layout.h"
#include "theme.h"

namespace screen {

FlipperScreen::FlipperScreen(viewmodel::BaseViewModel& vm, app::AssetManager& assets)
    : BaseScreen(vm, assets)
{
    init();
}

FlipperScreen::~FlipperScreen()
{
    if (mode_obs_) lv_observer_remove(mode_obs_);
    if (sel_obs_) lv_observer_remove(sel_obs_);
    if (vis_obs_) lv_observer_remove(vis_obs_);
    if (theme_obs_) lv_observer_remove(theme_obs_);
}

void FlipperScreen::build_content(lv_obj_t* content)
{
    using Layout = view::ScreenLayout;

    // 1) Flipper 4-row menu / file browser panel
    list_panel_ = lv_obj_create(content);
    lv_obj_remove_style_all(list_panel_);
    lv_obj_set_pos(list_panel_, Layout::kPagePadding, 3);
    lv_obj_set_size(list_panel_, Layout::kContentWidth, 92);
    lv_obj_clear_flag(list_panel_, LV_OBJ_FLAG_SCROLLABLE);

    auto* row_font   = assets().load_standard_font(13);
    auto* badge_font = assets().load_standard_font(11, app::StandardFontWeight::Regular);

    for (std::size_t i = 0; i < rows_.size(); ++i) {
        auto& r = rows_[i];
        r.box = lv_obj_create(list_panel_);
        lv_obj_remove_style_all(r.box);
        lv_obj_set_pos(r.box, 0, static_cast<int32_t>(i * 23));
        lv_obj_set_size(r.box, Layout::kContentWidth, 21);
        lv_obj_set_style_radius(r.box, 4, 0);
        lv_obj_set_style_pad_hor(r.box, 8, 0);
        lv_obj_clear_flag(r.box, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(r.box, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_user_data(r.box, reinterpret_cast<void*>(i));
        lv_obj_add_event_cb(r.box, row_click_cb, LV_EVENT_CLICKED, this);

        r.label = lv_label_create(r.box);
        lv_obj_set_style_text_font(r.label, row_font ? row_font : &lv_font_montserrat_14, 0);
        lv_label_set_long_mode(r.label, LV_LABEL_LONG_CLIP);
        lv_obj_set_width(r.label, 186);
        lv_obj_align(r.label, LV_ALIGN_LEFT_MID, 0, 0);
        lv_label_bind_text(r.label, view_model().row_label_subject(i), nullptr);

        r.badge = lv_label_create(r.box);
        lv_obj_set_style_text_font(r.badge, badge_font ? badge_font : &lv_font_montserrat_10, 0);
        lv_label_set_long_mode(r.badge, LV_LABEL_LONG_CLIP);
        lv_obj_set_width(r.badge, 94);
        lv_obj_set_style_text_align(r.badge, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_align(r.badge, LV_ALIGN_RIGHT_MID, 0, 0);
        lv_label_bind_text(r.badge, view_model().row_badge_subject(i), nullptr);
    }

    // 2) Flipper active signal tool panel
    tool_panel_ = lv_obj_create(content);
    lv_obj_remove_style_all(tool_panel_);
    lv_obj_set_pos(tool_panel_, Layout::kPagePadding, 3);
    lv_obj_set_size(tool_panel_, Layout::kContentWidth, 92);
    lv_obj_clear_flag(tool_panel_, LV_OBJ_FLAG_SCROLLABLE);

    auto* eye_font = assets().load_standard_font(10);
    auto* pri_font = assets().load_standard_font(20);
    auto* sec_font = assets().load_standard_font(12, app::StandardFontWeight::Regular);

    eyebrow_ = lv_label_create(tool_panel_);
    lv_obj_set_pos(eyebrow_, 0, 1);
    lv_obj_set_width(eyebrow_, Layout::kContentWidth);
    lv_label_set_long_mode(eyebrow_, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(eyebrow_, eye_font ? eye_font : &lv_font_montserrat_10, 0);
    lv_label_bind_text(eyebrow_, view_model().eyebrow_subject(), nullptr);

    primary_ = lv_label_create(tool_panel_);
    lv_obj_set_pos(primary_, 0, 17);
    lv_obj_set_width(primary_, Layout::kContentWidth);
    lv_label_set_long_mode(primary_, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(primary_, pri_font ? pri_font : &lv_font_montserrat_14, 0);
    lv_label_bind_text(primary_, view_model().primary_subject(), nullptr);

    secondary_ = lv_label_create(tool_panel_);
    lv_obj_set_pos(secondary_, 0, 48);
    lv_obj_set_width(secondary_, Layout::kContentWidth);
    lv_label_set_long_mode(secondary_, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(secondary_, sec_font ? sec_font : &lv_font_montserrat_12, 0);
    lv_label_bind_text(secondary_, view_model().secondary_subject(), nullptr);

    bar_ = lv_bar_create(tool_panel_);
    lv_obj_set_pos(bar_, 0, 71);
    lv_obj_set_size(bar_, Layout::kContentWidth, 12);
    lv_bar_set_range(bar_, 0, 100);
    lv_obj_set_style_radius(bar_, 3, 0);
    lv_obj_set_style_radius(bar_, 3, LV_PART_INDICATOR);
    lv_bar_bind_value(bar_, view_model().progress_subject());

    // 3) Bottom divider + Flipper status hint bar
    divider_ = lv_obj_create(content);
    lv_obj_remove_style_all(divider_);
    lv_obj_set_pos(divider_, Layout::kPagePadding, 98);
    lv_obj_set_size(divider_, Layout::kContentWidth, 1);
    lv_obj_set_style_bg_opa(divider_, LV_OPA_COVER, 0);

    auto* status_font = assets().load_standard_font(10);
    status_ = lv_label_create(content);
    lv_obj_set_pos(status_, Layout::kPagePadding, 104);
    lv_obj_set_width(status_, Layout::kContentWidth);
    lv_label_set_long_mode(status_, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(status_, status_font ? status_font : &lv_font_montserrat_10, 0);
    lv_label_bind_text(status_, view_model().status_subject(), nullptr);

    mode_obs_  = lv_subject_add_observer(view_model().is_tool_view_subject(), observer_cb, this);
    sel_obs_   = lv_subject_add_observer(view_model().selected_row_subject(), observer_cb, this);
    vis_obs_   = lv_subject_add_observer(view_model().visible_rows_subject(), observer_cb, this);
    theme_obs_ = lv_subject_add_observer(view_model().dark_mode_subject(), observer_cb, this);
    sync_state();
}

void FlipperScreen::sync_state()
{
    const bool dark    = view_model().is_dark_mode();
    const auto colors  = view::palette(dark);
    const bool is_tool = lv_subject_get_int(view_model().is_tool_view_subject()) != 0;

    if (is_tool) {
        lv_obj_add_flag(list_panel_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(tool_panel_, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(list_panel_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(tool_panel_, LV_OBJ_FLAG_HIDDEN);
    }

    const int visible  = lv_subject_get_int(view_model().visible_rows_subject());
    const int selected = lv_subject_get_int(view_model().selected_row_subject());

    const lv_color_t sel_bg   = dark ? lv_color_hex(0xFF8200) : lv_color_hex(0x111111);
    const lv_color_t sel_fg   = dark ? lv_color_hex(0x111111) : lv_color_hex(0xFF8200);
    const lv_color_t unsel_fg = colors.text;
    const lv_color_t badge_fg = dark ? lv_color_hex(0xFFA340) : lv_color_hex(0x3B1D00);

    for (int i = 0; i < static_cast<int>(rows_.size()); ++i) {
        auto& r = rows_[static_cast<std::size_t>(i)];
        if (i >= visible) {
            lv_obj_add_flag(r.box, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_remove_flag(r.box, LV_OBJ_FLAG_HIDDEN);
        const bool is_sel = (i == selected);
        lv_obj_set_style_bg_color(r.box, sel_bg, 0);
        lv_obj_set_style_bg_opa(r.box, is_sel ? LV_OPA_COVER : LV_OPA_0, 0);
        lv_obj_set_style_text_color(r.label, is_sel ? sel_fg : unsel_fg, 0);
        lv_obj_set_style_text_color(r.badge, is_sel ? sel_fg : badge_fg, 0);
    }

    lv_obj_set_style_text_color(eyebrow_, colors.text_disabled, 0);
    lv_obj_set_style_text_color(primary_, colors.primary, 0);
    lv_obj_set_style_text_color(secondary_, colors.text, 0);
    lv_obj_set_style_bg_color(bar_, dark ? lv_color_hex(0x2B2016) : lv_color_hex(0xCC6600), 0);
    lv_obj_set_style_bg_opa(bar_, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(bar_, colors.primary, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(divider_, colors.border, 0);
    lv_obj_set_style_text_color(status_, colors.primary, 0);
}

void FlipperScreen::observer_cb(lv_observer_t* observer, lv_subject_t*)
{
    auto* self = static_cast<FlipperScreen*>(lv_observer_get_user_data(observer));
    if (self) self->sync_state();
}

void FlipperScreen::row_click_cb(lv_event_t* event)
{
    auto* self = static_cast<FlipperScreen*>(lv_event_get_user_data(event));
    auto* box  = lv_event_get_target_obj(event);
    if (!self || !box) return;
    const int clicked = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(box)));
    const int current = lv_subject_get_int(self->view_model().selected_row_subject());
    if (clicked != current) {
        self->view_model().move_cursor(clicked - current);
    }
    self->view_model().activate_selected();
}

} // namespace screen
