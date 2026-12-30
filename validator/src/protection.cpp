// SPDX-License-Identifier: MIT
// Circuit-protection physics checks (EMAS protection.json). `datasheet` is the
// datasheetInfo object: part.{family,formFactor}, electrical (the family's own
// block, selected by part.family), thermal, mechanical.
//
// part.family is a pinned discriminator over a closed oneOf, so each family has
// its own electrical block and its own checks: fuse, resettableFuse (PPTC),
// gasDischargeTube and sparkGap (both carry the sparkover block),
// surgeProtectiveDevice, thermalCutoff, esdSuppressor (polymer / thin-film ESD
// suppressors, EMAS 2026-12-28), electronicCurrentLimiter (solid-state series
// limiters, EMAS 487068b), and fuseHolder (no physics check yet: a holder's
// ratings are independent of one another).
//
// Apart from the electronicCurrentLimiter bands, whose thresholds come from its
// eleven datasheets, only IMPOSSIBLE checks are implemented: each is an ordering a real part cannot
// violate, so it needs no calibration against live rows. The catalogue had no
// protection.ndjson when this file was written (2026-10-18); the SUSPICIOUS
// screens of the proposal (cold-resistance power, speed vs I2t, GDT insulation
// resistance and capacitance, PPTC voltage ceiling, family vs description) wait
// for live rows to set their thresholds.
#include "tas_validator/helpers.hpp"
#include "tas_validator/thresholds.hpp"
#include "tas_validator/validator.hpp"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace tas {

namespace {

// One end of a dimensionWithTolerance (or a bare number, which is its own both
// ends). `lower` picks the guaranteed floor: minimum, else nominal; the upper end
// picks maximum, else nominal. A one-sided bound on the other side gives no such
// end (nullopt): a max-only value has no floor to compare. Never resolves a
// maximum into a floor or a minimum into a ceiling.
std::optional<double> bound_end(const json& node, const char* key, bool lower) {
    if (!node.is_object() || !node.contains(key)) return std::nullopt;
    const json& f = node.at(key);
    if (f.is_number()) return scalar(&f, key);
    if (!f.is_object())
        throw MalformedField(std::string(key) + ": expected number or {nominal,minimum,maximum}, got " +
                             std::string(f.type_name()));
    for (const char* k : {lower ? "minimum" : "maximum", "nominal"})
        if (f.contains(k)) return scalar(&f.at(k), std::string(key) + "." + k);
    if (!f.contains(lower ? "maximum" : "minimum"))
        throw MalformedField(std::string(key) + ": object has no numeric nominal/minimum/maximum");
    return std::nullopt;
}

// ---------------------------------------------------------------- fuse
void check_fuse(const json& e, const Ctx& ctx, std::vector<Finding>& out,
                std::vector<std::string>& skipped) {
    const auto rated = scalar_at(e, {"ratedCurrent"});
    const auto v_ac = scalar_at(e, {"ratedVoltageAc"});
    const auto v_dc = scalar_at(e, {"ratedVoltageDc"});

    // CHECK PRT_FUSE_BREAK_VS_RATED / PRT_FUSE_BREAK_VOLTAGE. A breaking capacity
    // is the largest prospective current the link interrupts at a stated voltage.
    // Below the link's own rated current it would be unable to clear an ordinary
    // overload it is designed to carry (same physics as SWT_INTERRUPT_CAPACITY).
    // A line stated above the link's nominal rated voltage for that kind of supply
    // is SUSPICIOUS, not IMPOSSIBLE (Alf, 2026-12-10): agencies print their own
    // interrupting ratings at their own test voltages, and a real sheet can list
    // one above the nominal rating -- Bel Fuse RST (250 V AC rated) prints a UL
    // "277V AC @ 100A" interrupting rating beside "250V AC @ 35A". Such a line is
    // worth a re-read, not proof the record is wrong.
    const json* bcs = array_at(e, "breakingCapacities", "electrical.breakingCapacities");
    if (bcs == nullptr) {
        skipped.push_back("PRT_FUSE_BREAK_VS_RATED");
        skipped.push_back("PRT_FUSE_BREAK_VOLTAGE");
    } else {
        for (std::size_t i = 0; i < bcs->size(); ++i) {
            const json& bc = (*bcs)[i];
            const std::string where = "electrical.breakingCapacities[" + std::to_string(i) + "]";
            if (!bc.is_object()) throw MalformedField(where + " is not an object");
            const auto cur = scalar_at(bc, {"current"});
            if (cur && rated && *cur < *rated)
                emit(out, ctx, "PRT_FUSE_BREAK_VS_RATED", Severity::Impossible, *cur, *rated,
                     fmt(where + ".current [A] is below the fuse's own ratedCurrent", *cur, *rated));
            const auto volt = scalar_at(bc, {"voltage"});
            if (!volt) continue;
            const auto type = string_at(bc, "voltageType", where + ".voltageType");
            std::optional<double> limit;
            if (type && *type == "ac")
                limit = v_ac;
            else if (type && *type == "dc")
                limit = v_dc;
            else if (v_ac && v_dc)  // acDc or unstated: above EVERY stated rating
                limit = std::max(*v_ac, *v_dc);
            else if (v_ac)
                limit = v_ac;
            else if (v_dc)
                limit = v_dc;
            if (!limit) {
                skipped.push_back("PRT_FUSE_BREAK_VOLTAGE");
                continue;
            }
            if (*volt > *limit)
                emit(out, ctx, "PRT_FUSE_BREAK_VOLTAGE", Severity::Suspicious, *volt, *limit,
                     fmt(where + ".voltage [V] is above the fuse's rated voltage for that supply "
                                 "type",
                         *volt, *limit));
        }
    }

    // CHECK PRT_FUSE_OPENING_ORDER. Each openingTimes line is the band
    // [minimumTime, maximumTime] the link opens in at currentMultiple x I_n.
    //  (a) On one line the minimum cannot exceed the maximum.
    //  (b) Across lines, more current melts the element sooner -- but the bands
    //      of neighbouring lines OVERLAP on real tables, so "a higher multiple's
    //      maximum exceeds a lower multiple's minimum" is NOT a violation: the
    //      IEC 60127-2 time-lag (T) table allows up to 3 s at 4 x I_n while
    //      requiring at least 0.4 s at 2.75 x I_n, and that rule (the original
    //      proposal's) would condemn every T fuse. What no real link can do is
    //      open, at its FASTEST, at a higher multiple LATER than it opens, at its
    //      SLOWEST, at a lower one: min(I2) > max(I1) for I2 > I1. That is the
    //      only cross-line ordering asserted.
    const json* ots = array_at(e, "openingTimes", "electrical.openingTimes");
    if (ots == nullptr) {
        skipped.push_back("PRT_FUSE_OPENING_ORDER");
    } else {
        // multiple -> {smallest minimumTime, largest maximumTime} stated at it
        std::map<double, std::pair<std::optional<double>, std::optional<double>>> band;
        for (std::size_t i = 0; i < ots->size(); ++i) {
            const json& ot = (*ots)[i];
            const std::string where = "electrical.openingTimes[" + std::to_string(i) + "]";
            if (!ot.is_object()) throw MalformedField(where + " is not an object");
            const auto m = scalar_at(ot, {"currentMultiple"});
            const auto tmin = scalar_at(ot, {"minimumTime"});
            const auto tmax = scalar_at(ot, {"maximumTime"});
            if (tmin && tmax && *tmin > *tmax)
                emit(out, ctx, "PRT_FUSE_OPENING_ORDER", Severity::Impossible, *tmin, *tmax,
                     fmt(where + ".minimumTime [s] exceeds its maximumTime", *tmin, *tmax));
            if (!m) continue;
            auto& b = band[*m];
            if (tmin && (!b.first || *tmin < *b.first)) b.first = tmin;
            if (tmax && (!b.second || *tmax > *b.second)) b.second = tmax;
        }
        // std::map iterates in ascending multiple: compare every lower line with
        // every higher one (tables have a handful of lines, so O(n^2) is nothing).
        for (auto lo = band.begin(); lo != band.end(); ++lo) {
            if (!lo->second.second) continue;
            for (auto hi = std::next(lo); hi != band.end(); ++hi) {
                if (!hi->second.first) continue;
                if (*hi->second.first > *lo->second.second)
                    emit(out, ctx, "PRT_FUSE_OPENING_ORDER", Severity::Impossible,
                         *hi->second.first, *lo->second.second,
                         fmt("openingTimes: the fastest opening at " + std::to_string(hi->first) +
                                 " x I_n is slower than the slowest at " +
                                 std::to_string(lo->first) + " x I_n [s]",
                             *hi->second.first, *lo->second.second));
            }
        }
    }

    // CHECK PRT_FUSE_I2T_ORDER. Clearing I2t = melting (pre-arcing) I2t + arcing
    // I2t, so it cannot be smaller -- but only when both describe the same
    // short-circuit regime. A melting I2t stated at a long pre-arcing time
    // includes the heat conducted out of the element and grows with that time,
    // while the clearing I2t is measured at the breaking test in a few ms; see
    // thr::PRT_I2T_ADIABATIC_TIME_S. So the order is asserted only when the
    // melting I2t time is absent (datasheets that omit it print the nominal,
    // short-time value) or within that adiabatic limit.
    // meltingI2t is a dimensionWithTolerance (EMAS 2026-12-05) holding what the
    // sheet prints, often a single bound: the order is impossible only when the
    // clearing I2t's ceiling lies below the melting I2t's floor. A max-only
    // melting I2t (Littelfuse 392) has no floor, so it is not compared.
    const auto melt = bound_end(e, "meltingI2t", /*lower=*/true);
    const auto clear = bound_end(e, "clearingI2t", /*lower=*/false);
    const auto melt_t = scalar_at(e, {"meltingI2tTime"});
    if (!melt || !clear) {
        skipped.push_back("PRT_FUSE_I2T_ORDER");
    } else if (melt_t && *melt_t > thr::PRT_I2T_ADIABATIC_TIME_S) {
        skipped.push_back("PRT_FUSE_I2T_ORDER");
    } else if (*clear < *melt) {
        emit(out, ctx, "PRT_FUSE_I2T_ORDER", Severity::Impossible, *clear, *melt,
             fmt("clearingI2t [A^2 s] is below the meltingI2t (clearing = melting + arcing)",
                 *clear, *melt));
    }
}

// ---------------------------------------------------------------- PPTC
void check_pptc(const json& e, const Ctx& ctx, std::vector<Finding>& out,
                std::vector<std::string>& skipped) {
    const auto hold = scalar_at(e, {"holdCurrent"});
    const auto trip = scalar_at(e, {"tripCurrent"});

    // CHECK PRT_PPTC_TRIP_HOLD: a PPTC carries I_hold indefinitely and must trip
    // at I_trip, so I_trip > I_hold (datasheets print 1.7-3 x).
    if (hold && trip) {
        if (*trip <= *hold)
            emit(out, ctx, "PRT_PPTC_TRIP_HOLD", Severity::Impossible, *trip, *hold,
                 fmt("tripCurrent [A] is not above holdCurrent", *trip, *hold));
    } else {
        skipped.push_back("PRT_PPTC_TRIP_HOLD");
    }

    // CHECK PRT_PPTC_RES_ORDER: the initial resistance band [R_min, R_max] is
    // ordered, and the post-trip resistance R1max -- the device after it has
    // tripped and cooled, which never fully recovers -- cannot be below the
    // smallest initial resistance.
    const auto rmin = scalar_at(e, {"minimumResistance"});
    const auto rmax = scalar_at(e, {"maximumResistance"});
    const auto r1 = scalar_at(e, {"maximumResistanceAfterTrip"});
    if (rmin && rmax && *rmin > *rmax)
        emit(out, ctx, "PRT_PPTC_RES_ORDER", Severity::Impossible, *rmin, *rmax,
             fmt("minimumResistance [Ohm] exceeds maximumResistance", *rmin, *rmax));
    if (rmin && r1 && *r1 < *rmin)
        emit(out, ctx, "PRT_PPTC_RES_ORDER", Severity::Impossible, *r1, *rmin,
             fmt("maximumResistanceAfterTrip [Ohm] is below minimumResistance", *r1, *rmin));
    if (!rmin || (!rmax && !r1)) skipped.push_back("PRT_PPTC_RES_ORDER");

    // CHECK PRT_PPTC_FAULT_VS_HOLD: I_max is the largest fault current the device
    // survives WHILE tripping; a fault smaller than I_trip never trips it, so an
    // I_max below I_trip is not a fault rating at all.
    const auto imax = scalar_at(e, {"maximumFaultCurrent"});
    if (imax && trip) {
        if (*imax < *trip)
            emit(out, ctx, "PRT_PPTC_FAULT_VS_HOLD", Severity::Impossible, *imax, *trip,
                 fmt("maximumFaultCurrent [A] is below tripCurrent", *imax, *trip));
    } else {
        skipped.push_back("PRT_PPTC_FAULT_VS_HOLD");
    }

    // CHECK PRT_PPTC_TTT_CURRENT: the time-to-trip is stated at a fault current
    // that trips the device; below I_trip it is not guaranteed to trip at all.
    const json* ttt = at(e, "timeToTrip");
    const auto ttt_i = ttt != nullptr ? scalar_at(*ttt, {"current"}) : std::nullopt;
    if (ttt_i && trip) {
        if (*ttt_i < *trip)
            emit(out, ctx, "PRT_PPTC_TTT_CURRENT", Severity::Impossible, *ttt_i, *trip,
                 fmt("timeToTrip.current [A] is below tripCurrent", *ttt_i, *trip));
    } else {
        skipped.push_back("PRT_PPTC_TTT_CURRENT");
    }
}

// ---------------------------------------------------------------- GDT / spark gap
void check_sparkover(const json& e, const Ctx& ctx, std::vector<Finding>& out,
                     std::vector<std::string>& skipped) {
    const json* dc = at(e, "dcSparkoverVoltage");
    const auto vmin = band_end(dc, "minimum", "electrical.dcSparkoverVoltage");
    const auto vnom = band_end(dc, "nominal", "electrical.dcSparkoverVoltage");
    const auto vmax = band_end(dc, "maximum", "electrical.dcSparkoverVoltage");

    // CHECK PRT_GDT_SPARKOVER_BAND: the printed DC sparkover tolerance band is
    // ordered, minimum <= nominal <= maximum.
    bool band_bad = false;
    double bv = 0.0, bt = 0.0;
    if (vmin && vmax && *vmin > *vmax) { band_bad = true; bv = *vmin; bt = *vmax; }
    else if (vmin && vnom && *vnom < *vmin) { band_bad = true; bv = *vnom; bt = *vmin; }
    else if (vmax && vnom && *vnom > *vmax) { band_bad = true; bv = *vnom; bt = *vmax; }
    if (band_bad)
        emit(out, ctx, "PRT_GDT_SPARKOVER_BAND", Severity::Impossible, bv, bt,
             fmt("dcSparkoverVoltage band is not ordered minimum <= nominal <= maximum [V]", bv,
                 bt));
    if (static_cast<int>(vmin.has_value()) + vnom.has_value() + vmax.has_value() < 2)
        skipped.push_back("PRT_GDT_SPARKOVER_BAND");

    // CHECK PRT_GDT_IMPULSE_VS_DC: a fast ramp breaks the gas down LATER, at a
    // higher voltage, than the slow DC ramp (the formative delay), so no impulse
    // sparkover can sit below the DC sparkover's guaranteed minimum. Only the
    // printed minimum is used: a nominal is not a bound.
    const json* imp = array_at(e, "impulseSparkoverVoltages", "electrical.impulseSparkoverVoltages");
    if (imp == nullptr || !vmin) {
        skipped.push_back("PRT_GDT_IMPULSE_VS_DC");
    } else {
        for (std::size_t i = 0; i < imp->size(); ++i) {
            const json& line = (*imp)[i];
            const std::string where =
                "electrical.impulseSparkoverVoltages[" + std::to_string(i) + "]";
            if (!line.is_object()) throw MalformedField(where + " is not an object");
            const auto v = scalar_at(line, {"voltage"});
            if (v && *v < *vmin)
                emit(out, ctx, "PRT_GDT_IMPULSE_VS_DC", Severity::Impossible, *v, *vmin,
                     fmt(where + ".voltage [V] is below the DC sparkover minimum", *v, *vmin));
        }
    }

    // CHECK PRT_GDT_ARC_GLOW: after sparkover the discharge passes from glow to
    // arc as the current rises, and the arc burns at a lower voltage than the
    // glow (tens of volts against roughly 60-200 V). The glow in turn sits below
    // the voltage that started the discharge. That voltage is the NOMINAL DC
    // sparkover (Alf ruling 2026-12-30): the printed minimum is the low end of a
    // tolerance band over many tubes, not a bound on one tube's glow voltage --
    // TDK B88069X9550B502 prints a glow of "~200 V" beside 230 V +-20 % (184 V
    // minimum) and was refused by the old comparison with the minimum. A record
    // that prints only the band's ends is judged against the maximum, which no
    // glow voltage can reach either.
    const auto arc = scalar_at(e, {"arcVoltage"});
    const auto glow = scalar_at(e, {"glowVoltage"});
    const auto vstart = vnom ? vnom : vmax;
    if (arc && glow && *arc >= *glow)
        emit(out, ctx, "PRT_GDT_ARC_GLOW", Severity::Impossible, *arc, *glow,
             fmt("arcVoltage [V] is not below glowVoltage", *arc, *glow));
    if (glow && vstart && *glow >= *vstart)
        emit(out, ctx, "PRT_GDT_ARC_GLOW", Severity::Impossible, *glow, *vstart,
             fmt(vnom ? "glowVoltage [V] is not below the DC sparkover nominal"
                      : "glowVoltage [V] is not below the DC sparkover maximum",
                 *glow, *vstart));
    if (!glow || (!arc && !vstart)) skipped.push_back("PRT_GDT_ARC_GLOW");

    // CHECK PRT_GDT_PULSE_ORDER: within ONE waveform, a larger surge wears the
    // electrodes faster, so the device cannot survive MORE operations at a
    // HIGHER current than at a lower one. Different waveforms are never compared
    // (10/700 and 5/320 are separate labels by design, see PEAS surgeWaveform).
    const json* pulses = array_at(e, "impulseDischargeCurrents", "electrical.impulseDischargeCurrents");
    if (pulses == nullptr) {
        skipped.push_back("PRT_GDT_PULSE_ORDER");
    } else {
        struct P { std::string wf; double i; double n; };
        std::vector<P> ps;
        for (std::size_t k = 0; k < pulses->size(); ++k) {
            const json& line = (*pulses)[k];
            const std::string where = "electrical.impulseDischargeCurrents[" + std::to_string(k) + "]";
            if (!line.is_object()) throw MalformedField(where + " is not an object");
            const auto wf = string_at(line, "waveform", where + ".waveform");
            const auto i = scalar_at(line, {"current"});
            const auto n = scalar_at(line, {"operations"});
            if (wf && i && n) ps.push_back({*wf, *i, *n});
        }
        for (const auto& a : ps)
            for (const auto& b : ps)
                if (a.wf == b.wf && b.i > a.i && b.n > a.n)
                    emit(out, ctx, "PRT_GDT_PULSE_ORDER", Severity::Impossible, b.n, a.n,
                         fmt("impulseDischargeCurrents at " + a.wf + ": more operations at " +
                                 std::to_string(b.i) + " A than at " + std::to_string(a.i) + " A",
                             b.n, a.n));
    }
}

// ---------------------------------------------------------------- SPD module
void check_spd(const json& e, const Ctx& ctx, std::vector<Finding>& out,
               std::vector<std::string>& skipped) {
    // CHECK PRT_SPD_IMAX_IN: IEC 61643-11 I_max is the largest single 8/20 surge
    // the module survives, I_n the one it survives repeatedly (15 times), so at
    // the same waveform I_max >= I_n.
    const json* in = at(e, "nominalDischargeCurrent");
    const json* im = at(e, "maximumDischargeCurrent");
    if (in != nullptr && im != nullptr && in->is_object() && im->is_object()) {
        const auto i_n = scalar_at(*in, {"current"});
        const auto i_m = scalar_at(*im, {"current"});
        const auto wf_n = string_at(*in, "waveform", "electrical.nominalDischargeCurrent.waveform");
        const auto wf_m = string_at(*im, "waveform", "electrical.maximumDischargeCurrent.waveform");
        if (i_n && i_m && wf_n && wf_m && *wf_n == *wf_m) {
            if (*i_m < *i_n)
                emit(out, ctx, "PRT_SPD_IMAX_IN", Severity::Impossible, *i_m, *i_n,
                     fmt("maximumDischargeCurrent [A] is below nominalDischargeCurrent at the "
                         "same waveform",
                         *i_m, *i_n));
        } else {
            skipped.push_back("PRT_SPD_IMAX_IN");
        }
    } else {
        skipped.push_back("PRT_SPD_IMAX_IN");
    }

    // CHECK PRT_SPD_UP_UC: the protection level U_p is the residual voltage the
    // module lets through while conducting a surge; it must clear the highest
    // continuous voltage U_c (whose AC peak is sqrt(2) higher still), or the
    // module would conduct on the mains it sits across.
    const auto up = scalar_at(e, {"voltageProtectionLevel"});
    const auto uc = scalar_at(e, {"maximumContinuousOperatingVoltage"});
    if (up && uc) {
        if (*up <= *uc)
            emit(out, ctx, "PRT_SPD_UP_UC", Severity::Impossible, *up, *uc,
                 fmt("voltageProtectionLevel [V] is not above maximumContinuousOperatingVoltage",
                     *up, *uc));
    } else {
        skipped.push_back("PRT_SPD_UP_UC");
    }
}

// ---------------------------------------------------------------- thermal cut-off
void check_tco(const json& e, const Ctx& ctx, std::vector<Finding>& out,
               std::vector<std::string>& skipped) {
    const auto tf = scalar_at(e, {"ratedFunctioningTemperature"});
    const auto th = scalar_at(e, {"holdingTemperature"});
    const auto tm = scalar_at(e, {"maximumTemperatureLimit"});

    // CHECK PRT_TCO_HOLD_VS_TF (IEC 60691): T_h is the highest temperature the
    // device holds for 168 h WITHOUT opening, so it lies below the rated
    // functioning temperature T_f at which it opens.
    if (tf && th) {
        if (*th >= *tf)
            emit(out, ctx, "PRT_TCO_HOLD_VS_TF", Severity::Impossible, *th, *tf,
                 fmt("holdingTemperature [degC] is not below ratedFunctioningTemperature", *th,
                     *tf));
    } else {
        skipped.push_back("PRT_TCO_HOLD_VS_TF");
    }

    // CHECK PRT_TCO_TM_VS_TF (IEC 60691): T_m is the temperature up to which the
    // OPENED device stays open without re-closing or breaking down, so it is at
    // or above T_f. (Optifuse K10B, SEFUSE SF/R and Multicomp BTT rows all print
    // T_h < T_f <= T_m.)
    if (tf && tm) {
        if (*tm < *tf)
            emit(out, ctx, "PRT_TCO_TM_VS_TF", Severity::Impossible, *tm, *tf,
                 fmt("maximumTemperatureLimit [degC] is below ratedFunctioningTemperature", *tm,
                     *tf));
    } else {
        skipped.push_back("PRT_TCO_TM_VS_TF");
    }
}

// ---------------------------------------------------------------- ESD suppressor
// IEC 61000-4-2 test levels 1..4: the contact and air discharge voltages a part
// meeting that level withstands, in V. Constants of the standard, not tuned
// thresholds, so they live here and not in thresholds.hpp.
constexpr double kEsdLevelContactV[4] = {2000.0, 4000.0, 6000.0, 8000.0};
constexpr double kEsdLevelAirV[4] = {2000.0, 4000.0, 8000.0, 15000.0};

// Two esdDischargeTest objects describe the same discharge when both are stated
// and agree on mode and generator voltage. An unstated test is taken as the same
// discharge (sheets that print one test for the whole table state it once).
bool same_esd_test(const json& e, const char* a, const char* b) {
    const json* ta = at(e, a);
    const json* tb = at(e, b);
    if (ta == nullptr || tb == nullptr) return true;
    if (!ta->is_object()) throw MalformedField(std::string("electrical.") + a + " is not an object");
    if (!tb->is_object()) throw MalformedField(std::string("electrical.") + b + " is not an object");
    const auto ma = string_at(*ta, "dischargeMode", std::string("electrical.") + a + ".dischargeMode");
    const auto mb = string_at(*tb, "dischargeMode", std::string("electrical.") + b + ".dischargeMode");
    const auto va = scalar_at(*ta, {"testVoltage"});
    const auto vb = scalar_at(*tb, {"testVoltage"});
    return ma == mb && va == vb;
}

void check_esd(const json& e, const Ctx& ctx, std::vector<Finding>& out,
               std::vector<std::string>& skipped) {
    const auto rated = scalar_at(e, {"ratedVoltage"});

    // CHECK PRT_ESD_CLAMP_VS_TRIGGER. The trigger (peak) voltage is the HIGHEST
    // voltage across the part during the discharge; the clamping voltage is read
    // later in the same discharge, after the part has turned on, so it cannot
    // exceed the peak. Compared only when both are measured under the same
    // discharge (a higher generator voltage raises both).
    //  - the clamp's floor above the trigger's ceiling: IMPOSSIBLE;
    //  - the clamp's ceiling above the trigger's ceiling: SUSPICIOUS (both bounds
    //    can hold, but a sheet printing a looser clamp limit than its peak limit
    //    usually means swapped columns).
    const auto trig_hi = bound_end(e, "triggerVoltage", /*lower=*/false);
    const auto clamp_lo = bound_end(e, "clampingVoltage", /*lower=*/true);
    const auto clamp_hi = bound_end(e, "clampingVoltage", /*lower=*/false);
    if (!trig_hi || (!clamp_lo && !clamp_hi) ||
        !same_esd_test(e, "triggerVoltageTest", "clampingVoltageTest")) {
        skipped.push_back("PRT_ESD_CLAMP_VS_TRIGGER");
    } else if (clamp_lo && *clamp_lo > *trig_hi) {
        emit(out, ctx, "PRT_ESD_CLAMP_VS_TRIGGER", Severity::Impossible, *clamp_lo, *trig_hi,
             fmt("clampingVoltage [V] floor is above the triggerVoltage (peak) ceiling", *clamp_lo,
                 *trig_hi));
    } else if (clamp_hi && *clamp_hi > *trig_hi) {
        emit(out, ctx, "PRT_ESD_CLAMP_VS_TRIGGER", Severity::Suspicious, *clamp_hi, *trig_hi,
             fmt("clampingVoltage [V] ceiling is above the triggerVoltage (peak) ceiling",
                 *clamp_hi, *trig_hi));
    }

    // CHECK PRT_ESD_RATED_VS_CLAMP. The rated voltage is the largest voltage the
    // part carries continuously in its OFF state. A clamp voltage at or below it
    // would mean the triggered part holds the line below its own working voltage
    // and never turns off (same physics as PRT_SPD_UP_UC). Compared with the
    // clamp's ceiling: the part's guaranteed clamp lies at or below it.
    if (!rated || !clamp_hi) {
        skipped.push_back("PRT_ESD_RATED_VS_CLAMP");
    } else if (*rated >= *clamp_hi) {
        emit(out, ctx, "PRT_ESD_RATED_VS_CLAMP", Severity::Impossible, *rated, *clamp_hi,
             fmt("ratedVoltage [V] is not below the clampingVoltage ceiling", *rated, *clamp_hi));
    }

    // CHECK PRT_ESD_LEAKAGE_VOLTAGE. The leakage current is an OFF-state figure,
    // measured at a voltage the part may carry. A test voltage above the rated
    // voltage is a test condition, not a contradiction a part cannot have (as
    // PRT_FUSE_BREAK_VOLTAGE), so it is SUSPICIOUS: worth a re-read.
    const auto leak_v = scalar_at(e, {"leakageCurrentVoltage"});
    if (!rated || !leak_v) {
        skipped.push_back("PRT_ESD_LEAKAGE_VOLTAGE");
    } else if (*leak_v > *rated) {
        emit(out, ctx, "PRT_ESD_LEAKAGE_VOLTAGE", Severity::Suspicious, *leak_v, *rated,
             fmt("leakageCurrentVoltage [V] is above ratedVoltage", *leak_v, *rated));
    }

    // CHECK PRT_ESD_CAPACITANCE_SIGN. An off-state capacitance is positive. Every
    // printed end is checked: no end may be negative, and the typical or upper
    // end (or a bare value) may not be zero. A printed minimum of 0 is real
    // ("0.05 +/- 0.05 pF" on NIC NXED0402) and stays quiet.
    const auto caps = printed_ends(at(e, "capacitance"), "electrical.capacitance");
    if (caps.empty()) skipped.push_back("PRT_ESD_CAPACITANCE_SIGN");
    for (const auto& [end, v] : caps) {
        if (v < 0.0 || (v == 0.0 && end != "minimum"))
            emit(out, ctx, "PRT_ESD_CAPACITANCE_SIGN", Severity::Impossible, v, 0.0,
                 fmt("capacitance." + end + " [F] is not positive", v, 0.0));
    }

    // CHECK PRT_ESD_LEVEL_CONTACT. IEC 61000-4-2 level L means the part withstands
    // the level's contact discharge (2/4/6/8 kV), or its air discharge
    // (2/4/8/15 kV) where contact cannot be applied. A contact withstand rating
    // below the stated level's contact voltage contradicts the level unless the
    // air rating carries it:
    //  - air rating stated and also below the level's air voltage: IMPOSSIBLE
    //    (neither discharge reaches the claimed level);
    //  - air rating not stated: SUSPICIOUS (the level may rest on an air test the
    //    record does not carry).
    // A rating above the level (an understated level) is not flagged.
    const auto level = scalar_at(e, {"esdLevel"});
    const auto contact = scalar_at(e, {"esdVoltageContact"});
    const auto air = scalar_at(e, {"esdVoltageAir"});
    if (!level || !contact) {
        skipped.push_back("PRT_ESD_LEVEL_CONTACT");
    } else {
        const double lv = *level;
        if (lv != 1.0 && lv != 2.0 && lv != 3.0 && lv != 4.0)
            throw MalformedField("electrical.esdLevel: expected 1, 2, 3 or 4");
        const auto idx = static_cast<std::size_t>(lv) - 1;
        const double need_c = kEsdLevelContactV[idx];
        const double need_a = kEsdLevelAirV[idx];
        if (*contact < need_c) {
            if (air && *air < need_a)
                emit(out, ctx, "PRT_ESD_LEVEL_CONTACT", Severity::Impossible, *contact, need_c,
                     fmt("esdVoltageContact and esdVoltageAir [V] are both below the stated "
                         "IEC 61000-4-2 esdLevel's discharge voltages (contact shown)",
                         *contact, need_c));
            else if (!air)
                emit(out, ctx, "PRT_ESD_LEVEL_CONTACT", Severity::Suspicious, *contact, need_c,
                     fmt("esdVoltageContact [V] is below the stated IEC 61000-4-2 esdLevel's "
                         "contact voltage",
                         *contact, need_c));
        }
    }
}

// ---------------------------------------------------------------- electronic current limiter
// Every dimensionWithTolerance of the electronicCurrentLimiter block, with its label.
std::vector<std::pair<std::string, const json*>> ecl_bands(const json& e) {
    std::vector<std::pair<std::string, const json*>> out;
    const auto add = [&out](const json& block, const std::string& prefix,
                            std::initializer_list<const char*> keys) {
        for (const char* k : keys)
            if (const json* f = at(block, k); f != nullptr) out.emplace_back(prefix + k, f);
    };
    const auto block_at = [](const json& parent, const char* key,
                             const std::string& label) -> const json* {
        const json* b = at(parent, key);
        if (b != nullptr && !b->is_object()) throw MalformedField(label + " is not an object");
        return b;
    };
    add(e, "", {"triggerCurrent", "seriesResistance", "resistanceMismatch", "responseTime",
                "quiescentCurrent", "resetVoltage", "resetVoltageReverse"});
    if (const json* m = block_at(e, "lineVoltageMonitor", "electrical.lineVoltageMonitor"))
        add(*m, "lineVoltageMonitor.",
            {"supplyVoltage", "thresholdOffsetVoltage", "supplyCurrent"});
    if (const json* c = block_at(e, "integratedClamp", "electrical.integratedClamp")) {
        add(*c, "integratedClamp.", {"capacitance"});
        for (const char* side : {"positive", "negative"}) {
            const std::string prefix = std::string("integratedClamp.") + side + ".";
            const json* s = block_at(*c, side, "electrical.integratedClamp." + std::string(side));
            if (s == nullptr) continue;
            add(*s, prefix, {"breakdownVoltage", "leakageCurrent"});
            const json* cl = array_at(*s, "clampingVoltages", "electrical." + prefix + "clampingVoltages");
            if (cl == nullptr) continue;
            for (std::size_t i = 0; i < cl->size(); ++i) {
                const std::string where = prefix + "clampingVoltages[" + std::to_string(i) + "]";
                if (!(*cl)[i].is_object()) throw MalformedField(where + " is not an object");
                add((*cl)[i], where + ".", {"voltage"});
            }
        }
    }
    return out;
}

void check_ecl(const json& e, const Ctx& ctx, std::vector<Finding>& out,
               std::vector<std::string>& skipped) {
    // Both ratings are required by EMAS and every check below rests on them, so a
    // record without one is malformed, not merely sparse.
    const auto trigger = printed_ends(at(e, "triggerCurrent"), "electrical.triggerCurrent");
    if (trigger.empty())
        throw MalformedField("electrical.triggerCurrent is required on an electronicCurrentLimiter");
    const auto vimp = scalar_at(e, {"impulseWithstandVoltage"});
    if (!vimp)
        throw MalformedField(
            "electrical.impulseWithstandVoltage is required on an electronicCurrentLimiter");

    // CHECK PRT_ECL_POSITIVITY. A limiter that trips at zero current never conducts, and
    // one that blocks zero volts blocks nothing. The other figures are magnitudes: none
    // may be negative (a sign carried over from a "-0.5 ... +0.5" cell).
    for (const auto& [end, v] : trigger)
        if (v <= 0.0)
            emit(out, ctx, "PRT_ECL_POSITIVITY", Severity::Impossible, v, 0.0,
                 fmt("triggerCurrent." + end + " [A] is not positive", v, 0.0));
    if (*vimp <= 0.0)
        emit(out, ctx, "PRT_ECL_POSITIVITY", Severity::Impossible, *vimp, 0.0,
             fmt("impulseWithstandVoltage [V] is not positive", *vimp, 0.0));
    for (const char* k : {"seriesResistance", "resistanceMismatch", "responseTime",
                          "quiescentCurrent", "resetVoltage", "resetVoltageReverse"})
        for (const auto& [end, v] : printed_ends(at(e, k), std::string("electrical.") + k))
            if (v < 0.0)
                emit(out, ctx, "PRT_ECL_POSITIVITY", Severity::Impossible, v, 0.0,
                     fmt(std::string(k) + "." + end + " is negative", v, 0.0));

    // CHECK PRT_ECL_BAND_ORDER: minimum <= typical <= maximum is what the words mean.
    for (const auto& [label, dim] : ecl_bands(e))
        for (const auto& b : band_order_violations(dim, "electrical." + label))
            emit(out, ctx, "PRT_ECL_BAND_ORDER", Severity::Impossible, b.lower_value,
                 b.upper_value,
                 fmt(label + "." + b.lower + " exceeds its " + b.upper, b.lower_value,
                     b.upper_value));

    // CHECK PRT_ECL_TRIGGER_RANGE: these parts protect signal and telecom lines; a trigger
    // a decade outside every printed value is a unit slip or a wrong column.
    for (const auto& [end, v] : trigger)
        if (v > 0.0 && (v < thr::PRT_ECL_TRIGGER_SUS_LO || v > thr::PRT_ECL_TRIGGER_SUS_HI))
            emit(out, ctx, "PRT_ECL_TRIGGER_RANGE", Severity::Suspicious, v,
                 v < thr::PRT_ECL_TRIGGER_SUS_LO ? thr::PRT_ECL_TRIGGER_SUS_LO
                                                 : thr::PRT_ECL_TRIGGER_SUS_HI,
                 fmt("triggerCurrent." + end + " [A] is outside the band of real limiters", v));

    // CHECK PRT_ECL_WITHSTAND_VS_AC: the tripped part blocks the crest of its continuous AC
    // rating on every cycle, so what it blocks for one short pulse cannot be less.
    const auto vac = scalar_at(e, {"ratedVoltageAc"});
    if (!vac) {
        skipped.push_back("PRT_ECL_WITHSTAND_VS_AC");
    } else {
        const double crest = *vac * std::sqrt(2.0);
        if (*vimp * thr::PRT_ECL_AC_PEAK_ROUNDING < crest)
            emit(out, ctx, "PRT_ECL_WITHSTAND_VS_AC", Severity::Impossible, *vimp, crest,
                 fmt("impulseWithstandVoltage [V] is below the peak of ratedVoltageAc", *vimp,
                     crest));
    }

    // CHECK PRT_ECL_RESET_VS_WITHSTAND: below the reset voltage the part conducts again, so a
    // reset voltage at or above the withstand voltage would mean it never blocks at its rating.
    //  - the reset floor there: IMPOSSIBLE;
    //  - only the reset ceiling there: SUSPICIOUS (a loose limit contradicts nothing).
    bool any_reset = false;
    for (const char* k : {"resetVoltage", "resetVoltageReverse"}) {
        const auto lo = bound_end(e, k, /*lower=*/true);
        const auto hi = bound_end(e, k, /*lower=*/false);
        if (lo || hi) any_reset = true;
        if (lo && *lo >= *vimp)
            emit(out, ctx, "PRT_ECL_RESET_VS_WITHSTAND", Severity::Impossible, *lo, *vimp,
                 fmt(std::string(k) + " [V] floor is not below impulseWithstandVoltage", *lo,
                     *vimp));
        else if (hi && *hi >= *vimp)
            emit(out, ctx, "PRT_ECL_RESET_VS_WITHSTAND", Severity::Suspicious, *hi, *vimp,
                 fmt(std::string(k) + " [V] ceiling is not below impulseWithstandVoltage", *hi,
                     *vimp));
    }
    if (!any_reset) skipped.push_back("PRT_ECL_RESET_VS_WITHSTAND");

    // CHECK PRT_ECL_RESPONSE_RANGE: a MOSFET turning itself off takes tens of ns to about 1 us;
    // milliseconds are a thermal device (a PPTC), picoseconds a unit slip.
    const auto response = printed_ends(at(e, "responseTime"), "electrical.responseTime");
    if (response.empty()) skipped.push_back("PRT_ECL_RESPONSE_RANGE");
    for (const auto& [end, v] : response)
        if (v >= 0.0 && (v < thr::PRT_ECL_RESPONSE_SUS_LO || v > thr::PRT_ECL_RESPONSE_SUS_HI))
            emit(out, ctx, "PRT_ECL_RESPONSE_RANGE", Severity::Suspicious, v,
                 v < thr::PRT_ECL_RESPONSE_SUS_LO ? thr::PRT_ECL_RESPONSE_SUS_LO
                                                  : thr::PRT_ECL_RESPONSE_SUS_HI,
                 fmt("responseTime." + end + " [s] is outside the band of real limiters", v));

    // CHECK PRT_ECL_CHANNELS: a package holds a whole number of limiters, at least one.
    const auto channels = scalar_at(e, {"numberOfChannels"});
    if (!channels) {
        skipped.push_back("PRT_ECL_CHANNELS");
    } else if (*channels < 1.0 || *channels != std::floor(*channels)) {
        emit(out, ctx, "PRT_ECL_CHANNELS", Severity::Impossible, *channels, 1.0,
             fmt("numberOfChannels is not a whole number of at least 1", *channels, 1.0));
    } else if (*channels > thr::PRT_ECL_CHANNELS_SUS_HI) {
        emit(out, ctx, "PRT_ECL_CHANNELS", Severity::Suspicious, *channels,
             thr::PRT_ECL_CHANNELS_SUS_HI,
             fmt("numberOfChannels is more than one package of limiters holds", *channels,
                 thr::PRT_ECL_CHANNELS_SUS_HI));
    }

    // CHECK PRT_ECL_QUIESCENT_VS_TRIGGER: the quiescent current is what still flows after the
    // part has tripped. At or above the trigger current nothing was limited (IMPOSSIBLE on the
    // ends that cannot overlap); a sizeable fraction of it is worth a re-read (SUSPICIOUS).
    const auto iq_lo = bound_end(e, "quiescentCurrent", /*lower=*/true);
    const auto iq_hi = bound_end(e, "quiescentCurrent", /*lower=*/false);
    const auto trig_lo = bound_end(e, "triggerCurrent", /*lower=*/true);
    const auto trig_hi = bound_end(e, "triggerCurrent", /*lower=*/false);
    if (!(iq_lo && trig_hi) && !(iq_hi && trig_lo)) {
        skipped.push_back("PRT_ECL_QUIESCENT_VS_TRIGGER");
    } else if (iq_lo && trig_hi && *iq_lo >= *trig_hi) {
        emit(out, ctx, "PRT_ECL_QUIESCENT_VS_TRIGGER", Severity::Impossible, *iq_lo, *trig_hi,
             fmt("quiescentCurrent [A] floor is not below the triggerCurrent ceiling", *iq_lo,
                 *trig_hi));
    } else if (iq_hi && trig_lo && *iq_hi > *trig_lo * thr::PRT_ECL_IQ_TRIGGER_SUS) {
        emit(out, ctx, "PRT_ECL_QUIESCENT_VS_TRIGGER", Severity::Suspicious, *iq_hi,
             *trig_lo * thr::PRT_ECL_IQ_TRIGGER_SUS,
             fmt("quiescentCurrent [A] ceiling is a large fraction of the triggerCurrent floor",
                 *iq_hi, *trig_lo * thr::PRT_ECL_IQ_TRIGGER_SUS));
    }

    // CHECK PRT_ECL_CLAMP_BREAKDOWN: the integrated clamp is a TVS, off at its working
    // (standoff) voltage, so it breaks down above it. Read on the lowest printed end, with the
    // same guard band as DIO_TVS_ORDERING: a breakdown LIMIT slightly below the working voltage
    // is a sheet convention (SUSPICIOUS), one far below it is a wrong column (IMPOSSIBLE).
    const json* clamp = at(e, "integratedClamp");
    bool any_clamp = false;
    if (clamp != nullptr) {
        for (const char* side : {"positive", "negative"}) {
            const json* s = at(*clamp, side);
            if (s == nullptr) continue;
            const auto vwm = scalar_at(*s, {"workingVoltage"});
            const auto vbr = scalar_at_toward(*s, {"breakdownVoltage"}, BandEnd::Minimum);
            if (!vwm || !vbr) continue;
            any_clamp = true;
            const std::string where = std::string("integratedClamp.") + side;
            if (*vbr < *vwm * thr::DIO_TVS_VBR_VSO_GUARD)
                emit(out, ctx, "PRT_ECL_CLAMP_BREAKDOWN", Severity::Impossible, *vbr, *vwm,
                     fmt(where + ".breakdownVoltage [V] is below its workingVoltage", *vbr, *vwm));
            else if (*vbr < *vwm)
                emit(out, ctx, "PRT_ECL_CLAMP_BREAKDOWN", Severity::Suspicious, *vbr, *vwm,
                     fmt(where + ".breakdownVoltage [V] is in the guard band below its "
                                 "workingVoltage",
                         *vbr, *vwm));
        }
    }
    if (!any_clamp) skipped.push_back("PRT_ECL_CLAMP_BREAKDOWN");
}

}  // namespace

void check_protection(const json& datasheet, const Ctx& ctx, std::vector<Finding>& out,
                      std::vector<std::string>& skipped) {
    const json* part = at(datasheet, "part");
    const auto family =
        part != nullptr ? string_at(*part, "family", "part.family") : std::nullopt;
    if (!family) {
        // The schema requires part.family once a part is described; without it the
        // electrical block cannot be read (each family has its own). Missing data
        // skips, it never reads as valid.
        skipped.push_back("PRT_*");
        return;
    }
    const json* e = at(datasheet, "electrical");
    if (e == nullptr || !e->is_object()) {
        skipped.push_back("PRT_*");
        return;
    }
    if (*family == "fuse")
        check_fuse(*e, ctx, out, skipped);
    else if (*family == "resettableFuse")
        check_pptc(*e, ctx, out, skipped);
    else if (*family == "gasDischargeTube" || *family == "sparkGap")
        check_sparkover(*e, ctx, out, skipped);
    else if (*family == "surgeProtectiveDevice")
        check_spd(*e, ctx, out, skipped);
    else if (*family == "thermalCutoff")
        check_tco(*e, ctx, out, skipped);
    else if (*family == "esdSuppressor")
        check_esd(*e, ctx, out, skipped);
    else if (*family == "electronicCurrentLimiter")
        check_ecl(*e, ctx, out, skipped);
    else if (*family == "fuseHolder")
        skipped.push_back("PRT_HOLDER_*");  // no ordering between a holder's ratings
    else
        throw MalformedField("part.family '" + *family + "' is not an EMAS protection family");
}

}  // namespace tas
