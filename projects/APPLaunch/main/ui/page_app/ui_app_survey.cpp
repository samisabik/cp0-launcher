/*
 * SPDX-License-Identifier: MIT
 */

#define APP_PAGE_IMPLEMENTATION_UNIT
#include "ui_app_survey.hpp"

#include "../app_support.hpp"
#include "cp0_lvgl_app.h"
#include "cp0_theme.hpp"
#include "input_keys.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <ctime>
#include <fcntl.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

namespace {

namespace theme = cp0::theme;

// The primary UART on the 40-pin header, which the Grove port shares.
constexpr const char *kPort = "/dev/serial0";
constexpr const char *kGrovePower = "/sys/class/leds/grove_5v_out/brightness";
// 0 routes the Grove port to the UART, 1 to the I2C bus.
constexpr const char *kGroveFunction = "/sys/class/leds/grove_fun/brightness";
constexpr const char *kBandConfigKey = "survey_band";

constexpr uint32_t kRefreshMs = 50;
constexpr uint32_t kSilentMs = 2500;
constexpr uint32_t kRetryMs = 3000;
constexpr uint32_t kFlushMs = 1000;
// One row per window. A receiver reporting faster than this still gets one
// row per window, so every row holds several sweeps.
constexpr uint32_t kRowMs = 900;
// Without position reports the window is still collected for the display.
constexpr uint32_t kIdleWindowMs = 1500;

void write_text(const char *path, const char *text)
{
    if (std::FILE *file = std::fopen(path, "w")) {
        std::fputs(text, file);
        std::fclose(file);
    }
}

std::string fixed(double value, int decimals)
{
    char text[32];
    std::snprintf(text, sizeof(text), "%.*f", decimals, value);
    return text;
}

std::string elapsed(uint32_t seconds)
{
    char text[24];
    std::snprintf(text, sizeof(text), "%u:%02u", static_cast<unsigned>(seconds / 60),
                  static_cast<unsigned>(seconds % 60));
    return text;
}

int config_int(const char *key, int fallback)
{
    int value = fallback;
    cp0_signal_config_api({"GetInt", key, std::to_string(fallback)}, [&](int code, std::string data) {
        if (code == 0) value = std::atoi(data.c_str());
    });
    return value;
}

void set_config_int(const char *key, int value)
{
    cp0_signal_config_api({"SetInt", key, std::to_string(value)}, nullptr);
    cp0_signal_config_api({"Save"}, nullptr);
}

void set_visible(lv_obj_t *obj, bool on)
{
    if (!obj || lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN) == !on) return;
    if (on)
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
}

} // namespace

UISurveyPage::UISurveyPage() : AppPage()
{
    set_page_title("Survey");
    reclaim_top_bar();
    dir_ = app_support::home_dir() + "/survey";
    mkdir(dir_.c_str(), 0755);
    const int saved = config_int(kBandConfigKey, menu_selection_);
    if (saved >= 0 && saved < kBandCount) menu_selection_ = saved;
    live_.fill(static_cast<int8_t>(spectrum::kMinDbm));
    latest_ = live_;
    pixels_.assign(static_cast<std::size_t>(kPlotW) * kPlotH, app_support::rgb565(theme::kPanel));

    write_text(kGroveFunction, "0");
    write_text(kGrovePower, "1");
    open_port();
    create_ui();
    render();
    rate_start_ms_ = last_row_ms_ = lv_tick_get();
    worker_ = std::thread([this] { worker_loop(); });
    timer_ = lv_timer_create(timer_cb, kRefreshMs, this);
    if (root_screen_)
        lv_obj_add_event_cb(root_screen_, event_cb, static_cast<lv_event_code_t>(LV_EVENT_KEYBOARD), this);
}

UISurveyPage::~UISurveyPage()
{
    if (timer_) lv_timer_delete(timer_);
    timer_ = nullptr;
    if (root_screen_) lv_obj_remove_event_cb_with_user_data(root_screen_, event_cb, this);
    stop_ = true;
    if (worker_.joinable()) worker_.join();
    radio_.close();
    try {
        stop_log(nullptr);
    } catch (...) {
    }
    close_port();
}

void UISurveyPage::create_ui()
{
    if (!ui_APP_Container) return;
    cp0::ui::paint_background(ui_APP_Container);
    const cp0::ui::TitleRow title = cp0::ui::title_row(ui_APP_Container, "survey");
    status_ = title.status;

    peak_ = cp0::ui::readout(ui_APP_Container, 4, 19, 102, 40, "peak");
    active_ = cp0::ui::readout(ui_APP_Container, 110, 19, 102, 40, "active");
    sats_ = cp0::ui::readout(ui_APP_Container, 216, 19, 100, 40, "sats");

    cp0::ui::panel(ui_APP_Container, 4, 62, 312, 40);
    canvas_ = lv_canvas_create(ui_APP_Container);
    if (canvas_) {
        lv_canvas_set_buffer(canvas_, pixels_.data(), kPlotW, kPlotH, LV_COLOR_FORMAT_RGB565);
        lv_obj_set_pos(canvas_, kPlotX, kPlotY);
    }

    cp0::ui::panel(ui_APP_Container, 4, 105, 312, 46);
    for (int i = 0; i < kInfoRows; ++i) {
        info_[i] = cp0::ui::label(ui_APP_Container, 9, 108 + i * 13, theme::kIdle);
        if (!info_[i]) continue;
        lv_obj_set_width(info_[i], 302);
        lv_label_set_long_mode(info_[i], LV_LABEL_LONG_CLIP);
    }

    menu_ = cp0::ui::panel(ui_APP_Container, 4, 19, 312, 132).box;
    if (menu_) {
        cp0::ui::set_text(cp0::ui::label(menu_, 8, 4, theme::kDim), "band to survey  MHz", theme::kDim);
        for (int i = 0; i < kBandCount; ++i) {
            menu_rows_[i] = cp0::ui::box(menu_, 6, 24 + i * 20, 300, 15, theme::kSelect);
            if (!menu_rows_[i]) continue;
            const spectrum::Band &band = spectrum::kBands[static_cast<std::size_t>(i)];
            menu_names_[i] = cp0::ui::label(menu_rows_[i], 4, 2, theme::kText);
            if (menu_names_[i])
                lv_label_set_text(menu_names_[i], (std::to_string(i + 1) + "  " + band.label).c_str());
            lv_obj_t *range = cp0::ui::label(menu_rows_[i], 96, 2, theme::kIdle);
            if (!range) continue;
            lv_obj_set_width(range, 200);
            lv_obj_set_style_text_align(range, LV_TEXT_ALIGN_RIGHT, 0);
            lv_label_set_text(range, survey::band_range(band).c_str());
        }
        cp0::ui::set_text(cp0::ui::label(menu_, 8, 98, theme::kIdle), "fit the antenna that matches the band",
                          theme::kIdle);
        cp0::ui::set_text(cp0::ui::label(menu_, 8, 112, theme::kIdle), "the gps receiver goes on the grove port",
                          theme::kIdle);
    }

    footer_ = cp0::ui::footer(ui_APP_Container);
}

void UISurveyPage::worker_loop()
{
    std::string error;
    if (!radio_.open(error)) {
        radio_.close();
        std::lock_guard<std::mutex> lock(mutex_);
        radio_error_ = error.empty() ? "CC1101 setup failed" : error;
        radio_state_ = static_cast<int>(Radio::Failed);
        return;
    }
    radio_state_ = static_cast<int>(Radio::Ready);

    int8_t dbm[spectrum::kBins];
    while (!stop_) {
        const int band = band_;
        if (band < 0) {
            usleep(20000);
            continue;
        }
        if (!radio_.sweep(spectrum::kBands[static_cast<std::size_t>(band)], dbm)) {
            usleep(100000);
            continue;
        }
        // A sweep of the previous band is dropped.
        std::lock_guard<std::mutex> lock(mutex_);
        if (band_ != band) continue;
        window_.add(dbm);
        std::copy(dbm, dbm + spectrum::kBins, latest_.begin());
        ++sweep_count_;
    }
    radio_.close();
}

void UISurveyPage::choose_band(int index)
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        band_ = index;
        window_.reset();
        latest_.fill(static_cast<int8_t>(spectrum::kMinDbm));
    }
    live_.fill(static_cast<int8_t>(spectrum::kMinDbm));
    shown_.reset();
    summary_ = {};
    sweeps_per_second_ = 0;
    last_row_ms_ = lv_tick_get();
    menu_selection_ = index;
    menu_open_ = false;
    message_.clear();
    set_config_int(kBandConfigKey, index);
}

void UISurveyPage::open_port()
{
    last_open_ms_ = lv_tick_get();
    gps_fd_ = open(kPort, O_RDONLY | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (gps_fd_ < 0) return;
    termios tty{};
    if (tcgetattr(gps_fd_, &tty) != 0) {
        close_port();
        return;
    }
    cfmakeraw(&tty);
    cfsetispeed(&tty, B115200);
    cfsetospeed(&tty, B115200);
    tty.c_cflag |= CLOCAL | CREAD;
    tty.c_cflag &= ~static_cast<tcflag_t>(CRTSCTS);
    if (tcsetattr(gps_fd_, TCSANOW, &tty) != 0) {
        close_port();
        return;
    }
    tcflush(gps_fd_, TCIFLUSH);
}

void UISurveyPage::close_port()
{
    if (gps_fd_ < 0) return;
    close(gps_fd_);
    gps_fd_ = -1;
}

void UISurveyPage::read_port()
{
    if (gps_fd_ < 0) return;
    char buffer[2048];
    while (true) {
        const ssize_t count = read(gps_fd_, buffer, sizeof(buffer));
        if (count > 0) {
            last_data_ms_ = lv_tick_get();
            for (const gps::Fix &fix : parser_.feed(buffer, static_cast<std::size_t>(count))) {
                fix_ = fix;
                have_report_ = true;
                if (lv_tick_get() - last_row_ms_ >= kRowMs) collect(true);
            }
            continue;
        }
        if (count < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) close_port();
        return;
    }
}

bool UISurveyPage::receiving() const
{
    return gps_fd_ >= 0 && have_report_ && lv_tick_get() - last_data_ms_ < kSilentMs;
}

// Closes the window: its bins become the displayed hold and, with a position
// and a running log, one row of the file.
void UISurveyPage::collect(bool on_fix)
{
    const int band = band_;
    if (band < 0) return;
    last_row_ms_ = lv_tick_get();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        shown_ = window_;
        window_.reset();
    }
    const spectrum::Band &span = spectrum::kBands[static_cast<std::size_t>(band)];
    summary_ = survey::summarize(span, shown_);
    if (!on_fix || !log_ || !fix_.valid || summary_.sweeps == 0) return;
    if (std::fputs(survey::csv_row(fix_, summary_, shown_).c_str(), log_) < 0) {
        stop_log("write failed");
        return;
    }
    ++log_rows_;
}

void UISurveyPage::start_log()
{
    const int band = band_;
    if (log_ || band < 0) return;
    if (static_cast<Radio>(radio_state_.load()) != Radio::Ready) {
        message_ = "no radio to log from";
        return;
    }
    const spectrum::Band &span = spectrum::kBands[static_cast<std::size_t>(band)];
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    log_file_ = survey::log_name(span, local.tm_year + 1900, local.tm_mon + 1, local.tm_mday, local.tm_hour,
                                 local.tm_min, local.tm_sec);
    log_ = std::fopen((dir_ + "/" + log_file_).c_str(), "w");
    if (!log_) {
        message_ = "cannot write in ~/survey";
        return;
    }
    std::fputs(survey::csv_header(span).c_str(), log_);
    log_rows_ = 0;
    log_started_ms_ = log_flushed_ms_ = lv_tick_get();
    message_.clear();
}

void UISurveyPage::stop_log(const char *reason)
{
    if (!log_) return;
    const bool saved = std::fclose(log_) == 0;
    log_ = nullptr;
    if (reason)
        message_ = std::string(reason) + ", " + std::to_string(log_rows_) + " rows in " + log_file_;
    else if (saved)
        message_ = "saved " + log_file_ + "  " + std::to_string(log_rows_) + " rows";
    else
        message_ = "could not save " + log_file_;
}

// The latest sweep as a filled trace, with the hold of the last window as a
// line above it.
void UISurveyPage::draw_plot()
{
    if (!canvas_) return;
    const uint16_t bg = app_support::rgb565(theme::kPanel);
    const uint16_t fill = app_support::rgb565(theme::kFill);
    const uint16_t line = app_support::rgb565(theme::kAccent);
    const uint16_t hold = app_support::rgb565(theme::kText);
    auto y_for = [](int dbm) {
        const int clamped = std::clamp(dbm, spectrum::kMinDbm, spectrum::kMaxDbm);
        return (kPlotH - 1) -
               (clamped - spectrum::kMinDbm) * (kPlotH - 1) / (spectrum::kMaxDbm - spectrum::kMinDbm);
    };
    std::fill(pixels_.begin(), pixels_.end(), bg);
    const bool held = shown_.sweeps() > 0;
    for (int x = 0; x < kPlotW; ++x) {
        const std::size_t bin = static_cast<std::size_t>(x * spectrum::kBins / kPlotW);
        const int y = y_for(live_[bin]);
        pixels_[static_cast<std::size_t>(y) * kPlotW + x] = line;
        for (int below = y + 1; below < kPlotH; ++below) pixels_[static_cast<std::size_t>(below) * kPlotW + x] = fill;
        if (!held) continue;
        const int top = y_for(shown_.max_hold()[bin]);
        if (top < y) pixels_[static_cast<std::size_t>(top) * kPlotW + x] = hold;
    }
    lv_obj_invalidate(canvas_);
}

void UISurveyPage::render()
{
    const Radio radio = static_cast<Radio>(radio_state_.load());
    const int band = band_;
    const bool chosen = band >= 0;
    const bool live = receiving();
    const bool fixed_position = live && fix_.valid;
    const bool measured = chosen && radio == Radio::Ready && summary_.sweeps > 0;
    const std::string label = chosen ? spectrum::kBands[static_cast<std::size_t>(band)].label : "";

    if (radio == Radio::Failed)
        cp0::ui::set_text(status_, "no radio", theme::kDanger);
    else if (!chosen)
        cp0::ui::set_text(status_, "pick a band", theme::kIdle);
    else if (log_)
        cp0::ui::set_text(status_, (label + "  rec").c_str(), theme::kDanger);
    else if (!live)
        cp0::ui::set_text(status_, (label + "  no gps").c_str(), theme::kDanger);
    else if (fix_.valid)
        cp0::ui::set_text(status_, (label + "  fix").c_str(), theme::kAccent);
    else
        cp0::ui::set_text(status_, (label + "  no fix").c_str(), theme::kWarn);

    if (measured) {
        const std::string peak_caption = "peak  " + spectrum::format_mhz(summary_.peak_hz);
        if (peak_.label) cp0::ui::set_text(peak_.label, peak_caption.c_str(), theme::kDim);
        cp0::ui::set_readout(peak_, std::to_string(summary_.peak_dbm), "dBm");
        const std::string active_caption = "active  floor " + std::to_string(summary_.floor_dbm);
        if (active_.label) cp0::ui::set_text(active_.label, active_caption.c_str(), theme::kDim);
        cp0::ui::set_readout(active_, std::to_string(summary_.active_bins), "bins",
                             summary_.active_bins > 0 ? theme::kAccent : theme::kText);
    } else {
        if (peak_.label) cp0::ui::set_text(peak_.label, "peak", theme::kDim);
        cp0::ui::set_readout(peak_, "--", "dBm", theme::kDim);
        if (active_.label) cp0::ui::set_text(active_.label, "active", theme::kDim);
        cp0::ui::set_readout(active_, "--", "bins", theme::kDim);
    }
    if (fixed_position)
        cp0::ui::set_readout(sats_, std::to_string(fix_.sats), "hdop " + fixed(fix_.hdop, 1));
    else
        cp0::ui::set_readout(sats_, live ? std::to_string(parser_.in_view()) : "--", "in view", theme::kDim);

    const std::string rate = fixed(sweeps_per_second_, 1) + " sweeps/s";
    if (radio == Radio::Failed) {
        std::string error;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            error = radio_error_;
        }
        cp0::ui::set_text(info_[0], cp0::ui::lower(error).c_str(), theme::kDanger);
    } else if (gps_fd_ < 0) {
        cp0::ui::set_text(info_[0], "cannot open /dev/serial0", theme::kDanger);
    } else if (!live) {
        cp0::ui::set_text(info_[0], ("waiting for the gps receiver  " + rate).c_str(), theme::kIdle);
    } else if (!fix_.valid) {
        cp0::ui::set_text(info_[0], ("waiting for a position  " + rate).c_str(), theme::kWarn);
    } else {
        const std::string line = fixed(fix_.lat, 6) + "  " + fixed(fix_.lon, 6) + "  " + rate;
        cp0::ui::set_text(info_[0], line.c_str(), theme::kText);
    }

    if (log_) {
        cp0::ui::set_text(info_[1], ("log " + log_file_).c_str(), theme::kAccent);
        const std::string count = std::to_string(log_rows_) + " rows  " +
                                  elapsed((lv_tick_get() - log_started_ms_) / 1000) +
                                  (fixed_position ? "" : "  waiting for a fix");
        cp0::ui::set_text(info_[2], count.c_str(), fixed_position ? theme::kText : theme::kWarn);
    } else {
        cp0::ui::set_text(info_[1], "logs are csv files in ~/survey", theme::kIdle);
        cp0::ui::set_text(info_[2], message_.c_str(), theme::kText);
    }

    set_visible(menu_, menu_open_);
    if (menu_open_) {
        for (int i = 0; i < kBandCount; ++i) {
            if (!menu_rows_[i]) continue;
            const bool on = i == menu_selection_;
            const lv_opa_t opa = on ? LV_OPA_COVER : LV_OPA_TRANSP;
            if (lv_obj_get_style_bg_opa(menu_rows_[i], LV_PART_MAIN) != opa)
                lv_obj_set_style_bg_opa(menu_rows_[i], opa, 0);
            cp0::ui::set_text_color(menu_names_[i], on ? theme::kAccent : theme::kText);
        }
        cp0::ui::set_footer(footer_, {{"up dn", "pick"}, {"enter", "survey"}, {"esc", chosen ? "back" : "home"}});
    } else if (log_) {
        cp0::ui::set_footer(footer_, {{"enter", "stop and save"}});
    } else {
        cp0::ui::set_footer(footer_, {{"enter", "start log"}, {"tab", "band"}});
    }
}

void UISurveyPage::on_timer()
{
    const uint32_t now = lv_tick_get();
    if (gps_fd_ < 0 && now - last_open_ms_ > kRetryMs) open_port();
    read_port();
    if (now - last_row_ms_ >= kIdleWindowMs) collect(false);

    uint32_t count = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        live_ = latest_;
        count = sweep_count_;
    }
    if (now - rate_start_ms_ >= 1000) {
        sweeps_per_second_ =
            static_cast<float>(count - rate_start_count_) * 1000.0f / static_cast<float>(now - rate_start_ms_);
        rate_start_count_ = count;
        rate_start_ms_ = now;
    }
    if (log_ && now - log_flushed_ms_ >= kFlushMs) {
        log_flushed_ms_ = now;
        if (std::fflush(log_) != 0) stop_log("write failed");
    }
    render();
    if (!menu_open_) draw_plot();
}

void UISurveyPage::timer_cb(lv_timer_t *timer) noexcept
{
    auto *page = static_cast<UISurveyPage *>(lv_timer_get_user_data(timer));
    if (!page) return;
    try {
        page->on_timer();
    } catch (...) {
    }
}

void UISurveyPage::event_cb(lv_event_t *event) noexcept
{
    auto *page = static_cast<UISurveyPage *>(lv_event_get_user_data(event));
    if (!page || !launcher_ui::events::is_key_pressed(event)) return;
    const struct key_item *item = launcher_ui::events::keyboard_item(event);
    if (!item || item->key_state == KBD_KEY_REPEATED) return;
    const uint32_t key = item->semantic_key ? item->semantic_key : item->key_code;
    try {
        if (page->menu_open_)
            page->handle_menu_key(key);
        else
            page->handle_key(key);
    } catch (...) {
    }
}

void UISurveyPage::handle_menu_key(uint32_t key)
{
    const bool chosen = band_ >= 0;
    if (key == KEY_ESC && !chosen) {
        if (navigate_home) navigate_home();
        return;
    }
    if (key == KEY_ESC || key == KEY_TAB) {
        if (chosen) menu_open_ = false;
    } else if (key == KEY_ENTER || key == KEY_KPENTER) {
        choose_band(menu_selection_);
    } else if (key == KEY_UP || key == KEY_DOWN) {
        menu_selection_ = (menu_selection_ + (key == KEY_DOWN ? 1 : kBandCount - 1)) % kBandCount;
    } else if (key >= KEY_1 && key < KEY_1 + static_cast<uint32_t>(kBandCount)) {
        choose_band(static_cast<int>(key - KEY_1));
    } else {
        return;
    }
    render();
}

void UISurveyPage::handle_key(uint32_t key)
{
    switch (key) {
    case KEY_ESC:
        stop_log(nullptr);
        if (navigate_home) navigate_home();
        return;
    case KEY_ENTER:
    case KEY_KPENTER:
    case KEY_SPACE:
        if (log_)
            stop_log(nullptr);
        else
            start_log();
        break;
    case KEY_TAB:
        if (log_) return;
        menu_open_ = true;
        break;
    default:
        return;
    }
    render();
}
