// SPDX-License-Identifier: MIT
// MOSFET physics checks. `datasheet` is the mosfet datasheetInfo object:
//   electrical.{drainSourceVoltage,gateSourceVoltageMax,onResistance,
//     gateThresholdVoltage,inputCapacitance(Ciss),outputCapacitance(Coss),
//     reverseTransferCapacitance(Crss),totalGateCharge,gateSourceCharge,
//     gateDrainCharge,bodyDiodeForwardVoltage,powerDissipation},
//   thermal.{thermalResistanceJunctionCase,junctionTemperatureMax},
//   part.technology.
#include "tas_validator/helpers.hpp"
#include "tas_validator/thresholds.hpp"
#include "tas_validator/validator.hpp"

#include <cctype>
#include <cmath>
#include <limits>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace tas {

namespace {

// Does this package name denote an ISOLATED (fully-molded / insulated-tab)
// power outline? The distinction is load-bearing for MOS_IDC_VS_THERMAL below:
// vendors rate an isolated part at its NON-isolated sibling's silicon current
// with an explicit duty-cycle footnote, so a 2-3x cold overcommit is the rating
// convention there and a data defect on a bare package.
//
// This is written as the industry's NAMING CONVENTIONS, not as a list of the
// spellings someone has happened to meet. The previous version was such a list
// (fullpak / fullpack / to220f / to3pf) and it cost a human reading 31 YAGEO
// datasheets to discover that TO-220CFM -- "case fully molded", the same
// isolated class, 99 live rows -- was not on it. TO-220FP (43 rows), TO-247ISO
// (6) and ISOPLUS247 (2) were missing for the same reason. The conventions:
//
//   * "FullPAK"/"FullPack"  -- the marketing name (Infineon, ST, Vishay).
//   * "CFM"                 -- Case Fully Molded (YAGEO/XSemi, Diodes Inc).
//   * "ISO"/"ISOPLUS"/"ISOTOP" -- the explicit isolated-baseplate families
//                              (IXYS ISOPLUS247, TO-247ISO, SOT-227 ISOTOP).
//   * a TO-220/247/264/3P outline whose number is followed DIRECTLY by F, FP or
//     FM and nothing else -- the universal suffix for the isolated variant of a
//     tab outline (TO-220F, TO-220FP, TO-3PF, TO-247F). The trailing boundary is
//     required so this branch cannot swallow an unrelated suffix.
//
// NOT isolated, and deliberately absent: LFPAK/PowerSO8 (a copper-clip SMD
// package with an exposed drain pad, 300+ live rows) -- "PAK" alone must never
// be the test.
//
// What this function deliberately does NOT do is infer isolation from the
// record's own thermal numbers. The tempting corroborator -- powerDissipation
// equal to (Tjmax-25)/Rth(j-c), which every real isolated row satisfies -- is
// satisfied EXACTLY as well by the defect this check was written for: ABT #500's
// IPW80R280P7 is a TO-247 carrying its FullPak sibling's whole thermal row, so
// its Ptot and its Rth agree with each other (that is why MOS_POWER_THERMAL
// cannot see it) and it would be granted the 4x isolated bar by any such rule --
// at 2.0x it would then pass. That would widen the bar instead of fixing the
// classification, which is worse than the false positive being fixed.
bool is_isolated_power_package(const std::string& pkg_norm) {
    if (pkg_norm.empty()) return false;
    if (tech_has(pkg_norm, "fullpak") || tech_has(pkg_norm, "fullpack")) return true;
    if (tech_has(pkg_norm, "cfm")) return true;   // Case Fully Molded
    if (tech_has(pkg_norm, "iso")) return true;   // TO-247ISO, ISOPLUS247, ISOTOP
    // norm_tech has already lowercased and stripped punctuation, so "TO-220FP"
    // is "to220fp" here. The suffix must not be followed by another LETTER, so
    // "to220fullpak" cannot match as "to220f" + junk (it is caught by the
    // FullPAK branch above instead). A following DIGIT is allowed on purpose:
    // vendors append a lead count to the outline, and "TO-3PF-3L" normalises to
    // "to3pf3l" — dropping that allowance silently unclassifies it, which is the
    // same kind of miss this rewrite exists to end.
    static const std::regex ISO_SUFFIX(R"(to(?:220|247|264|3p)(?:f|fp|fm)(?![a-z]))");
    return std::regex_search(pkg_norm, ISO_SUFFIX);
}

// SAS mosfet subType, on the part or on one die. powerBlock describes a package
// (both halves of a bridge), not one channel.
enum class MosChannel { N, P, PowerBlock };

// nullopt when `obj` is null or carries no subType; MalformedField when the value is
// not a SAS mosfet subType.
std::optional<MosChannel> mosfet_channel(const json* obj, const std::string& label) {
    if (obj == nullptr || !obj->is_object()) return std::nullopt;
    const auto st = string_at(*obj, "subType", label);
    if (!st) return std::nullopt;
    if (*st == "nChannel") return MosChannel::N;
    if (*st == "pChannel") return MosChannel::P;
    if (*st == "powerBlock") return MosChannel::PowerBlock;
    throw MalformedField(label + " '" + *st + "' is not a SAS mosfet subType");
}

// Body-diode forward voltage on one electrical block (the package's or one die's).
// SAS mosfet.json (Alf approved 2026-12-07): bodyDiodeForwardVoltage is a number
// (the typical) OR a dimensionWithTolerance holding the ends the sheet prints, and
// V_SD = V_S - V_D across the conducting body diode -- positive on an n-channel
// part, negative on a p-channel one, with the object's bounds in NUMERIC order
// (p-channel "typ -0.85, max -1.2" is {nominal -0.85, minimum -1.2}).
//
// The checks read every printed end (printed_ends / band_end), never one end
// chosen to stand for the others: the old check read only the first end present
// and only when it was positive, so a p-channel value was never checked at all.
//   MOS_BODY_DIODE_VF        IMPOSSIBLE  a printed |V_SD| outside (0.2, 8) V: no
//                                        silicon, SiC or GaN reverse-conduction
//                                        drop lies there.
//   MOS_BODY_DIODE_VF_SIGN   SUSPICIOUS  a printed end against the channel's sign
//                                        (positive on p-channel, negative on
//                                        n-channel): the stored sign breaks the
//                                        schema convention; the magnitude may well
//                                        be the sheet's. Skipped when the channel
//                                        is unknown or the block is a powerBlock.
//   MOS_BODY_DIODE_VF_ORDER  IMPOSSIBLE  minimum <= nominal <= maximum violated
//                                        among the printed ends.
void check_body_diode_vf(const json& elec, const std::string& where,
                         const std::optional<MosChannel>& channel, const Ctx& ctx,
                         std::vector<Finding>& out, std::vector<std::string>& skipped) {
    const std::string label = where + "bodyDiodeForwardVoltage";
    const json* vf = at(elec, "bodyDiodeForwardVoltage");
    const auto ends = printed_ends(vf, label);
    if (ends.empty()) {
        skipped.push_back("MOS_BODY_DIODE_VF");
        return;
    }

    for (const auto& [end, v] : ends)
        if (std::fabs(v) < thr::MOS_BODY_VF_LO || std::fabs(v) > thr::MOS_BODY_VF_HI)
            emit(out, ctx, "MOS_BODY_DIODE_VF", Severity::Impossible, v, 0,
                 fmt(label + "." + end + ": |V_SD| outside (0.2,8) V", v));

    if (!channel || *channel == MosChannel::PowerBlock) {
        skipped.push_back("MOS_BODY_DIODE_VF_SIGN");
    } else {
        const bool p = *channel == MosChannel::P;
        for (const auto& [end, v] : ends)
            if (p ? v > 0 : v < 0)
                emit(out, ctx, "MOS_BODY_DIODE_VF_SIGN", Severity::Suspicious, v, 0,
                     fmt(label + "." + end +
                             (p ? " is positive on a p-channel part (V_SD = V_S - V_D is negative)"
                                : " is negative on an n-channel part (V_SD = V_S - V_D is positive)"),
                         v));
    }

    const auto mn = band_end(vf, "minimum", label);
    const auto nom = band_end(vf, "nominal", label);
    const auto mx = band_end(vf, "maximum", label);
    auto order = [&](const std::optional<double>& lo, const char* lo_name,
                     const std::optional<double>& hi, const char* hi_name) {
        if (lo && hi && *lo > *hi)
            emit(out, ctx, "MOS_BODY_DIODE_VF_ORDER", Severity::Impossible, *lo, *hi,
                 fmt(label + "." + lo_name + " > " + label + "." + hi_name +
                         " (bounds are in numeric order; p-channel values are negative)",
                     *lo, *hi));
    };
    order(mn, "minimum", nom, "nominal");
    order(nom, "nominal", mx, "maximum");
    if (!nom) order(mn, "minimum", mx, "maximum");
}

// The SAS switching and recovery times (Alf ruling 218, 2026-12-23) are PEAS
// dimensionWithTolerance: typical in nominal, a MAX-column-only value as
// {maximum}. A printed band is [minimum, maximum] around its typical, so
// minimum <= nominal <= maximum is what the three words mean; a band that breaks
// it is a transposed column or a unit slip on one end. Compared on the ends the
// datasheet prints (band_order_violations); a bare number has no ends.
const std::vector<const char*> MOSFET_TIMES = {"turnOnDelay", "riseTime", "turnOffDelay",
                                               "fallTime", "reverseRecoveryTime"};
const std::vector<const char*> DIODE_TIMES = {"reverseRecoveryTime"};

void check_time_bands(const json& elec, const std::vector<const char*>& keys, const std::string& prefix,
                      const char* code, const Ctx& ctx, std::vector<Finding>& out, bool& any,
                      const char* unit = "s") {
    for (const char* k : keys) {
        const json* f = at(elec, k);
        if (f == nullptr || f->is_null()) continue;
        any = true;
        const std::string l = prefix + k;
        for (const auto& v : band_order_violations(f, l))
            emit(out, ctx, code, Severity::Impossible, v.lower_value, v.upper_value,
                 fmt(l + "." + v.lower + " exceeds its " + v.upper + " [" + unit + "]",
                     v.lower_value, v.upper_value));
    }
}

// SAS onResistance as a PEAS dimensionWithTolerance (DRAFT SAS R_DS(on) RFC, 2026-12-27): the printed typical in
// nominal, the guaranteed maximum in maximum. A typ above its max is a transposed column or a unit slip on one
// end (MOS_RDSON_BAND_ORDER), and a resistance at or below zero on any printed end is no resistance at all
// (MOS_RDSON_NONPOSITIVE): the schema cannot bound the members of a dimensionWithTolerance, so the > 0 check lives
// here. A bare number (the pre-RFC form) has no ends to order but is still checked for > 0.
void check_rdson(const json& elec, const std::string& prefix, const char* order_code, const char* sign_code,
                 const Ctx& ctx, std::vector<Finding>& out, bool& any) {
    const json* f = at(elec, "onResistance");
    if (f == nullptr || f->is_null()) return;
    any = true;
    const std::string l = prefix + "onResistance";
    for (const auto& v : band_order_violations(f, l))
        emit(out, ctx, order_code, Severity::Impossible, v.lower_value, v.upper_value,
             fmt(l + "." + v.lower + " exceeds its " + v.upper + " [Ohm]", v.lower_value, v.upper_value));
    auto nonpositive = [&](double x, const std::string& where) {
        if (!(x > 0.0))
            emit(out, ctx, sign_code, Severity::Impossible, x, 0.0, fmt(where + " <= 0 [Ohm]", x, 0.0));
    };
    if (f->is_number()) {
        nonpositive(f->get<double>(), l);
    } else if (f->is_object()) {
        for (const char* k : {"minimum", "nominal", "maximum"})
            if (f->contains(k) && (*f)[k].is_number()) nonpositive((*f)[k].get<double>(), l + "." + k);
    }
}

// SAS onResistancePoints[] / gateChargePoints[] (Alf 2026-12-27, folded into the R_DS(on) landing): the values at
// every printed gate drive, beside the unchanged headline scalars. The schema makes each point a closed object with
// a required gateSourceVoltage; what it cannot say is how the points relate to each other and to the headline.
//   <P>_RDSON_POINTS_HEADLINE        IMPOSSIBLE  the headline onResistance is not one of the points: no point at the
//                                                headline's V_GS (and I_D, where both state it) prints every end the
//                                                headline prints with the same value.
//   <P>_GATE_CHARGE_POINTS_HEADLINE  IMPOSSIBLE  the headline totalGateCharge is not a printed end of the Q_g of a
//                                                point at totalGateChargeVgs (any V_GS when that is not stored); the
//                                                headline Q_gs / Q_gd likewise, checked once some point carries that
//                                                quantity (the stored record gives Q_gs / Q_gd no V_GS of their own).
//   <P>_RDSON_POINTS_DUPLICATE /
//   <P>_GATE_CHARGE_POINTS_DUPLICATE IMPOSSIBLE  two points state the same conditions (V_GS, and I_D / T_J or V_DS /
//                                                I_D, each compared as stated-or-absent): one printed row twice.
//   <P>_RDSON_POINTS_NONPOSITIVE /
//   <P>_GATE_CHARGE_POINTS_NONPOSITIVE IMPOSSIBLE a printed end <= 0.
//   <P>_RDSON_POINTS_BAND_ORDER /
//   <P>_GATE_CHARGE_POINTS_BAND_ORDER IMPOSSIBLE  minimum <= nominal <= maximum violated within a point.
//   <P>_RDSON_VGS_TREND              SUSPICIOUS  at the same I_D and T_J, R_DS(on) rises as |V_GS| rises (compared end
//                                                by end, on the ends both points print): the channel conducts better
//                                                with more gate drive, so a rise is two rows swapped or a unit slip.
// <P> is MOS for a discrete block (package or die) and MOD for a MOSFET-module switch position. A point that is not
// an object, or lacks a numeric gateSourceVoltage, is malformed data, not a finding: MalformedField.
std::string num_str(double x) {
    std::ostringstream m;
    m << x;
    return m.str();
}
double point_number(const json& p, const char* key, const std::string& label) {
    const json* f = at(p, key);
    if (f == nullptr || !f->is_number() || !std::isfinite(f->get<double>()))
        throw MalformedField(label + "." + key + " is required and must be a finite number");
    return f->get<double>();
}
std::optional<double> point_condition(const json& p, const char* key, const std::string& label) {
    const json* f = at(p, key);
    if (f == nullptr || f->is_null()) return std::nullopt;
    if (!f->is_number() || !std::isfinite(f->get<double>()))
        throw MalformedField(label + "." + key + " must be a finite number");
    return f->get<double>();
}
// Does `value` (a headline: a bare number or a dimensionWithTolerance) sit in `printed` (a point's value)? A bare
// headline number must equal one printed end; a headline object must print each of its ends, at the same value, in
// the point.
bool headline_in_point(const json& value, const json* printed, const std::string& hl, const std::string& pl) {
    if (printed == nullptr || printed->is_null()) return false;
    const auto ends = printed_ends(printed, pl);
    if (value.is_number()) {
        const double x = value.get<double>();
        for (const auto& [end, y] : ends)
            if (y == x) return true;
        return false;
    }
    const auto mine = printed_ends(&value, hl);
    if (mine.empty()) return false;
    for (const auto& [end, x] : mine) {
        const auto y = band_end(printed, end.c_str(), pl);
        if (!y || *y != x) return false;
    }
    return true;
}
bool same_condition(const std::optional<double>& a, const std::optional<double>& b) {
    return a.has_value() == b.has_value() && (!a || *a == *b);
}

void check_points(const json& elec, const std::string& prefix, const std::string& P, const Ctx& ctx,
                  std::vector<Finding>& out, bool& any_r, bool& any_q) {
    auto band_and_sign = [&](const json* v, const std::string& l, const std::string& order_code,
                             const std::string& sign_code, const char* unit) {
        for (const auto& b : band_order_violations(v, l))
            emit(out, ctx, order_code, Severity::Impossible, b.lower_value, b.upper_value,
                 fmt(l + "." + b.lower + " exceeds its " + b.upper + " [" + unit + "]", b.lower_value, b.upper_value));
        for (const auto& [end, x] : printed_ends(v, l))
            if (!(x > 0.0))
                emit(out, ctx, sign_code, Severity::Impossible, x, 0.0,
                     fmt(l + (end == "value" ? "" : "." + end) + " <= 0 [" + unit + "]", x, 0.0));
    };

    // --- onResistancePoints -------------------------------------------------------------------------------------
    if (const json* rp = array_at(elec, "onResistancePoints", prefix + "onResistancePoints")) {
        any_r = true;
        struct RP { size_t i; double vgs; std::optional<double> id, tj; const json* r; };
        std::vector<RP> pts;
        for (size_t i = 0; i < rp->size(); ++i) {
            const json& p = (*rp)[i];
            const std::string l = prefix + "onResistancePoints[" + std::to_string(i) + "]";
            if (!p.is_object()) throw MalformedField(l + " is not an object");
            const json* r = at(p, "onResistance");
            if (r == nullptr || r->is_null()) throw MalformedField(l + ".onResistance is required");
            pts.push_back({i, point_number(p, "gateSourceVoltage", l), point_condition(p, "drainCurrent", l),
                           point_condition(p, "junctionTemperature", l), r});
            band_and_sign(r, l + ".onResistance", P + "_RDSON_POINTS_BAND_ORDER", P + "_RDSON_POINTS_NONPOSITIVE",
                          "Ohm");
        }
        for (size_t a = 0; a < pts.size(); ++a)
            for (size_t b = a + 1; b < pts.size(); ++b)
                if (pts[a].vgs == pts[b].vgs && same_condition(pts[a].id, pts[b].id) &&
                    same_condition(pts[a].tj, pts[b].tj))
                    emit(out, ctx, P + "_RDSON_POINTS_DUPLICATE", Severity::Impossible, pts[a].vgs, 0.0,
                         fmt(prefix + "onResistancePoints[" + std::to_string(pts[a].i) + "] and [" +
                                 std::to_string(pts[b].i) + "] state the same V_GS, I_D and T_J [V]",
                             pts[a].vgs));
        // Trend: at the same I_D and T_J, more gate drive never raises R_DS(on).
        for (size_t a = 0; a < pts.size(); ++a)
            for (size_t b = 0; b < pts.size(); ++b) {
                if (!(std::fabs(pts[b].vgs) > std::fabs(pts[a].vgs))) continue;
                if (!same_condition(pts[a].id, pts[b].id) || !same_condition(pts[a].tj, pts[b].tj)) continue;
                for (const char* end : {"minimum", "nominal", "maximum"}) {
                    const auto lo = band_end(pts[a].r, end, prefix + "onResistancePoints");
                    const auto hi = band_end(pts[b].r, end, prefix + "onResistancePoints");
                    if (lo && hi && *hi > *lo)
                        emit(out, ctx, P + "_RDSON_VGS_TREND", Severity::Suspicious, *hi, *lo,
                             fmt(prefix + "onResistancePoints[" + std::to_string(pts[b].i) + "]." + end + " at |V_GS| " +
                                     num_str(std::fabs(pts[b].vgs)) + " exceeds [" +
                                     std::to_string(pts[a].i) + "]." + end + " at the lower |V_GS| [Ohm]",
                                 *hi, *lo));
                }
            }
        // Headline.
        if (const json* hl = at(elec, "onResistance"); hl != nullptr && !hl->is_null()) {
            const auto hvgs = point_condition(elec, "onResistanceVgs", prefix.substr(0, prefix.size() - 1));
            const auto hid = point_condition(elec, "onResistanceId", prefix.substr(0, prefix.size() - 1));
            bool found = false;
            for (const auto& p : pts) {
                if (hvgs && p.vgs != *hvgs) continue;
                if (hid && p.id && *p.id != *hid) continue;
                if (headline_in_point(*hl, p.r, prefix + "onResistance",
                                      prefix + "onResistancePoints[" + std::to_string(p.i) + "].onResistance")) {
                    found = true;
                    break;
                }
            }
            if (!found)
                emit(out, ctx, P + "_RDSON_POINTS_HEADLINE", Severity::Impossible,
                     static_cast<double>(pts.size()), 0.0,
                     fmt(prefix + "onResistance " + hl->dump() + " (V_GS " +
                             (hvgs ? num_str(*hvgs) : std::string("not stated")) +
                             ") is none of the onResistancePoints", static_cast<double>(pts.size())));
        }
    }

    // --- gateChargePoints ---------------------------------------------------------------------------------------
    if (const json* qp = array_at(elec, "gateChargePoints", prefix + "gateChargePoints")) {
        any_q = true;
        struct QP { size_t i; double vgs; std::optional<double> vds, id; const json* q[3]; };
        static const char* const CHARGES[3] = {"totalGateCharge", "gateSourceCharge", "gateDrainCharge"};
        std::vector<QP> pts;
        for (size_t i = 0; i < qp->size(); ++i) {
            const json& p = (*qp)[i];
            const std::string l = prefix + "gateChargePoints[" + std::to_string(i) + "]";
            if (!p.is_object()) throw MalformedField(l + " is not an object");
            QP x{i, point_number(p, "gateSourceVoltage", l), point_condition(p, "drainSourceVoltage", l),
                 point_condition(p, "drainCurrent", l), {nullptr, nullptr, nullptr}};
            for (int k = 0; k < 3; ++k) {
                const json* c = at(p, CHARGES[k]);
                if (c == nullptr || c->is_null()) continue;
                x.q[k] = c;
                band_and_sign(c, l + "." + CHARGES[k], P + "_GATE_CHARGE_POINTS_BAND_ORDER",
                              P + "_GATE_CHARGE_POINTS_NONPOSITIVE", "C");
            }
            pts.push_back(x);
        }
        for (size_t a = 0; a < pts.size(); ++a)
            for (size_t b = a + 1; b < pts.size(); ++b)
                if (pts[a].vgs == pts[b].vgs && same_condition(pts[a].vds, pts[b].vds) &&
                    same_condition(pts[a].id, pts[b].id))
                    emit(out, ctx, P + "_GATE_CHARGE_POINTS_DUPLICATE", Severity::Impossible, pts[a].vgs, 0.0,
                         fmt(prefix + "gateChargePoints[" + std::to_string(pts[a].i) + "] and [" +
                                 std::to_string(pts[b].i) + "] state the same V_GS, V_DS and I_D [V]",
                             pts[a].vgs));
        const auto hvgs = point_condition(elec, "totalGateChargeVgs", prefix.substr(0, prefix.size() - 1));
        for (int k = 0; k < 3; ++k) {
            const json* hl = at(elec, CHARGES[k]);
            if (hl == nullptr || hl->is_null()) continue;
            if (!hl->is_number()) throw MalformedField(prefix + CHARGES[k] + " must be a number");
            // Q_gs / Q_gd: checked once a point carries the quantity (the record gives them no V_GS of their own).
            bool carried = false, found = false;
            for (const auto& p : pts) {
                if (p.q[k] == nullptr) continue;
                carried = true;
                if (k == 0 && hvgs && p.vgs != *hvgs) continue;
                if (headline_in_point(*hl, p.q[k], prefix + CHARGES[k],
                                      prefix + "gateChargePoints[" + std::to_string(p.i) + "]." + CHARGES[k])) {
                    found = true;
                    break;
                }
            }
            if (!found && (k == 0 || carried))
                emit(out, ctx, P + "_GATE_CHARGE_POINTS_HEADLINE", Severity::Impossible, hl->get<double>(), 0.0,
                     fmt(prefix + CHARGES[k] + (k == 0 && hvgs ? " at V_GS " + num_str(*hvgs) : "") +
                             " is no printed end of any gateChargePoints[]." + CHARGES[k] + " [C]",
                         hl->get<double>()));
        }
    }
}

}  // namespace

// --- electrical.ambientRatings[] (SAS e2586d7) --------------------------------
// A board-mounted part's datasheet rates I_D / P_D / I_S at an AMBIENT temperature
// under a stated time base (10 s or steady state) and mounting, with the R_th(j-a)
// that applies to that condition. These checks hold the printed table to the
// physics that generates it. P-channel currents are stored signed: every current
// comparison is on magnitudes.

struct AmbPoint {
    double ta = 0;
    std::optional<double> vgs, id, pd, is;
    // junctionTemperature (SAS b00d8fe): the junction temperature this row's
    // ratings assume, where the datasheet states one (TI chip-scale NexFET: I_D
    // "at a device temperature of 105 C"). Absent = T_j(max).
    std::optional<double> tj;
};
struct AmbEntry {
    size_t index = 0;
    std::string time_base;               // "steadyState" / "transient" / "" (absent)
    std::optional<std::string> mounting;
    std::optional<double> rth_max, rth_nom;
    std::vector<AmbPoint> points;
};

std::string amb_label(const AmbEntry& e) {
    std::ostringstream m;
    m << "ambientRatings[" << e.index << "]("
      << (e.time_base.empty() ? std::string("no timeBase") : e.time_base) << ")";
    return m.str();
}

bool same_vgs(const AmbPoint& a, const AmbPoint& b) {
    if (a.vgs.has_value() != b.vgs.has_value()) return false;
    return !a.vgs || std::fabs(*a.vgs - *b.vgs) < 1e-9;
}

// The junction temperature a point's ratings assume: its own junctionTemperature,
// else the part's T_j(max). Empty when neither is known.
std::optional<double> tj_eff(const AmbPoint& q, std::optional<double> tjmax) {
    return q.tj ? q.tj : tjmax;
}

// Two points rate the part under the same junction condition. Both unstated means
// both assume T_j(max), which is the same condition even when T_j(max) itself is
// not on the record; one stated and the other unknown cannot be compared.
bool same_tj(const AmbPoint& a, const AmbPoint& b, std::optional<double> tjmax) {
    const auto ea = tj_eff(a, tjmax), eb = tj_eff(b, tjmax);
    if (!ea && !eb) return true;
    return ea && eb && std::fabs(*ea - *eb) < 1e-9;
}

// Strictly greater beyond float noise (both operands are printed datasheet figures).
bool exceeds(double a, double b) { return a > b + 1e-9 * std::max(1.0, std::fabs(b)); }

// x rounded to n significant figures (n >= 1).
double round_sig(double x, int n) {
    if (x == 0.0 || !std::isfinite(x)) return x;
    const double p = std::pow(10.0, std::floor(std::log10(std::fabs(x))) - n + 1);
    return std::round(x / p) * p;
}

// Check 3: does a printed P_D match P_D = (Tj - T_A)/R_th(j-a) of condition c under any
// convention vendors actually print with? Candidates:
//   R_th(j-a): the maximum OR the nominal (typical) -- sheets compute from either;
//   Tj: the point's effective Tj (own junctionTemperature, else T_j(max)), OR 150 C
//       when T_j(max) > 150 and the point states no Tj of its own (vendors compute
//       175 C parts' P_D at 150 C); a point that names its own Tj is never re-based;
//   match: within MOS_AMB_PD_THERMAL_TOL, OR the expectation rounded to 1 or 2
//       significant figures equals the printed P_D (vendor rounding).
// `best` is the candidate closest to the printed value (for the message).
struct PdMatch {
    bool ok = false;
    bool any = false;      // at least one candidate could be formed
    double expect = 0;     // closest candidate
    std::string how;       // its R_th / Tj description
};
PdMatch pd_match(const AmbPoint& a, const AmbEntry& c, std::optional<double> tjmax) {
    PdMatch r;
    if (!a.pd) return r;
    std::vector<std::pair<double, std::string>> tjs;
    if (const auto t = tj_eff(a, tjmax)) tjs.emplace_back(*t, a.tj ? "own Tj" : "Tjmax");
    if (!a.tj && tjmax && *tjmax > 150.0) tjs.emplace_back(150.0, "Tj=150 C");
    std::vector<std::pair<double, std::string>> rths;
    if (c.rth_max && *c.rth_max > 0) rths.emplace_back(*c.rth_max, "R_th(j-a),max");
    if (c.rth_nom && *c.rth_nom > 0) rths.emplace_back(*c.rth_nom, "R_th(j-a),typ");
    double best_dev = std::numeric_limits<double>::max();
    for (const auto& [tj, tjl] : tjs) {
        if (!(tj > a.ta)) continue;
        for (const auto& [rth, rl] : rths) {
            const double expect = (tj - a.ta) / rth;
            const double dev = std::fabs(*a.pd / expect - 1.0);
            bool ok = dev <= thr::MOS_AMB_PD_THERMAL_TOL;
            for (int n : {1, 2}) {
                const double rr = round_sig(expect, n);
                ok = ok || std::fabs(*a.pd - rr) <= 1e-9 * std::max(1.0, std::fabs(rr));
            }
            r.any = true;
            r.ok = r.ok || ok;
            if (dev < best_dev) {
                best_dev = dev;
                r.expect = expect;
                r.how = rl + ", " + tjl;
            }
        }
    }
    return r;
}

std::vector<AmbEntry> parse_ambient_ratings(const json& elec, const std::string& where) {
    std::vector<AmbEntry> entries;
    const json* arr = array_at(elec, "ambientRatings", where + "ambientRatings");
    if (arr == nullptr) return entries;
    for (size_t i = 0; i < arr->size(); ++i) {
        const json& e = (*arr)[i];
        const std::string lbl = where + "ambientRatings[" + std::to_string(i) + "]";
        if (!e.is_object()) throw MalformedField(lbl + " is not an object");
        AmbEntry a;
        a.index = i;
        if (auto tb = string_at(e, "timeBase", lbl + ".timeBase")) a.time_base = *tb;
        a.mounting = string_at(e, "mounting", lbl + ".mounting");
        const json* rth = at(e, "thermalResistanceJunctionAmbient");
        if (rth != nullptr && !rth->is_null()) {
            a.rth_max = band_end(rth, "maximum", lbl + ".thermalResistanceJunctionAmbient");
            a.rth_nom = band_end(rth, "nominal", lbl + ".thermalResistanceJunctionAmbient");
        }
        if (const json* pts = array_at(e, "points", lbl + ".points")) {
            for (size_t k = 0; k < pts->size(); ++k) {
                const json& p = (*pts)[k];
                const std::string pl = lbl + ".points[" + std::to_string(k) + "]";
                if (!p.is_object()) throw MalformedField(pl + " is not an object");
                auto ta = scalar_at(p, {"ambientTemperature"});
                if (!ta) throw MalformedField(pl + " has no ambientTemperature");
                AmbPoint q;
                q.ta = *ta;
                q.vgs = scalar_at(p, {"gateSourceVoltage"});
                q.id = scalar_at(p, {"continuousDrainCurrent"});
                q.pd = scalar_at(p, {"powerDissipation"});
                q.is = scalar_at(p, {"bodyDiodeContinuousCurrent"});
                q.tj = scalar_at(p, {"junctionTemperature"});
                a.points.push_back(q);
            }
        }
        entries.push_back(std::move(a));
    }
    return entries;
}

// Runs the ambientRatings checks on one electrical block (the package block, or one
// die's). `tc_idc` is the same block's case-referred continuousDrainCurrent.
void check_ambient_ratings(const json& elec, std::optional<double> tc_idc,
                           std::optional<double> tjmax, const std::string& where,
                           const Ctx& ctx, std::vector<Finding>& out,
                           std::vector<std::string>& skipped) {
    const std::vector<AmbEntry> entries = parse_ambient_ratings(elec, where);
    if (entries.empty()) return;

    // CHECK 1 (IMPOSSIBLE): a steady-state rating cannot exceed the transient one
    // for the same mounting -- the 10 s figure is the steady-state figure plus the
    // thermal capacitance the junction has not yet filled. So I_D, P_D and I_S at
    // steady state are <= the transient values at the same T_A and V_GS, and the
    // steady-state R_th(j-a) is >= the transient one.
    for (const auto& ss : entries) {
        if (ss.time_base != "steadyState") continue;
        for (const auto& tr : entries) {
            if (tr.time_base != "transient" || ss.mounting != tr.mounting) continue;
            std::optional<double> rss, rtr;
            if (ss.rth_max && tr.rth_max) { rss = ss.rth_max; rtr = tr.rth_max; }
            else if (ss.rth_nom && tr.rth_nom) { rss = ss.rth_nom; rtr = tr.rth_nom; }
            if (rss && rtr && exceeds(*rtr, *rss))
                emit(out, ctx, "MOS_AMB_STEADY_VS_TRANSIENT", Severity::Impossible, *rss, *rtr,
                     fmt(where + amb_label(ss) + " R_th(j-a) is below " + amb_label(tr) +
                             "'s: a steady-state junction-to-ambient resistance cannot be "
                             "smaller than the transient one [K/W]",
                         *rss, *rtr));
            for (const auto& a : ss.points)
                for (const auto& b : tr.points) {
                    if (std::fabs(a.ta - b.ta) > 1e-9 || !same_vgs(a, b) ||
                        !same_tj(a, b, tjmax))
                        continue;
                    struct Q { const char* name; std::optional<double> s, t; };
                    for (const Q& q : {Q{"continuousDrainCurrent", a.id, b.id},
                                       Q{"powerDissipation", a.pd, b.pd},
                                       Q{"bodyDiodeContinuousCurrent", a.is, b.is}}) {
                        if (q.s && q.t && exceeds(std::fabs(*q.s), std::fabs(*q.t)))
                            emit(out, ctx, "MOS_AMB_STEADY_VS_TRANSIENT", Severity::Impossible,
                                 std::fabs(*q.s), std::fabs(*q.t),
                                 fmt(where + amb_label(ss) + " " + q.name + " at T_A=" +
                                         std::to_string(a.ta) + " C exceeds the transient " +
                                         amb_label(tr) + " value: a steady-state rating "
                                         "cannot exceed the time-limited one",
                                     std::fabs(*q.s), std::fabs(*q.t)));
                    }
                }
        }
    }

    for (const auto& e : entries) {
        // CHECK 2 (IMPOSSIBLE): within one condition, I_D and P_D cannot rise as the
        // ambient gets hotter -- the junction has less headroom (Tj - T_A) to spend.
        // Only rows that hold the junction at the same temperature are compared: an
        // I_D held at Tj = 105 C at T_A = 25 C may sit below a T_j(max) row at 70 C.
        for (const auto& a : e.points)
            for (const auto& b : e.points) {
                if (!(b.ta > a.ta) || !same_vgs(a, b) || !same_tj(a, b, tjmax)) continue;
                if (a.id && b.id && exceeds(std::fabs(*b.id), std::fabs(*a.id)))
                    emit(out, ctx, "MOS_AMB_MONOTONE_TA", Severity::Impossible,
                         std::fabs(*b.id), std::fabs(*a.id),
                         fmt(where + amb_label(e) + " continuousDrainCurrent rises from T_A=" +
                                 std::to_string(a.ta) + " C to T_A=" + std::to_string(b.ta) +
                                 " C [A]",
                             std::fabs(*b.id), std::fabs(*a.id)));
                if (a.pd && b.pd && exceeds(*b.pd, *a.pd))
                    emit(out, ctx, "MOS_AMB_MONOTONE_TA", Severity::Impossible, *b.pd, *a.pd,
                         fmt(where + amb_label(e) + " powerDissipation rises from T_A=" +
                                 std::to_string(a.ta) + " C to T_A=" + std::to_string(b.ta) +
                                 " C [W]",
                             *b.pd, *a.pd));
            }

        // CHECK 5 (IMPOSSIBLE): a board-mounted part cannot carry more current than
        // the same die with its case held at 25 C.
        if (tc_idc)
            for (const auto& a : e.points)
                if (a.id && exceeds(std::fabs(*a.id), std::fabs(*tc_idc)))
                    emit(out, ctx, "MOS_AMB_ABOVE_CASE", Severity::Impossible, std::fabs(*a.id),
                         std::fabs(*tc_idc),
                         fmt(where + amb_label(e) + " continuousDrainCurrent at T_A=" +
                                 std::to_string(a.ta) +
                                 " C exceeds the case-referred (T_C=25 C) continuousDrainCurrent",
                             std::fabs(*a.id), std::fabs(*tc_idc)));

        // CHECK 8: a stated junction temperature against the row's T_A and the
        // part's own limit.
        //  (a) IMPOSSIBLE: Tj <= T_A -- no heat can flow out of the junction, so the
        //      rating would be zero.
        //  (b) IMPOSSIBLE: Tj > T_j(max) -- the rating would run the part above its
        //      own limit.
        //  (c) OK note (INFO, the validator has no INFO severity): Tj == T_j(max)
        //      says what absence already says. Valid when the sheet prints it.
        for (const auto& a : e.points) {
            if (!a.tj) continue;
            if (!exceeds(*a.tj, a.ta))
                emit(out, ctx, "MOS_AMB_TJ_NOT_ABOVE_TA", Severity::Impossible, *a.tj, a.ta,
                     fmt(where + amb_label(e) + " junctionTemperature at T_A=" +
                             std::to_string(a.ta) +
                             " C is not above the ambient: no heat can leave the junction "
                             "and the rating would be zero [C]",
                         *a.tj, a.ta));
            if (!tjmax) {
                skipped.push_back("MOS_AMB_TJ_ABOVE_TJMAX");
            } else if (exceeds(*a.tj, *tjmax)) {
                emit(out, ctx, "MOS_AMB_TJ_ABOVE_TJMAX", Severity::Impossible, *a.tj, *tjmax,
                     fmt(where + amb_label(e) + " junctionTemperature at T_A=" +
                             std::to_string(a.ta) +
                             " C exceeds thermal.junctionTemperatureMax: the rating would "
                             "run the part above its own limit [C]",
                         *a.tj, *tjmax));
            } else if (std::fabs(*a.tj - *tjmax) < 1e-9) {
                emit(out, ctx, "MOS_AMB_TJ_AT_TJMAX", Severity::Ok, *a.tj, *tjmax,
                     where + amb_label(e) + " junctionTemperature at T_A=" +
                         std::to_string(a.ta) +
                         " C equals thermal.junctionTemperatureMax, which an absent "
                         "junctionTemperature already means (INFO, not a defect)");
            }
        }

        // Checks 3 and 4 use each point's effective junction temperature (its own
        // junctionTemperature, else T_j(max)). A point that needs T_j(max) when the
        // record has none cannot be checked; points with their own Tj still can.
        if (!tjmax) {
            bool needs_tjmax = false;
            for (const auto& a : e.points) needs_tjmax = needs_tjmax || !a.tj;
            if (needs_tjmax) {
                skipped.push_back("MOS_AMB_PD_THERMAL");
                skipped.push_back("MOS_AMB_DERATING_SHAPE");
            }
        }
        // A point is checkable when its effective Tj is known and above its T_A
        // (Tj <= T_A is check 8's finding, not a thermal-law one).
        auto headroom = [&](const AmbPoint& q) -> std::optional<double> {
            const auto tj = tj_eff(q, tjmax);
            if (!tj || !(*tj > q.ta)) return std::nullopt;
            return *tj - q.ta;
        };

        // CHECK 4 (SUSPICIOUS): derating shape, ONE-SIDED. At a fixed R_DS(on), I^2 R =
        // (Tj - T_A)/R_th, so I_D scales as sqrt(Tj - T_A) -- but only when BOTH rows
        // are thermally limited. A sheet that caps the cool I_D below its thermal limit
        // (package or bond-wire rating) makes I_D(hot)/I_D(cool) LARGER than the sqrt
        // law, which is legitimate (PMXB56EN, IRF7380). So this fires only when the
        // ratio falls more than 15% BELOW sqrt: the hot current drops faster than heat
        // explains, i.e. a typo or another condition's figure. Hot-R_DS(on) curvature
        // and rounding stay inside the 15%. Reference = the coolest row of each V_GS and
        // junction condition: R_DS(on) at 105 C is not R_DS(on) at 150 C, so rows held
        // at different junction temperatures are never compared.
        for (const auto& a : e.points) {
            const auto ha = headroom(a);
            if (!a.id || *a.id == 0.0 || !ha) continue;
            bool coolest = true;
            for (const auto& c : e.points)
                if (c.id && same_vgs(a, c) && same_tj(a, c, tjmax) && c.ta < a.ta)
                    coolest = false;
            if (!coolest) continue;
            for (const auto& b : e.points) {
                if (!b.id || !(b.ta > a.ta) || !same_vgs(a, b) || !same_tj(a, b, tjmax))
                    continue;
                const auto hb = headroom(b);
                if (!hb) continue;
                double ratio = std::fabs(*b.id) / std::fabs(*a.id);
                double expect = std::sqrt(*hb / *ha);
                if (ratio < expect * (1.0 - thr::MOS_AMB_DERATING_TOL))
                    emit(out, ctx, "MOS_AMB_DERATING_SHAPE", Severity::Suspicious, ratio, expect,
                         fmt(where + amb_label(e) + " I_D(T_A=" + std::to_string(b.ta) +
                                 ")/I_D(T_A=" + std::to_string(a.ta) +
                                 ") is more than 15% BELOW sqrt((Tj-T_A2)/(Tj-T_A1)): the hot current "
                                 "falls faster than heat explains (typo or another condition's "
                                 "figure; a ratio above sqrt is a capped cool I_D and is not "
                                 "flagged)",
                             ratio, expect));
            }
        }

        // CHECK 3: P_D = (Tj - T_A) / R_th(j-a) of the same condition, +/-5%, under any
        // vendor convention pd_match() accepts (R_th max or typical; Tj the point's
        // effective Tj, or 150 C on a >150 C part whose point states no Tj; vendor
        // rounding to 1-2 significant figures). The tolerance itself is not widened.
        // SUSPICIOUS for a timed condition. For an UNTIMED one (no timeBase: the
        // datasheet prints a single column without saying which R_th it used) it is
        // only an INFO note naming which condition's R_th(j-a) the P_D matches -- a
        // pointer for a human, never written into the record and never a finding
        // against it.
        if (e.time_base.empty()) {
            bool any_pd = false;
            std::vector<std::string> matches;
            for (const auto& c : entries) {
                bool all = true, tested = false;
                for (const auto& a : e.points) {
                    if (!a.pd || !headroom(a)) continue;
                    const auto m = pd_match(a, c, tjmax);
                    if (!m.any) continue;
                    any_pd = tested = true;
                    if (!m.ok) all = false;
                }
                if (tested && all) matches.push_back(amb_label(c));
            }
            if (any_pd) {
                std::string m = where + amb_label(e) + " has no timeBase; its powerDissipation ";
                if (matches.empty()) {
                    m += "matches (Tj-T_A)/R_th(j-a) of no condition on the record";
                } else {
                    m += "matches (Tj-T_A)/R_th(j-a) of ";
                    for (size_t i = 0; i < matches.size(); ++i)
                        m += (i ? ", " : "") + matches[i];
                }
                emit(out, ctx, "MOS_AMB_PD_UNTIMED", Severity::Ok,
                     static_cast<double>(matches.size()), 0, m + " (INFO, not a defect)");
            }
            continue;
        }
        if (!(e.rth_max && *e.rth_max > 0) && !(e.rth_nom && *e.rth_nom > 0)) {
            bool has_pd = false;
            for (const auto& a : e.points) has_pd = has_pd || a.pd.has_value();
            if (has_pd) skipped.push_back("MOS_AMB_PD_THERMAL");
            continue;
        }
        for (const auto& a : e.points) {
            if (!a.pd || !headroom(a)) continue;
            const auto m = pd_match(a, e, tjmax);
            if (!m.any || m.ok) continue;
            emit(out, ctx, "MOS_AMB_PD_THERMAL", Severity::Suspicious, *a.pd, m.expect,
                 fmt(where + amb_label(e) + " powerDissipation at T_A=" +
                         std::to_string(a.ta) +
                         " C matches (Tj-T_A)/R_th(j-a) of the same condition under no vendor "
                         "convention (R_th max or typ; Tj = the point's Tj, else Tjmax, or 150 C "
                         "on a >150 C part; 5% or 1-2 significant-figure rounding); closest "
                         "candidate uses " + m.how + " [W]",
                     *a.pd, m.expect));
        }
    }
}

// Check 7 support: is this an AMBIENT-CLASS package -- one whose datasheet has no
// case-referred rating at all (SO-8, SOT-23, TSOP-6, SC-70, CSP...)? The regexes
// and the order are the ambient-ratings census's (staging/cleanup/schema_gaps/
// ambient_ratings/census/census.py), class A only: the exposed-pad look-alikes
// (PowerPAK SO-8, SO-8FL, DFN3x3 -- class B, which DO have a T_C row on many
// sheets) are tested first and excluded. With no case, a Vishay part number's
// Siliconix suffix names the package (DY = SO-8, DV = TSOP-6, DS = SOT-23, ...).
bool is_ambient_class_package(const std::string& case_raw, const std::string& mfr,
                              const std::string& pn) {
    using std::regex;
    static const regex B_RE(
        R"(powerpak|so-?8\s*fl|sso8|super\s*so|power-?so|lfpak|pqfn|dfn\s*-?\s*(2020|2x2|3x3|3\.3|5|8)|)"
        R"(powerdi|u8fl|wdfn|vdfn|udfn2020|sot-?223|sot-?89|tdson|tsdson|son|mlpak|pmpak|thin-?pak|)"
        R"(powerpair|chipfet\s*power|dfnw|qfn|wson|vson|s3o8|hsop|picostar|lga)",
        regex::icase | regex::ECMAScript);
    static const regex A_RE(
        R"(^(so-?8|soic|sop-?8|so8|8-?soic|sot-?23|sot23|tsot|tsop|sc-?70|sc-?75|sc-?89|sc-?88|)"
        R"(sot-?3[0-9]{2}|sot-?5[0-9]{2}|sot-?7[0-9]{2}|sot-?883|sot-?666|tssop|msop|micro8|)"
        R"(chipfet|microfoot|wlcsp|csp|dfn10|dfn06|dfn0|x[12]-?dfn|sot-?963|ssot|smini|usm|vesm|)"
        R"(es6|tsmt|tumt|vmt|emt|sst|umt|sc-?59|sc-?74|sc-?96|to-?236|sot-?346|sot-?457|sot-?563|)"
        R"(dsbga|ucsp|bga))",
        regex::icase | regex::ECMAScript);
    std::string c = case_raw;
    while (!c.empty() && std::isspace(static_cast<unsigned char>(c.back()))) c.pop_back();
    size_t lead = 0;
    while (lead < c.size() && std::isspace(static_cast<unsigned char>(c[lead]))) ++lead;
    c = c.substr(lead);
    if (!c.empty()) {
        if (std::regex_search(c, B_RE)) return false;
        return std::regex_search(c, A_RE);
    }
    if (mfr.rfind("Vishay", 0) != 0) return false;
    // First match wins, exactly as the census orders them; true iff it is class A.
    struct V { regex rx; bool class_a; };
    static const std::vector<V> VISHAY = {
        {regex(R"(^SQ?[iI]?[0-9]{4}[A-Z]{0,2}(DY|EY))"), true},
        {regex(R"(^SQ?[iI]?[0-9]{4}[A-Z]{0,2}(DV|EV))"), true},
        {regex(R"(^SQ?[iI]?[0-9]{4}[A-Z]{0,2}(DS|ES))"), true},
        {regex(R"(^Si1[0-9]{3}[A-Z]{0,2}(DL|DH|DW|EDH|EDL))"), true},
        {regex(R"(^Si1[0-9]{3}[A-Z]{0,2}(X|DX|EDX|DR)$)"), true},
        {regex(R"(^Si[0-9]{4}[A-Z]{0,2}(DB|EDB))"), true},
        {regex(R"(^Si[0-9]{4}[A-Z]{0,2}DQ)"), true},
        {regex(R"(^Si5[0-9]{3}[A-Z]{0,2}DC)"), true},
        {regex(R"(^Si[0-9]{4}[A-Z]{0,2}DU)"), false},
        {regex(R"(^(Si7|SiR|SIR|SiJ|SiDR|SiRA|SiRS|SiRC|SiE|SQJ))"), false},
        {regex(R"(^(Si[0-9]{4}[A-Z]{0,2}DN|SiS|SiSS|SiSA|SiSH|SiSF|SiSD))"), false},
        {regex(R"(^(SiA|SiB|Si[0-9]{4}[A-Z]{0,2}(DJ|EDK|DK)))"), false},
        {regex(R"(^SiZ)"), false},
        {regex(R"(^(SiH|IRF|IRL|SUP|SUM|SUD|SUB|SQM|SQD|SQP|SiHF))"), false},
    };
    for (const auto& v : VISHAY)
        if (std::regex_search(pn, v.rx)) return v.class_a;
    return false;
}

// SAS mosfet part.gateInterface (SAS d5332e2, ruling 216 of 2026-12-22). Absent is an
// external gate (the schema's rule); a value other than the two SAS defines is malformed.
enum class GateInterface { External, IntegratedDriver };

GateInterface gate_interface(const json& datasheet) {
    const json* part = at(datasheet, "part");
    if (part == nullptr || !part->is_object()) return GateInterface::External;
    const auto gi = string_at(*part, "gateInterface", "part.gateInterface");
    if (!gi || *gi == "externalGate") return GateInterface::External;
    if (*gi == "integratedDriver") return GateInterface::IntegratedDriver;
    throw MalformedField("part.gateInterface '" + *gi + "' is neither externalGate nor integratedDriver");
}

// CHECK MOS_INTEGRATED_DRIVER_GATE (SUSPICIOUS), ruling 216: an integrated-driver part
// (no gate pin) carrying a typical V_GS(th) inside the e-mode GaN band together with
// any of C_iss / Q_gs / Q_gd. That is the pattern of the fabricated LMG rows the audit
// deleted (a generic 1.0/1.5/2.5 V threshold beside invented gate capacitance and
// charge). SUSPICIOUS, not IMPOSSIBLE: SAS lets an integrated-driver record carry a
// gate figure printed for the internal FET (LMG3100 prints Q_g), so a real sheet could
// in principle print these. The typical is the nominal, else the middle of a printed
// [minimum, maximum]; a lone bound is no typical and the check is skipped.
void check_integrated_driver_gate(const json& elec, const std::string& where, const Ctx& ctx,
                                  std::vector<Finding>& out, std::vector<std::string>& skipped) {
    const json* vthf = at(elec, "gateThresholdVoltage");
    std::optional<double> typical;
    if (vthf != nullptr) {
        if (vthf->is_number()) {
            typical = vthf->get<double>();
        } else {
            const auto nom = band_end(vthf, "nominal", where + "gateThresholdVoltage");
            const auto mn = band_end(vthf, "minimum", where + "gateThresholdVoltage");
            const auto mx = band_end(vthf, "maximum", where + "gateThresholdVoltage");
            if (nom) typical = *nom;
            else if (mn && mx) typical = 0.5 * (*mn + *mx);
        }
    }
    if (!typical) {
        skipped.push_back("MOS_INTEGRATED_DRIVER_GATE");
        return;
    }
    std::vector<std::string> gate_figures;
    for (const char* k : {"inputCapacitance", "gateSourceCharge", "gateDrainCharge"})
        if (scalar_at(elec, {k})) gate_figures.push_back(k);
    if (*typical >= thr::MOS_INTDRV_VTH_LO && *typical <= thr::MOS_INTDRV_VTH_HI && !gate_figures.empty()) {
        std::string list;
        for (const auto& g : gate_figures) list += (list.empty() ? "" : ", ") + g;
        emit(out, ctx, "MOS_INTEGRATED_DRIVER_GATE", Severity::Suspicious, *typical, thr::MOS_INTDRV_VTH_HI,
             fmt("integrated-driver part (no gate pin) carries a generic GaN V_GS(th) [V] beside " + list +
                     " at " + where + "electrical; its sheet prints no gate threshold",
                 *typical, thr::MOS_INTDRV_VTH_HI));
    }
}

std::string string_or_empty(const json* f) {
    return (f != nullptr && f->is_string()) ? f->get<std::string>() : std::string();
}

void check_mosfets(const json& datasheet, const Ctx& ctx, std::vector<Finding>& out,
                   std::vector<std::string>& skipped) {
    const json* elec = at(datasheet, "electrical");
    auto tjmax_amb = scalar_at(datasheet, {"thermal", "junctionTemperatureMax"});
    const bool integrated_driver = gate_interface(datasheet) == GateInterface::IntegratedDriver;
    // CHECK MOS_TIME_BAND_ORDER on the package block and on every die's block (a
    // dies[] entry reuses the package electrical shape).
    {
        bool any = false;
        if (elec != nullptr && elec->is_object())
            check_time_bands(*elec, MOSFET_TIMES, "electrical.", "MOS_TIME_BAND_ORDER", ctx, out, any);
        if (const json* dies = array_at(datasheet, "dies", "dies"))
            for (size_t i = 0; i < dies->size(); ++i) {
                const json* de = at((*dies)[i], "electrical");
                if (de == nullptr || !de->is_object()) continue;
                check_time_bands(*de, MOSFET_TIMES, "dies[" + std::to_string(i) + "].electrical.",
                                 "MOS_TIME_BAND_ORDER", ctx, out, any);
            }
        if (!any) skipped.push_back("MOS_TIME_BAND_ORDER");
    }
    // CHECK MOS_RDSON_BAND_ORDER / MOS_RDSON_NONPOSITIVE on the package block and on every die's block.
    {
        bool any = false;
        if (elec != nullptr && elec->is_object())
            check_rdson(*elec, "electrical.", "MOS_RDSON_BAND_ORDER", "MOS_RDSON_NONPOSITIVE", ctx, out, any);
        if (const json* dies = array_at(datasheet, "dies", "dies"))
            for (size_t i = 0; i < dies->size(); ++i) {
                const json* de = at((*dies)[i], "electrical");
                if (de == nullptr || !de->is_object()) continue;
                check_rdson(*de, "dies[" + std::to_string(i) + "].electrical.", "MOS_RDSON_BAND_ORDER",
                            "MOS_RDSON_NONPOSITIVE", ctx, out, any);
            }
        if (!any) {
            skipped.push_back("MOS_RDSON_BAND_ORDER");
            skipped.push_back("MOS_RDSON_NONPOSITIVE");
        }
    }
    // CHECK MOS_RDSON_POINTS_* / MOS_GATE_CHARGE_POINTS_* / MOS_RDSON_VGS_TREND on the package block and every die.
    {
        bool any_r = false, any_q = false;
        if (elec != nullptr && elec->is_object()) check_points(*elec, "electrical.", "MOS", ctx, out, any_r, any_q);
        if (const json* dies = array_at(datasheet, "dies", "dies"))
            for (size_t i = 0; i < dies->size(); ++i) {
                const json* de = at((*dies)[i], "electrical");
                if (de == nullptr || !de->is_object()) continue;
                check_points(*de, "dies[" + std::to_string(i) + "].electrical.", "MOS", ctx, out, any_r, any_q);
            }
        if (!any_r)
            for (const char* c : {"MOS_RDSON_POINTS_HEADLINE", "MOS_RDSON_POINTS_DUPLICATE", "MOS_RDSON_POINTS_NONPOSITIVE",
                                  "MOS_RDSON_POINTS_BAND_ORDER", "MOS_RDSON_VGS_TREND"})
                skipped.push_back(c);
        if (!any_q)
            for (const char* c : {"MOS_GATE_CHARGE_POINTS_HEADLINE", "MOS_GATE_CHARGE_POINTS_DUPLICATE",
                                  "MOS_GATE_CHARGE_POINTS_NONPOSITIVE", "MOS_GATE_CHARGE_POINTS_BAND_ORDER"})
                skipped.push_back(c);
    }
    if (elec == nullptr) {
        // A multi-die part carries one electrical block per die and none at package
        // level; each die's ambientRatings are checked against that die's own T_C
        // rating. The rest of the discrete checks read the package block only.
        if (const json* dies = array_at(datasheet, "dies", "dies")) {
            const auto part_channel = mosfet_channel(at(datasheet, "part"), "part.subType");
            for (size_t i = 0; i < dies->size(); ++i) {
                const json* de = at((*dies)[i], "electrical");
                if (de == nullptr || !de->is_object()) continue;
                const std::string where = "dies[" + std::to_string(i) + "].";
                // The die's T_C = 25 C rating only; a heatsink- or junction-referred point is never one.
                const json* die_idc = at(*de, "continuousDrainCurrent");
                const auto die_tc_idc = case_rating_at_25c(die_idc, where + "electrical.continuousDrainCurrent");
                if (!die_tc_idc && die_idc != nullptr && !die_idc->is_null())
                    skipped.push_back("MOS_AMB_ABOVE_CASE");
                check_ambient_ratings(*de, die_tc_idc, tjmax_amb, where, ctx, out, skipped);
                // A die states its own channel (a complementary pair has one of each);
                // a die that does not inherits the part's.
                auto channel = mosfet_channel(&(*dies)[i], where + "subType");
                if (!channel) channel = part_channel;
                check_body_diode_vf(*de, where + "electrical.", channel, ctx, out, skipped);
                if (integrated_driver) check_integrated_driver_gate(*de, where, ctx, out, skipped);
            }
        }
        skipped.push_back("MOS_*");
        return;
    }
    std::string tech = norm_tech(at(datasheet, "part", "technology"));
    if (integrated_driver) check_integrated_driver_gate(*elec, "", ctx, out, skipped);
    else skipped.push_back("MOS_INTEGRATED_DRIVER_GATE");

    // CHECK (NEW): capacitance hierarchy. C_rss is C_gd, a component of both
    // C_iss (C_gs + C_gd) and C_oss (C_ds + C_gd), so Crss > 0, Coss >= Crss and
    // Ciss > Crss are structural: breaking one is IMPOSSIBLE (MOS_CAP_HIERARCHY).
    // Coss == Crss means C_ds rounds away: onsemi FDS6673BZ-F085 prints 600 pF typical
    // for both and its two curves merge at that voltage. Stored as printed, flagged
    // SUSPICIOUS as MOS_CAP_COSS_CRSS (Alf ruling 2027-01-02).
    // Ciss > Coss is only the usual case, not physics: real sheets print Coss >= Ciss
    // (ROHM R6003KND3 Ciss 185 pF < Coss 205 pF at 25 V; Infineon IPB083N15N5LF
    // 160 pF < 740 pF). Stored as printed, flagged SUSPICIOUS under its own code
    // MOS_CAP_CISS_COSS (Alf ruling 2026-12-25).
    auto ciss = scalar_at(*elec, {"inputCapacitance"});
    auto coss = scalar_at(*elec, {"outputCapacitance"});
    auto crss = scalar_at(*elec, {"reverseTransferCapacitance"});
    if (ciss && coss && crss) {
        if (!(*crss > 0 && *coss >= *crss && *ciss > *crss)) {
            std::ostringstream m;
            m << "capacitance order violated: require Crss>0, Coss>=Crss, Ciss>Crss; Ciss="
              << *ciss << " Coss=" << *coss << " Crss=" << *crss;
            emit(out, ctx, "MOS_CAP_HIERARCHY", Severity::Impossible, *crss, 0, m.str());
        } else if (!(*ciss > *coss)) {
            std::ostringstream m;
            m << "Coss >= Ciss (usual order is Ciss>Coss; some sheets print it): Ciss="
              << *ciss << " Coss=" << *coss << " Crss=" << *crss;
            emit(out, ctx, "MOS_CAP_CISS_COSS", Severity::Suspicious, *coss, *ciss, m.str());
        } else if (*coss == *crss) {
            emit(out, ctx, "MOS_CAP_COSS_CRSS", Severity::Suspicious, *coss, *crss,
                 fmt("Coss equals Crss (C_ds rounds away) [F]", *coss, *crss));
        }
    } else {
        skipped.push_back("MOS_CAP_HIERARCHY");
        skipped.push_back("MOS_CAP_CISS_COSS");
        skipped.push_back("MOS_CAP_COSS_CRSS");
    }

    // CHECK (NEW): gate-charge hierarchy.
    auto qg = scalar_at(*elec, {"totalGateCharge"});
    auto qgs = scalar_at(*elec, {"gateSourceCharge"});
    auto qgd = scalar_at(*elec, {"gateDrainCharge"});
    if (qg && qgs && qgd && *qg > 0) {
        double sum = *qgs + *qgd;
        if (*qgs > *qg || *qgd > *qg || sum > *qg * thr::MOS_QG_SUM_SLACK)
            emit(out, ctx, "MOS_CHARGE_HIERARCHY", Severity::Impossible, sum, *qg,
                 fmt("Qgs+Qgd exceeds total Qg", sum, *qg));
    } else {
        skipped.push_back("MOS_CHARGE_HIERARCHY");
    }

    // CHECK (NEW): gate-threshold window + ordering + technology band.
    // P-channel parts carry negative Vth / Vgs; reason about MAGNITUDES so the
    // sign convention does not masquerade as a violation.
    const json* vthf = at(*elec, "gateThresholdVoltage");
    double vth_mag = 0;  // representative |Vth|, reused by the Vgs headroom check
    if (vthf) {
        auto nom = scalar_at(*vthf, {"nominal"});
        auto mn = scalar_at(*vthf, {"minimum"});
        auto mx = scalar_at(*vthf, {"maximum"});
        // Ordering: nominal must lie within the [min,max] bracket. Convention-
        // agnostic — P-channel datasheets label Vth min/max by magnitude in some
        // catalog records and by signed value in others, so neither pure signed nor
        // pure magnitude ordering is correct. We flag only a nominal outside the
        // bracket, which is a true error under either convention.
        if (nom && mn && mx) {
            double lo = std::min(*mn, *mx), hi = std::max(*mn, *mx);
            if (*nom < lo - 1e-9 || *nom > hi + 1e-9)
                emit(out, ctx, "MOS_VTH_WINDOW", Severity::Impossible, *nom, 0,
                     "Vth nominal outside [minimum, maximum] bracket");
        }
        double lo = thr::MOS_VTH_SI_LO, hi = thr::MOS_VTH_SI_HI;
        if (tech_has(tech, "sic")) { lo = thr::MOS_VTH_SIC_LO; hi = thr::MOS_VTH_SIC_HI; }
        else if (tech_has(tech, "gan")) { lo = thr::MOS_VTH_GAN_LO; hi = thr::MOS_VTH_GAN_HI; }
        // The band holds a TYPICAL threshold. A nominal is one, and so (to a fair
        // approximation) is the middle of a stated [min, max]. A LONE bound is not:
        // a lone maximum says only that the typical lies below it, so it can show a
        // threshold too LOW (max < lo) and never one too high; a lone minimum, the
        // reverse. Reading a lone 6.5 V maximum as the typical flagged 208 real
        // Littelfuse rows. A lone NEGATIVE bound is a P-channel value, and P-channel
        // records label min/max by magnitude in some rows and by signed value in
        // others (see the ordering check above), so it is not known which edge it
        // bounds and the band check is skipped, not guessed.
        std::optional<double> typical;
        if (nom) typical = std::fabs(*nom);
        else if (mn && mx) typical = 0.5 * (std::fabs(*mn) + std::fabs(*mx));
        if (typical) {
            vth_mag = *typical;
            if (vth_mag > 0 && (vth_mag < lo || vth_mag > hi))
                emit(out, ctx, "MOS_VTH_WINDOW", Severity::Suspicious, vth_mag, 0,
                     fmt("|Vth| outside expected band for technology", vth_mag));
        } else if (mn && !mx && *mn > 0) {
            if (*mn > hi)
                emit(out, ctx, "MOS_VTH_WINDOW", Severity::Suspicious, *mn, hi,
                     fmt("Vth minimum above the technology's typical band [V]", *mn, hi));
        } else if (mx && !mn && *mx > 0) {
            if (*mx < lo)
                emit(out, ctx, "MOS_VTH_WINDOW", Severity::Suspicious, *mx, lo,
                     fmt("Vth maximum below the technology's typical band [V]", *mx, lo));
        } else if ((mn && !mx && *mn < 0) || (mx && !mn && *mx < 0)) {
            skipped.push_back("MOS_VTH_WINDOW");
        }
    } else {
        skipped.push_back("MOS_VTH_WINDOW");
    }

    // CHECK: gate-drive coherence (SUSPICIOUS, never IMPOSSIBLE). The old check
    // compared abs-max Vgs to Vth(max) and mass-invalidated real ROHM/Infineon SiC
    // parts whose gateThresholdVoltage field is polluted with the recommended gate-
    // DRIVE window (~15 V), not the true ~3 V threshold. The correct invariant uses
    // the Rds(on) test drive (onResistanceVgs): it must exceed |Vth(max)| and stay
    // within |gateSourceVoltageMax|.
    auto vgsmax = scalar_at(*elec, {"gateSourceVoltageMax"});
    auto vdrive = scalar_at(*elec, {"onResistanceVgs"});

    // CHECK (NEW): the gate rating is a gate-oxide rating. Magnitude, so the
    // P-channel sign convention does not matter.
    if (vgsmax && std::fabs(*vgsmax) > thr::MOS_VGS_MAX_ABS_IMP)
        emit(out, ctx, "MOS_VGS_MAX_RATING", Severity::Impossible, std::fabs(*vgsmax),
             thr::MOS_VGS_MAX_ABS_IMP,
             fmt("|gateSourceVoltageMax| exceeds any gate-oxide rating [V] (a watt or "
                 "another column, not a gate limit)",
                 std::fabs(*vgsmax), thr::MOS_VGS_MAX_ABS_IMP));

    if (vdrive && vthf) {
        auto vthmax = scalar_at(*vthf, {"maximum"});
        if (!vthmax) vthmax = scalar_at(*vthf, {"nominal"});
        if (vthmax && std::fabs(*vdrive) <= std::fabs(*vthmax))
            emit(out, ctx, "MOS_VGS_VS_VTH", Severity::Suspicious, std::fabs(*vdrive),
                 std::fabs(*vthmax),
                 fmt("onResistanceVgs <= |Vth(max)|: Rds(on) drive could not enhance the device",
                     std::fabs(*vdrive), std::fabs(*vthmax)));
    }
    if (vdrive && vgsmax && std::fabs(*vdrive) > std::fabs(*vgsmax) + 1e-9)
        emit(out, ctx, "MOS_VGS_VS_VTH", Severity::Suspicious, std::fabs(*vdrive),
             std::fabs(*vgsmax),
             fmt("onResistanceVgs exceeds |gateSourceVoltageMax| (drive above abs-max rating)",
                 std::fabs(*vdrive), std::fabs(*vgsmax)));

    // The case-referred T_C = 25 C drain-current rating, which every check below that
    // uses `idc` assumes (MOS_IDC_VS_THERMAL holds the case at 25 C). From the list form
    // only a case point at 25 C counts: a point referred to the HEATSINK (SAS
    // currentRatingPoint reference "heatsink", T_H) or to the JUNCTION (reference
    // "junction", T_J; TI LMG3410R070 "40 A at T_J = 25 C") is not a case rating and a case
    // point at another temperature is not the 25 C one -- neither is derated or
    // substituted. A rating with no such point skips those checks, named in `skipped`.
    // Where the sheet prints more than one figure (SAS 126f669 limitedBy: silicon-limited
    // and package-limited at 25 C, or a package limit printed without a temperature), the
    // rating is the LOWEST applicable one (Alf 2026-12-31; see case_rating_at_25c): it is
    // the current the part may carry continuously. A list holding only figures without a
    // temperature has no 25 C rating and skips the same checks.
    const json* idc_field = at(*elec, "continuousDrainCurrent");
    auto idc = case_rating_at_25c(idc_field, "continuousDrainCurrent");
    if (!idc && idc_field != nullptr && !idc_field->is_null())
        for (const char* c : {"MOS_IPULSE_VS_IDC", "MOS_IDC_VS_THERMAL", "MOS_PD_VS_IDC",
                              "MOS_AMB_ABOVE_CASE", "MOS_TA_IN_TC_FIELD"})
            skipped.push_back(c);

    // CHECK: pulsed drain current must be >= continuous (magnitude — P-ch negative).
    auto ipulse = scalar_at(*elec, {"pulsedDrainCurrent"});
    if (idc && ipulse && std::fabs(*ipulse) + 1e-9 < std::fabs(*idc))
        emit(out, ctx, "MOS_IPULSE_VS_IDC", Severity::Impossible, *ipulse, *idc,
             fmt("|pulsedDrainCurrent| < |continuousDrainCurrent|", std::fabs(*ipulse),
                 std::fabs(*idc)));

    // CHECK: body-diode forward voltage (band, sign by channel, bound order).
    check_body_diode_vf(*elec, "electrical.", mosfet_channel(at(datasheet, "part"), "part.subType"),
                        ctx, out, skipped);

    // CHECK (NEW): power vs thermal consistency Pdiss ~ (Tjmax-25)/Rth(j-c).
    auto pdiss = scalar_at(*elec, {"powerDissipation"});
    auto ron = scalar_at(*elec, {"onResistance"});
    auto rthjc = scalar_at(datasheet, {"thermal", "thermalResistanceJunctionCase"});
    auto tjmax = scalar_at(datasheet, {"thermal", "junctionTemperatureMax"});

    // CHECK (NEW): a Coss/Crss pair generated by a closed-form formula instead of
    // measured (ABT #531, 67 rows, 2026-09-04 fabrication sweep): outputCapacitance
    // = onResistance^2 * 10^k EXACTLY, for an integer k, AND
    // reverseTransferCapacitance = outputCapacitance/10 EXACTLY.
    //
    // ABT (adversarial review, 2026-09-04): the original comment here overclaimed.
    // Of the 12 "cleared by the conjunction" rows the first version cited as proof,
    // 8 had NO reverseTransferCapacitance field AT ALL -- they were cleared by a
    // missing field the librarian exists to backfill, not by a genuinely different
    // ratio. Of the remaining 4 that DID carry Crss, only some sat far from 0.1;
    // one (onsemi NTBG050N120SC1) sits at 0.088, one datasheet-rounding away from
    // firing. And a false positive was CONSTRUCTED, not hypothetical: Ron=0.1 ohm,
    // Coss=100 pF, Crss=10 pF are ordinary 1-significant-figure datasheet typicals
    // for a small 100 V/100 mOhm SMD part, and they satisfy both conditions EXACTLY
    // -- three round numbers rounded to one sig fig can coincide with this formula
    // by pure chance, and nothing in the record's own Ron/Coss/Crss triplet can
    // tell that apart from a generator's output. The fix is the SAME one used
    // elsewhere in this fabrication sweep: require a search-query citation (see
    // has_search_query_citation, helpers.hpp) as a second, independent signal --
    // real datasheet typicals essentially never ALSO carry a search-engine-query
    // "citation". This drops recall from 67/67 to 66/67 (the one loss, Wolfspeed
    // C3M0016120D, was independently disproven by other means already) while
    // closing the constructed false positive (a real IRF/onsemi-style typical with
    // a real manufacturer citation no longer qualifies).
    //
    // Also: this check currently fires on ZERO live mosfet records (all 67 known
    // matches are already quarantined) -- it is a REGRESSION GUARD against this
    // exact generator reappearing, not an active detector proven against today's
    // corpus. Say so plainly: a clean sweep of live data is not evidence the rule
    // generalizes, only that this specific batch is gone.
    //
    // SUSPICIOUS: a generative/statistical signature, not a physics violation.
    if (ron && coss && *ron > 0 && *coss > 0) {
        double log_ratio = std::log10(*coss / (*ron * *ron));
        double nearest_k = std::round(log_ratio);
        if (std::fabs(log_ratio - nearest_k) < 1e-6 && crss && *crss > 0) {
            double crss_ratio = *crss / *coss;
            if (std::fabs(crss_ratio - 0.1) < 1e-6 &&
                has_search_query_citation(datasheet, ctx.component_obj))
                emit(out, ctx, "MOS_CAP_FORMULA", Severity::Suspicious, *coss, *ron,
                     fmt("outputCapacitance = onResistance^2*10^k and "
                         "reverseTransferCapacitance = outputCapacitance/10 EXACTLY, AND the "
                         "citation is a search query -- a generated pair, not two independent "
                         "measurements",
                         *coss, *ron));
        }
    }
    // The ceiling comes from thermal_power_ceiling(), not from Rth(j-c) alone:
    // it is the MAXIMUM over the references the record carries, so a row whose
    // j-c and j-a values sit in each other's fields is judged by the smaller
    // resistance rather than accused, and a row carrying only Rth(j-a) is
    // SKIPPED outright (Vishay SIHP065N60E-GE3 stores a real 250 W Ptot with
    // only a 62 K/W j-a path -- 124x the 2.0 W that reference implies -- and was
    // the adversarial review's near-miss false accusation).
    if (pdiss && *pdiss > 0) {
        auto ceiling = thermal_power_ceiling(datasheet);
        if (!ceiling) {
            skipped.push_back("MOS_POWER_THERMAL");
        } else {
            double pmax = *ceiling;
            double ratio = *pdiss / pmax;
            // Upper bound only: datasheets often rate Pdiss at an elevated case
            // temperature (giving ratio < 1), so the lower bound was a false-positive.
            if (ratio > thr::MOS_PTHERMAL_RATIO_SUS)
                emit(out, ctx, "MOS_POWER_THERMAL", Severity::Suspicious, *pdiss, pmax,
                     fmt("powerDissipation exceeds thermal limit (Tjmax-25)/Rth(j-c) [W]", *pdiss, pmax));
        }
    }

    // CHECK (NEW): the rated continuous drain current against the record's own
    // thermal path. ABT #500: a TO-247 record carrying a sibling package's thermal
    // table is internally consistent between Ptot and Rth(j-c) -- both come from the
    // same wrong row -- so MOS_POWER_THERMAL above cannot see it. What gives it away
    // is that the die cannot conduct its own rated current through that thermal path:
    // IPW80R280P7 stored 16 A through 0.28 ohm (71.7 W cold) behind a 3.5 K/W path
    // good for 35.7 W, where the TO-247 datasheet says 1.2 K/W / 101 W.
    if (idc && ron && rthjc && tjmax && *ron > 0 && *rthjc > 0 && *tjmax > 25.0) {
        // Isolated packages (FullPAK / TO-220F / TO-220CFM / TO-3PF) are rated at
        // a duty cycle their vendors STATE on the Id row -- Infineon "Maximum Duty
        // Cycle D = 0.50", YAGEO XSemi "Maximum duty cycle D=0.5", both quoted in
        // full beside MOS_IDC_RATED_DUTY_CYCLE_ISO. The loss at the rated point is
        // therefore D*Id^2*Ron, and this check used to leave the factor out. It
        // showed: over 9,629 live rows the check produced 33 findings, all of them
        // isolated full-mold packages, and the SMALLEST excess was 2.004x -- the
        // floor of the surviving band was the constant the check had forgotten.
        // Applying D lands those 33 at 1.00-1.80x, i.e. at their rating, which is
        // what "limited by Tj,max" means. Every one of the 33 is a faithful
        // transcription: its stored powerDissipation equals (Tjmax-25)/Rth(j-c) to
        // within 0.64%.
        //
        // D is NOT applied to a bare package. Nothing in a bare datasheet states
        // one, and halving the loss globally would exactly undo the check: the
        // exhibit it was written for, a TO-247 IPW80R280P7 wearing its FullPak
        // sibling's thermal table, sits at 2.008x and would drop to 1.004x.
        //
        // One bar for both classes now. The isolated IMPOSSIBLE threshold is
        // unchanged in effect -- 2.0x on the duty-corrected loss IS the 4.0x on
        // the uncorrected loss it used to be -- and the 2.0-4.0x Suspicious band
        // it used to report is deleted rather than rescaled, because that band was
        // the duty cycle. What remains of the residual after D (1.00-1.80x) is
        // inside Ron typ-vs-max plus the undocumented package substitution
        // Infineon's own footnote admits to ("TO-220 equivalent": the Id is quoted
        // against a bare TO-220's thermal path while Ptot is the FullPAK's), so
        // the check cannot adjudicate an isolated part's vendor-rated Id at that
        // resolution and must not pretend to.
        std::string pkg = norm_tech(at(datasheet, "part", "case"));
        bool isolated = is_isolated_power_package(pkg);
        double duty = isolated ? thr::MOS_IDC_RATED_DUTY_CYCLE_ISO : 1.0;
        double pcond = duty * (*idc) * (*idc) * (*ron);  // at the 25 C Rds(on)
        double pmax = (*tjmax - 25.0) / *rthjc;          // case held at 25 C
        if (pcond > pmax * thr::MOS_IDC_THERMAL_RATIO_IMP)
            emit(out, ctx, "MOS_IDC_VS_THERMAL", Severity::Impossible, pcond, pmax,
                 fmt("conduction loss at the rated continuous drain current, at the duty "
                     "cycle the package class is rated for, exceeds (Tjmax-25)/Rth(j-c) [W]",
                     pcond, pmax));
    }

    // CHECK (NEW): powerDissipation that is really an on-resistance. The May-2026
    // Vishay import wrote the grid's r_DS(on)-at-4.5-V column (P7016) into the
    // watt field (P7008) on 961 records -- SiRS4300DP, a 680 A part, stored
    // 0.00068 "W". Ohms in a watt field land orders of magnitude below any
    // package rating, so test against the package the drain rating implies rather
    // than against the ohm value itself.
    if (pdiss && idc && std::fabs(*idc) >= thr::MOS_PD_IDC_A && *pdiss < thr::MOS_PD_IDC_W)
        emit(out, ctx, "MOS_PD_VS_IDC", Severity::Impossible, *pdiss, thr::MOS_PD_IDC_W,
             fmt("powerDissipation below any package able to carry the rated continuous "
                 "drain current [W]", *pdiss, thr::MOS_PD_IDC_W));

    // CHECK (NEW): a totalGateCharge that is not gate charge. ABT #512 -- 2 nC on a
    // Vishay 80 V / 5.5 mohm / 72 A die (the grid's real Qg is 55 nC), and onsemi's
    // parametric export publishes Q_gs under its "Qg Typ @ VGS = 10 V" heading.
    // Ron and Qg both scale with channel width in opposite directions, so their
    // product is a die-area-independent technology constant; see the thresholds.
    if (qg && ron && *qg > 0 && *ron > 0) {
        double fom = *ron * (*qg);  // ohm*C
        double floor = tech_has(tech, "gan") ? thr::MOS_QG_RON_FOM_GAN_IMP
                                             : thr::MOS_QG_RON_FOM_SI_IMP;
        if (fom < floor)
            emit(out, ctx, "MOS_QG_VS_RON", Severity::Impossible, fom, floor,
                 fmt("onResistance*totalGateCharge below the switching figure of merit "
                     "any real die reaches [ohm*C] (the charge field holds another "
                     "quantity)", fom, floor));
    } else {
        skipped.push_back("MOS_QG_VS_RON");
    }

    // CHECK (NEW, advisory): specific-Ron floor proxy Ron*Vds^2 by technology.
    auto vds = scalar_at(*elec, {"drainSourceVoltage"});
    if (ron && vds && *ron > 0 && *vds > 0) {
        double metric = *ron * (*vds) * (*vds);  // ohm*V^2
        double floor = thr::MOS_RON_VDS2_SI_SUS;
        if (tech_has(tech, "sic")) floor = thr::MOS_RON_VDS2_SIC_SUS;
        else if (tech_has(tech, "gan")) floor = thr::MOS_RON_VDS2_GAN_SUS;
        if (metric < floor)
            emit(out, ctx, "MOS_RON_FLOOR", Severity::Suspicious, metric, floor,
                 fmt("Ron*Vds^2 below silicon-limit proxy for technology", metric, floor));
    }

    // CHECK (NEW, adversarial physics review 2026-09-04): the SAME Ron*Qg figure
    // of merit as MOS_QG_VS_RON above, but floored PER VOLTAGE CLASS. That check
    // uses one global silicon floor, which is necessarily set by the best 30 V
    // logic-level die and is therefore ~100x too permissive for a 600 V part --
    // FDP22N50 (55 mohm*nC on a 500 V part), STL240N6F7 (a 60 V family recorded
    // at 650 V) and IXTX3N250L (2500 V recorded at 8.3 mohm against a datasheet
    // that says under 10 OHMS) all cleared it.
    //
    // The FOM is die-area independent but NOT voltage independent: specific Ron
    // and gate charge per unit width both climb steeply with blocking voltage, so
    // no amount of die area lets a 600 V superjunction reach a 30 V die's FOM.
    // See the thresholds header for the calibrated per-class population.
    //
    // SUSPICIOUS, never Impossible. Three of the eight live hits are Navitas
    // GaNFast parts whose ELECTRICALS are right and whose technology field wrongly
    // reads "Si" -- the record IS wrong, but the wrong field is the label, so this
    // must not block a shard build.
    if (qg && ron && vds && *qg > 0 && *ron > 0 && *vds >= thr::MOS_FOM_VCLASS_MIN_VDS) {
        double fom = *ron * (*qg);  // ohm*C
        double floor;
        if (tech_has(tech, "gan")) {
            floor = thr::MOS_FOM_GAN_SUS;
        } else if (tech_has(tech, "sic")) {
            floor = thr::MOS_FOM_SIC_SUS;
        } else if (*vds < 400) {
            floor = thr::MOS_FOM_SI_200_SUS;
        } else if (*vds <= 700) {
            floor = thr::MOS_FOM_SI_400_SUS;
        } else if (*vds <= 1200) {
            floor = thr::MOS_FOM_SI_700_SUS;
        } else {
            floor = thr::MOS_FOM_SI_1200_SUS;
        }
        if (fom < floor)
            emit(out, ctx, "MOS_FOM_VCLASS", Severity::Suspicious, fom, floor,
                 fmt("onResistance*totalGateCharge below the switching figure of merit "
                     "this technology reaches at this blocking voltage [ohm*C] (one of "
                     "Ron, Qg, Vds or the technology label is wrong)", fom, floor));
    } else if (!(qg && ron && vds)) {
        skipped.push_back("MOS_FOM_VCLASS");
    }

    // electrical.ambientRatings[] checks 1-5 (see check_ambient_ratings).
    check_ambient_ratings(*elec, idc, tjmax, "", ctx, out, skipped);

    // CHECK 7 (SUSPICIOUS, never blocking): a T_A figure in the T_C field. An
    // ambient-class package (SO-8, SOT-23, TSOP-6 ...) has no case-referred rating
    // on its datasheet; when such a record nonetheless stores continuousDrainCurrent
    // with no ambientRatings, AND its powerDissipation equals (Tjmax - 25)/R_th(j-a)
    // -- the board-mounted P_D, not a case one -- the I_D beside it is almost
    // certainly the T_A = 25 C row filed as T_C (census: 9 of 9 comparable SO-8 /
    // TSOP-6 / SOT-23 sheets). Not blocking: the number is a real datasheet figure
    // in the wrong slot, and moving it is a migration, not a rejection.
    if (idc && pdiss && *pdiss > 0 && tjmax && *tjmax > 25.0 && !elec->contains("ambientRatings")) {
        auto rja = scalar_at(datasheet, {"thermal", "thermalResistanceJunctionAmbient"});
        if (rja && *rja > 0 &&
            std::fabs(*pdiss * *rja / (*tjmax - 25.0) - 1.0) <= thr::MOS_AMB_PD_THERMAL_TOL) {
            std::string case_raw = string_or_empty(at(datasheet, "part", "case"));
            if (case_raw.empty()) case_raw = string_or_empty(at(datasheet, "mechanical", "case"));
            std::string mfr, pn = string_or_empty(at(datasheet, "part", "partNumber"));
            if (ctx.component_obj != nullptr) {
                mfr = string_or_empty(at(*ctx.component_obj, "manufacturerInfo", "name"));
                if (pn.empty())
                    pn = string_or_empty(at(*ctx.component_obj, "manufacturerInfo", "reference"));
            }
            if (is_ambient_class_package(case_raw, mfr, pn))
                emit(out, ctx, "MOS_TA_IN_TC_FIELD", Severity::Suspicious, *pdiss,
                     (*tjmax - 25.0) / *rja,
                     fmt("ambient-class package with continuousDrainCurrent and no "
                         "ambientRatings, whose powerDissipation equals (Tjmax-25)/R_th(j-a): "
                         "likely a T_A = 25 C rating stored in the T_C field [W]",
                         *pdiss, (*tjmax - 25.0) / *rja));
        }
    }
}

// SAS power module. Its switch block reuses the discrete mosfet electrical shape by
// $ref, so the schema accepts electrical.switch.ambientRatings -- but a power module
// is a baseplate part rated at its case/heatsink, never board-mounted at an ambient
// temperature. An ambient rating there is the wrong datasheet or the wrong family.
void check_power_modules(const json& datasheet, const Ctx& ctx, std::vector<Finding>& out,
                         std::vector<std::string>& skipped) {
    const json* sw = at(datasheet, "electrical", "switch");
    // CHECK MOD_TIME_BAND_ORDER: a MOSFET-module switch position reuses the
    // discrete mosfet electrical shape and the co-pack diode the diode shape, so
    // their switching / recovery times are bands too (see MOSFET_TIMES).
    {
        bool any = false;
        if (sw != nullptr && sw->is_object())
            check_time_bands(*sw, MOSFET_TIMES, "electrical.switch.", "MOD_TIME_BAND_ORDER", ctx,
                             out, any);
        const json* dio = at(datasheet, "electrical", "diode");
        if (dio != nullptr && dio->is_object())
            check_time_bands(*dio, DIODE_TIMES, "electrical.diode.", "MOD_TIME_BAND_ORDER", ctx,
                             out, any);
        if (!any) skipped.push_back("MOD_TIME_BAND_ORDER");
    }
    // CHECK MOD_DIODE_BAND_ORDER: the co-pack diode's forwardVoltage and
    // reverseLeakageCurrent are dimensionWithTolerance (Alf ruling 231), same ordering
    // as the discrete diode's DIO_VF_BAND_ORDER / DIO_IR_BAND_ORDER.
    {
        bool any = false;
        if (const json* dio = at(datasheet, "electrical", "diode"); dio != nullptr && dio->is_object()) {
            check_time_bands(*dio, {"forwardVoltage"}, "electrical.diode.", "MOD_DIODE_BAND_ORDER",
                             ctx, out, any, "V");
            check_time_bands(*dio, {"reverseLeakageCurrent"}, "electrical.diode.",
                             "MOD_DIODE_BAND_ORDER", ctx, out, any, "A");
        }
        if (!any) skipped.push_back("MOD_DIODE_BAND_ORDER");
    }

    // CHECK MOD_RDSON_BAND_ORDER / MOD_RDSON_NONPOSITIVE: a MOSFET-module switch position's R_DS(on) is the same
    // dimensionWithTolerance as the discrete part's (an IGBT switch carries none).
    {
        bool any = false;
        if (sw != nullptr && sw->is_object())
            check_rdson(*sw, "electrical.switch.", "MOD_RDSON_BAND_ORDER", "MOD_RDSON_NONPOSITIVE", ctx, out, any);
        if (!any) {
            skipped.push_back("MOD_RDSON_BAND_ORDER");
            skipped.push_back("MOD_RDSON_NONPOSITIVE");
        }
    }
    // CHECK MOD_RDSON_POINTS_* / MOD_GATE_CHARGE_POINTS_* / MOD_RDSON_VGS_TREND on a MOSFET-module switch position.
    {
        bool any_r = false, any_q = false;
        if (sw != nullptr && sw->is_object()) check_points(*sw, "electrical.switch.", "MOD", ctx, out, any_r, any_q);
        if (!any_r)
            for (const char* c : {"MOD_RDSON_POINTS_HEADLINE", "MOD_RDSON_POINTS_DUPLICATE", "MOD_RDSON_POINTS_NONPOSITIVE",
                                  "MOD_RDSON_POINTS_BAND_ORDER", "MOD_RDSON_VGS_TREND"})
                skipped.push_back(c);
        if (!any_q)
            for (const char* c : {"MOD_GATE_CHARGE_POINTS_HEADLINE", "MOD_GATE_CHARGE_POINTS_DUPLICATE",
                                  "MOD_GATE_CHARGE_POINTS_NONPOSITIVE", "MOD_GATE_CHARGE_POINTS_BAND_ORDER"})
                skipped.push_back(c);
    }
    if (sw == nullptr || !sw->is_object()) {
        skipped.push_back("MOD_SWITCH_AMBIENT_RATINGS");
        return;
    }
    const json* amb = array_at(*sw, "ambientRatings", "electrical.switch.ambientRatings");
    if (amb != nullptr)
        emit(out, ctx, "MOD_SWITCH_AMBIENT_RATINGS", Severity::Suspicious,
             static_cast<double>(amb->size()), 0,
             "power-module switch carries electrical.switch.ambientRatings: a module is rated "
             "at its case/baseplate, not board-mounted at an ambient temperature");
}

}  // namespace tas
