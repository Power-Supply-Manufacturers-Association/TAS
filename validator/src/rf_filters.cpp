// SPDX-License-Identifier: MIT
// RF filter physics checks (RFAS rfFilter.json, PEAS `rf` discriminator).
//
// An RFAS record is {"rf": {"antenna" | "rfFilter": {...}}}: the single family key
// is the discriminator (the SAS / TDAS / FAS pattern). The dispatcher turns that
// key into an RfFamily ONCE (rf_family below) and switches on the enum; an unknown
// key, or more than one, is malformed and throws. Only rfFilter has checks: an
// antenna record throws std::invalid_argument naming the gap, exactly as every rf
// record did before this file existed, rather than passing with nothing checked.
//
// rfFilter electrical (rfFilter.json + PEAS utils rfBandBase / rfAttenuationPoint /
// rfPowerRating):
//   response            lowPass|highPass|bandPass|bandStop|diplexer|multiplexer
//   characteristicImpedance [ohm]
//   cutOffFrequency     [Hz]
//   passbands[]         frequency (dimensionWithTolerance, Hz: minimum = lower
//                       edge, maximum = upper edge, nominal = centre), and the
//                       dimensionWithTolerance figures insertionLoss [dB],
//                       returnLoss [dB], vswr [-], passbandRipple [dB],
//                       groupDelay [s]
//   attenuationPoints[] frequency (point = nominal, or minimum..maximum range)
//                       and attenuation [dB]
//   powerRatings[]      power [W], temperature [C], signal
// Losses and rejection are POSITIVE dB magnitudes (the documented SI exception):
// a sheet's "Return loss < -10 dB" is stored as returnLoss.minimum = 10.
//
// The operating-temperature order (minimum <= maximum) is GEN_TEMP_ORDER in
// check_generic, which runs on every family before this file's checks.
//
// No fallbacks: a figure the record does not carry is never assumed. A stop-band
// row is placed against the pass band only from the edges the sheet PRINTS; a
// pass band without both edges takes no part in the in-band test, and a record
// without `response` skips the side test (RFF_STOPBAND_SIDE in `skipped`).
#include "tas_validator/helpers.hpp"
#include "tas_validator/thresholds.hpp"
#include "tas_validator/validator.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace tas {

namespace {

enum class RfResponse { LowPass, HighPass, BandPass, BandStop, Diplexer, Multiplexer };

// The rfFilter response enum, parsed once. An unknown value is malformed.
std::optional<RfResponse> response_of(const json& elec) {
    auto s = string_at(elec, "response", "electrical.response");
    if (!s) return std::nullopt;
    if (*s == "lowPass") return RfResponse::LowPass;
    if (*s == "highPass") return RfResponse::HighPass;
    if (*s == "bandPass") return RfResponse::BandPass;
    if (*s == "bandStop") return RfResponse::BandStop;
    if (*s == "diplexer") return RfResponse::Diplexer;
    if (*s == "multiplexer") return RfResponse::Multiplexer;
    throw MalformedField("electrical.response '" + *s + "' is not an rfFilter response");
}

// A frequency span as printed: lo/hi are the printed edges (a point row has lo == hi
// == nominal). Either end may be absent; nothing is inferred.
struct Span {
    std::optional<double> lo;
    std::optional<double> hi;
};

// The span a stop-band row covers: minimum..maximum when printed, else the nominal
// point. A row printing only one edge is that edge on that side only.
Span row_span(const json* freq, const std::string& label) {
    Span s;
    auto mn = band_end(freq, "minimum", label);
    auto nom = band_end(freq, "nominal", label);
    auto mx = band_end(freq, "maximum", label);
    if (freq != nullptr && freq->is_number()) {
        s.lo = s.hi = freq->get<double>();
        return s;
    }
    s.lo = mn ? mn : nom;
    s.hi = mx ? mx : nom;
    return s;
}

// Every printed end of a frequency must be > 0 Hz.
void require_positive_frequency(const json* freq, const std::string& label, const Ctx& ctx,
                                std::vector<Finding>& out) {
    for (const auto& [end, f] : printed_ends(freq, label))
        if (f <= 0.0)
            emit(out, ctx, "RFF_FREQUENCY_POSITIVE", Severity::Impossible, f, 0,
                 label + (end == "value" ? "" : "." + end) + " <= 0 Hz");
}

// True when a dimensionWithTolerance breaks minimum <= nominal <= maximum among
// the ends it prints. A pure predicate: require_ordered() reports, this decides
// whether a disordered span may still be placed against the pass band.
bool disordered(const json* d, const std::string& label) {
    auto mn = band_end(d, "minimum", label);
    auto nom = band_end(d, "nominal", label);
    auto mx = band_end(d, "maximum", label);
    return (mn && mx && *mn > *mx) || (nom && ((mn && *nom < *mn) || (mx && *nom > *mx)));
}

// minimum <= nominal <= maximum on a dimensionWithTolerance. (void, so the
// check-code generator sees `code` as a forwarded literal.)
void require_ordered(const json* d, const std::string& label, const char* code, const Ctx& ctx,
                     std::vector<Finding>& out) {
    auto mn = band_end(d, "minimum", label);
    auto nom = band_end(d, "nominal", label);
    auto mx = band_end(d, "maximum", label);
    if (mn && mx && *mn > *mx)
        emit(out, ctx, code, Severity::Impossible, *mn, *mx, label + " minimum > maximum");
    else if (nom && ((mn && *nom < *mn) || (mx && *nom > *mx)))
        emit(out, ctx, code, Severity::Impossible, *nom, mn ? *mn : *mx,
             label + " nominal lies outside its own minimum..maximum");
}

std::string end_label(const std::string& label, const std::string& end) {
    return end == "value" ? label : label + "." + end;
}

void check_passband_figures(const json& pb, const std::string& label, const Ctx& ctx,
                            std::vector<Finding>& out) {
    for (const char* k : {"insertionLoss", "returnLoss", "vswr", "passbandRipple", "groupDelay"})
        require_ordered(at(pb, k), label + "." + k, "RFF_TOLERANCE_ORDER", ctx, out);

    // CHECK: insertion loss. A passive filter has no gain, so a negative loss is
    // impossible beyond measurement rounding; a pass-band loss of tens of dB is no
    // pass band at all.
    const std::string il = label + ".insertionLoss";
    for (const auto& [end, v] : printed_ends(at(pb, "insertionLoss"), il)) {
        if (v < -thr::RFF_IL_NEG_TOL_DB)
            emit(out, ctx, "RFF_INSERTION_LOSS", Severity::Impossible, v, -thr::RFF_IL_NEG_TOL_DB,
                 fmt(end_label(il, end) + " < 0 dB: a passive filter has no gain [dB]", v,
                     -thr::RFF_IL_NEG_TOL_DB));
        else if (v > thr::RFF_IL_IMP_HI_DB)
            emit(out, ctx, "RFF_INSERTION_LOSS", Severity::Impossible, v, thr::RFF_IL_IMP_HI_DB,
                 fmt(end_label(il, end) + " is no pass band [dB]", v, thr::RFF_IL_IMP_HI_DB));
        else if (v > thr::RFF_IL_SUS_HI_DB)
            emit(out, ctx, "RFF_INSERTION_LOSS", Severity::Suspicious, v, thr::RFF_IL_SUS_HI_DB,
                 fmt(end_label(il, end) + " high for a pass band [dB]", v, thr::RFF_IL_SUS_HI_DB));
    }

    // CHECK: return loss is a positive dB magnitude (|S11| <= 1 for a passive port).
    const std::string rl = label + ".returnLoss";
    for (const auto& [end, v] : printed_ends(at(pb, "returnLoss"), rl))
        if (v < 0.0)
            emit(out, ctx, "RFF_RETURN_LOSS", Severity::Impossible, v, 0,
                 fmt(end_label(rl, end) + " < 0 dB [dB]", v, 0.0));

    // CHECK: VSWR = (1 + |G|) / (1 - |G|) >= 1; above 5 the port reflects > 44 % of
    // the incident voltage, possible but not a matched pass band.
    const std::string vs = label + ".vswr";
    for (const auto& [end, v] : printed_ends(at(pb, "vswr"), vs)) {
        if (v < 1.0)
            emit(out, ctx, "RFF_VSWR", Severity::Impossible, v, 1.0,
                 fmt(end_label(vs, end) + " < 1", v, 1.0));
        else if (v > thr::RFF_VSWR_SUS_HI)
            emit(out, ctx, "RFF_VSWR", Severity::Suspicious, v, thr::RFF_VSWR_SUS_HI,
                 fmt(end_label(vs, end) + " high for a pass band", v, thr::RFF_VSWR_SUS_HI));
    }
}

// Does the stop-band row's span lie (at least partly) INSIDE the pass band [lo, hi]?
// Touching an edge is not inside: a row printed AT the band edge is legitimate.
bool row_inside_band(const Span& row, double lo, double hi) {
    const double slack = thr::RFF_BAND_EDGE_REL * hi;
    if (!row.lo || !row.hi) {  // one-sided row: its single printed edge is a point
        const double p = row.lo ? *row.lo : *row.hi;
        return p > lo + slack && p < hi - slack;
    }
    const double overlap = std::min(*row.hi, hi) - std::max(*row.lo, lo);
    if (*row.lo == *row.hi) return *row.lo > lo + slack && *row.lo < hi - slack;
    return overlap > slack;
}

void check_rf_filter(const json& elec, const Ctx& ctx, std::vector<Finding>& out,
                     std::vector<std::string>& skipped) {
    const std::optional<RfResponse> resp = response_of(elec);

    // CHECK: characteristic impedance.
    if (auto z = scalar_at(elec, {"characteristicImpedance"}); z && *z <= 0.0)
        emit(out, ctx, "RFF_IMPEDANCE", Severity::Impossible, *z, 0,
             fmt("electrical.characteristicImpedance <= 0 [ohm]", *z, 0.0));

    require_positive_frequency(at(elec, "cutOffFrequency"), "electrical.cutOffFrequency", ctx,
                               out);

    // Pass bands: frequencies, edge order, figures. Collect the bands whose two
    // edges are printed and in order, for the stop-band placement below.
    struct Band {
        std::optional<double> lo, hi;
    };
    std::vector<Band> bands;
    if (const json* pbs = array_at(elec, "passbands", "electrical.passbands")) {
        for (size_t i = 0; i < pbs->size(); ++i) {
            const json& pb = (*pbs)[i];
            const std::string label = "electrical.passbands[" + std::to_string(i) + "]";
            if (!pb.is_object()) throw MalformedField(label + " is not an object");
            const json* f = at(pb, "frequency");
            require_positive_frequency(f, label + ".frequency", ctx, out);
            require_ordered(f, label + ".frequency", "RFF_BAND_ORDER", ctx, out);
            check_passband_figures(pb, label, ctx, out);
            if (disordered(f, label + ".frequency")) continue;
            Band b;
            b.lo = band_end(f, "minimum", label + ".frequency");
            b.hi = band_end(f, "maximum", label + ".frequency");
            if ((b.lo && *b.lo <= 0.0) || (b.hi && *b.hi <= 0.0)) continue;
            bands.push_back(b);
        }
    }

    // CHECK: power ratings.
    if (const json* prs = array_at(elec, "powerRatings", "electrical.powerRatings")) {
        for (size_t i = 0; i < prs->size(); ++i) {
            const json& pr = (*prs)[i];
            const std::string label = "electrical.powerRatings[" + std::to_string(i) + "]";
            if (!pr.is_object()) throw MalformedField(label + " is not an object");
            if (auto p = scalar(at(pr, "power"), label + ".power"); p && *p <= 0.0)
                emit(out, ctx, "RFF_POWER", Severity::Impossible, *p, 0,
                     fmt(label + ".power <= 0 [W]", *p, 0.0));
        }
    }

    const json* rows = array_at(elec, "attenuationPoints", "electrical.attenuationPoints");
    if (rows == nullptr) return;

    // The side test needs the response and a printed edge on the relevant side.
    std::optional<double> pb_top, pb_bottom;  // highest upper edge, lowest lower edge
    for (const auto& b : bands) {
        if (b.hi) pb_top = pb_top ? std::max(*pb_top, *b.hi) : *b.hi;
        if (b.lo) pb_bottom = pb_bottom ? std::min(*pb_bottom, *b.lo) : *b.lo;
    }
    if (!resp) skipped.push_back("RFF_STOPBAND_SIDE");
    // A diplexer / multiplexer lists one pass band per channel, and a rejection row
    // for one channel legitimately sits inside another channel's band, so neither
    // placement test applies to it.
    const bool placement = !resp || (*resp != RfResponse::Diplexer &&
                                     *resp != RfResponse::Multiplexer);

    for (size_t i = 0; i < rows->size(); ++i) {
        const json& row = (*rows)[i];
        const std::string label = "electrical.attenuationPoints[" + std::to_string(i) + "]";
        if (!row.is_object()) throw MalformedField(label + " is not an object");
        const json* f = at(row, "frequency");
        const json* a = at(row, "attenuation");

        // CHECK: attenuation is a positive dB magnitude.
        require_ordered(a, label + ".attenuation", "RFF_TOLERANCE_ORDER", ctx, out);
        for (const auto& [end, v] : printed_ends(a, label + ".attenuation"))
            if (v < 0.0)
                emit(out, ctx, "RFF_ATTENUATION", Severity::Impossible, v, 0,
                     fmt(end_label(label + ".attenuation", end) + " < 0 dB [dB]", v, 0.0));

        if (f == nullptr) continue;  // no frequency: nothing to place
        require_positive_frequency(f, label + ".frequency", ctx, out);
        require_ordered(f, label + ".frequency", "RFF_BAND_ORDER", ctx, out);
        if (disordered(f, label + ".frequency")) continue;
        bool nonpositive = false;
        for (const auto& [end, v] : printed_ends(f, label + ".frequency"))
            if (v <= 0.0) nonpositive = true;
        if (nonpositive) continue;
        const Span span = row_span(f, label + ".frequency");
        if (!span.lo && !span.hi) continue;
        if (!placement) continue;

        // CHECK: a stop-band row inside the filter's own pass band (both edges printed).
        bool inside = false;
        for (const auto& b : bands) {
            if (!b.lo || !b.hi) continue;
            if (row_inside_band(span, *b.lo, *b.hi)) {
                const double where = span.lo ? *span.lo : *span.hi;
                emit(out, ctx, "RFF_STOPBAND_IN_PASSBAND", Severity::Impossible, where, *b.lo,
                     fmt(label + " rejection row lies inside the filter's own pass band, whose "
                                 "lower edge is the threshold [Hz]",
                         where, *b.lo));
                inside = true;
                break;
            }
        }
        if (inside || !resp) continue;

        // CHECK: low-pass rejection lies ABOVE the pass band, high-pass BELOW it.
        const double row_top = span.hi ? *span.hi : *span.lo;
        const double row_bottom = span.lo ? *span.lo : *span.hi;
        if (*resp == RfResponse::LowPass && pb_top &&
            row_top < *pb_top * (1.0 - thr::RFF_BAND_EDGE_REL))
            emit(out, ctx, "RFF_STOPBAND_SIDE", Severity::Impossible, row_top, *pb_top,
                 fmt(label + " low-pass rejection row lies below the pass band's upper edge "
                             "[Hz]",
                     row_top, *pb_top));
        else if (*resp == RfResponse::HighPass && pb_bottom &&
                 row_bottom > *pb_bottom * (1.0 + thr::RFF_BAND_EDGE_REL))
            emit(out, ctx, "RFF_STOPBAND_SIDE", Severity::Impossible, row_bottom, *pb_bottom,
                 fmt(label + " high-pass rejection row lies above the pass band's lower edge "
                             "[Hz]",
                     row_bottom, *pb_bottom));
    }
}

}  // namespace

const char* to_string(RfFamily f) {
    switch (f) {
        case RfFamily::Antenna: return "antenna";
        case RfFamily::Filter: return "rfFilter";
    }
    throw std::logic_error("unhandled RfFamily");
}

std::optional<RfFamily> rf_family(const json& rf_obj) {
    if (!rf_obj.is_object()) throw MalformedField("rf is not a JSON object");
    if (rf_obj.empty()) return std::nullopt;  // RFAS pre-sourcing seed {}
    if (rf_obj.size() != 1) throw MalformedField("rf carries more than one family key");
    const std::string& key = rf_obj.begin().key();
    if (key == "antenna") return RfFamily::Antenna;
    if (key == "rfFilter") return RfFamily::Filter;
    throw MalformedField("rf family '" + key + "' is not an RFAS family");
}

void check_rf_filters(const json& datasheet, const Ctx& ctx, std::vector<Finding>& out,
                      std::vector<std::string>& skipped) {
    const json* elec = at(datasheet, "electrical");
    if (elec == nullptr) {
        skipped.push_back("RFF_*");
        return;
    }
    if (!elec->is_object()) throw MalformedField("electrical is not an object");
    check_rf_filter(*elec, ctx, out, skipped);
}

}  // namespace tas
