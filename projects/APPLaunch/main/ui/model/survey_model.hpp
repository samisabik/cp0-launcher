/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "gps_model.hpp"
#include "spectrum_model.hpp"

#include <array>
#include <cstdint>
#include <string>

// Logic of the Survey page: CC1101 band sweeps collected between two GPS
// position reports, reduced to one CSV row per position.
namespace survey {

// A bin counts as active when its strongest reading stands this far above the
// floor of the same window.
constexpr int kActiveMarginDb = 10;

using Bins = std::array<int8_t, spectrum::kBins>;

// Strongest reading of every bin over the sweeps since the last reset.
class Window
{
public:
    Window() { reset(); }

    void add(const int8_t *dbm);
    void reset();
    int sweeps() const { return sweeps_; }
    const Bins &max_hold() const { return max_; }

private:
    int sweeps_ = 0;
    Bins max_{};
};

struct Summary {
    int sweeps = 0;
    int peak_dbm = spectrum::kMinDbm;
    uint32_t peak_hz = 0;
    // Median of the window's bins: the level of the quiet part of the band.
    int floor_dbm = spectrum::kMinDbm;
    int active_bins = 0;
};

Summary summarize(const spectrum::Band &band, const Window &window);

// The columns of a GPS log, then the summary, then one column per bin named
// by its frequency in MHz. Ends in a newline.
std::string csv_header(const spectrum::Band &band);
std::string csv_row(const gps::Fix &fix, const Summary &summary, const Window &window);

// "20261128-101500-433.csv"
std::string log_name(const spectrum::Band &band, int year, int month, int day, int hour, int minute, int second);

// "433.05 - 434.79"
std::string band_range(const spectrum::Band &band);

} // namespace survey
