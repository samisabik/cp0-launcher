/*
 * SPDX-License-Identifier: MIT
 */

#pragma once
#include "../launcher_ui_app_page.hpp"
#include "../model/survey_model.hpp"
#include "../spectrum_scanner.hpp"
#include "cp0_theme.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// ============================================================
//  Survey  UISurveyPage
//  Band activity logger: the CC1101 sweeps one band while a GPS receiver on
//  the Grove port reports positions. About once a second the strongest
//  reading of every bin since the last row goes into a CSV file in ~/survey
//  with the position, ready to be drawn as a heat map.
//
//  The page opens on the band menu. The radio only reads RSSI here, with
//  GDO0 high impedance, because that pin shares a header line with the
//  UART the GPS receiver talks on.
//
//  Keys:
//    band menu      UP / DOWN or 1..3 pick, ENTER starts sweeping
//    ENTER / SPACE  start a log, or stop and save the running one
//    TAB            band menu (while no log is running)
//    ESC            stop the log and go home
// ============================================================
class UISurveyPage : public AppPage
{
public:
    UISurveyPage();
    ~UISurveyPage() override;

private:
    static constexpr int kInfoRows = 3;
    static constexpr int kBandCount = static_cast<int>(spectrum::kBands.size());
    static constexpr int kPlotX = 8;
    static constexpr int kPlotY = 65;
    static constexpr int kPlotW = 304;
    static constexpr int kPlotH = 34;

    enum class Radio { Opening, Ready, Failed };

    // Worker side. The worker owns the radio and sweeps the chosen band; the
    // LVGL thread collects the window under the mutex.
    Cc1101 radio_;
    std::thread worker_;
    std::atomic<bool> stop_{false};
    std::atomic<int> radio_state_{static_cast<int>(Radio::Opening)};
    std::atomic<int> band_{-1};
    std::mutex mutex_;
    survey::Window window_;
    survey::Bins latest_{};
    uint32_t sweep_count_ = 0;
    std::string radio_error_;

    int gps_fd_ = -1;
    gps::Parser parser_;
    gps::Fix fix_;
    bool have_report_ = false;
    uint32_t last_data_ms_ = 0;
    uint32_t last_open_ms_ = 0;

    survey::Window shown_;
    survey::Summary summary_;
    survey::Bins live_{};
    uint32_t last_row_ms_ = 0;
    uint32_t rate_start_ms_ = 0;
    uint32_t rate_start_count_ = 0;
    float sweeps_per_second_ = 0;

    std::string dir_;
    std::FILE *log_ = nullptr;
    std::string log_file_;
    uint32_t log_started_ms_ = 0;
    uint32_t log_flushed_ms_ = 0;
    long log_rows_ = 0;
    std::string message_;

    bool menu_open_ = true;
    int menu_selection_ = 1;

    std::vector<uint16_t> pixels_;
    lv_obj_t *status_ = nullptr;
    cp0::ui::Readout peak_;
    cp0::ui::Readout active_;
    cp0::ui::Readout sats_;
    lv_obj_t *canvas_ = nullptr;
    std::array<lv_obj_t *, kInfoRows> info_{};
    lv_obj_t *menu_ = nullptr;
    std::array<lv_obj_t *, kBandCount> menu_rows_{};
    std::array<lv_obj_t *, kBandCount> menu_names_{};
    lv_obj_t *footer_ = nullptr;
    lv_timer_t *timer_ = nullptr;

    void create_ui();
    void worker_loop();
    void choose_band(int index);
    void open_port();
    void close_port();
    void read_port();
    bool receiving() const;
    void collect(bool on_fix);
    void start_log();
    void stop_log(const char *reason);
    void draw_plot();
    void render();
    void on_timer();
    void handle_key(uint32_t key);
    void handle_menu_key(uint32_t key);

    static void timer_cb(lv_timer_t *timer) noexcept;
    static void event_cb(lv_event_t *event) noexcept;
};
