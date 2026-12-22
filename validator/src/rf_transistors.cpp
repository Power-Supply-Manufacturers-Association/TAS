// SPDX-License-Identifier: MIT
// RF power transistor physics checks (SAS rfTransistor.json, SAS-RFC 0004, approved by
// Alf 2026-12-21). `datasheet` is the datasheetInfo object: part (technology Si / GaN /
// GaAs, optional subType ldmos / vdmos / hemt), rfCharacteristics (band, supply),
// EITHER one package-level electrical block OR a dies[] array (push-pull, Doherty,
// dual-path) whose entries each carry their own electrical block, then the printed RF
// rows (rfPerformance[], loadMismatch[]).
//
// The ten RF_* checks of the RFC's section 5.2. MOS_POWER_THERMAL is deliberately NOT
// ported: an RF sheet measures R_th(j-c) under RF drive at a hot case (MRF101AN: 1.1 K/W
// at T_C 77 C, 150 W CW), so (T_jmax - 25) / R_th = 136 W does not reproduce the printed
// P_D of 182 W, and a copied mosfet check would fire on a correct record.
//
// A dimensionWithTolerance is collapsed to one number ONLY through
// PEAS::resolve_dimensional_values (dim() below), with the preference each check names;
// band and ordering checks compare the ends the sheet prints (band_end / printed_ends).
// No fallbacks: a present field of the wrong shape throws MalformedField; a missing one
// skips its check.
#include "tas_validator/helpers.hpp"
#include "tas_validator/thresholds.hpp"
#include "tas_validator/validator.hpp"

#include "DimensionJson.hpp"  // PEAS::resolve_dimensional_values

#include <cmath>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace tas {

namespace {

using PEAS::DimensionalValues;

// How a structure's gate threshold is signed. Silicon RF FETs (LDMOS, VDMOS) are
// n-channel enhancement devices; GaN and GaAs RF transistors are HEMTs, normally
// depletion mode.
enum class Structure { SiliconMos, Hemt, Unknown };

std::optional<std::string> rf_subtype(const json& obj, const std::string& label) {
    const auto st = string_at(obj, "subType", label);
    if (!st) return std::nullopt;
    if (*st == "ldmos" || *st == "vdmos" || *st == "hemt") return st;
    throw MalformedField(label + " '" + *st + "' is not a SAS rfTransistor subType");
}

// The structure a block is judged as: its own (or the part's) printed subType first,
// else the part's technology, which the schema requires and narrows to Si / GaN / GaAs.
Structure structure_of(const std::optional<std::string>& subtype,
                       const std::optional<std::string>& technology) {
    if (subtype) return *subtype == "hemt" ? Structure::Hemt : Structure::SiliconMos;
    if (!technology) return Structure::Unknown;
    if (*technology == "Si") return Structure::SiliconMos;
    if (*technology == "GaN" || *technology == "GaAs") return Structure::Hemt;
    throw MalformedField("part.technology '" + *technology +
                         "' is not an rfTransistor technology (Si, GaN, GaAs)");
}

// One dimensionWithTolerance (or bare number) collapsed with `pref`. nullopt when the
// field is absent or JSON null; MalformedField when it is any other type, an object
// with no numeric minimum / nominal / maximum, or a present end that is not a finite
// number.
std::optional<double> dim(const json* f, const std::string& label, DimensionalValues pref) {
    if (f == nullptr || f->is_null()) return std::nullopt;
    if (f->is_number()) {
        const double v = f->get<double>();
        if (!std::isfinite(v)) throw MalformedField(label + " is not a finite number");
        return v;
    }
    if (!f->is_object()) throw MalformedField(label + " is neither a number nor an object");
    if (printed_ends(f, label).empty())  // validates each present end; throws if malformed
        throw MalformedField(label + " has no minimum / nominal / maximum");
    return PEAS::resolve_dimensional_values(*f, pref);
}

bool prints(const json* f, const char* end) {
    return f->is_number() || (f->contains(end) && !(*f)[end].is_null());
}

// The column two printed figures share, so a check compares like with like (a
// production-test row prints Min. beside a reference-circuit Typ.): nominal, else
// minimum, else maximum. A bare number counts as every column. nullopt = no shared
// column, the comparison is skipped.
std::optional<DimensionalValues> shared_column(const json* a, const json* b) {
    if (prints(a, "nominal") && prints(b, "nominal")) return DimensionalValues::NOMINAL;
    if (prints(a, "minimum") && prints(b, "minimum")) return DimensionalValues::MINIMUM;
    if (prints(a, "maximum") && prints(b, "maximum")) return DimensionalValues::MAXIMUM;
    return std::nullopt;
}

const json* present(const json& obj, const char* key) {
    const json* f = at(obj, key);
    return (f == nullptr || f->is_null()) ? nullptr : f;
}

std::string show(double v) {
    std::ostringstream s;
    s << v;
    return s.str();
}

void check_electrical(const json& e, const std::string& where, Structure structure,
                      const std::optional<double>& supply, const Ctx& ctx,
                      std::vector<Finding>& out, std::vector<std::string>& skipped) {
    if (!e.is_object()) throw MalformedField(where + " is not an object");

    // CHECK RF_CAP_HIERARCHY. Same physics as MOS_CAP_HIERARCHY: C_rss is C_gd, a
    // component of both C_iss (C_gs + C_gd) and C_oss (C_ds + C_gd), and every RF FET
    // sheet prints C_iss above C_oss (MRF101AN 149 > 43.4 > 0.96 pF).
    const auto ciss = scalar_at(e, {"inputCapacitance"});
    const auto coss = scalar_at(e, {"outputCapacitance"});
    const auto crss = scalar_at(e, {"reverseTransferCapacitance"});
    if (ciss && coss && crss) {
        if (!(*ciss > *coss && *coss > *crss && *crss > 0))
            emit(out, ctx, "RF_CAP_HIERARCHY", Severity::Impossible, *crss, 0,
                 where + ": capacitance order violated: require Ciss>Coss>Crss>0; Ciss=" +
                     show(*ciss) + " Coss=" + show(*coss) + " Crss=" + show(*crss));
    } else {
        skipped.push_back("RF_CAP_HIERARCHY");
    }

    // CHECK RF_VTH_WINDOW. The printed columns are ordered (min <= typ <= max). The
    // sign follows the structure: an LDMOS / VDMOS is an n-channel ENHANCEMENT device,
    // so every printed V_GS(th) is positive (MRF101AN 1.7 / 2.2 / 2.7 V) -- zero or
    // below is a depletion device or a sign slip, IMPOSSIBLE. A GaN / GaAs HEMT is
    // normally depletion mode (negative threshold); enhancement-mode HEMTs exist, so a
    // positive one is only SUSPICIOUS.
    const json* vth = present(e, "gateThresholdVoltage");
    if (vth == nullptr) {
        skipped.push_back("RF_VTH_WINDOW");
    } else {
        const std::string vl = where + ".gateThresholdVoltage";
        const auto lo = band_end(vth, "minimum", vl);
        const auto nom = band_end(vth, "nominal", vl);
        const auto hi = band_end(vth, "maximum", vl);
        if ((lo && nom && *lo > *nom) || (nom && hi && *nom > *hi) || (lo && hi && *lo > *hi))
            emit(out, ctx, "RF_VTH_WINDOW", Severity::Impossible, lo ? *lo : *nom,
                 hi ? *hi : *nom, fmt(vl + " columns are not ordered min <= typ <= max",
                                      lo ? *lo : *nom, hi ? *hi : *nom));
        for (const auto& [end, v] : printed_ends(vth, vl)) {
            if (structure == Structure::SiliconMos && v <= 0)
                emit(out, ctx, "RF_VTH_WINDOW", Severity::Impossible, v, 0,
                     fmt(vl + "." + end + " [V] is not positive on a silicon (LDMOS/VDMOS) "
                                          "enhancement device",
                         v));
            if (structure == Structure::Hemt && v > 0)
                emit(out, ctx, "RF_VTH_WINDOW", Severity::Suspicious, v, 0,
                     fmt(vl + "." + end + " [V] is positive on a HEMT, which is normally "
                                          "depletion mode",
                         v));
        }
    }

    // CHECK RF_VGSQ_VS_VTH. V_GS(Q) is the gate bias that sets the quiescent drain
    // current I_DQ > 0 (class AB). Drain current flows only once V_GS is above the
    // threshold, in an enhancement LDMOS (2.5 V over 1.7 V on MRF101AN) and in a
    // depletion HEMT alike (-2.7 V over -3 V). Compared generously: the highest V_GS(Q)
    // the sheet allows against the lowest threshold it prints. SUSPICIOUS: a
    // sub-threshold bias for a tiny I_DQ is conceivable.
    const auto vgsq = dim(present(e, "gateQuiescentVoltage"), where + ".gateQuiescentVoltage",
                          DimensionalValues::MAXIMUM);
    const auto vth_lo = dim(vth, where + ".gateThresholdVoltage", DimensionalValues::MINIMUM);
    if (!vgsq || !vth_lo) {
        skipped.push_back("RF_VGSQ_VS_VTH");
    } else if (*vgsq < *vth_lo) {
        emit(out, ctx, "RF_VGSQ_VS_VTH", Severity::Suspicious, *vgsq, *vth_lo,
             fmt(where + ".gateQuiescentVoltage [V] lies below the gate threshold voltage",
                 *vgsq, *vth_lo));
    }

    // CHECK RF_SUPPLY_VS_BREAKDOWN. The supply the part is characterised at cannot exceed
    // its own maximum operating V_DD, and neither can reach the drain breakdown
    // V_(BR)DSS nor exceed the absolute-maximum V_DSS: the RF drain swings to about twice
    // V_DD around it (MRF101AN: 50 V <= 50 V < 133 V). Generous ends: the HIGHEST
    // breakdown and rating the sheet prints.
    const auto vop = scalar_at(e, {"operatingVoltageMax"});
    const auto vbr = dim(present(e, "drainSourceBreakdownVoltage"),
                         where + ".drainSourceBreakdownVoltage", DimensionalValues::MAXIMUM);
    const auto vdss = band_end(present(e, "drainSourceVoltageRating"), "maximum",
                               where + ".drainSourceVoltageRating");
    bool compared = false;
    auto above = [&](const std::optional<double>& a, const char* an,
                     const std::optional<double>& b, const char* bn, bool strict) {
        if (!a || !b) return;
        compared = true;
        if (strict ? *a >= *b : *a > *b)
            emit(out, ctx, "RF_SUPPLY_VS_BREAKDOWN", Severity::Impossible, *a, *b,
                 fmt(where + ": " + an + (strict ? " reaches " : " exceeds ") + bn, *a, *b));
    };
    above(supply, "rfCharacteristics.supplyVoltage [V]", vop, "operatingVoltageMax", false);
    above(supply, "rfCharacteristics.supplyVoltage [V]", vbr, "drainSourceBreakdownVoltage", true);
    above(supply, "rfCharacteristics.supplyVoltage [V]", vdss, "drainSourceVoltageRating", false);
    above(vop, "operatingVoltageMax [V]", vbr, "drainSourceBreakdownVoltage", true);
    above(vop, "operatingVoltageMax [V]", vdss, "drainSourceVoltageRating", false);
    if (!compared) skipped.push_back("RF_SUPPLY_VS_BREAKDOWN");
}

// Package P_D for RF_CW_DISSIPATION: the single block's, or the sum over every die when
// each die prints its own. nullopt when any block lacks it.
std::optional<double> package_dissipation(const json* e, const json* dies) {
    if (e != nullptr) return scalar_at(*e, {"powerDissipation"});
    if (dies == nullptr || dies->empty()) return std::nullopt;
    double sum = 0;
    for (const json& d : *dies) {
        const json* de = at(d, "electrical");
        if (de == nullptr || !de->is_object()) return std::nullopt;
        const auto p = scalar_at(*de, {"powerDissipation"});
        if (!p) return std::nullopt;
        sum += *p;
    }
    return sum;
}

// The bias a printed row was measured at, for RF_COMPRESSION_ORDER: rows compare only
// when every condition they state is the same (absent == absent).
std::string row_conditions(const json& r, const std::string& label) {
    std::ostringstream key;
    const auto f = dim(present(r, "frequency"), label + ".frequency", DimensionalValues::NOMINAL);
    key << "f=" << (f ? show(*f) : "-");
    for (const char* k : {"supplyVoltage", "quiescentDrainCurrent", "caseTemperature",
                          "pulseWidth", "dutyCycle"}) {
        const auto v = scalar_at(r, {k});
        key << ';' << k << '=' << (v ? show(*v) : "-");
    }
    for (const char* k : {"signal", "outputPowerKind"}) {
        const auto v = string_at(r, k, label + "." + k);
        key << ';' << k << '=' << (v ? *v : "-");
    }
    return key.str();
}

void check_rf_rows(const json& ds, const std::optional<double>& pd, const Ctx& ctx,
                   std::vector<Finding>& out, std::vector<std::string>& skipped) {
    const json* rows = array_at(ds, "rfPerformance", "rfPerformance");
    const json* band = at(ds, "rfCharacteristics", "frequencyRange");
    const auto band_lo = band_end(band, "minimum", "rfCharacteristics.frequencyRange");
    const auto band_hi = band_end(band, "maximum", "rfCharacteristics.frequencyRange");

    if (rows == nullptr || rows->empty()) {
        for (const char* c : {"RF_EFFICIENCY_FRACTION", "RF_GAIN_BALANCE", "RF_COMPRESSION_ORDER",
                              "RF_POINT_IN_BAND", "RF_CW_DISSIPATION"})
            skipped.push_back(c);
        return;
    }
    bool eff_seen = false, gain_seen = false, band_seen = false, cw_seen = false;
    // RF_COMPRESSION_ORDER: per bias, the outputPower row of each compression definition.
    struct Compressed { std::string conditions; const json* p1; const json* p3; const json* psat;
                        std::string w1, w3, wsat; };
    std::vector<Compressed> groups;

    for (std::size_t i = 0; i < rows->size(); ++i) {
        const json& r = (*rows)[i];
        const std::string w = "rfPerformance[" + std::to_string(i) + "]";
        if (!r.is_object()) throw MalformedField(w + " is not an object");
        const json* pout = present(r, "outputPower");
        const json* eff = present(r, "drainEfficiency");

        // CHECK RF_EFFICIENCY_FRACTION. Drain efficiency P_out / P_DC is a fraction in
        // (0, 1] (MRF101AN 0.767, 0.796); a percent stored unconverted (76.7) or a zero
        // is not an efficiency.
        if (eff != nullptr) {
            eff_seen = true;
            for (const auto& [end, v] : printed_ends(eff, w + ".drainEfficiency"))
                if (!(v > 0 && v <= 1))
                    emit(out, ctx, "RF_EFFICIENCY_FRACTION", Severity::Impossible, v, 1,
                         fmt(w + ".drainEfficiency." + end + " is not a fraction in (0, 1]", v, 1));
        }

        // CHECK RF_GAIN_BALANCE. A row printing P_in, P_out and G_ps states one ratio
        // three times: G_ps = 10 log10(P_out / P_in) (MRF101AN 230 MHz: 0.9 W -> 115 W
        // is 21.06 dB against 21.1 dB printed). Skipped when the two powers are stated as
        // different kinds (peak against average). SUSPICIOUS.
        const auto pin = scalar_at(r, {"inputPower"});
        const json* gain = present(r, "powerGain");
        const auto pin_kind = string_at(r, "inputPowerKind", w + ".inputPowerKind");
        const auto pout_kind = string_at(r, "outputPowerKind", w + ".outputPowerKind");
        if (pin && pout != nullptr && gain != nullptr &&
            !(pin_kind && pout_kind && *pin_kind != *pout_kind)) {
            if (const auto col = shared_column(pout, gain)) {
                gain_seen = true;
                const double po = *dim(pout, w + ".outputPower", *col);
                const double g = *dim(gain, w + ".powerGain", *col);
                if (!(*pin > 0 && po > 0)) {
                    // A non-positive power has no logarithm: reported, not judged.
                    skipped.push_back("RF_GAIN_BALANCE:" + w + ":nonpositive-power");
                } else {
                    const double g_calc = 10.0 * std::log10(po / *pin);
                    if (std::fabs(g_calc - g) > thr::RF_GAIN_BALANCE_DB)
                        emit(out, ctx, "RF_GAIN_BALANCE", Severity::Suspicious, g_calc, g,
                             fmt(w + ": 10 log10(outputPower / inputPower) [dB] departs from "
                                     "the printed powerGain by more than " +
                                     show(thr::RF_GAIN_BALANCE_DB) + " dB",
                                 g_calc, g));
                }
            }
        }

        // CHECK RF_POINT_IN_BAND. Every frequency a row prints lies inside the band the
        // part is sold for (MRF101AN 13.56 and 230 MHz in 1.8-250 MHz). SUSPICIOUS: a
        // sheet may characterise just outside its headline band.
        const json* rf = present(r, "frequency");
        if (rf != nullptr && (band_lo || band_hi)) {
            band_seen = true;
            for (const auto& [end, v] : printed_ends(rf, w + ".frequency")) {
                if (band_lo && v < *band_lo * (1 - thr::RF_BAND_EDGE_REL))
                    emit(out, ctx, "RF_POINT_IN_BAND", Severity::Suspicious, v, *band_lo,
                         fmt(w + ".frequency." + end +
                                 " [Hz] lies below rfCharacteristics.frequencyRange.minimum",
                             v, *band_lo));
                if (band_hi && v > *band_hi * (1 + thr::RF_BAND_EDGE_REL))
                    emit(out, ctx, "RF_POINT_IN_BAND", Severity::Suspicious, v, *band_hi,
                         fmt(w + ".frequency." + end +
                                 " [Hz] lies above rfCharacteristics.frequencyRange.maximum",
                             v, *band_hi));
            }
        }

        // CHECK RF_CW_DISSIPATION. Under CW drive the transistor dissipates
        // P_DC - P_out = P_out (1/eta - 1) (plus P_in, left out so the bound stays
        // generous), which cannot exceed its own P_D rating (MRF101AN 13.56 MHz CW:
        // 33.3 W against 182 W). Generous columns: the LOWEST output power and the
        // HIGHEST efficiency printed. SUSPICIOUS: P_D is a T_C = 25 C rating.
        const auto signal = string_at(r, "signal", w + ".signal");
        if (signal && *signal == "continuousWave" && pout != nullptr && eff != nullptr && pd) {
            cw_seen = true;
            const double po = *dim(pout, w + ".outputPower", DimensionalValues::MINIMUM);
            const double eta = *dim(eff, w + ".drainEfficiency", DimensionalValues::MAXIMUM);
            if (eta > 0 && eta <= 1) {  // outside (0, 1] RF_EFFICIENCY_FRACTION has fired
                const double diss = po * (1.0 / eta - 1.0);
                if (diss > *pd)
                    emit(out, ctx, "RF_CW_DISSIPATION", Severity::Suspicious, diss, *pd,
                         fmt(w + ": CW dissipation outputPower * (1/drainEfficiency - 1) [W] "
                                 "exceeds powerDissipation",
                             diss, *pd));
            }
        }

        const auto def = string_at(r, "outputPowerDefinition", w + ".outputPowerDefinition");
        if (pout != nullptr && def && *def != "atInputPower") {
            const std::string cond = row_conditions(r, w);
            Compressed* g = nullptr;
            for (auto& c : groups)
                if (c.conditions == cond) g = &c;
            if (g == nullptr) {
                groups.push_back({cond, nullptr, nullptr, nullptr, "", "", ""});
                g = &groups.back();
            }
            if (*def == "compression1dB") { g->p1 = pout; g->w1 = w; }
            else if (*def == "compression3dB") { g->p3 = pout; g->w3 = w; }
            else if (*def == "saturated") { g->psat = pout; g->wsat = w; }
            else throw MalformedField(w + ".outputPowerDefinition '" + *def + "' is not known");
        }
    }

    // CHECK RF_COMPRESSION_ORDER. At one frequency and bias the output power grows with
    // drive until it saturates, so it passes the 1 dB compression point before the 3 dB
    // one and both before saturation: P1dB <= P3dB <= P_sat (MRF101AN 230 MHz: 110 <=
    // 128 W). Compared in the column both figures print.
    bool comp_seen = false;
    for (const auto& g : groups) {
        auto order = [&](const json* a, const std::string& wa, const char* an, const json* b,
                         const std::string& wb, const char* bn) {
            if (a == nullptr || b == nullptr) return;
            const auto col = shared_column(a, b);
            if (!col) return;
            comp_seen = true;
            const double va = *dim(a, wa + ".outputPower", *col);
            const double vb = *dim(b, wb + ".outputPower", *col);
            if (va > vb)
                emit(out, ctx, "RF_COMPRESSION_ORDER", Severity::Impossible, va, vb,
                     fmt(wa + " " + an + " outputPower [W] exceeds " + wb + " " + bn +
                             " at the same frequency and bias",
                         va, vb));
        };
        order(g.p1, g.w1, "P1dB", g.p3, g.w3, "P3dB");
        order(g.p3, g.w3, "P3dB", g.psat, g.wsat, "Psat");
        order(g.p1, g.w1, "P1dB", g.psat, g.wsat, "Psat");
    }
    if (!eff_seen) skipped.push_back("RF_EFFICIENCY_FRACTION");
    if (!gain_seen) skipped.push_back("RF_GAIN_BALANCE");
    if (!comp_seen) skipped.push_back("RF_COMPRESSION_ORDER");
    if (!band_seen) skipped.push_back("RF_POINT_IN_BAND");
    if (!cw_seen) skipped.push_back("RF_CW_DISSIPATION");
}

}  // namespace

void check_rf_transistors(const json& datasheet, const Ctx& ctx, std::vector<Finding>& out,
                          std::vector<std::string>& skipped) {
    const json* part = at(datasheet, "part");
    const auto part_sub = part != nullptr ? rf_subtype(*part, "part.subType") : std::nullopt;
    const auto tech = part != nullptr ? string_at(*part, "technology", "part.technology")
                                      : std::nullopt;
    const auto supply = dim(at(datasheet, "rfCharacteristics", "supplyVoltage"),
                            "rfCharacteristics.supplyVoltage", DimensionalValues::NOMINAL);

    const json* e = present(datasheet, "electrical");
    const json* dies = array_at(datasheet, "dies", "dies");
    if (e != nullptr)
        check_electrical(*e, "electrical", structure_of(part_sub, tech), supply, ctx, out,
                         skipped);
    if (dies != nullptr) {
        for (std::size_t i = 0; i < dies->size(); ++i) {
            const json& d = (*dies)[i];
            const std::string where = "dies[" + std::to_string(i) + "]";
            if (!d.is_object()) throw MalformedField(where + " is not an object");
            // A die states its structure only where the die of one package differ.
            const auto die_sub = rf_subtype(d, where + ".subType");
            const json* de = present(d, "electrical");
            if (de == nullptr) {
                skipped.push_back("RF_*:" + where + ":no-electrical");
                continue;
            }
            check_electrical(*de, where + ".electrical",
                             structure_of(die_sub ? die_sub : part_sub, tech), supply, ctx, out,
                             skipped);
        }
    }
    if (e == nullptr && dies == nullptr) skipped.push_back("RF_*:no-electrical");

    // RF_CW_DISSIPATION compares a package-level CW row against the package P_D.
    check_rf_rows(datasheet, package_dissipation(e, dies), ctx, out, skipped);

    // CHECK RF_VSWR_RANGE. A voltage standing-wave ratio (1 + |Gamma|) / (1 - |Gamma|)
    // is at least 1 by definition (MRF101AN: > 65:1).
    const json* lm = array_at(datasheet, "loadMismatch", "loadMismatch");
    if (lm == nullptr || lm->empty()) {
        skipped.push_back("RF_VSWR_RANGE");
    } else {
        for (std::size_t i = 0; i < lm->size(); ++i) {
            const json& r = (*lm)[i];
            const std::string w = "loadMismatch[" + std::to_string(i) + "]";
            if (!r.is_object()) throw MalformedField(w + " is not an object");
            const json* vswr = present(r, "vswr");
            if (vswr == nullptr) throw MalformedField(w + " has no vswr");
            for (const auto& [end, v] : printed_ends(vswr, w + ".vswr"))
                if (v < 1)
                    emit(out, ctx, "RF_VSWR_RANGE", Severity::Impossible, v, 1,
                         fmt(w + ".vswr." + end + " is below 1", v, 1));
        }
    }
}

}  // namespace tas
