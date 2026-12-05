/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */

#include "app.h"

#include "application_config.h"
#include "asset_manager.h"
#include "base_viewmodel.h"
#include "display_sync.h"
#include "help_popup.h"
#include "linux_input.h"
#include "logger.h"
#include "screen_manager.h"
#include "screenshot_service.h"
#include "theme.h"
#include "toast.h"

#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>

#if USE_DESKTOP
#include "desktop_simulator_frame.h"
#else
#include "core/cap_detector.h"
#include "core/cap_hw.h"
#if APP_USE_DRM
#include "src/drivers/display/drm/lv_linux_drm.h"
#else
#include "src/drivers/display/fb/lv_linux_fbdev.h"
#endif
#endif

#ifndef APP_FRAMEBUFFER_DEVICE
#define APP_FRAMEBUFFER_DEVICE "/dev/fb0"
#endif

#ifndef APP_DRM_DEVICE
#define APP_DRM_DEVICE "/dev/dri/card0"
#endif

#ifndef APP_DRM_CONNECTOR_ID
#define APP_DRM_CONNECTOR_ID -1
#endif

#ifndef APP_CONFIG_FILE
#define APP_CONFIG_FILE "template-app.conf"
#endif

namespace app {
namespace {

void quit_requested_observer(lv_observer_t* observer, lv_subject_t* subject)
{
    auto* running = static_cast<bool*>(lv_observer_get_user_data(observer));
    if (running && lv_subject_get_int(subject)) {
        *running = false;
    }
}

struct DarkModePersistence {
    std::string config_path;
    bool last_dark_mode;
};

std::string writable_config_path()
{
#if USE_DESKTOP
    return APP_CONFIG_FILE;
#else
    if (const char* xdg_config_home = std::getenv("XDG_CONFIG_HOME")) {
        const std::filesystem::path root(xdg_config_home);
        if (!root.empty() && root.is_absolute()) {
            return (root / "template-app" / "template-app.conf").string();
        }
    }
    if (const char* home = std::getenv("HOME")) {
        const std::filesystem::path root(home);
        if (!root.empty() && root.is_absolute()) {
            return (root / ".config" / "template-app" / "template-app.conf").string();
        }
    }
    return APP_CONFIG_FILE;
#endif
}

void persist_dark_mode_observer(lv_observer_t* observer, lv_subject_t* subject)
{
    auto* persistence = static_cast<DarkModePersistence*>(lv_observer_get_user_data(observer));
    if (!persistence) return;
    const bool dark_mode = lv_subject_get_int(subject) != 0;
    if (dark_mode == persistence->last_dark_mode) return;
    persistence->last_dark_mode = dark_mode;

    ApplicationConfig config;
    std::string error;
    (void)load_application_config(persistence->config_path, config, error);
    config.dark_mode = dark_mode;
    (void)save_application_config(persistence->config_path, config, error);
}

class ShortcutController {
public:
    ShortcutController(viewmodel::BaseViewModel& view_model, AssetManager& assets)
        : view_model_(view_model),
          toast_(std::make_unique<view::widgets::Toast>(lv_layer_top(), view_model, assets)),
          help_popup_(std::make_unique<view::widgets::HelpPopup>(lv_layer_top(), view_model, assets))
    {
        toast_->build();
        help_popup_->build();
        platform::set_global_key_listener(global_key_listener, this);
        platform::set_key_release_listener(key_release_listener, this);
    }

    ~ShortcutController()
    {
        platform::clear_key_release_listener(key_release_listener, this);
        platform::clear_global_key_listener(global_key_listener, this);
    }

private:
    void log_key_state(uint32_t key, bool long_pressed)
    {
        if (!std::getenv("SIGIL_UI_KEYLOG")) return;
        LOG_INFO("UIKEY key={} long={} mode={} title={} primary={} status={}",
                 key, long_pressed,
                 static_cast<int>(view_model_.view_mode()),
                 lv_subject_get_string(view_model_.title_subject()),
                 lv_subject_get_string(view_model_.primary_subject()),
                 lv_subject_get_string(view_model_.status_subject()));
    }

    bool handle_key(uint32_t key, bool long_pressed)
    {
        if (key == platform::kKeyPrintScreen) {
            if (!long_pressed) {
                const auto result = platform::screenshot::capture_active_screen();
                if (result.success) {
                    LOG_INFO("screenshot saved: {}", result.path);
                    toast_->show_highlighted("Saved to ", result.path, "",
                                             view::widgets::ToastTone::Success, 4200, true);
                } else {
                    toast_->show("Screenshot failed: " + result.error,
                                 view::widgets::ToastTone::Error, 3000);
                }
            }
            return true;
        }

        if (key == platform::kKeyHelp) {
            if (!long_pressed) {
                toast_->hide();
                if (help_popup_->visible()) help_popup_->hide();
                else help_popup_->show(view_model_.current_page());
            }
            return true;
        }

        if (help_popup_->visible()) {
            if (key == LV_KEY_ESC && !long_pressed) help_popup_->hide();
            return true;
        }

        if (view_model_.handle_key(key, long_pressed)) {
            log_key_state(key, long_pressed);
            return true;
        }

        if (key != LV_KEY_ESC) return false;

        // On Flipper MainMenu: hold ESC or double-tap ESC within 1.5 s to exit.
        if (long_pressed) {
            if (exit_key_pressed_ == key && exit_armed_) {
                toast_->hide();
                log_key_state(key, long_pressed);
                view_model_.request_quit();
            }
        } else if (view_model_.view_mode() == viewmodel::ViewMode::MainMenu) {
            const auto now = lv_tick_get();
            if (last_short_esc_ && lv_tick_elaps(last_short_esc_) < 1500) {
                toast_->hide();
                log_key_state(key, long_pressed);
                view_model_.request_quit();
                return true;
            }
            last_short_esc_   = now;
            exit_key_pressed_ = key;
            exit_armed_       = true;
            toast_->show_persistent_highlighted("Hold ", "ESC", " to exit",
                                                view::widgets::ToastTone::Warning);
        }
        return true;
    }

    void handle_release(uint32_t key)
    {
        if (key != exit_key_pressed_) return;
        toast_->hide();
        exit_key_pressed_ = 0;
        exit_armed_       = false;
    }

    static bool global_key_listener(uint32_t key, const char*, bool long_pressed, void* user_data)
    {
        auto* controller = static_cast<ShortcutController*>(user_data);
        return controller && controller->handle_key(key, long_pressed);
    }

    static void key_release_listener(uint32_t key, const char*, void* user_data)
    {
        auto* controller = static_cast<ShortcutController*>(user_data);
        if (controller) controller->handle_release(key);
    }

    viewmodel::BaseViewModel& view_model_;
    std::unique_ptr<view::widgets::Toast> toast_;
    std::unique_ptr<view::widgets::HelpPopup> help_popup_;
    uint32_t exit_key_pressed_{0};
    bool exit_armed_{false};
    uint32_t last_short_esc_{0};
};

#if USE_DESKTOP
class DesktopAutoTest {
public:
    DesktopAutoTest(viewmodel::BaseViewModel& vm, bool& running)
        : vm_(vm), running_(running)
    {
        timer_ = lv_timer_create(timer_cb, 100, this);
    }

private:
    void require(bool condition, const char* message)
    {
        if (!condition) {
            LOG_ERROR("UI auto-test failed: {}", message);
            std::exit(2);
        }
    }

    void capture(const char* name)
    {
        const auto result = platform::screenshot::capture_active_screen();
        require(result.success, name);
        LOG_INFO("UI auto-test screenshot {}: {}", name, result.path);
    }

    void step()
    {
        ++tick_;
        switch (tick_) {
            case 3:
                // 1) 3-in-1 Cap Main Menu: Sub-GHz / Infrared / 2.4G nRF24 / Settings
                require(vm_.view_mode() == viewmodel::ViewMode::MainMenu, "initial main menu");
                require(lv_subject_get_int(vm_.visible_rows_subject()) == 4, "3-in-1 shows 4 main rows");
                require(std::string(lv_subject_get_string(vm_.row_label_subject(0))) == "Sub-GHz", "row 0 Sub-GHz");
                require(std::string(lv_subject_get_string(vm_.row_label_subject(1))) == "Infrared", "row 1 Infrared");
                require(std::string(lv_subject_get_string(vm_.row_label_subject(2))) == "2.4G nRF24", "row 2 nRF24");
                require(std::string(lv_subject_get_string(vm_.row_label_subject(3))) == "Settings", "row 3 Settings");
                capture("1-main-menu-3in1");
                vm_.handle_key(LV_KEY_ENTER, false); // Enter Sub-GHz submenu
                require(vm_.view_mode() == viewmodel::ViewMode::AppMenu, "Sub-GHz app menu");
                capture("2-subghz-menu");
                vm_.handle_key(LV_KEY_ENTER, false); // Start Sub-GHz Read
                break;

            case 14:
                // Sub-GHz Read decoded Princeton 0xABCDE5 -> Save .sub + Transmit
                require(std::string(lv_subject_get_string(vm_.primary_subject())).find("Princeton") != std::string::npos,
                        "Sub-GHz decoded Princeton");
                vm_.handle_key('s', false);
                require(std::string(lv_subject_get_string(vm_.status_subject())).find("Saved:") == 0,
                        "Sub-GHz saved .sub");
                capture("3-subghz-decoded-saved");
                vm_.handle_key(LV_KEY_ENTER, false); // Send Sub-GHz
                break;

            case 20:
                require(std::string(lv_subject_get_string(vm_.primary_subject())).find("Sent") != std::string::npos,
                        "Sub-GHz sent OK");
                vm_.handle_key(LV_KEY_ESC, false); // Back to Sub-GHz menu
                vm_.handle_key(LV_KEY_ESC, false); // Back to Main Menu
                // 2) Open Infrared -> Learn New Remote
                vm_.handle_key(LV_KEY_DOWN, false);
                vm_.handle_key(LV_KEY_ENTER, false);
                require(std::string(lv_subject_get_string(vm_.title_subject())) == "Infrared", "Infrared menu");
                vm_.handle_key(LV_KEY_ENTER, false); // Start Learn New Remote
                break;

            case 29:
                require(std::string(lv_subject_get_string(vm_.primary_subject())).find("NEC") != std::string::npos,
                        "IR decoded NEC");
                vm_.handle_key('s', false);
                require(std::string(lv_subject_get_string(vm_.status_subject())).find("Saved:") == 0,
                        "IR saved .ir");
                capture("4-ir-learned-saved");
                vm_.handle_key(LV_KEY_ENTER, false); // Send IR
                break;

            case 34:
                require(std::string(lv_subject_get_string(vm_.primary_subject())).find("IR Sent") != std::string::npos,
                        "IR sent OK");
                vm_.handle_key(LV_KEY_ESC, false); // Back to Infrared menu
                vm_.handle_key(LV_KEY_ESC, false); // Back to Main Menu
                // 3) Switch to NFC+CC1101 hardware profile & test Classic Flipper Orange LCD theme!
                vm_.set_cap_profile(model::CapProfile::Cc1101Nfc);
                vm_.set_dark_mode(false); // Classic Flipper Orange Backlit LCD!
                require(lv_subject_get_int(vm_.visible_rows_subject()) == 3, "NFC+CC1101 shows 3 main rows");
                require(std::string(lv_subject_get_string(vm_.row_label_subject(0))) == "Sub-GHz", "NFC cap row 0");
                require(std::string(lv_subject_get_string(vm_.row_label_subject(1))) == "NFC", "NFC cap row 1");
                require(std::string(lv_subject_get_string(vm_.row_label_subject(2))) == "Settings", "NFC cap row 2");
                capture("5-main-menu-nfc-orange-lcd");
                vm_.handle_key(LV_KEY_DOWN, false);  // Select NFC
                vm_.handle_key(LV_KEY_ENTER, false); // Enter NFC menu
                vm_.handle_key(LV_KEY_ENTER, false); // Start Read Card
                break;

            case 42:
                require(std::string(lv_subject_get_string(vm_.primary_subject())).find("MFC1K") != std::string::npos,
                        "NFC read MIFARE Classic 1K");
                vm_.handle_key('s', false);
                require(std::string(lv_subject_get_string(vm_.status_subject())).find("Saved:") == 0,
                        "NFC saved .nfc");
                vm_.handle_key('w', false); // First W arms confirmation
                require(std::string(lv_subject_get_string(vm_.softkey_subject(4))) == "CONFIRM!",
                        "NFC write requires 2-step confirmation");
                capture("6-nfc-read-write-armed");
                vm_.set_dark_mode(true);
                break;

            case 44:
                LOG_INFO("UI auto-test passed");
                running_ = false;
                break;

            default:
                break;
        }
    }

    static void timer_cb(lv_timer_t* timer)
    {
        auto* self = static_cast<DesktopAutoTest*>(lv_timer_get_user_data(timer));
        if (self) self->step();
    }

    viewmodel::BaseViewModel& vm_;
    bool& running_;
    int tick_ = 0;
    lv_timer_t* timer_ = nullptr;
};
#endif

#if !USE_DESKTOP
lv_display_t* init_device_display()
{
#if APP_USE_DRM
    auto* display = lv_linux_drm_create();
    if (!display) return nullptr;
    if (lv_linux_drm_set_file(display, APP_DRM_DEVICE, APP_DRM_CONNECTOR_ID) != LV_RESULT_OK) {
        lv_display_delete(display);
        return nullptr;
    }
    platform::init_key_input(display);
    return display;
#else
    auto* display = lv_linux_fbdev_create();
    if (!display) return nullptr;
    if (lv_linux_fbdev_set_file(display, APP_FRAMEBUFFER_DEVICE) != LV_RESULT_OK) {
        lv_display_delete(display);
        return nullptr;
    }
    platform::init_key_input(display);
    return display;
#endif
}
#endif

} // namespace

int Application::run()
{
    logger::Logger::init();
    logger::Logger::set_tag("sigil");

    lv_init();

    AssetManager assets;
    viewmodel::BaseViewModel view_model;
    const std::string user_config_path = writable_config_path();
    std::string loaded_config_path = APP_CONFIG_FILE;
    if (user_config_path != APP_CONFIG_FILE) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(user_config_path, ec)) {
            loaded_config_path = user_config_path;
        }
    }

    ApplicationConfig config;
    std::string config_error;
    if (load_application_config(loaded_config_path, config, config_error)) {
        if (std::getenv("SIGIL_UI_AUTOTEST")) {
            config.cap_profile   = model::CapProfile::Auto;
            config.frequency_khz = 433920;
            config.tx_power_dbm  = -10;
            config.dark_mode     = true;
        }
#if !USE_DESKTOP
        // Detect Cap before initializing SPI0 LCD so panel refresh traffic never corrupts probing.
        if (config.cap_profile == model::CapProfile::Auto) {
            sigil::CapHw cap_hw;
            sigil::CapDetection detection;
            std::string cap_error;
            if (sigil::detectCap(cap_hw, detection, cap_error)) {
                const auto resolved = (detection.type == sigil::CapType::Cc1101Nfc)
                                          ? model::CapProfile::Cc1101Nfc
                                          : model::CapProfile::DualRadio;
                config.cap_profile = resolved;
                LOG_INFO("pre-display cap detect: {} / {}",
                         sigil::capTypeName(detection.type), detection.detail);
            } else {
                LOG_WARN("pre-display cap detect failed: {}", cap_error);
            }
        }
#endif
        view_model.set_dark_mode(config.dark_mode);
        view_model.set_cap_profile(config.cap_profile);
        view_model.set_radio_config(config.frequency_khz, config.tx_power_dbm);
    }

#if USE_DESKTOP
    DesktopSimulatorFrame simulator_frame(assets);
    auto* display = simulator_frame.display();
#else
    auto* display = init_device_display();
#endif
    if (!display) {
        LOG_ERROR("failed to initialize display");
        return 1;
    }

    auto* standard_font = assets.load_standard_font(14);
    view::apply_lvgl_theme(display,
                           view_model.is_dark_mode(),
                           standard_font ? standard_font : LV_FONT_DEFAULT);

#if USE_DESKTOP
    simulator_frame.bind_dark_mode(view_model.dark_mode_subject());
#endif

    ScreenManager screen_manager(view_model, assets);
    screen_manager.start();
    ShortcutController shortcuts(view_model, assets);
    if (view_model.cap_profile() == model::CapProfile::Auto) {
        view_model.detect_cap();
    }

    DarkModePersistence dark_mode_persistence{ user_config_path, view_model.is_dark_mode() };
    auto* dark_mode_observer = lv_subject_add_observer(view_model.dark_mode_subject(),
                                                        persist_dark_mode_observer,
                                                        &dark_mode_persistence);

    bool running = true;
#if USE_DESKTOP
    std::unique_ptr<DesktopAutoTest> auto_test;
    if (std::getenv("SIGIL_UI_AUTOTEST")) {
        auto_test = std::make_unique<DesktopAutoTest>(view_model, running);
    }
#endif
    auto* quit_observer = lv_subject_add_observer(view_model.quit_requested_subject(),
                                                  quit_requested_observer,
                                                  &running);

    while (running
#if USE_DESKTOP
           && simulator_frame.process_events()
#endif
    ) {
        {
            app::display::RenderLock render_lock;
            lv_timer_handler();
            app::display::frame_counter().fetch_add(1, std::memory_order_relaxed);
        }
        if (app::display::take_full_refresh()) {
            app::display::RenderLock render_lock;
            lv_obj_invalidate(lv_screen_active());
            lv_refr_now(nullptr);
        }
        lv_delay_ms(5);
    }

    if (quit_observer) lv_observer_remove(quit_observer);
    if (dark_mode_observer) lv_observer_remove(dark_mode_observer);

    config.dark_mode     = view_model.is_dark_mode();
    config.frequency_khz = view_model.frequency_khz();
    config.tx_power_dbm  = view_model.tx_power_dbm();
    config.cap_profile   = view_model.cap_profile();
    (void)save_application_config(user_config_path, config, config_error);
    return 0;
}

} // namespace app
