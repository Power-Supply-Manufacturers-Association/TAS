// SPDX-License-Identifier: MIT
// EMI line-filter physics checks (FAS filter.json, PEAS `filter` discriminator).
//
// A FAS record is {"filter": {"signalLineFilter" | "powerLineFilter": {...}}}: the
// single family key is the discriminator (the SAS / TDAS pattern). The dispatcher
// turns that key into a FilterFamily ONCE (filter_family below) and switches on the
// enum; an unknown key, or more than one, is malformed and throws -- it never
// falls through to "no checks ran".
//
// signalLineFilter electrical: topology (pi|t|l|lc|feedthrough|array),
//   numberOfLines, capacitance (dimensionWithTolerance, F per line),
//   ratedVoltageDC [V], ratedCurrent [A per line], dcResistance
//   (dimensionWithTolerance, ohm), insulationResistance [ohm], cutOffFrequency
//   [Hz], attenuationPoints[].
// powerLineFilter electrical (provisional FAS field set): ratedVoltageAC,
//   ratedVoltageDC [V], lineFrequency (dimensionWithTolerance, Hz),
//   ratedCurrents[].current [A], insertionLossPoints[].
//
// The operating-temperature order (minimum <= maximum) is GEN_TEMP_ORDER in
// check_generic, which runs on every family before this file's checks.
//
// Field presence on the first import (141 Murata NFA/NFE/NFL/NFW LC filters,
// 2026-12-07): topology, numberOfLines, ratedCurrent, ratedVoltageDC on 100%;
// capacitance 68%; cutOffFrequency 56%; insulationResistance 89%.
#include "tas_validator/helpers.hpp"
#include "tas_validator/thresholds.hpp"
#include "tas_validator/validator.hpp"

#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace tas {

namespace {

enum class FilterTopology { Pi, T, L, Lc, Feedthrough, Array };

// The FAS signalLineFilter topology enum, parsed once. An unknown value is a
// malformed record (the schema would refuse it), never a silent "no topology".
std::optional<FilterTopology> topology_of(const json& elec) {
    auto s = string_at(elec, "topology", "electrical.topology");
    if (!s) return std::nullopt;
    if (*s == "pi") return FilterTopology::Pi;
    if (*s == "t") return FilterTopology::T;
    if (*s == "l") return FilterTopology::L;
    if (*s == "lc") return FilterTopology::Lc;
    if (*s == "feedthrough") return FilterTopology::Feedthrough;
    if (*s == "array") return FilterTopology::Array;
    throw MalformedField("electrical.topology '" + *s + "' is not a FAS signalLineFilter topology");
}

// Every printed end of a scalar-or-dimension field must be > 0.
void require_positive(const json& elec, const char* key, const Ctx& ctx,
                      std::vector<Finding>& out) {
    for (const auto& [end, v] : printed_ends(at(elec, key), std::string("electrical.") + key))
        if (v <= 0.0)
            emit(out, ctx, "FLT_POSITIVITY", Severity::Impossible, v, 0,
                 std::string("electrical.") + key + (end == "value" ? "" : "." + end) + " <= 0");
}

// minimum <= nominal <= maximum on a dimensionWithTolerance.
void require_ordered(const json& elec, const char* key, const Ctx& ctx,
                     std::vector<Finding>& out) {
    const json* d = at(elec, key);
    const std::string label = std::string("electrical.") + key;
    auto mn = band_end(d, "minimum", label);
    auto nom = band_end(d, "nominal", label);
    auto mx = band_end(d, "maximum", label);
    if (mn && mx && *mn > *mx)
        emit(out, ctx, "FLT_TOLERANCE_ORDER", Severity::Impossible, *mn, *mx,
             label + " minimum > maximum");
    else if (nom && ((mn && *nom < *mn) || (mx && *nom > *mx)))
        emit(out, ctx, "FLT_TOLERANCE_ORDER", Severity::Impossible, *nom, mn ? *mn : *mx,
             label + " nominal lies outside its own minimum..maximum");
}

// Rated voltage: positive, and below the unit-slip ceiling.
void check_voltage(const json& elec, const char* key, double sus_hi, double imp_hi,
                   const Ctx& ctx, std::vector<Finding>& out) {
    auto v = scalar_at(elec, {key});
    if (!v || *v <= 0.0) return;  // non-positive already reported by FLT_POSITIVITY
    if (*v > imp_hi)
        emit(out, ctx, "FLT_RATED_VOLTAGE", Severity::Impossible, *v, imp_hi,
             fmt(std::string("electrical.") + key + " beyond any line filter [V]", *v, imp_hi));
    else if (sus_hi > 0.0 && *v > sus_hi)
        emit(out, ctx, "FLT_RATED_VOLTAGE", Severity::Suspicious, *v, sus_hi,
             fmt(std::string("electrical.") + key + " high for a signal-line filter [V]", *v,
                 sus_hi));
}

void check_signal_line(const json& elec, const Ctx& ctx, std::vector<Finding>& out) {
    for (const char* k : {"capacitance", "ratedVoltageDC", "ratedCurrent", "cutOffFrequency"})
        require_positive(elec, k, ctx, out);
    require_ordered(elec, "capacitance", ctx, out);
    require_ordered(elec, "dcResistance", ctx, out);

    // CHECK: capacitance per line, every printed end.
    for (const auto& [end, c] : printed_ends(at(elec, "capacitance"), "electrical.capacitance")) {
        if (c <= 0.0) continue;
        if (c < thr::FLT_CAP_IMP_LO || c > thr::FLT_CAP_IMP_HI)
            emit(out, ctx, "FLT_CAPACITANCE_RANGE", Severity::Impossible, c,
                 c < thr::FLT_CAP_IMP_LO ? thr::FLT_CAP_IMP_LO : thr::FLT_CAP_IMP_HI,
                 fmt("electrical.capacitance." + end + " outside any line filter [F]", c));
        else if (c < thr::FLT_CAP_SUS_LO || c > thr::FLT_CAP_SUS_HI)
            emit(out, ctx, "FLT_CAPACITANCE_RANGE", Severity::Suspicious, c,
                 c < thr::FLT_CAP_SUS_LO ? thr::FLT_CAP_SUS_LO : thr::FLT_CAP_SUS_HI,
                 fmt("electrical.capacitance." + end + " outside typical 1 pF..100 uF [F]", c));
    }

    // CHECK: rated current per line.
    if (auto i = scalar_at(elec, {"ratedCurrent"}); i && *i > 0.0) {
        if (*i > thr::FLT_SIG_CURRENT_IMP_HI)
            emit(out, ctx, "FLT_RATED_CURRENT", Severity::Impossible, *i,
                 thr::FLT_SIG_CURRENT_IMP_HI,
                 fmt("electrical.ratedCurrent beyond any signal-line filter [A]", *i,
                     thr::FLT_SIG_CURRENT_IMP_HI));
        else if (*i > thr::FLT_SIG_CURRENT_SUS_HI)
            emit(out, ctx, "FLT_RATED_CURRENT", Severity::Suspicious, *i,
                 thr::FLT_SIG_CURRENT_SUS_HI,
                 fmt("electrical.ratedCurrent in the power-line class [A]", *i,
                     thr::FLT_SIG_CURRENT_SUS_HI));
    }

    check_voltage(elec, "ratedVoltageDC", thr::FLT_SIG_VOLTAGE_SUS_HI, thr::FLT_SIG_VOLTAGE_IMP_HI,
                  ctx, out);

    // CHECK: cut-off frequency.
    if (auto f = scalar_at(elec, {"cutOffFrequency"}); f && *f > 0.0) {
        if (*f < thr::FLT_CUTOFF_IMP_LO || *f > thr::FLT_CUTOFF_IMP_HI)
            emit(out, ctx, "FLT_CUTOFF_RANGE", Severity::Impossible, *f,
                 *f < thr::FLT_CUTOFF_IMP_LO ? thr::FLT_CUTOFF_IMP_LO : thr::FLT_CUTOFF_IMP_HI,
                 fmt("electrical.cutOffFrequency outside any EMI filter [Hz]", *f));
        else if (*f < thr::FLT_CUTOFF_SUS_LO || *f > thr::FLT_CUTOFF_SUS_HI)
            emit(out, ctx, "FLT_CUTOFF_RANGE", Severity::Suspicious, *f,
                 *f < thr::FLT_CUTOFF_SUS_LO ? thr::FLT_CUTOFF_SUS_LO : thr::FLT_CUTOFF_SUS_HI,
                 fmt("electrical.cutOffFrequency outside typical 10 kHz..20 GHz [Hz]", *f));
    }

    // CHECK: insulation resistance (a minimum, in ohm).
    if (auto ir = scalar_at(elec, {"insulationResistance"})) {
        if (*ir < 0.0)
            emit(out, ctx, "FLT_POSITIVITY", Severity::Impossible, *ir, 0,
                 "electrical.insulationResistance < 0");
        else if (*ir > thr::FLT_IR_IMP_HI)
            emit(out, ctx, "FLT_INSULATION_RESISTANCE", Severity::Impossible, *ir,
                 thr::FLT_IR_IMP_HI,
                 fmt("electrical.insulationResistance beyond any datasheet figure [ohm]", *ir,
                     thr::FLT_IR_IMP_HI));
        else if (*ir < thr::FLT_IR_SUS_LO)
            emit(out, ctx, "FLT_INSULATION_RESISTANCE", Severity::Suspicious, *ir,
                 thr::FLT_IR_SUS_LO,
                 fmt("electrical.insulationResistance below 100 kOhm is a leak, not insulation "
                     "[ohm]",
                     *ir, thr::FLT_IR_SUS_LO));
    }

    // CHECK: DC resistance per line.
    for (const auto& [end, r] : printed_ends(at(elec, "dcResistance"), "electrical.dcResistance")) {
        if (r < 0.0)
            emit(out, ctx, "FLT_POSITIVITY", Severity::Impossible, r, 0,
                 "electrical.dcResistance." + end + " < 0");
        else if (r > thr::FLT_DCR_SUS_HI)
            emit(out, ctx, "FLT_DC_RESISTANCE", Severity::Suspicious, r, thr::FLT_DCR_SUS_HI,
                 fmt("electrical.dcResistance." + end + " above 1 kOhm per line [ohm]", r,
                     thr::FLT_DCR_SUS_HI));
    }

    // CHECK: number of lines, and an array that filters a single line.
    if (auto n = scalar_at(elec, {"numberOfLines"})) {
        if (*n < 1.0)
            emit(out, ctx, "FLT_LINES", Severity::Impossible, *n, 1, "electrical.numberOfLines < 1");
        else if (*n > thr::FLT_LINES_SUS_HI)
            emit(out, ctx, "FLT_LINES", Severity::Suspicious, *n, thr::FLT_LINES_SUS_HI,
                 fmt("electrical.numberOfLines more than any filter array", *n,
                     thr::FLT_LINES_SUS_HI));
        else if (*n < 2.0 && topology_of(elec) == FilterTopology::Array)
            emit(out, ctx, "FLT_LINES", Severity::Suspicious, *n, 2,
                 "topology 'array' on a part that filters a single line");
    } else {
        (void)topology_of(elec);  // still reject an unknown topology value
    }
}

void check_power_line(const json& elec, const Ctx& ctx, std::vector<Finding>& out) {
    require_positive(elec, "ratedVoltageAC", ctx, out);
    require_positive(elec, "ratedVoltageDC", ctx, out);
    require_ordered(elec, "lineFrequency", ctx, out);
    check_voltage(elec, "ratedVoltageAC", 0.0, thr::FLT_PWR_VOLTAGE_IMP_HI, ctx, out);
    check_voltage(elec, "ratedVoltageDC", 0.0, thr::FLT_PWR_VOLTAGE_IMP_HI, ctx, out);

    const json* rated = array_at(elec, "ratedCurrents", "electrical.ratedCurrents");
    if (rated == nullptr) return;
    for (const auto& row : *rated) {
        if (!row.is_object())
            throw MalformedField("electrical.ratedCurrents[] entry is not an object");
        auto i = scalar_at(row, {"current"});
        if (!i)
            throw MalformedField("electrical.ratedCurrents[] entry has no current");
        if (*i <= 0.0)
            emit(out, ctx, "FLT_POSITIVITY", Severity::Impossible, *i, 0,
                 "electrical.ratedCurrents[].current <= 0");
        else if (*i > thr::FLT_PWR_CURRENT_IMP_HI)
            emit(out, ctx, "FLT_RATED_CURRENT", Severity::Impossible, *i,
                 thr::FLT_PWR_CURRENT_IMP_HI,
                 fmt("electrical.ratedCurrents[].current beyond any power-line filter [A]", *i,
                     thr::FLT_PWR_CURRENT_IMP_HI));
    }
}

}  // namespace

const char* to_string(FilterFamily f) {
    switch (f) {
        case FilterFamily::SignalLine: return "signalLineFilter";
        case FilterFamily::PowerLine: return "powerLineFilter";
    }
    throw std::logic_error("unhandled FilterFamily");
}

std::optional<FilterFamily> filter_family(const json& filter_obj) {
    if (!filter_obj.is_object()) throw MalformedField("filter is not a JSON object");
    if (filter_obj.empty()) return std::nullopt;  // FAS pre-sourcing seed {}
    if (filter_obj.size() != 1)
        throw MalformedField("filter carries more than one family key");
    const std::string& key = filter_obj.begin().key();
    if (key == "signalLineFilter") return FilterFamily::SignalLine;
    if (key == "powerLineFilter") return FilterFamily::PowerLine;
    throw MalformedField("filter family '" + key + "' is not a FAS family");
}

void check_signal_line_filters(const json& datasheet, const Ctx& ctx, std::vector<Finding>& out,
                               std::vector<std::string>& skipped) {
    const json* elec = at(datasheet, "electrical");
    if (elec == nullptr) {
        skipped.push_back("FLT_*");
        return;
    }
    check_signal_line(*elec, ctx, out);
}

void check_power_line_filters(const json& datasheet, const Ctx& ctx, std::vector<Finding>& out,
                              std::vector<std::string>& skipped) {
    const json* elec = at(datasheet, "electrical");
    if (elec == nullptr) {
        skipped.push_back("FLT_*");
        return;
    }
    check_power_line(*elec, ctx, out);
}

}  // namespace tas
