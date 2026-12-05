/* SPDX-License-Identifier: MIT */
#include "base_viewmodel.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>

namespace viewmodel {
namespace {

constexpr uint32_t kSubGhzPresetsKhz[] = { 315000, 433420, 433920, 868350, 915000 };
constexpr int kTxPowerPresetsDbm[]     = { -20, -15, -10, -6, 0 };

std::string format_freq_short(uint32_t khz)
{
    char buf[24];
    std::snprintf(buf, sizeof buf, "%.2fM", khz / 1000.0);
    return buf;
}

const char* app_name(model::FlipperApp app)
{
    switch (app) {
        case model::FlipperApp::SubGhz:   return "Sub-GHz";
        case model::FlipperApp::Nfc:      return "NFC";
        case model::FlipperApp::Infrared: return "Infrared";
        case model::FlipperApp::Nrf24:    return "2.4G nRF24";
        case model::FlipperApp::Settings: return "Settings";
    }
    return "Flipper";
}

model::AppPage page_for_app(model::FlipperApp app)
{
    switch (app) {
        case model::FlipperApp::SubGhz:   return model::AppPage::SubGhz;
        case model::FlipperApp::Nfc:      return model::AppPage::Nfc;
        case model::FlipperApp::Infrared: return model::AppPage::Infrared;
        case model::FlipperApp::Nrf24:    return model::AppPage::Nrf24;
        case model::FlipperApp::Settings: return model::AppPage::Settings;
    }
    return model::AppPage::Overview;
}

} // namespace

BaseViewModel::BaseViewModel()
    : title_subject_("SIGIL"),
      dark_mode_subject_(model_.dark_mode()),
      current_page_subject_(static_cast<int>(model_.current_page())),
      quit_requested_subject_(false),
      is_tool_view_subject_(false),
      visible_rows_subject_(0),
      selected_row_subject_(0),
      row_labels_{
          reactive::StringSubject<40>(""),
          reactive::StringSubject<40>(""),
          reactive::StringSubject<40>(""),
          reactive::StringSubject<40>(""),
      },
      row_badges_{
          reactive::StringSubject<28>(""),
          reactive::StringSubject<28>(""),
          reactive::StringSubject<28>(""),
          reactive::StringSubject<28>(""),
      },
      eyebrow_subject_(""),
      primary_subject_("Ready"),
      secondary_subject_(""),
      progress_subject_(0),
      status_subject_("UP/DN Move   ENTER Select"),
      softkeys_{
          reactive::StringSubject<16>("EXIT"),
          reactive::StringSubject<16>("UP/DN"),
          reactive::StringSubject<16>(""),
          reactive::StringSubject<16>("SET"),
          reactive::StringSubject<16>("OPEN"),
      },
      backend_(std::make_unique<backend::SigilBackend>())
{
    backend_timer_ = lv_timer_create(backend_timer_cb, 40, this);
    refresh_ui();
}

BaseViewModel::~BaseViewModel()
{
    if (backend_timer_) {
        lv_timer_delete(backend_timer_);
        backend_timer_ = nullptr;
    }
    if (backend_) backend_->cancel();
}

void BaseViewModel::set_dark_mode(bool enabled)
{
    model_.set_dark_mode(enabled);
    dark_mode_subject_.set(enabled);
    refresh_ui();
}

void BaseViewModel::set_radio_config(uint32_t frequency_khz, int tx_power_dbm)
{
    if (frequency_khz < 300000 || frequency_khz > 928000) frequency_khz = 433920;
    model_.set_frequency_khz(frequency_khz);
    model_.set_tx_power_dbm(std::clamp(tx_power_dbm, -20, 0));
    refresh_ui();
}

void BaseViewModel::set_cap_profile(model::CapProfile profile)
{
    model_.set_cap_profile(profile);
    if (profile != model::CapProfile::Auto) {
        model_.set_detected_hardware(profile);
    }
    if (model_.resolved_hardware() == model::CapProfile::DualRadio &&
        (model_.frequency_khz() < 387000 || model_.frequency_khz() > 464000)) {
        model_.set_frequency_khz(433920);
    }
    main_cursor_ = 0;
    refresh_ui();
}

void BaseViewModel::detect_cap()
{
    backend::Request req;
    req.operation   = backend::Operation::DetectCap;
    req.cap_profile = model_.cap_profile();
    active_request_id_ = backend_->submit(req);
}

void BaseViewModel::show_overview_page()
{
    backend_->cancel();
    nfc_write_armed_ = false;
    active_tool_     = ActiveTool::None;
    view_mode_       = ViewMode::MainMenu;
    model_.set_current_page(model::AppPage::Overview);
    current_page_subject_.set(static_cast<int>(model::AppPage::Overview));
    refresh_ui();
}

sigil::storage::Category BaseViewModel::current_storage_category() const
{
    switch (current_app_) {
        case model::FlipperApp::SubGhz:   return sigil::storage::Category::SubGhz;
        case model::FlipperApp::Infrared: return sigil::storage::Category::Infrared;
        case model::FlipperApp::Nfc:      return sigil::storage::Category::Nfc;
        case model::FlipperApp::Nrf24:    return sigil::storage::Category::Nrf24;
        case model::FlipperApp::Settings: break;
    }
    return sigil::storage::Category::SubGhz;
}

void BaseViewModel::rebuild_saved_cache()
{
    saved_entries_ = sigil::storage::listSaved(current_storage_category());
    if (saved_entries_.empty()) {
        saved_cursor_ = 0;
    } else if (saved_cursor_ >= static_cast<int>(saved_entries_.size())) {
        saved_cursor_ = static_cast<int>(saved_entries_.size()) - 1;
    }
}

std::vector<BaseViewModel::MenuItem> BaseViewModel::current_menu_items() const
{
    std::vector<MenuItem> items;
    if (view_mode_ == ViewMode::MainMenu) {
        // Dynamically filter menu items for the active hardware Cap!
        items.push_back({ "Sub-GHz", format_freq_short(model_.frequency_khz()),
                          static_cast<int>(model::FlipperApp::SubGhz) });
        if (model_.has_nfc()) {
            items.push_back({ "NFC", "13.56M", static_cast<int>(model::FlipperApp::Nfc) });
        }
        if (model_.has_infrared()) {
            items.push_back({ "Infrared", "38kHz", static_cast<int>(model::FlipperApp::Infrared) });
        }
        if (model_.has_nrf24()) {
            items.push_back({ "2.4G nRF24", "CH" + std::to_string(model_.nrf_channel()),
                              static_cast<int>(model::FlipperApp::Nrf24) });
        }
        const char* hw_tag = (model_.resolved_hardware() == model::CapProfile::Cc1101Nfc)
                                 ? "NFC+CC"
                                 : "3-IN-1";
        items.push_back({ "Settings", hw_tag, static_cast<int>(model::FlipperApp::Settings) });
        return items;
    }

    if (view_mode_ == ViewMode::AppMenu) {
        const auto saved_count = sigil::storage::listSaved(current_storage_category()).size();
        const std::string saved_badge = std::to_string(saved_count) + " file" + (saved_count == 1 ? "" : "s");
        switch (current_app_) {
            case model::FlipperApp::SubGhz:
                items.push_back({ "Read", format_freq_short(model_.frequency_khz()), 0 });
                items.push_back({ "Read RAW", "Pulse", 1 });
                items.push_back({ "Frequency Analyzer", "Sweep", 2 });
                items.push_back({ "Saved", saved_badge, 3 });
                break;
            case model::FlipperApp::Infrared:
                items.push_back({ "Learn New Remote", "BCM7 RX", 0 });
                items.push_back({ "Universal TV Power", "4 Brands", 1 });
                items.push_back({ "Saved Remotes", saved_badge, 2 });
                break;
            case model::FlipperApp::Nfc:
                items.push_back({ "Read Card", "MFC/NTAG", 0 });
                items.push_back({ "Saved Cards", saved_badge, 1 });
                break;
            case model::FlipperApp::Nrf24:
                items.push_back({ "Channel Scanner", "CH0-100", 0 });
                items.push_back({ "Address Sniffer", "CH" + std::to_string(model_.nrf_channel()), 1 });
                items.push_back({ "Saved Packets", saved_badge, 2 });
                break;
            case model::FlipperApp::Settings:
                break;
        }
        return items;
    }

    if (view_mode_ == ViewMode::SavedList) {
        for (std::size_t i = 0; i < saved_entries_.size(); ++i) {
            items.push_back({ saved_entries_[i].name, saved_entries_[i].summary, static_cast<int>(i) });
        }
        if (items.empty()) {
            items.push_back({ "(No saved files yet)", "Empty", -1 });
        }
        return items;
    }

    if (view_mode_ == ViewMode::Settings) {
        std::string cap_badge;
        if (model_.cap_profile() == model::CapProfile::Auto) {
            cap_badge = (model_.resolved_hardware() == model::CapProfile::Cc1101Nfc)
                            ? "AUTO>NFC+CC"
                            : "AUTO>3-IN-1";
        } else if (model_.cap_profile() == model::CapProfile::Cc1101Nfc) {
            cap_badge = "NFC+CC1101";
        } else {
            cap_badge = "CC+IR+NRF24";
        }
        items.push_back({ "Hardware Module", cap_badge, 0 });
        items.push_back({ "Sub-GHz Freq", format_freq_short(model_.frequency_khz()), 1 });
        items.push_back({ "TX Power", std::to_string(model_.tx_power_dbm()) + " dBm", 2 });
        items.push_back({ "Display Theme", model_.dark_mode() ? "Dark OLED" : "Orange LCD", 3 });
        return items;
    }

    return items;
}

void BaseViewModel::refresh_softkeys()
{
    if (view_mode_ == ViewMode::MainMenu) {
        softkeys_[0].set("ESC Exit");
        softkeys_[1].set("UP/DN");
        softkeys_[2].set("");
        softkeys_[3].set("SET");
        softkeys_[4].set("ENT Open");
        return;
    }
    if (view_mode_ == ViewMode::AppMenu) {
        softkeys_[0].set("ESC Back");
        softkeys_[1].set("UP/DN");
        softkeys_[2].set("");
        softkeys_[3].set("");
        softkeys_[4].set("ENT Run");
        return;
    }
    if (view_mode_ == ViewMode::Settings) {
        softkeys_[0].set("ESC Back");
        softkeys_[1].set("UP/DN");
        softkeys_[2].set("L/R Set");
        softkeys_[3].set("");
        softkeys_[4].set("ENT Next");
        return;
    }
    if (view_mode_ == ViewMode::SavedList) {
        const bool has_files = !saved_entries_.empty();
        const bool is_nfc = (current_app_ == model::FlipperApp::Nfc);
        softkeys_[0].set("ESC Back");
        softkeys_[1].set("UP/DN");
        softkeys_[2].set(has_files ? "D Del" : "");
        softkeys_[3].set("");
        softkeys_[4].set(!has_files ? "" : (is_nfc ? (nfc_write_armed_ ? "CONFIRM!" : "ENT Emu") : "ENT Send"));
        return;
    }

    // ToolView softkeys
    softkeys_[0].set(backend_->busy() ? "ESC Stop" : "ESC Back");
    softkeys_[1].set("");
    if (active_tool_ == ActiveTool::SubGhzRead || active_tool_ == ActiveTool::SubGhzReadRaw ||
        active_tool_ == ActiveTool::NrfSniff) {
        softkeys_[2].set("L/R Freq");
    } else {
        softkeys_[2].set("");
    }

    const auto cat = current_storage_category();
    const bool can_save = !backend_->busy() && backend_->has_captured(cat) &&
                          (active_tool_ == ActiveTool::SubGhzRead ||
                           active_tool_ == ActiveTool::SubGhzReadRaw ||
                           active_tool_ == ActiveTool::IrLearn ||
                           active_tool_ == ActiveTool::NfcRead ||
                           active_tool_ == ActiveTool::NrfSniff);
    softkeys_[3].set(can_save ? "S Save" : "");

    if (backend_->busy()) {
        softkeys_[4].set("BUSY");
    } else if (active_tool_ == ActiveTool::NfcRead || active_tool_ == ActiveTool::NfcWrite ||
               active_tool_ == ActiveTool::NfcEmulate) {
        softkeys_[4].set(nfc_write_armed_ ? "CONFIRM!" : (backend_->has_captured(cat) ? "ENT Emu" : "ENT Read"));
    } else if (active_tool_ == ActiveTool::SubGhzAnalyzer || active_tool_ == ActiveTool::NrfScan) {
        softkeys_[4].set("ENT Scan");
    } else {
        softkeys_[4].set("ENT Send");
    }
}

void BaseViewModel::refresh_ui()
{
    const char* hw_title = (model_.resolved_hardware() == model::CapProfile::Cc1101Nfc)
                               ? "SIGIL / NFC+CC"
                               : "SIGIL / 3-IN-1";

    if (view_mode_ == ViewMode::MainMenu) {
        title_subject_.set(hw_title);
    } else if (view_mode_ == ViewMode::AppMenu) {
        title_subject_.set(app_name(current_app_));
    } else if (view_mode_ == ViewMode::SavedList) {
        title_subject_.set((std::string(app_name(current_app_)) + " / Saved").c_str());
    } else if (view_mode_ == ViewMode::Settings) {
        title_subject_.set("Settings");
    }

    is_tool_view_subject_.set(view_mode_ == ViewMode::ToolView);

    if (view_mode_ != ViewMode::ToolView) {
        const auto items = current_menu_items();
        int cursor = 0;
        if (view_mode_ == ViewMode::MainMenu) cursor = main_cursor_;
        else if (view_mode_ == ViewMode::AppMenu) cursor = app_cursor_;
        else if (view_mode_ == ViewMode::SavedList) cursor = saved_cursor_;
        else if (view_mode_ == ViewMode::Settings) cursor = settings_cursor_;

        const int total = static_cast<int>(items.size());
        cursor = total > 0 ? std::clamp(cursor, 0, total - 1) : 0;

        int scroll_top = 0;
        if (cursor >= static_cast<int>(kVisibleRows)) {
            scroll_top = cursor - static_cast<int>(kVisibleRows) + 1;
        }
        const int visible = std::min<int>(static_cast<int>(kVisibleRows), std::max(0, total - scroll_top));
        visible_rows_subject_.set(visible);
        selected_row_subject_.set(cursor - scroll_top);

        for (std::size_t r = 0; r < kVisibleRows; ++r) {
            const int idx = scroll_top + static_cast<int>(r);
            if (idx < total) {
                row_labels_[r].set(items[static_cast<std::size_t>(idx)].label.c_str());
                row_badges_[r].set(items[static_cast<std::size_t>(idx)].badge.c_str());
            } else {
                row_labels_[r].set("");
                row_badges_[r].set("");
            }
        }

        if (view_mode_ == ViewMode::MainMenu) {
            status_subject_.set(model_.resolved_hardware() == model::CapProfile::Cc1101Nfc
                                    ? "Module: NFC + CC1101"
                                    : "Module: CC1101 + IR + nRF24");
        } else if (view_mode_ == ViewMode::Settings) {
            status_subject_.set("UP/DN Select   L/R Change   ESC Back");
        } else if (view_mode_ == ViewMode::SavedList) {
            if (saved_entries_.empty()) {
                status_subject_.set("Capture & press [S] to save signals");
            } else if (nfc_write_armed_) {
                status_subject_.set("Place blank CUID card, press W/ENTER to write!");
            } else {
                status_subject_.set(saved_entries_[static_cast<std::size_t>(cursor)].summary.c_str());
            }
        } else {
            status_subject_.set("UP/DN Select   ENTER Open   ESC Back");
        }
    }

    refresh_softkeys();
}

void BaseViewModel::move_cursor(int delta)
{
    if (view_mode_ == ViewMode::ToolView) return;
    nfc_write_armed_ = false;
    const int total = static_cast<int>(current_menu_items().size());
    if (total <= 0) return;

    int* cur = &main_cursor_;
    if (view_mode_ == ViewMode::AppMenu) cur = &app_cursor_;
    else if (view_mode_ == ViewMode::SavedList) cur = &saved_cursor_;
    else if (view_mode_ == ViewMode::Settings) cur = &settings_cursor_;

    *cur = (*cur + delta + total) % total;
    refresh_ui();
}

void BaseViewModel::adjust_value(int delta)
{
    if (view_mode_ == ViewMode::Settings) {
        if (settings_cursor_ == 0) {
            // Cycle Auto -> Cc1101Nfc -> DualRadio
            const int next = (static_cast<int>(model_.cap_profile()) + (delta >= 0 ? 1 : 2)) % 3;
            set_cap_profile(static_cast<model::CapProfile>(next));
            if (model_.cap_profile() == model::CapProfile::Auto) detect_cap();
        } else if (settings_cursor_ == 1) {
            if (model_.resolved_hardware() == model::CapProfile::DualRadio) {
                status_subject_.set("3-in-1 module antenna is fixed 433.92 MHz");
                return;
            }
            int idx = 2;
            for (int i = 0; i < 5; ++i) {
                if (kSubGhzPresetsKhz[i] == model_.frequency_khz()) idx = i;
            }
            idx = (idx + (delta >= 0 ? 1 : 4)) % 5;
            model_.set_frequency_khz(kSubGhzPresetsKhz[idx]);
            refresh_ui();
        } else if (settings_cursor_ == 2) {
            int idx = 2;
            for (int i = 0; i < 5; ++i) {
                if (kTxPowerPresetsDbm[i] >= model_.tx_power_dbm()) { idx = i; break; }
            }
            idx = std::clamp(idx + (delta >= 0 ? 1 : -1), 0, 4);
            model_.set_tx_power_dbm(kTxPowerPresetsDbm[idx]);
            refresh_ui();
        } else if (settings_cursor_ == 3) {
            set_dark_mode(!model_.dark_mode());
        }
        return;
    }

    if (view_mode_ == ViewMode::ToolView) {
        if (active_tool_ == ActiveTool::SubGhzRead || active_tool_ == ActiveTool::SubGhzReadRaw) {
            if (model_.resolved_hardware() == model::CapProfile::DualRadio) {
                status_subject_.set("3-in-1 module fixed at 433.92 MHz");
                return;
            }
            int idx = 2;
            for (int i = 0; i < 5; ++i) {
                if (kSubGhzPresetsKhz[i] == model_.frequency_khz()) idx = i;
            }
            idx = (idx + (delta >= 0 ? 1 : 4)) % 5;
            model_.set_frequency_khz(kSubGhzPresetsKhz[idx]);
            start_tool(active_tool_);
        } else if (active_tool_ == ActiveTool::NrfSniff) {
            const int ch = std::clamp(static_cast<int>(model_.nrf_channel()) + delta, 0, 100);
            model_.set_nrf_channel(static_cast<uint8_t>(ch));
            start_tool(ActiveTool::NrfSniff);
        }
    }
}

void BaseViewModel::open_app(model::FlipperApp app)
{
    current_app_ = app;
    nfc_write_armed_ = false;
    model_.set_current_page(page_for_app(app));
    current_page_subject_.set(static_cast<int>(model_.current_page()));
    if (app == model::FlipperApp::Settings) {
        settings_cursor_ = 0;
        view_mode_ = ViewMode::Settings;
    } else {
        app_cursor_ = 0;
        view_mode_ = ViewMode::AppMenu;
    }
    refresh_ui();
}

void BaseViewModel::execute_app_menu_item(int item_id)
{
    switch (current_app_) {
        case model::FlipperApp::SubGhz:
            if (item_id == 0) start_tool(ActiveTool::SubGhzRead);
            else if (item_id == 1) start_tool(ActiveTool::SubGhzReadRaw);
            else if (item_id == 2) start_tool(ActiveTool::SubGhzAnalyzer);
            else if (item_id == 3) { rebuild_saved_cache(); view_mode_ = ViewMode::SavedList; refresh_ui(); }
            break;
        case model::FlipperApp::Infrared:
            if (item_id == 0) start_tool(ActiveTool::IrLearn);
            else if (item_id == 1) start_tool(ActiveTool::IrUniversalTv);
            else if (item_id == 2) { rebuild_saved_cache(); view_mode_ = ViewMode::SavedList; refresh_ui(); }
            break;
        case model::FlipperApp::Nfc:
            if (item_id == 0) start_tool(ActiveTool::NfcRead);
            else if (item_id == 1) { rebuild_saved_cache(); view_mode_ = ViewMode::SavedList; refresh_ui(); }
            break;
        case model::FlipperApp::Nrf24:
            if (item_id == 0) start_tool(ActiveTool::NrfScan);
            else if (item_id == 1) start_tool(ActiveTool::NrfSniff);
            else if (item_id == 2) { rebuild_saved_cache(); view_mode_ = ViewMode::SavedList; refresh_ui(); }
            break;
        case model::FlipperApp::Settings:
            break;
    }
}

void BaseViewModel::start_tool(ActiveTool tool, const std::string& file_path)
{
    backend_->cancel();
    nfc_write_armed_  = false;
    active_tool_      = tool;
    active_file_path_ = file_path;
    view_mode_        = ViewMode::ToolView;

    backend::Request req;
    req.cap_profile   = model_.cap_profile();
    req.frequency_khz = model_.frequency_khz();
    req.tx_power_dbm  = model_.tx_power_dbm();
    req.nrf_channel   = model_.nrf_channel();
    req.file_path     = file_path;

    switch (tool) {
        case ActiveTool::SubGhzRead:
            title_subject_.set("Sub-GHz / Read");
            eyebrow_subject_.set(("CC1101 OOK | " + format_freq_short(req.frequency_khz)).c_str());
            req.operation = backend::Operation::SubGhzRead;
            break;
        case ActiveTool::SubGhzReadRaw:
            title_subject_.set("Sub-GHz / Read RAW");
            eyebrow_subject_.set(("CC1101 RAW | " + format_freq_short(req.frequency_khz)).c_str());
            req.operation = backend::Operation::SubGhzReadRaw;
            break;
        case ActiveTool::SubGhzAnalyzer:
            title_subject_.set("Frequency Analyzer");
            eyebrow_subject_.set("CC1101 RSSI SWEEP");
            req.operation = backend::Operation::SubGhzAnalyzer;
            break;
        case ActiveTool::SubGhzSavedTx:
            title_subject_.set("Sub-GHz / Emulate");
            eyebrow_subject_.set("SAVED .SUB TRANSMIT");
            req.operation = backend::Operation::SubGhzSend;
            break;
        case ActiveTool::IrLearn:
            title_subject_.set("IR / Learn Remote");
            eyebrow_subject_.set("IR RX BCM7 (38 kHz)");
            req.operation = backend::Operation::IrRead;
            break;
        case ActiveTool::IrUniversalTv:
            title_subject_.set("IR / Universal TV");
            eyebrow_subject_.set("IR TX BCM22");
            req.operation = backend::Operation::IrUniversalTv;
            break;
        case ActiveTool::IrSavedTx:
            title_subject_.set("IR / Send Remote");
            eyebrow_subject_.set("SAVED .IR TRANSMIT");
            req.operation = backend::Operation::IrSend;
            break;
        case ActiveTool::NfcRead:
            title_subject_.set("NFC / Read Card");
            eyebrow_subject_.set("ST25R3916 ISO14443-A");
            req.operation = backend::Operation::NfcRead;
            break;
        case ActiveTool::NfcWrite:
            title_subject_.set("NFC / Write Magic");
            eyebrow_subject_.set("GEN2 CUID / GEN1A WRITE");
            req.operation = backend::Operation::NfcWrite;
            break;
        case ActiveTool::NfcEmulate:
            title_subject_.set("NFC / Emulate");
            eyebrow_subject_.set("ST25R3916 PASSIVE TARGET");
            req.operation = backend::Operation::NfcEmulate;
            break;
        case ActiveTool::NrfScan:
            title_subject_.set("nRF24 / Scanner");
            eyebrow_subject_.set("2.4 GHz RPD SWEEP");
            req.operation = backend::Operation::NrfScan;
            break;
        case ActiveTool::NrfSniff:
            title_subject_.set("nRF24 / Sniffer");
            eyebrow_subject_.set(("2.4 GHz CH" + std::to_string(req.nrf_channel)).c_str());
            req.operation = backend::Operation::NrfSniff;
            break;
        case ActiveTool::NrfSavedTx:
            title_subject_.set("nRF24 / Replay");
            eyebrow_subject_.set("SAVED .NRF REPLAY");
            req.operation = backend::Operation::NrfSend;
            break;
        case ActiveTool::None:
            return;
    }

    primary_subject_.set("Starting...");
    secondary_subject_.set("");
    progress_subject_.set(10);
    status_subject_.set("Initializing hardware...");
    active_request_id_ = backend_->submit(req);
    refresh_ui();
}

void BaseViewModel::arm_or_execute_nfc_write(const std::string& file_path)
{
    if (!nfc_write_armed_) {
        nfc_write_armed_  = true;
        active_file_path_ = file_path;
        status_subject_.set("CONFIRM: Place target card, press W/ENTER again!");
        refresh_softkeys();
        return;
    }
    nfc_write_armed_ = false;
    start_tool(ActiveTool::NfcWrite, file_path);
}

void BaseViewModel::activate_selected()
{
    if (view_mode_ == ViewMode::MainMenu) {
        const auto items = current_menu_items();
        if (main_cursor_ >= 0 && main_cursor_ < static_cast<int>(items.size())) {
            open_app(static_cast<model::FlipperApp>(items[static_cast<std::size_t>(main_cursor_)].id));
        }
        return;
    }
    if (view_mode_ == ViewMode::AppMenu) {
        const auto items = current_menu_items();
        if (app_cursor_ >= 0 && app_cursor_ < static_cast<int>(items.size())) {
            execute_app_menu_item(items[static_cast<std::size_t>(app_cursor_)].id);
        }
        return;
    }
    if (view_mode_ == ViewMode::Settings) {
        adjust_value(1);
        return;
    }
    if (view_mode_ == ViewMode::SavedList) {
        if (saved_entries_.empty()) return;
        const std::string path = saved_entries_[static_cast<std::size_t>(saved_cursor_)].path;
        switch (current_app_) {
            case model::FlipperApp::SubGhz:   start_tool(ActiveTool::SubGhzSavedTx, path); break;
            case model::FlipperApp::Infrared: start_tool(ActiveTool::IrSavedTx, path); break;
            case model::FlipperApp::Nfc:
                if (nfc_write_armed_) arm_or_execute_nfc_write(path);
                else start_tool(ActiveTool::NfcEmulate, path);
                break;
            case model::FlipperApp::Nrf24:    start_tool(ActiveTool::NrfSavedTx, path); break;
            case model::FlipperApp::Settings: break;
        }
        return;
    }

    // ToolView primary action (Enter / 9)
    if (backend_->busy()) return;
    switch (active_tool_) {
        case ActiveTool::SubGhzRead:
        case ActiveTool::SubGhzReadRaw:
            if (backend_->has_captured(sigil::storage::Category::SubGhz)) {
                backend::Request req;
                req.operation     = backend::Operation::SubGhzSend;
                req.cap_profile   = model_.cap_profile();
                req.frequency_khz = model_.frequency_khz();
                req.tx_power_dbm  = model_.tx_power_dbm();
                active_request_id_ = backend_->submit(req);
            } else {
                start_tool(active_tool_);
            }
            break;
        case ActiveTool::SubGhzSavedTx:
            start_tool(ActiveTool::SubGhzSavedTx, active_file_path_);
            break;
        case ActiveTool::SubGhzAnalyzer:
            start_tool(ActiveTool::SubGhzAnalyzer);
            break;
        case ActiveTool::IrLearn:
            if (backend_->has_captured(sigil::storage::Category::Infrared)) {
                backend::Request req;
                req.operation   = backend::Operation::IrSend;
                req.cap_profile = model_.cap_profile();
                active_request_id_ = backend_->submit(req);
            } else {
                start_tool(ActiveTool::IrLearn);
            }
            break;
        case ActiveTool::IrUniversalTv:
            start_tool(ActiveTool::IrUniversalTv);
            break;
        case ActiveTool::IrSavedTx:
            start_tool(ActiveTool::IrSavedTx, active_file_path_);
            break;
        case ActiveTool::NfcRead:
        case ActiveTool::NfcWrite:
        case ActiveTool::NfcEmulate:
            if (nfc_write_armed_) {
                arm_or_execute_nfc_write(active_file_path_);
            } else if (!active_file_path_.empty()) {
                start_tool(ActiveTool::NfcEmulate, active_file_path_);
            } else if (backend_->has_captured(sigil::storage::Category::Nfc)) {
                start_tool(ActiveTool::NfcEmulate);
            } else {
                start_tool(ActiveTool::NfcRead);
            }
            break;
        case ActiveTool::NrfScan:
            start_tool(ActiveTool::NrfScan);
            break;
        case ActiveTool::NrfSniff:
            if (backend_->has_captured(sigil::storage::Category::Nrf24)) {
                backend::Request req;
                req.operation    = backend::Operation::NrfSend;
                req.cap_profile  = model_.cap_profile();
                req.tx_power_dbm = model_.tx_power_dbm();
                active_request_id_ = backend_->submit(req);
            } else {
                start_tool(ActiveTool::NrfSniff);
            }
            break;
        case ActiveTool::NrfSavedTx:
            start_tool(ActiveTool::NrfSavedTx, active_file_path_);
            break;
        case ActiveTool::None:
            break;
    }
    refresh_softkeys();
}

void BaseViewModel::go_back()
{
    nfc_write_armed_ = false;
    if (view_mode_ == ViewMode::ToolView) {
        if (backend_->busy()) {
            backend_->cancel();
        }
        if (!active_file_path_.empty()) {
            active_file_path_.clear();
            active_tool_ = ActiveTool::None;
            rebuild_saved_cache();
            view_mode_ = ViewMode::SavedList;
        } else {
            active_tool_ = ActiveTool::None;
            view_mode_ = ViewMode::AppMenu;
        }
        refresh_ui();
        return;
    }
    if (view_mode_ == ViewMode::SavedList) {
        view_mode_ = ViewMode::AppMenu;
        refresh_ui();
        return;
    }
    if (view_mode_ == ViewMode::AppMenu || view_mode_ == ViewMode::Settings) {
        show_overview_page();
        return;
    }
}

void BaseViewModel::save_current()
{
    if (view_mode_ != ViewMode::ToolView || backend_->busy()) return;
    std::string path, summary, error;
    if (backend_->save_captured(current_storage_category(), path, summary, error)) {
        const std::string fname = std::filesystem::path(path).filename().string();
        status_subject_.set(("Saved: " + fname).c_str());
    } else {
        status_subject_.set(("Save error: " + error).c_str());
    }
    refresh_softkeys();
}

void BaseViewModel::delete_selected_saved()
{
    if (view_mode_ != ViewMode::SavedList || saved_entries_.empty()) return;
    std::string error;
    const std::string target = saved_entries_[static_cast<std::size_t>(saved_cursor_)].path;
    const std::string name   = saved_entries_[static_cast<std::size_t>(saved_cursor_)].name;
    if (sigil::storage::deleteSaved(target, error)) {
        rebuild_saved_cache();
        refresh_ui();
        status_subject_.set(("Deleted " + name).c_str());
    } else {
        status_subject_.set(("Delete failed: " + error).c_str());
    }
}

void BaseViewModel::trigger_softkey(std::size_t index)
{
    switch (index) {
        case 0:
            if (view_mode_ != ViewMode::MainMenu) go_back();
            else request_quit();
            break;
        case 1:
            move_cursor(1);
            break;
        case 2:
            if (view_mode_ == ViewMode::SavedList) delete_selected_saved();
            else adjust_value(1);
            break;
        case 3:
            if (view_mode_ == ViewMode::MainMenu) open_app(model::FlipperApp::Settings);
            else if (view_mode_ == ViewMode::ToolView) save_current();
            break;
        case 4:
            if (view_mode_ == ViewMode::ToolView &&
                (active_tool_ == ActiveTool::NfcRead || active_tool_ == ActiveTool::NfcWrite) &&
                backend_->has_captured(sigil::storage::Category::Nfc)) {
                arm_or_execute_nfc_write({});
            } else {
                activate_selected();
            }
            break;
        default:
            break;
    }
}

bool BaseViewModel::handle_key(uint32_t key, bool long_pressed)
{
    if (long_pressed) return false;

    switch (key) {
        case LV_KEY_UP:
        case 'f':
        case 'F':
            move_cursor(-1);
            return true;
        case LV_KEY_DOWN:
        case 'x':
        case 'X':
            move_cursor(1);
            return true;
        case LV_KEY_LEFT:
        case 'z':
        case 'Z':
            adjust_value(-1);
            return true;
        case LV_KEY_RIGHT:
        case 'c':
        case 'C':
            adjust_value(1);
            return true;
        case LV_KEY_ENTER:
        case '9':
            activate_selected();
            return true;
        case 's':
        case 'S':
            if (view_mode_ == ViewMode::ToolView) {
                save_current();
                return true;
            }
            return false;
        case 'w':
        case 'W':
            if (current_app_ == model::FlipperApp::Nfc) {
                if (view_mode_ == ViewMode::SavedList && !saved_entries_.empty()) {
                    arm_or_execute_nfc_write(saved_entries_[static_cast<std::size_t>(saved_cursor_)].path);
                    return true;
                }
                if (view_mode_ == ViewMode::ToolView && backend_->has_captured(sigil::storage::Category::Nfc)) {
                    arm_or_execute_nfc_write({});
                    return true;
                }
            }
            return false;
        case 'd':
        case 'D':
        case LV_KEY_BACKSPACE:
            if (view_mode_ == ViewMode::SavedList) {
                delete_selected_saved();
                return true;
            }
            if (key == LV_KEY_BACKSPACE && view_mode_ != ViewMode::MainMenu) {
                go_back();
                return true;
            }
            return false;
        case LV_KEY_ESC:
            if (view_mode_ != ViewMode::MainMenu) {
                go_back();
                return true;
            }
            return false; // Let ShortcutController handle hold-ESC / double-ESC quit on MainMenu
        default:
            break;
    }

    // Quick numeric shortcuts 1..4 on menus!
    if (key >= '1' && key <= '4' && view_mode_ != ViewMode::ToolView) {
        const int idx = static_cast<int>(key - '1');
        const auto items = current_menu_items();
        if (idx < static_cast<int>(items.size())) {
            if (view_mode_ == ViewMode::MainMenu) main_cursor_ = idx;
            else if (view_mode_ == ViewMode::AppMenu) app_cursor_ = idx;
            else if (view_mode_ == ViewMode::SavedList) saved_cursor_ = idx;
            else if (view_mode_ == ViewMode::Settings) settings_cursor_ = idx;
            refresh_ui();
            activate_selected();
            return true;
        }
    }

    return false;
}

void BaseViewModel::request_quit()
{
    backend_->cancel();
    quit_requested_subject_.set(true);
}

void BaseViewModel::backend_timer_cb(lv_timer_t* timer)
{
    auto* self = static_cast<BaseViewModel*>(lv_timer_get_user_data(timer));
    if (self) self->poll_backend();
}

void BaseViewModel::poll_backend()
{
    const auto events = backend_->drain_events();
    if (events.empty()) return;

    for (const auto& ev : events) {
        if (ev.operation == backend::Operation::DetectCap) {
            if (ev.kind == backend::EventKind::Completed && ev.detected_cap != model::CapProfile::Auto) {
                model_.set_detected_hardware(ev.detected_cap);
                if (model_.resolved_hardware() == model::CapProfile::DualRadio &&
                    (model_.frequency_khz() < 387000 || model_.frequency_khz() > 464000)) {
                    model_.set_frequency_khz(433920);
                }
                refresh_ui();
            }
            continue;
        }

        if (ev.request_id != active_request_id_ || view_mode_ != ViewMode::ToolView) {
            continue;
        }

        if (!ev.primary.empty()) primary_subject_.set(ev.primary.c_str());
        secondary_subject_.set(ev.secondary.c_str());
        progress_subject_.set(std::clamp(ev.progress, 0, 100));
        if (!ev.status.empty()) status_subject_.set(ev.status.c_str());
    }
    refresh_softkeys();
}

} // namespace viewmodel
