/*
 * SPDX-License-Identifier: MIT
 */

#include "survey_model.hpp"

#include <algorithm>
#include <cstdio>

namespace survey {

void Window::add(const int8_t *dbm)
{
    for (int bin = 0; bin < spectrum::kBins; ++bin) max_[bin] = std::max(max_[bin], dbm[bin]);
    ++sweeps_;
}

void Window::reset()
{
    sweeps_ = 0;
    max_.fill(static_cast<int8_t>(spectrum::kMinDbm));
}

Summary summarize(const spectrum::Band &band, const Window &window)
{
    Summary summary;
    summary.sweeps = window.sweeps();
    if (summary.sweeps == 0) return summary;
    const Bins &bins = window.max_hold();
    const auto peak = std::max_element(bins.begin(), bins.end());
    summary.peak_dbm = *peak;
    summary.peak_hz = spectrum::bin_frequency(band, static_cast<int>(peak - bins.begin()));
    Bins sorted = bins;
    std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
    summary.floor_dbm = sorted[sorted.size() / 2];
    summary.active_bins = static_cast<int>(std::count_if(
        bins.begin(), bins.end(), [&](int8_t dbm) { return dbm >= summary.floor_dbm + kActiveMarginDb; }));
    return summary;
}

std::string csv_header(const spectrum::Band &band)
{
    std::string header = gps::kCsvHeader;
    header.pop_back();
    header += ",sweeps,peak_dbm,peak_mhz,floor_dbm,active_bins";
    for (int bin = 0; bin < spectrum::kBins; ++bin)
        header += "," + spectrum::format_mhz(spectrum::bin_frequency(band, bin));
    return header + "\n";
}

std::string csv_row(const gps::Fix &fix, const Summary &summary, const Window &window)
{
    std::string row = gps::csv_row(fix);
    row.pop_back();
    row += "," + std::to_string(summary.sweeps) + "," + std::to_string(summary.peak_dbm) + "," +
           spectrum::format_mhz(summary.peak_hz) + "," + std::to_string(summary.floor_dbm) + "," +
           std::to_string(summary.active_bins);
    for (int8_t dbm : window.max_hold()) row += "," + std::to_string(dbm);
    return row + "\n";
}

std::string log_name(const spectrum::Band &band, int year, int month, int day, int hour, int minute, int second)
{
    char text[80];
    std::snprintf(text, sizeof(text), "%04d%02d%02d-%02d%02d%02d-%s.csv", year, month, day, hour, minute, second,
                  band.label);
    return text;
}

std::string band_range(const spectrum::Band &band)
{
    char text[40];
    std::snprintf(text, sizeof(text), "%.2f - %.2f", band.start_hz / 1e6, band.stop_hz / 1e6);
    return text;
}

} // namespace survey
