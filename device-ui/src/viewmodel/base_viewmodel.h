/* SPDX-License-Identifier: MIT */
#pragma once

#include "subjects.h"
#include "base_model.h"
#include "../backend/sigil_backend.h"
#include "lvgl.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace viewmodel {

enum class ViewMode : uint8_t {
    MainMenu  = 0,
    AppMenu   = 1,
    SavedList = 2,
    Settings  = 3,
    ToolView  = 4,
};

enum class ActiveTool : uint8_t {
    None = 0,
    SubGhzRead,
    SubGhzReadRaw,
    SubGhzAnalyzer,
    SubGhzSavedTx,
    IrLearn,
    IrUniversalTv,
    IrSavedTx,
    NfcRead,
    NfcWrite,
    NfcEmulate,
    NrfScan,
    NrfSniff,
    NrfSavedTx,
};

class BaseViewModel {
public:
    static constexpr std::size_t kVisibleRows = 4;
    static constexpr std::size_t kSoftKeyCount = 5;

    BaseViewModel();
    ~BaseViewModel();
    BaseViewModel(const BaseViewModel&) = delete;
    BaseViewModel& operator=(const BaseViewModel&) = delete;

    // Frame subjects
    lv_subject_t* title_subject() { return title_subject_.native(); }
    lv_subject_t* dark_mode_subject() { return dark_mode_subject_.native(); }
    lv_subject_t* current_page_subject() { return current_page_subject_.native(); }
    lv_subject_t* quit_requested_subject() { return quit_requested_subject_.native(); }

    // View mode & Flipper list subjects
    lv_subject_t* is_tool_view_subject() { return is_tool_view_subject_.native(); }
    lv_subject_t* visible_rows_subject() { return visible_rows_subject_.native(); }
    lv_subject_t* selected_row_subject() { return selected_row_subject_.native(); }
    lv_subject_t* row_label_subject(std::size_t row) { return row_labels_[row].native(); }
    lv_subject_t* row_badge_subject(std::size_t row) { return row_badges_[row].native(); }

    // Tool panel & status subjects
    lv_subject_t* eyebrow_subject() { return eyebrow_subject_.native(); }
    lv_subject_t* primary_subject() { return primary_subject_.native(); }
    lv_subject_t* secondary_subject() { return secondary_subject_.native(); }
    lv_subject_t* progress_subject() { return progress_subject_.native(); }
    lv_subject_t* status_subject() { return status_subject_.native(); }
    lv_subject_t* softkey_subject(std::size_t index) { return softkeys_[index].native(); }

    // State getters / configuration
    bool is_dark_mode() const { return model_.dark_mode(); }
    void set_dark_mode(bool enabled);
    model::AppPage current_page() const { return model_.current_page(); }
    ViewMode view_mode() const { return view_mode_; }
    ActiveTool active_tool() const { return active_tool_; }
    uint32_t frequency_khz() const { return model_.frequency_khz(); }
    int tx_power_dbm() const { return model_.tx_power_dbm(); }
    model::CapProfile cap_profile() const { return model_.cap_profile(); }
    model::CapProfile resolved_hardware() const { return model_.resolved_hardware(); }

    void set_radio_config(uint32_t frequency_khz, int tx_power_dbm);
    void set_cap_profile(model::CapProfile profile);
    void detect_cap();
    void show_overview_page();

    // Flipper navigation & softkey actions
    void move_cursor(int delta);
    void adjust_value(int delta);
    void activate_selected();
    void go_back();
    void save_current();
    void delete_selected_saved();
    void trigger_softkey(std::size_t index);

    bool handle_key(uint32_t key, bool long_pressed);
    void request_quit();

private:
    struct MenuItem {
        std::string label;
        std::string badge;
        int id = 0;
    };

    std::vector<MenuItem> current_menu_items() const;
    sigil::storage::Category current_storage_category() const;
    void rebuild_saved_cache();
    void refresh_ui();
    void refresh_softkeys();

    void open_app(model::FlipperApp app);
    void execute_app_menu_item(int item_id);
    void start_tool(ActiveTool tool, const std::string& file_path = {});
    void arm_or_execute_nfc_write(const std::string& file_path);

    static void backend_timer_cb(lv_timer_t* timer);
    void poll_backend();

    model::BaseModel model_;
    ViewMode view_mode_ = ViewMode::MainMenu;
    model::FlipperApp current_app_ = model::FlipperApp::SubGhz;
    ActiveTool active_tool_ = ActiveTool::None;

    int main_cursor_ = 0;
    int app_cursor_ = 0;
    int saved_cursor_ = 0;
    int settings_cursor_ = 0;

    std::vector<sigil::storage::SavedEntry> saved_entries_;
    std::string active_file_path_;
    bool nfc_write_armed_ = false;

    reactive::StringSubject<36> title_subject_;
    reactive::BoolSubject dark_mode_subject_;
    reactive::IntSubject current_page_subject_;
    reactive::BoolSubject quit_requested_subject_;

    reactive::BoolSubject is_tool_view_subject_;
    reactive::IntSubject visible_rows_subject_;
    reactive::IntSubject selected_row_subject_;
    std::array<reactive::StringSubject<40>, kVisibleRows> row_labels_;
    std::array<reactive::StringSubject<28>, kVisibleRows> row_badges_;

    reactive::StringSubject<48> eyebrow_subject_;
    reactive::StringSubject<48> primary_subject_;
    reactive::StringSubject<64> secondary_subject_;
    reactive::IntSubject progress_subject_;
    reactive::StringSubject<72> status_subject_;
    std::array<reactive::StringSubject<16>, kSoftKeyCount> softkeys_;

    std::unique_ptr<backend::SigilBackend> backend_;
    uint64_t active_request_id_ = 0;
    lv_timer_t* backend_timer_ = nullptr;
};

} // namespace viewmodel
