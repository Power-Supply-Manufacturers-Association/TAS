// SPDX-License-Identifier: MIT
// Controller (CTAS) physics checks. `datasheet` is the controller datasheetInfo:
//   function.{category,channelCount,maxPhaseCount}, electrical.{supplyVoltage,
//   switchingFrequencyMin/Max, uvlo[], isolation, gateDrive, shuntReference,
//   syncRectifier, ...}, thermal.{thermalResistanceJunctionAmbient,
//   thermalResistanceJunctionCase,maximumJunctionTemperature}.
// CTAS is the unified schema for every control IC (PWM / LLC / PFC / multiphase /
// phase-shift / sync-rect controllers, isolated & non-isolated gate drivers,
// references, shunt regulators, sense amps, hot-swap/eFuse). Most checks are
// STRUCTURAL ordering invariants every real controller obeys regardless of category;
// the magnitude bounds are deliberately wide (control ICs span huge parameter ranges).
#include "tas_validator/helpers.hpp"
#include "tas_validator/thresholds.hpp"
#include "tas_validator/validator.hpp"

#include <cmath>
#include <cstddef>
#include <string>

namespace tas {

namespace {

// A NEGATIVE LINEAR REGULATOR (CTAS 9c1127e: L7908CV, ADP7182), decided from the
// record's own typed fields and nothing else. It states electrical.linearRegulator,
// at least one of its ground-referred rail voltages is below zero, and none is above
// zero. The rail voltages are the ones CTAS's same-side-of-ground rule names
// (supplyVoltage, supplyVoltageAbsoluteMax, linearRegulator.outputVoltage,
// linearRegulator.adjustableRange) and fixedOutput.voltage; every stated bound of a
// {minimum|nominal|maximum} field counts. referenceVoltage is NOT evidence: a
// negative reference never makes a part a negative regulator. A record with rails on
// both sides of ground is not one either, so it keeps the positive-rail checks and
// its negative value is flagged as before.
bool is_negative_linear_regulator(const json& elec) {
    const json* lr = at(elec, "linearRegulator");
    if (lr == nullptr || !lr->is_object()) return false;
    bool below = false;
    bool above = false;
    const auto note_number = [&](const json& n) {
        if (!n.is_number()) return;  // a JSON boolean is not a number here
        const double v = n.get<double>();
        if (v < 0) below = true;
        if (v > 0) above = true;
    };
    const auto note = [&](const json* field) {
        if (field == nullptr) return;
        if (field->is_object()) {
            for (const char* k : {"minimum", "nominal", "maximum"})
                if (field->contains(k)) note_number((*field)[k]);
        } else {
            note_number(*field);
        }
    };
    note(at(elec, "supplyVoltage"));
    note(at(elec, "supplyVoltageAbsoluteMax"));
    note(at(*lr, "outputVoltage"));
    note(at(*lr, "adjustableRange"));
    note(at(elec, "fixedOutput", "voltage"));
    return below && !above;
}

}  // namespace

void check_controllers(const json& datasheet, const Ctx& ctx, std::vector<Finding>& out,
                       std::vector<std::string>& skipped) {
    // Both magnitude bounds below are keyed on the CTAS function.category
    // discriminator -- one global bound judged a gate driver and a PWM controller
    // identically and its entire live output was false positives (see
    // CTL_CATEGORY_LIMITS in thresholds.hpp). An absent/non-string category falls
    // to the widest row, never to a narrow one.
    std::string category;
    if (const json* fnc = at(datasheet, "function", "category"))
        if (fnc->is_string()) category = fnc->get<std::string>();
    const thr::CtlCategoryLimit& lim = thr::ctl_category_limit(category.c_str());

    // --- function-level invariant: maxPhaseCount >= channelCount ---
    if (const json* fn = at(datasheet, "function")) {
        auto ch = scalar_at(*fn, {"channelCount"});
        auto ph = scalar_at(*fn, {"maxPhaseCount"});
        if (ch && ph && *ph < *ch)
            emit(out, ctx, "CTL_PHASE_COUNT", Severity::Impossible, *ph, *ch,
                 fmt("maxPhaseCount < channelCount", *ph, *ch));
        if (ph && *ph > thr::CTL_PHASE_IMP)
            emit(out, ctx, "CTL_PHASE_COUNT", Severity::Impossible, *ph, thr::CTL_PHASE_IMP,
                 fmt("maxPhaseCount implausibly high", *ph, thr::CTL_PHASE_IMP));
        else if (ph && *ph > thr::CTL_PHASE_SUS)
            emit(out, ctx, "CTL_PHASE_COUNT", Severity::Suspicious, *ph, thr::CTL_PHASE_SUS,
                 fmt("maxPhaseCount high (real max ~20)", *ph, thr::CTL_PHASE_SUS));
    }

    const json* elec = at(datasheet, "electrical");
    if (elec == nullptr) {
        skipped.push_back("CTL_*");
        // thermal can still be checked below.
    }

    if (elec != nullptr) {
        // --- supply-voltage ordering + absolute-max coherence ---
        auto svmin = scalar_at(*elec, {"supplyVoltage", "minimum"});
        auto svmax = scalar_at(*elec, {"supplyVoltage", "maximum"});
        auto svabs = scalar_at(*elec, {"supplyVoltageAbsoluteMax"});
        // Voltages of a negative linear regulator are stored signed to its ground
        // (CTAS 9c1127e), bounds in numeric order: the ordering check is unchanged,
        // the sign checks below compare magnitudes for such a part only.
        const bool negreg = is_negative_linear_regulator(*elec);
        if (svmin && svmax && *svmin > *svmax)
            emit(out, ctx, "CTL_SUPPLY_ORDER", Severity::Impossible, *svmin, *svmax,
                 fmt("supplyVoltage minimum > maximum", *svmin, *svmax));
        if (svabs && (negreg ? *svabs == 0 : *svabs <= 0))
            emit(out, ctx, "CTL_POSITIVITY", Severity::Impossible, *svabs, 0,
                 "supplyVoltageAbsoluteMax <= 0");
        if (svabs && svmax && *svabs > 0 && *svabs < *svmax)
            emit(out, ctx, "CTL_SUPPLY_ABSMAX", Severity::Impossible, *svabs, *svmax,
                 fmt("supplyVoltageAbsoluteMax below the operating-maximum VCC", *svabs, *svmax));
        // The same coherence on a negative rail: the operating extreme is the MINIMUM
        // (the most negative input), and the absolute maximum lies at or beyond it.
        if (negreg && svabs && svmin && *svabs < 0 && *svabs > *svmin)
            emit(out, ctx, "CTL_SUPPLY_ABSMAX", Severity::Impossible, *svabs, *svmin,
                 fmt("supplyVoltageAbsoluteMax inside the operating range of a negative rail "
                     "(smaller in magnitude than the operating minimum)", *svabs, *svmin));

        // --- switching-frequency ordering ---
        auto fmin = scalar_at(*elec, {"switchingFrequencyMin"});
        auto fmax = scalar_at(*elec, {"switchingFrequencyMax"});
        if (fmin && fmax && *fmin > *fmax)
            emit(out, ctx, "CTL_FREQ_ORDER", Severity::Impossible, *fmin, *fmax,
                 fmt("switchingFrequencyMin > switchingFrequencyMax", *fmin, *fmax));

        // --- UVLO: turn-on (start) must sit above turn-off (stop). Only for a
        // positive (VCC-side) rail: a negative-rail VEE UVLO (e.g. UCC21737 rising
        // -3.1 V / falling -2.6 V) has more-negative = on, so the raw ordering flips
        // and would false-fire. Gate on both thresholds > 0. ---
        if (elec->contains("uvlo") && (*elec)["uvlo"].is_array()) {
            for (const auto& u : (*elec)["uvlo"]) {
                if (!u.is_object()) continue;
                auto start = scalar_at(u, {"startThreshold"});
                auto stop = scalar_at(u, {"stopThreshold"});
                if (start && stop && *start > 0 && *stop > 0 && *start <= *stop)
                    emit(out, ctx, "CTL_UVLO_ORDER", Severity::Impossible, *start, *stop,
                         fmt("UVLO startThreshold <= stopThreshold (turn-on must exceed turn-off)",
                             *start, *stop));
            }
        }

        // --- isolation barrier ordering. Only surge >= withstand and surge >= working
        // are universal: surge & working are peak, withstand is RMS (×√2 to peak), and
        // on wide-body parts withstand DECOUPLES from working (withstand can sit below
        // the peak working voltage), so withstand-vs-working is NOT enforced. ---
        if (const json* iso = at(*elec, "isolation")) {
            auto work = scalar_at(*iso, {"workingVoltage"});
            auto withs = scalar_at(*iso, {"withstandVoltageRms"});
            auto surge = scalar_at(*iso, {"surgeVoltage"});
            if (surge && withs && *surge < *withs)  // peak surge below RMS withstand: impossible
                emit(out, ctx, "CTL_ISO_ORDER", Severity::Impossible, *surge, *withs,
                     fmt("surgeVoltage below withstandVoltageRms", *surge, *withs));
            if (surge && work && *surge < *work)
                emit(out, ctx, "CTL_ISO_ORDER", Severity::Impossible, *surge, *work,
                     fmt("surgeVoltage below workingVoltage", *surge, *work));
            auto creep = scalar_at(*iso, {"creepage"});
            auto clear = scalar_at(*iso, {"clearance"});
            if (creep && clear && *creep > 0 && *clear > 0 && *creep < *clear)
                emit(out, ctx, "CTL_ISO_CREEP", Severity::Impossible, *creep, *clear,
                     fmt("creepage < clearance (surface path shorter than air path)", *creep,
                         *clear));
        }

        // --- shunt-reference cathode-current window ordering ---
        if (const json* sh = at(*elec, "shuntReference")) {
            auto imin = scalar_at(*sh, {"minCathodeCurrent"});
            auto imax = scalar_at(*sh, {"maxCathodeCurrent"});
            if (imin && imax && *imin > *imax)
                emit(out, ctx, "CTL_SHUNT_CATHODE", Severity::Impossible, *imin, *imax,
                     fmt("minCathodeCurrent > maxCathodeCurrent", *imin, *imax));
        }

        // --- sync-rectifier VDS turn-on threshold is negative by construction ---
        if (const json* sr = at(*elec, "syncRectifier")) {
            if (auto ton = scalar_at(*sr, {"turnOnThreshold"}))
                if (*ton >= 0)
                    emit(out, ctx, "CTL_SR_THRESHOLD", Severity::Suspicious, *ton, 0,
                         fmt("sync-rectifier turnOnThreshold should be negative (VDS sense) [V]",
                             *ton));
        }

        // --- maximum duty cycle is a fraction in [0,1] ---
        if (auto dmax = scalar_at(*elec, {"maxDutyCycle"}))
            if (*dmax < 0 || *dmax > 1)
                emit(out, ctx, "CTL_DUTY_RANGE", Severity::Impossible, *dmax, 1.0,
                     fmt("maxDutyCycle outside [0,1]", *dmax));

        // --- dead time must fit inside the switching period (deadTime < 1/fmax) ---
        if (fmax && *fmax > 0)
            if (auto dt = scalar_at(*elec, {"deadTime"}))
                if (*dt > 0 && *dt >= 1.0 / *fmax)
                    emit(out, ctx, "CTL_DEADTIME", Severity::Impossible, *dt, 1.0 / *fmax,
                         fmt("deadTime >= switching period (1/switchingFrequencyMax) [s]", *dt,
                             1.0 / *fmax));

        // --- dead time per pin setting (CTAS e658995 gateDrive.deadTimePoints). The circuit
        // chooses the setting AND the frequency, so a long setting only has to fit the longest
        // period the part runs at: at or beyond 1/switchingFrequencyMin no operating point has
        // room for it. Where only the highest frequency is stated the longest period is not
        // known, and a point that does not fit the shortest one is SUSPICIOUS. A part without
        // a stated frequency (NCP51820, a gate driver) has no period to compare with.
        if (const json* gd = at(*elec, "gateDrive"))
            if (const json* pts = array_at(*gd, "deadTimePoints", "gateDrive.deadTimePoints"))
                for (std::size_t i = 0; i < pts->size(); ++i) {
                    const std::string l = "gateDrive.deadTimePoints[" + std::to_string(i) + "]";
                    const json& p = (*pts)[i];
                    if (!p.is_object()) throw MalformedField(l + " is not an object");
                    const json* band = at(p, "deadTime");
                    const auto dt = scalar(band, l + ".deadTime");
                    if (!dt) throw MalformedField(l + " states no deadTime");
                    for (const auto& b : band_order_violations(band, l + ".deadTime"))
                        emit(out, ctx, "CTL_BAND_ORDER", Severity::Impossible, b.lower_value,
                             b.upper_value,
                             fmt(l + ".deadTime." + b.lower + " exceeds its " + b.upper + " [s]",
                                 b.lower_value, b.upper_value));
                    if (fmin && *fmin > 0) {
                        if (*dt >= 1.0 / *fmin)
                            emit(out, ctx, "CTL_DEADTIME", Severity::Impossible, *dt, 1.0 / *fmin,
                                 fmt(l + ".deadTime >= longest switching period "
                                         "(1/switchingFrequencyMin) [s]", *dt, 1.0 / *fmin));
                    } else if (fmax && *fmax > 0 && *dt >= 1.0 / *fmax) {
                        emit(out, ctx, "CTL_DEADTIME", Severity::Suspicious, *dt, 1.0 / *fmax,
                             fmt(l + ".deadTime >= shortest switching period "
                                     "(1/switchingFrequencyMax; no minimum stated) [s]", *dt,
                                 1.0 / *fmax));
                    }
                }

        // --- magnitude bounds (wide; catch unit-error / fabricated values) ---
        const std::string for_cat =
            std::string(" for category ") + (category.empty() ? "<unset>" : category);
        if (svabs && (*svabs > 0 || negreg)) {
            // Only the MAGNITUDE is bounded on a negative regulator (-35 V is 35 V).
            const double svabs_mag = negreg ? std::fabs(*svabs) : *svabs;
            if (svabs_mag > thr::CTL_VABSMAX_IMP)
                emit(out, ctx, "CTL_SUPPLY_RANGE", Severity::Impossible, *svabs,
                     thr::CTL_VABSMAX_IMP,
                     fmt("supplyVoltageAbsoluteMax beyond any IC breakdown class -- unit error [V]",
                         *svabs, thr::CTL_VABSMAX_IMP));
            else if (svabs_mag > lim.vabsmax_sus)
                emit(out, ctx, "CTL_SUPPLY_RANGE", Severity::Suspicious, *svabs, lim.vabsmax_sus,
                     fmt("supplyVoltageAbsoluteMax high" + for_cat + " [V]", *svabs,
                         lim.vabsmax_sus));
        }
        if (fmax && *fmax > 0) {
            if (*fmax > thr::CTL_FREQ_IMP)
                emit(out, ctx, "CTL_FREQ_RANGE", Severity::Impossible, *fmax, thr::CTL_FREQ_IMP,
                     fmt("switchingFrequencyMax beyond any switching silicon -- unit error [Hz]",
                         *fmax, thr::CTL_FREQ_IMP));
            else if (*fmax > lim.freq_sus)
                emit(out, ctx, "CTL_FREQ_RANGE", Severity::Suspicious, *fmax, lim.freq_sus,
                     fmt("switchingFrequencyMax high" + for_cat + " [Hz]", *fmax, lim.freq_sus));
        }
        if (auto vref = scalar_at(*elec, {"referenceVoltage"})) {
            // A negative regulator's reference sits below its ground (ADP7182 -1.22 V):
            // its magnitude is bounded like any other reference, and 0 stays impossible.
            const double vref_mag = negreg ? std::fabs(*vref) : *vref;
            if (vref_mag <= 0 || vref_mag > thr::CTL_VREF_IMP)
                emit(out, ctx, "CTL_REF_RANGE", Severity::Impossible, *vref, thr::CTL_VREF_IMP,
                     fmt("referenceVoltage out of range [V]", *vref));
            else if (vref_mag < thr::CTL_VREF_SUS_LO || vref_mag > thr::CTL_VREF_SUS_HI)
                emit(out, ctx, "CTL_REF_RANGE", Severity::Suspicious, *vref, 0,
                     fmt("referenceVoltage outside typical 0.4..12 V", *vref));
        }
        if (const json* cm = at(*elec, "currentMode"))
            if (auto cs = scalar_at(*cm, {"maxThresholdVoltage"})) {
                // maxThresholdVoltage is a SIGNED comparator threshold: positive for
                // source/series sensing (UC384x +1.0 V), negative for return-path
                // sensing (UCC2806x, ICE3PCS01G at -0.2 V). Only the MAGNITUDE is
                // bounded; the sign carries real datasheet information.
                const double cs_mag = std::fabs(*cs);
                if (cs_mag == 0.0 || cs_mag > thr::CTL_CS_THRESH_IMP)
                    emit(out, ctx, "CTL_CS_THRESHOLD", Severity::Impossible, *cs,
                         thr::CTL_CS_THRESH_IMP,
                         fmt("current-mode |maxThresholdVoltage| out of range [V]", cs_mag,
                             thr::CTL_CS_THRESH_IMP));
                else if (cs_mag > thr::CTL_CS_THRESH_SUS)
                    emit(out, ctx, "CTL_CS_THRESHOLD", Severity::Suspicious, *cs,
                         thr::CTL_CS_THRESH_SUS,
                         fmt("current-mode |maxThresholdVoltage| high [V]", cs_mag,
                             thr::CTL_CS_THRESH_SUS));
            }

        // --- gate-drive magnitude bounds ---
        if (const json* gd = at(*elec, "gateDrive")) {
            for (const char* k : {"sourceCurrentPeak", "sinkCurrentPeak"})
                if (auto i = scalar_at(*gd, {k})) {
                    if (*i > thr::CTL_GATE_I_IMP)
                        emit(out, ctx, "CTL_GATE_DRIVE", Severity::Impossible, *i,
                             thr::CTL_GATE_I_IMP,
                             fmt(std::string("gateDrive.") + k + " implausibly high [A]", *i,
                                 thr::CTL_GATE_I_IMP));
                    else if (*i > thr::CTL_GATE_I_SUS)
                        emit(out, ctx, "CTL_GATE_DRIVE", Severity::Suspicious, *i,
                             thr::CTL_GATE_I_SUS,
                             fmt(std::string("gateDrive.") + k + " high for a driver [A]", *i,
                                 thr::CTL_GATE_I_SUS));
                }
            if (auto dv = scalar_at(*gd, {"driveVoltage"})) {
                if (*dv > thr::CTL_DRIVE_V_IMP)
                    emit(out, ctx, "CTL_GATE_DRIVE", Severity::Impossible, *dv, thr::CTL_DRIVE_V_IMP,
                         fmt("gateDrive.driveVoltage implausibly high [V]", *dv,
                             thr::CTL_DRIVE_V_IMP));
                else if (*dv > thr::CTL_DRIVE_V_SUS)
                    emit(out, ctx, "CTL_GATE_DRIVE", Severity::Suspicious, *dv, thr::CTL_DRIVE_V_SUS,
                         fmt("gateDrive.driveVoltage high [V]", *dv, thr::CTL_DRIVE_V_SUS));
            }
            if (auto pd = scalar_at(*gd, {"propagationDelay"})) {
                if (*pd > thr::CTL_PROP_DELAY_IMP)
                    emit(out, ctx, "CTL_GATE_DRIVE", Severity::Impossible, *pd,
                         thr::CTL_PROP_DELAY_IMP,
                         fmt("gateDrive.propagationDelay implausibly long [s]", *pd,
                             thr::CTL_PROP_DELAY_IMP));
                else if (*pd > thr::CTL_PROP_DELAY_SUS)
                    emit(out, ctx, "CTL_GATE_DRIVE", Severity::Suspicious, *pd,
                         thr::CTL_PROP_DELAY_SUS,
                         fmt("gateDrive.propagationDelay long [s]", *pd, thr::CTL_PROP_DELAY_SUS));
            }
        }

        // --- isolation magnitude bounds ---
        if (const json* iso = at(*elec, "isolation")) {
            if (auto viso = scalar_at(*iso, {"withstandVoltageRms"})) {
                if (*viso > thr::CTL_ISO_VISO_IMP)
                    emit(out, ctx, "CTL_ISO_RANGE", Severity::Impossible, *viso,
                         thr::CTL_ISO_VISO_IMP,
                         fmt("withstandVoltageRms implausibly high [V]", *viso,
                             thr::CTL_ISO_VISO_IMP));
                else if (*viso > thr::CTL_ISO_VISO_SUS)
                    emit(out, ctx, "CTL_ISO_RANGE", Severity::Suspicious, *viso,
                         thr::CTL_ISO_VISO_SUS,
                         fmt("withstandVoltageRms very high [V]", *viso, thr::CTL_ISO_VISO_SUS));
            }
            if (auto cmti = scalar_at(*iso, {"cmti"})) {
                if (*cmti > thr::CTL_CMTI_IMP)
                    emit(out, ctx, "CTL_ISO_RANGE", Severity::Impossible, *cmti, thr::CTL_CMTI_IMP,
                         fmt("cmti implausibly high [V/s]", *cmti, thr::CTL_CMTI_IMP));
                else if (*cmti > thr::CTL_CMTI_SUS)
                    emit(out, ctx, "CTL_ISO_RANGE", Severity::Suspicious, *cmti, thr::CTL_CMTI_SUS,
                         fmt("cmti very high [V/s]", *cmti, thr::CTL_CMTI_SUS));
            }
        }

        // --- gate-drive positivity (peak currents / edge times are non-negative) ---
        if (const json* gd = at(*elec, "gateDrive"))
            for (const char* k : {"sourceCurrentPeak", "sinkCurrentPeak", "riseTime", "fallTime",
                                  "propagationDelay", "minPulseWidth"})
                if (auto v = scalar_at(*gd, {k}))
                    if (*v < 0)
                        emit(out, ctx, "CTL_POSITIVITY", Severity::Impossible, *v, 0,
                             std::string("gateDrive.") + k + " < 0");
    }

    // --- protections[] (CTAS e658995): brown-in level and a trip printed as a pin current ---
    if (const json* prots = array_at(datasheet, "protections", "protections"))
        for (std::size_t i = 0; i < prots->size(); ++i) {
            const json& p = (*prots)[i];
            const std::string l = "protections[" + std::to_string(i) + "]";
            if (!p.is_object()) throw MalformedField(l + " is not an object");
            // Brown-in above brown-out: the converter starts again on the RISING line, and
            // without a gap it would chatter at the trip level. Like ends are compared
            // (NCP1568: 109 / 113 / 118 V over 92 / 98 / 104 V); the two bands may overlap
            // across unlike ends (NCP1618A: restart minimum 103 V, trip maximum 108 V). A bare
            // threshold is the typical, as in CTAS scripts/validate.py.
            if (const json* restart = at(p, "restartThreshold")) {
                const std::string rl = l + ".restartThreshold";
                for (const auto& b : band_order_violations(restart, rl))
                    emit(out, ctx, "CTL_BAND_ORDER", Severity::Impossible, b.lower_value,
                         b.upper_value,
                         fmt(rl + "." + b.lower + " exceeds its " + b.upper + " [V]",
                             b.lower_value, b.upper_value));
                for (const auto& [end, trip] : printed_ends(at(p, "threshold"), l + ".threshold")) {
                    const char* like = end == "minimum"   ? "minimum"
                                       : end == "maximum" ? "maximum"
                                                          : "nominal";
                    const auto r = band_end(restart, like, rl);
                    if (r && *r <= trip)
                        emit(out, ctx, "CTL_RESTART_ORDER", Severity::Impossible, *r, trip,
                             fmt(rl + "." + like + " is not above the trip threshold [V]", *r,
                                 trip));
                }
            }
            // Zero and negative trip currents are refused by the schema; the order of the band
            // is what it cannot compare (NCP1618: 185 / 200 / 215 uA).
            if (const json* sc = at(p, "senseCurrent")) {
                const std::string sl = l + ".senseCurrent.threshold";
                const json* band = at(*sc, "threshold");
                if (band == nullptr) throw MalformedField(sl + " is absent");
                for (const auto& b : band_order_violations(band, sl))
                    emit(out, ctx, "CTL_BAND_ORDER", Severity::Impossible, b.lower_value,
                         b.upper_value,
                         fmt(sl + "." + b.lower + " exceeds its " + b.upper + " [A]",
                             b.lower_value, b.upper_value));
            }
        }

    // --- thermal ordering: junction-to-case <= junction-to-ambient ---
    auto jc = scalar_at(datasheet, {"thermal", "thermalResistanceJunctionCase"});
    auto ja = scalar_at(datasheet, {"thermal", "thermalResistanceJunctionAmbient"});
    if (jc && ja && *jc > *ja)
        emit(out, ctx, "CTL_THERMAL_ORDER", Severity::Impossible, *jc, *ja,
             fmt("thermalResistanceJunctionCase > thermalResistanceJunctionAmbient (case path cannot be "
                 "worse than ambient path)", *jc, *ja));
    if (auto tj = scalar_at(datasheet, {"thermal", "maximumJunctionTemperature"})) {
        if (*tj > thr::CTL_TJMAX_IMP)
            emit(out, ctx, "CTL_TJMAX", Severity::Impossible, *tj, thr::CTL_TJMAX_IMP,
                 fmt("maximumJunctionTemperature implausibly high [degC]", *tj, thr::CTL_TJMAX_IMP));
        else if (*tj > thr::CTL_TJMAX_SUS)
            emit(out, ctx, "CTL_TJMAX", Severity::Suspicious, *tj, thr::CTL_TJMAX_SUS,
                 fmt("maximumJunctionTemperature high [degC]", *tj, thr::CTL_TJMAX_SUS));
    }
}

}  // namespace tas
