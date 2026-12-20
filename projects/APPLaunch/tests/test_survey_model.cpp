/*
 * SPDX-License-Identifier: MIT
 */

#include "../main/ui/model/survey_model.hpp"

#include <algorithm>
#include <cassert>
#include <string>

namespace {

const spectrum::Band &kBand = spectrum::kBands[1];

survey::Bins flat(int dbm)
{
    survey::Bins bins;
    bins.fill(static_cast<int8_t>(dbm));
    return bins;
}

std::size_t columns(const std::string &line)
{
    return static_cast<std::size_t>(std::count(line.begin(), line.end(), ',')) + 1;
}

void window_holds_the_strongest_reading()
{
    survey::Window window;
    assert(window.sweeps() == 0);
    survey::Bins first = flat(-100);
    first[10] = -60;
    survey::Bins second = flat(-102);
    second[20] = -70;
    window.add(first.data());
    window.add(second.data());
    assert(window.sweeps() == 2);
    assert(window.max_hold()[0] == -100);
    assert(window.max_hold()[10] == -60);
    assert(window.max_hold()[20] == -70);
    window.reset();
    assert(window.sweeps() == 0);
    assert(window.max_hold()[10] == spectrum::kMinDbm);
}

void summary_of_an_empty_window()
{
    const survey::Summary summary = survey::summarize(kBand, survey::Window());
    assert(summary.sweeps == 0);
    assert(summary.active_bins == 0);
    assert(summary.peak_hz == 0);
}

void summary_finds_peak_floor_and_active_bins()
{
    survey::Window window;
    survey::Bins bins = flat(-98);
    bins[0] = -50;
    bins[80] = -88;
    bins[81] = -89;
    window.add(bins.data());
    const survey::Summary summary = survey::summarize(kBand, window);
    assert(summary.sweeps == 1);
    assert(summary.peak_dbm == -50);
    assert(summary.peak_hz == kBand.start_hz);
    assert(summary.floor_dbm == -98);
    // -88 is exactly the margin above the floor; -89 is one short of it.
    assert(summary.active_bins == 2);
}

void csv_is_a_gps_log_with_more_columns()
{
    const std::string header = survey::csv_header(kBand);
    assert(header.rfind("utc,lat,lon,", 0) == 0);
    assert(header.find(",quality,sweeps,peak_dbm,peak_mhz,floor_dbm,active_bins,433.050,") != std::string::npos);
    assert(header.size() > 9 && header.compare(header.size() - 9, 9, ",434.790\n") == 0);

    gps::Fix fix;
    fix.valid = true;
    fix.date = "2026-11-28";
    fix.time = "10:15:00.00";
    fix.lat = 46.5;
    fix.lon = 6.6;
    fix.sats = 9;
    fix.hdop = 1.1;
    fix.quality = 1;
    survey::Window window;
    survey::Bins bins = flat(-98);
    bins[159] = -61;
    window.add(bins.data());
    window.add(bins.data());
    const std::string row = survey::csv_row(fix, survey::summarize(kBand, window), window);
    assert(columns(row) == columns(header));
    assert(row.rfind("2026-11-28T10:15:00.00Z,46.5000000,6.6000000,", 0) == 0);
    assert(row.find(",2,-61,434.790,-98,1,-98,") != std::string::npos);
    assert(row.size() > 9 && row.compare(row.size() - 9, 9, ",-98,-61\n") == 0);
}

void names()
{
    assert(survey::log_name(kBand, 2026, 11, 28, 10, 15, 0) == "20261128-101500-433.csv");
    assert(survey::band_range(kBand) == "433.05 - 434.79");
    assert(survey::band_range(spectrum::kBands[2]) == "863.00 - 870.00");
}

} // namespace

int main()
{
    window_holds_the_strongest_reading();
    summary_of_an_empty_window();
    summary_finds_peak_floor_and_active_bins();
    csv_is_a_gps_log_with_more_columns();
    names();
    return 0;
}
