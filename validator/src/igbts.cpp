// SPDX-License-Identifier: MIT
// IGBT physics checks. `datasheet` is the igbt datasheetInfo object:
//   electrical.{collectorEmitterVoltage,continuousCollectorCurrent,
//     collectorEmitterSaturation}. continuousCollectorCurrent is a bare number
//     (Tc = 25 C) or a list of {value, temperature[, reference]} points (SAS igbt.json);
//     a point's reference is case (T_C, also when absent), heatsink (T_H) or junction (T_J).
#include "tas_validator/helpers.hpp"
#include "tas_validator/thresholds.hpp"
#include "tas_validator/validator.hpp"

#include <sstream>
#include <string>

namespace tas {

void check_igbts(const json& datasheet, const Ctx& ctx, std::vector<Finding>& out,
                 std::vector<std::string>& skipped) {
    const json* elec = at(datasheet, "electrical");
    if (elec == nullptr) {
        skipped.push_back("IGBT_*");
        return;
    }
    auto Vces = scalar_at(*elec, {"collectorEmitterVoltage"});
    // continuousCollectorCurrent is SAS's rating union: a bare number (the Tc = 25 C
    // rating, by the schema's definition) or a list of {value, temperature} points.
    // Every check below bounds a current at ANY case temperature (a rating can only
    // fall as Tc rises, so a 25 C ceiling is a ceiling for every point), so each one
    // runs over every point and none needs a 25 C value. A future check that does
    // need the 25 C rating must take the point stated at 25 C, or push its code to
    // `skipped` when there is none -- never derate or extrapolate one.
    // A point referred to the HEATSINK (reference "heatsink", T_H) or the JUNCTION
    // (reference "junction", T_J) is not a case rating and is never read as one. The two checks below still run on it, on
    // purpose: positivity holds at any reference, and the magnitude ceiling bounds a
    // current at any temperature measured anywhere on the thermal path (with heat
    // flowing, the case is hotter than the heatsink, so a rating at T_H = x is never
    // above the rating at T_C = x; the ceiling is a magnitude bound and holds for a
    // T_J-referred rating too). Its message says T_H / T_J, never Tc. A case-25 C check must use case_rating_at_25c().
    // A point WITHOUT a temperature (SAS 126f669, a package limit printed in a footnote)
    // and a silicon- or package-limited point (limitedBy) are checked the same way, for
    // the same reason: both checks bound a printed current figure whatever its
    // condition or kind. Neither needs the temperature, so nothing here reads one that
    // is absent. A silicon / package pair at one temperature is two figures, each
    // bounded by itself; they are never compared with each other.
    const json* Ic_field = at(*elec, "continuousCollectorCurrent");
    const bool Ic_listed = Ic_field != nullptr && Ic_field->is_array();
    const auto Ic_points = current_rating_points(Ic_field, "continuousCollectorCurrent");
    auto Vcesat = scalar_at(*elec, {"collectorEmitterSaturation"});

    // CHECK (NEW): positivity.
    if (Vces && *Vces <= 0)
        emit(out, ctx, "IGBT_POSITIVITY", Severity::Impossible, *Vces, 0,
             "collectorEmitterVoltage <= 0");
    for (const auto& pt : Ic_points) {
        const double Ic = pt.value;
        std::string at_tc;  // a bare number keeps its message unchanged
        if (Ic_listed) {
            std::ostringstream os;
            if (pt.temperature) {
                switch (pt.reference) {
                    case RatingReference::Case: os << " at Tc="; break;
                    case RatingReference::Heatsink: os << " at T_H="; break;
                    case RatingReference::Junction: os << " at T_J="; break;
                }
                os << *pt.temperature << " C";
            } else {
                // SAS 126f669: a figure the sheet prints with no temperature. Nothing
                // is put in its place; the message says so.
                os << " without temperature";
            }
            switch (pt.limit) {
                case RatingLimit::Unlabelled: break;
                case RatingLimit::Silicon: os << " (silicon-limited)"; break;
                case RatingLimit::Package: os << " (package-limited)"; break;
            }
            at_tc = os.str();
        }
        if (Ic <= 0)
            emit(out, ctx, "IGBT_POSITIVITY", Severity::Impossible, Ic, 0,
                 "continuousCollectorCurrent" + at_tc + " <= 0");

        // CHECK (NEW): magnitude sanity. Catches PN-digit-leak / unit-slip garbage
        // (a 16,000,000 A part passed before). Largest real module Ic ~3.6 kA, Vces ~4.5 kV.
        if (Ic > 0) {
            if (Ic > thr::IGBT_IC_IMP)
                emit(out, ctx, "IGBT_IC_RANGE", Severity::Impossible, Ic, thr::IGBT_IC_IMP,
                     fmt("continuousCollectorCurrent" + at_tc + " implausibly high [A]", Ic,
                         thr::IGBT_IC_IMP));
            else if (Ic > thr::IGBT_IC_SUS)
                emit(out, ctx, "IGBT_IC_RANGE", Severity::Suspicious, Ic, thr::IGBT_IC_SUS,
                     fmt("continuousCollectorCurrent" + at_tc + " very high [A]", Ic,
                         thr::IGBT_IC_SUS));
        }
    }
    if (Vces && *Vces > 0) {
        if (*Vces > thr::IGBT_VCES_IMP)
            emit(out, ctx, "IGBT_VCES_RANGE", Severity::Impossible, *Vces, thr::IGBT_VCES_IMP,
                 fmt("collectorEmitterVoltage implausibly high [V]", *Vces, thr::IGBT_VCES_IMP));
        else if (*Vces > thr::IGBT_VCES_SUS)
            emit(out, ctx, "IGBT_VCES_RANGE", Severity::Suspicious, *Vces, thr::IGBT_VCES_SUS,
                 fmt("collectorEmitterVoltage very high [V]", *Vces, thr::IGBT_VCES_SUS));
    }

    // CHECK (NEW): Vce(sat) range. The SUS upper ceiling is Vces-dependent —
    // 1600-1700 V parts legitimately reach ~7 V Vce(sat).
    if (Vcesat) {
        if (*Vcesat < thr::IGBT_VCESAT_HARD_LO || *Vcesat > thr::IGBT_VCESAT_HARD_HI) {
            emit(out, ctx, "IGBT_VCESAT_RANGE", Severity::Impossible, *Vcesat, 0,
                 fmt("Vce(sat) outside (0.3,8) V", *Vcesat));
        } else {
            double sus_hi = (Vces && *Vces > thr::IGBT_VCESAT_HV_VCES)
                                ? thr::IGBT_VCESAT_SUS_HI_HV
                                : thr::IGBT_VCESAT_SUS_HI;
            if (*Vcesat < thr::IGBT_VCESAT_SUS_LO || *Vcesat > sus_hi)
                emit(out, ctx, "IGBT_VCESAT_RANGE", Severity::Suspicious, *Vcesat, sus_hi,
                     fmt("Vce(sat) outside typical range for rated Vces", *Vcesat, sus_hi));
        }
    } else {
        skipped.push_back("IGBT_VCESAT_RANGE");
    }

    // CHECK (NEW): saturation voltage must be a small fraction of the rated CE voltage.
    if (Vces && Vcesat && *Vcesat >= *Vces)
        emit(out, ctx, "IGBT_VCESAT_VS_VCES", Severity::Impossible, *Vcesat, *Vces,
             fmt("Vce(sat) >= rated collectorEmitterVoltage", *Vcesat, *Vces));

    // CHECK (NEW, cross-parameter): Vce(sat)/Vces ratio band. Catches a part whose
    // Vce(sat) and Vces are each individually plausible but jointly incoherent.
    if (Vces && Vcesat && *Vces > 0 && *Vcesat > 0) {
        double ratio = *Vcesat / *Vces;
        if (ratio < thr::IGBT_VCESAT_RATIO_LO || ratio > thr::IGBT_VCESAT_RATIO_HI)
            emit(out, ctx, "IGBT_VCESAT_RATIO", Severity::Suspicious, ratio, 0,
                 fmt("Vce(sat)/Vces ratio outside typical 0.0003..0.02", ratio));
    }
}

}  // namespace tas
