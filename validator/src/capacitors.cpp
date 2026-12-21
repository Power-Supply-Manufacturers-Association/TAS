// SPDX-License-Identifier: MIT
// Capacitor physics checks. `datasheet` is the datasheetInfo object:
//   electrical.{capacitance,ratedVoltage,dissipationFactor,esr,leakageCurrent,
//               insulationResistance}, part.technology,
//   mechanical.shape.volume (or mechanical.dimensions).
#include "tas_validator/eseries.hpp"
#include "tas_validator/helpers.hpp"
#include "tas_validator/thresholds.hpp"
#include "tas_validator/validator.hpp"
#include "DimensionJson.hpp"  // PEAS::resolve_dimensional_values

#include <cmath>
#include <sstream>
#include <string>

namespace tas {
namespace {

// electrical.dissipationFactor is a dimensionWithTolerance (CAS, Alf ruling 193 of 2026-12-20): {nominal} for a
// typical value, {maximum} alone for a limit the maker prints. Collapsed with the canonical PEAS resolver (nominal,
// else mid-range, else the stated end), so a maximum-only DF is checked as the bound it is. Absent or null: nullopt;
// an object with no numeric bound, or a non-finite value: MalformedField, never guessed.
std::optional<double> dissipation_factor(const json& elec) {
    if (!elec.contains("dissipationFactor") || elec["dissipationFactor"].is_null()) return std::nullopt;
    const json& v = elec["dissipationFactor"];
    const std::string path = "dissipationFactor";
    bool resolvable = v.is_number();
    if (v.is_object())
        for (const char* k : {"nominal", "minimum", "maximum"})
            if (v.contains(k) && v[k].is_number()) resolvable = true;
    if (!resolvable)
        throw MalformedField(path + ": expected {nominal,minimum,maximum} with a numeric member, got " +
                             std::string(v.type_name()));
    const double d = PEAS::resolve_dimensional_values(v);
    if (!std::isfinite(d)) throw MalformedField(path + ": non-finite number");
    return d;
}

bool is_class2_ceramic(const std::string& t) {
    return tech_has(t, "class2") || tech_has(t, "x7r") || tech_has(t, "x5r");
}

// "tantalum" contains "alum": a tantalum part is never an aluminium electrolytic.
bool is_aluminum_electrolytic(const std::string& t) {
    return !tech_has(t, "tantalum") && (tech_has(t, "alum") || tech_has(t, "electrolytic"));
}

bool is_wet_tantalum(const std::string& t) {
    return tech_has(t, "tantalum") && tech_has(t, "wet");
}

bool is_edlc(const std::string& t) {
    return tech_has(t, "supercapacitor") || tech_has(t, "edlc");
}

// Wound or formed bulk construction: film (not thin-film silicon), aluminium
// electrolytic of any electrolyte, wet tantalum, EDLC.
bool is_bulk_wound(const std::string& t) {
    return (tech_has(t, "film") && !tech_has(t, "silicon")) || is_aluminum_electrolytic(t) ||
           is_wet_tantalum(t) || is_edlc(t);
}

// Dissipation-factor ceiling for a normalised technology token and the nominal
// capacitance (absent -> the capacitance-gated widenings do not apply).
double df_ceiling(const std::string& t, std::optional<double> C) {
    // Ceramic class-1 (C0G/NP0). Cover NP0-with-zero and "Class 1"/"Class I" forms
    // so a class-1 part is not given the looser X7R ceiling.
    if (tech_has(t, "npo") || tech_has(t, "np0") || tech_has(t, "c0g") ||
        tech_has(t, "classi") || tech_has(t, "class1"))
        return thr::CAP_DF_CERAMIC_NPO;
    // Class-3 (`ceramic-class-3`, or a technology naming Z5U/Y5V/Y5U). Tested
    // before class-2 so the class-3 string never falls to the generic ceramic
    // branch, which it used to (it matches neither "z5u" nor "y5v").
    if (tech_has(t, "class3") || tech_has(t, "y5v") || tech_has(t, "z5u") || tech_has(t, "y5u"))
        return thr::CAP_DF_CERAMIC_CLASS3;
    if (is_class2_ceramic(t) && C && *C >= thr::CAP_DF_CERAMIC_CLASS2_HIGH_C_GATE)
        return thr::CAP_DF_CERAMIC_CLASS2_HIGH_C;
    if (tech_has(t, "x7r") || tech_has(t, "x5r") || tech_has(t, "mlcc") || tech_has(t, "ceramic"))
        return thr::CAP_DF_CERAMIC_CLASS2;
    if (is_wet_tantalum(t)) return thr::CAP_DF_TANTALUM_WET;
    if (tech_has(t, "tantalum") && tech_has(t, "mno2")) return thr::CAP_DF_TANTALUM_MNO2;
    if (tech_has(t, "tantalum")) return thr::CAP_DF_TANTALUM;
    if (is_aluminum_electrolytic(t) && tech_has(t, "polymer")) return thr::CAP_DF_ALUMINUM_POLYMER;
    if (tech_has(t, "polymer")) return thr::CAP_DF_POLYMER;
    // Wet aluminium electrolytic: the largest cans (C >= 10 mF) have no
    // suspicious ceiling, only the IMPOSSIBLE bound; capacitance absent -> the
    // ordinary ceiling applies.
    if (is_aluminum_electrolytic(t) && C && *C >= thr::CAP_DF_ELECTROLYTIC_LARGE_CAN_GATE)
        return thr::CAP_DF_IMP;
    if (tech_has(t, "electrolytic") || tech_has(t, "alum")) return thr::CAP_DF_ELECTROLYTIC;
    if (tech_has(t, "film")) return thr::CAP_DF_FILM;
    return thr::CAP_DF_DEFAULT;
}

// Is a nominal capacitance on the preferred-value lattice its construction is
// actually catalogued on?
//  - below 10 pF: the 0.05 pF step lattice, exclusively (E-series does not
//    apply to absolute-tolerance values, and nothing is catalogued under 0.05 pF);
//  - wound/formed bulk parts at >= 1 uF: E24/E96, or any 1-2 significant-figure
//    round value;
//  - everything else: E24/E96.
bool cap_on_catalogue_grid(double c, const std::string& t) {
    if (c < thr::CAP_SUB_10PF_LIMIT) {
        const double n = c / thr::CAP_SUB_10PF_STEP;
        const double k = std::round(n);
        return k >= 1.0 && std::fabs(n - k) <= 1e-6 * n;
    }
    if (eseries::on_grid(c)) return true;
    return c >= thr::CAP_BULK_ROUND_VALUE_GATE && is_bulk_wound(t) &&
           eseries::sig_figs(c) <= thr::CAP_BULK_ROUND_VALUE_MAX_SIG_FIGS;
}

// Energy-density suspicious ceiling for a normalised technology token [J/m^3].
double energy_density_ceiling(const std::string& t) {
    if (tech_has(t, "tantalum")) return thr::CAP_ENERGY_DENSITY_SUS_TANT;
    if (tech_has(t, "electrolytic") || tech_has(t, "alum")) return thr::CAP_ENERGY_DENSITY_SUS_ALUM;
    if (tech_has(t, "film")) return thr::CAP_ENERGY_DENSITY_SUS_FILM;
    if (tech_has(t, "ceramic") || tech_has(t, "mlcc")) return thr::CAP_ENERGY_DENSITY_SUS_CERAMIC;
    return thr::CAP_ENERGY_DENSITY_IMP;  // unknown tech: only the hard ceiling applies
}

std::optional<double> cap_volume_m3(const json& datasheet) {
    // Preferred: explicit mechanical.shape.volume (seen in real records).
    if (auto v = scalar_at(datasheet, {"mechanical", "shape", "volume"})) return v;
    // Fallback: box from mechanical.dimensions {length,width,height}.
    if (const json* d = at(datasheet, "mechanical", "dimensions"))
        if (d->is_object()) return box_volume_m3(*d);
    return std::nullopt;
}

}  // namespace

void check_capacitors(const json& datasheet, const Ctx& ctx, std::vector<Finding>& out,
                      std::vector<std::string>& skipped) {
    const json* elec = at(datasheet, "electrical");
    if (elec == nullptr) {
        skipped.push_back("CAP_*");
        return;
    }
    auto C = scalar_at(*elec, {"capacitance"});
    auto V = scalar_at(*elec, {"ratedVoltage"});
    std::string tech = norm_tech(at(datasheet, "part", "technology"));

    // CHECK: positivity.
    if (C && *C <= 0)
        emit(out, ctx, "CAP_POSITIVITY", Severity::Impossible, *C, 0, "capacitance <= 0");
    if (V && *V <= 0)
        emit(out, ctx, "CAP_POSITIVITY", Severity::Impossible, *V, 0, "ratedVoltage <= 0");

    // CHECK: no BOUND of the capacitance may be negative (2026-09-06).
    // scalar_at() above resolves a {nominal,minimum,maximum} block to its
    // NOMINAL, so a negative minimum sitting beside a positive nominal is
    // invisible to the positivity check above -- which is exactly the shape the
    // live corpus carries: 16 Taiyo Yuden rows store
    //   capacitance = {nominal: 2e-13, minimum: -4.999999999999999e-14,
    //                  maximum: 4.5e-13}
    // i.e. a 0.2 pF part whose +-0.25 pF absolute tolerance was subtracted
    // arithmetically straight past zero by the importer. A negative capacitance
    // is not a suspicious value, it is not a value: no dielectric stores
    // negative charge per volt, and C < 0 makes the part an active element.
    // There is no threshold to calibrate and no reading under which it is
    // legitimate, hence IMPOSSIBLE. `< 0` and not `<= 0`: a stated bound of
    // exactly 0 F is degenerate but expressible (an unpopulated position), and
    // a non-positive NOMINAL is already covered by the check above.
    if (const json* cbounds = at(*elec, "capacitance"))
        if (cbounds->is_object())
            for (const char* k : {"nominal", "minimum", "maximum"})
                if (auto b = scalar_at(*cbounds, {k}))
                    if (*b < 0)
                        emit(out, ctx, "CAP_POSITIVITY", Severity::Impossible, *b, 0,
                             fmt(std::string("capacitance ") + k + " < 0 [F]", *b));

    // CHECK: capacitance magnitude — dimension-free unit-error guard. Only
    // supercapacitors exceed ~1 F, so a 100 F MLCC/electrolytic is a uF/F slip.
    if (C && *C > 0) {
        bool super = tech_has(tech, "supercapacitor") || tech_has(tech, "edlc");
        double imp = super ? thr::CAP_MAGNITUDE_SUPER_IMP : thr::CAP_MAGNITUDE_IMP;
        double sus = super ? thr::CAP_MAGNITUDE_SUPER_SUS : thr::CAP_MAGNITUDE_SUS;
        if (*C > imp)
            emit(out, ctx, "CAP_MAGNITUDE", Severity::Impossible, *C, imp,
                 fmt("capacitance implausibly large (likely uF/F unit error) [F]", *C, imp));
        else if (*C > sus)
            emit(out, ctx, "CAP_MAGNITUDE", Severity::Suspicious, *C, sus,
                 fmt("capacitance large for a non-supercapacitor [F]", *C, sus));
    }

    // CHECK: capacitance tolerance ordering.
    if (elec->contains("capacitance") && (*elec)["capacitance"].is_object()) {
        const json& cc = (*elec)["capacitance"];
        auto nom = scalar_at(cc, {"nominal"});
        auto mn = scalar_at(cc, {"minimum"});
        auto mx = scalar_at(cc, {"maximum"});
        if (nom && mn && *mn > *nom)
            emit(out, ctx, "CAP_TOLERANCE", Severity::Impossible, *mn, *nom, "capacitance minimum > nominal");
        if (nom && mx && *mx < *nom)
            emit(out, ctx, "CAP_TOLERANCE", Severity::Impossible, *mx, *nom, "capacitance maximum < nominal");
    }

    // CHECK: dissipation factor bounds. DF>=1 is physically possible for cold/HF
    // aluminum electrolytics, so it is SUSPICIOUS (not IMPOSSIBLE); only DF<0 or a
    // grossly-large DF is impossible.
    if (auto df = dissipation_factor(*elec)) {
        if (*df < 0)
            emit(out, ctx, "CAP_DF_BOUNDS", Severity::Impossible, *df, 0,
                 fmt("dissipation factor < 0", *df));
        else if (*df >= thr::CAP_DF_IMP)
            emit(out, ctx, "CAP_DF_BOUNDS", Severity::Impossible, *df, thr::CAP_DF_IMP,
                 fmt("dissipation factor implausibly large", *df, thr::CAP_DF_IMP));
        else {
            // Wet tantalum and the >= 10 mF wet aluminium cans are the families
            // whose ceiling is above 1; every other family keeps the DF >= 1 flag.
            const double ceil = df_ceiling(tech, C);
            if (*df >= 1.0 && ceil < 1.0)
                emit(out, ctx, "CAP_DF_BOUNDS", Severity::Suspicious, *df, 1.0,
                     fmt("dissipation factor >= 1 (only cold/HF electrolytics)", *df, 1.0));
            else if (*df > ceil)
                emit(out, ctx, "CAP_DF_BOUNDS", Severity::Suspicious, *df, ceil,
                     fmt("dissipation factor high for dielectric", *df, ceil));
        }
    } else {
        skipped.push_back("CAP_DF_BOUNDS");
    }

    // CHECK (NEW): stored-energy density 1/2 C V^2 / volume.
    if (C && V && *C > 0 && *V > 0) {
        if (auto vol = cap_volume_m3(datasheet)) {
            if (*vol > 0) {
                double density = 0.5 * (*C) * (*V) * (*V) / *vol;  // J/m^3
                double sus = energy_density_ceiling(tech);
                if (density > thr::CAP_ENERGY_DENSITY_IMP)
                    emit(out, ctx, "CAP_ENERGY_DENSITY", Severity::Impossible, density,
                         thr::CAP_ENERGY_DENSITY_IMP,
                         fmt("1/2 C V^2 / volume exceeds any capacitor technology [J/m^3]", density,
                             thr::CAP_ENERGY_DENSITY_IMP));
                else if (density > sus)
                    emit(out, ctx, "CAP_ENERGY_DENSITY", Severity::Suspicious, density, sus,
                         fmt("energy density high for technology [J/m^3]", density, sus));
            }
        } else {
            skipped.push_back("CAP_ENERGY_DENSITY");
        }
    }

    // CHECK (NEW): leakage current vs C*V (charge bled per second).
    if (C && V && *C > 0 && *V > 0) {
        if (auto leak = scalar_at(*elec, {"leakageCurrent"})) {
            if (*leak < 0) {
                emit(out, ctx, "CAP_POSITIVITY", Severity::Impossible, *leak, 0,
                     "leakageCurrent < 0");
            }
            double per_cv = *leak / (*C * *V);  // 1/s
            if (per_cv > thr::CAP_LEAKAGE_PER_CV_IMP)
                emit(out, ctx, "CAP_LEAKAGE_CV", Severity::Impossible, per_cv,
                     thr::CAP_LEAKAGE_PER_CV_IMP,
                     fmt("leakage / (C*V) physically impossible [1/s]", per_cv,
                         thr::CAP_LEAKAGE_PER_CV_IMP));
            else if (per_cv > thr::CAP_LEAKAGE_PER_CV_SUS &&
                     !(is_aluminum_electrolytic(tech) &&
                       *leak <= thr::CAP_LEAKAGE_FIXED_FLOOR_ALUMINUM))
                emit(out, ctx, "CAP_LEAKAGE_CV", Severity::Suspicious, per_cv,
                     thr::CAP_LEAKAGE_PER_CV_SUS, fmt("leakage high for C*V [1/s]", per_cv,
                                                      thr::CAP_LEAKAGE_PER_CV_SUS));
        }
    }

    // CHECK: ESR sanity (positivity + ESR*C time-constant upper bound).
    if (auto esr = scalar_at(*elec, {"esr"})) {
        if (*esr < 0)
            emit(out, ctx, "CAP_ESR_C", Severity::Impossible, *esr, 0, "ESR < 0");
        else if (C && *C > 0) {
            const double tau = *esr * *C;  // seconds
            const double lim =
                is_edlc(tech) ? thr::CAP_ESR_C_TAU_SUS_EDLC : thr::CAP_ESR_C_TAU_SUS;
            if (tau > lim)
                emit(out, ctx, "CAP_ESR_C", Severity::Suspicious, tau, lim,
                     fmt("ESR*C suspiciously high [s]", tau, lim));
        }
    }

    // CHECK (NEW): insulation time constant Riso*C. The low bound applies only to
    // BULK caps (C > 1 uF); ceramics legitimately compute sub-second RC. A negative
    // insulation resistance is impossible.
    if (C && *C > 0) {
        if (auto riso = scalar_at(*elec, {"insulationResistance"})) {
            if (*riso < 0)
                emit(out, ctx, "CAP_POSITIVITY", Severity::Impossible, *riso, 0,
                     "insulationResistance < 0");
            double rc = *riso * *C;  // seconds
            if (rc >= 0 && *C > thr::CAP_RC_GATE_FARAD && rc < thr::CAP_RC_SECONDS_SUS_LOW)
                emit(out, ctx, "CAP_INSULATION_RC", Severity::Suspicious, rc,
                     thr::CAP_RC_SECONDS_SUS_LOW, fmt("Riso*C suspiciously short [s]", rc,
                                                      thr::CAP_RC_SECONDS_SUS_LOW));
            else if (rc > thr::CAP_RC_SECONDS_SUS_HIGH)
                emit(out, ctx, "CAP_INSULATION_RC", Severity::Suspicious, rc,
                     thr::CAP_RC_SECONDS_SUS_HIGH, fmt("Riso*C suspiciously long [s]", rc,
                                                       thr::CAP_RC_SECONDS_SUS_HIGH));
        }
    }

    // CHECK (NEW, anti-synthesis): the nominal capacitance should land on the
    // preferred-value lattice its construction is catalogued on (IEC 60063
    // E-series, the sub-10 pF step grid, or bulk round values -- see
    // cap_on_catalogue_grid), and not be over-precise. SUSPICIOUS only —
    // a real-vs-fabricated signal, not a physics bound.
    if (const json* cf = at(*elec, "capacitance")) {
        std::optional<double> cnom;
        if (cf->is_number())
            cnom = cf->get<double>();
        else if (cf->is_object() && cf->contains("nominal") && (*cf)["nominal"].is_number())
            cnom = (*cf)["nominal"].get<double>();
        if (cnom && *cnom > 0) {
            if (!cap_on_catalogue_grid(*cnom, tech))
                emit(out, ctx, "CAP_E_SERIES", Severity::Suspicious, *cnom, 0,
                     fmt("capacitance is not a preferred value for its construction [F]",
                         *cnom));
            if (eseries::sig_figs(*cnom) > 4)
                emit(out, ctx, "GEN_OVERPRECISION", Severity::Suspicious, *cnom, 0,
                     fmt("capacitance nominal carries more significant figures than a preferred "
                         "value [F]",
                         *cnom));
        }
    }
}

}  // namespace tas
