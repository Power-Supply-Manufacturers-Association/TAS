// SPDX-License-Identifier: MIT
// LED physics checks (SAS led.json, {"semiconductor": {"led": ...}}). `datasheet` is
// the datasheetInfo object: part (emission class, die material), emitters[] (one per
// die / colour channel, each with its own electrical and optical block), thermal.
//
// The checks are conservation laws and the photon-energy bound, each applied with the
// most generous reading of the printed figures, so a real part cannot trip them:
//   LED_BAND_ORDER                 min <= typ <= max of every printed band
//   LED_BIN_ORDER                  a bin's lower limit does not exceed its upper limit
//   LED_POSITIVITY                 V_F, current ratings, fluxes and intensities > 0
//   LED_WAVELENGTH_RANGE           a wavelength inside the span any LED die emits
//   LED_EMISSION_CLASS             infrared / ultraviolet / visible agree with the wavelength
//   LED_VF_PHOTON_ENERGY           V_F cannot sit far below the photon energy hc/(q*lambda)
//   LED_TEST_CURRENT               a test current within the largest current rating printed
//   LED_CURRENT_RATING_ORDER       surge >= continuous (IMPOSSIBLE), pulsed >= continuous (SUSPICIOUS)
//   LED_OPTICAL_POWER_EXCEEDS_INPUT radiant flux > electrical input power (efficiency > 1)
//   LED_EFFICACY_LIMIT             luminous flux above 683 lm per electrical watt
//
// Schema-required structure (datasheetInfo.emitters, a non-empty array of objects)
// is required here too: its absence THROWS MalformedField. A check whose own inputs
// are absent skips itself (named in `skipped`); nothing is defaulted.
#include "tas_validator/helpers.hpp"
#include "tas_validator/thresholds.hpp"
#include "tas_validator/validator.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace tas {

namespace {

enum class Emission { Visible, White, Infrared, Ultraviolet, MultiColor };

// part.emission -> enum. nullopt when absent; MalformedField for a value outside the
// SAS ledEmission enum.
std::optional<Emission> emission_of(const json& datasheet) {
    const json* part = at(datasheet, "part");
    if (part == nullptr) return std::nullopt;
    const auto s = string_at(*part, "emission", "part.emission");
    if (!s) return std::nullopt;
    if (*s == "visible") return Emission::Visible;
    if (*s == "white") return Emission::White;
    if (*s == "infrared") return Emission::Infrared;
    if (*s == "ultraviolet") return Emission::Ultraviolet;
    if (*s == "multiColor") return Emission::MultiColor;
    throw MalformedField("part.emission '" + *s + "' is not a SAS ledEmission value");
}

// The printed ends of a band, plus their min / max.
struct Ends {
    std::vector<std::pair<std::string, double>> ends;
    bool empty() const { return ends.empty(); }
    double lo() const {
        double v = ends.front().second;
        for (const auto& e : ends) v = std::min(v, e.second);
        return v;
    }
    double hi() const {
        double v = ends.front().second;
        for (const auto& e : ends) v = std::max(v, e.second);
        return v;
    }
};

Ends ends_of(const json& block, const char* key, const std::string& label) {
    return Ends{printed_ends(at(block, key), label)};
}

void band_order(const json& block, const char* key, const std::string& label, const Ctx& ctx,
                std::vector<Finding>& out) {
    const json* dim = at(block, key);
    if (dim == nullptr || dim->is_null()) return;
    const auto mn = band_end(dim, "minimum", label);
    const auto nom = band_end(dim, "nominal", label);
    const auto mx = band_end(dim, "maximum", label);
    if (mn && mx && *mn > *mx)
        emit(out, ctx, "LED_BAND_ORDER", Severity::Impossible, *mn, *mx,
             fmt(label + ".minimum exceeds its maximum", *mn, *mx));
    if (mn && nom && *mn > *nom)
        emit(out, ctx, "LED_BAND_ORDER", Severity::Impossible, *mn, *nom,
             fmt(label + ".minimum exceeds its nominal (typical)", *mn, *nom));
    if (nom && mx && *nom > *mx)
        emit(out, ctx, "LED_BAND_ORDER", Severity::Impossible, *nom, *mx,
             fmt(label + ".nominal (typical) exceeds its maximum", *nom, *mx));
}

const char* const BANDED_ELECTRICAL[] = {"forwardVoltage"};
const char* const BANDED_OPTICAL[] = {
    "peakWavelength", "dominantWavelength", "centroidWavelength", "luminousFlux",
    "luminousIntensity", "radiantFlux", "radiantIntensity", "correlatedColorTemperature",
    "colorRenderingIndex"};
const char* const WAVELENGTHS[] = {"peakWavelength", "dominantWavelength", "centroidWavelength"};

// A scalar the schema stores as a bare number: nullopt when absent, MalformedField when
// it is not a finite number.
std::optional<double> number_at(const json& block, const char* key, const std::string& label) {
    const json* f = at(block, key);
    if (f == nullptr || f->is_null()) return std::nullopt;
    if (!f->is_number()) throw MalformedField(label + " is not a number");
    const double v = f->get<double>();
    if (!std::isfinite(v)) throw MalformedField(label + " is not finite");
    return v;
}

void check_emitter(const json& em, const std::string& at_label, std::optional<Emission> emission,
                   const Ctx& ctx, std::vector<Finding>& out, std::vector<std::string>& skipped) {
    if (!em.is_object()) throw MalformedField(at_label + " is not an object");
    const json* el = at(em, "electrical");
    const json* op = at(em, "optical");
    if (el != nullptr && !el->is_null() && !el->is_object())
        throw MalformedField(at_label + ".electrical is not an object");
    if (op != nullptr && !op->is_null() && !op->is_object())
        throw MalformedField(at_label + ".optical is not an object");
    static const json EMPTY = json::object();
    const json& e = (el != nullptr && el->is_object()) ? *el : EMPTY;
    const json& o = (op != nullptr && op->is_object()) ? *op : EMPTY;
    const std::string le = at_label + ".electrical";
    const std::string lo = at_label + ".optical";

    // CHECK LED_BAND_ORDER. minimum <= typical <= maximum is what the three words mean;
    // compared on the ends the datasheet prints.
    for (const char* k : BANDED_ELECTRICAL) band_order(e, k, le + "." + k, ctx, out);
    for (const char* k : BANDED_OPTICAL) band_order(o, k, lo + "." + k, ctx, out);

    // CHECK LED_BIN_ORDER. A bin is the interval [minimum, maximum] a part number ships
    // in; a lower limit above the upper limit is an empty bin.
    if (const json* bins = array_at(o, "bins", lo + ".bins")) {
        for (size_t i = 0; i < bins->size(); ++i) {
            const json& b = (*bins)[i];
            const std::string lb = lo + ".bins[" + std::to_string(i) + "]";
            if (!b.is_object()) throw MalformedField(lb + " is not an object");
            const auto bmn = number_at(b, "minimum", lb + ".minimum");
            const auto bmx = number_at(b, "maximum", lb + ".maximum");
            if (bmn && bmx && *bmn > *bmx)
                emit(out, ctx, "LED_BIN_ORDER", Severity::Impossible, *bmn, *bmx,
                     fmt(lb + ".minimum exceeds its maximum", *bmn, *bmx));
        }
    }

    // CHECK LED_POSITIVITY. A forward voltage, a current rating, a flux or an intensity
    // of zero or below describes no emitting diode.
    const Ends vf = ends_of(e, "forwardVoltage", le + ".forwardVoltage");
    for (const auto& [end, val] : vf.ends)
        if (val <= 0)
            emit(out, ctx, "LED_POSITIVITY", Severity::Impossible, val, 0,
                 fmt(le + ".forwardVoltage." + end + " [V] is not positive", val));
    static const char* const POSITIVE_SCALARS[] = {"forwardVoltageCurrent", "forwardCurrentMax",
                                                   "peakForwardCurrent", "surgeForwardCurrent"};
    for (const char* k : POSITIVE_SCALARS)
        if (const auto v = number_at(e, k, le + "." + k); v && *v <= 0)
            emit(out, ctx, "LED_POSITIVITY", Severity::Impossible, *v, 0,
                 fmt(le + "." + k + " [A] is not positive", *v));
    if (const auto v = number_at(o, "testCurrent", lo + ".testCurrent"); v && *v <= 0)
        emit(out, ctx, "LED_POSITIVITY", Severity::Impossible, *v, 0,
             fmt(lo + ".testCurrent [A] is not positive", *v));
    static const char* const POSITIVE_BANDS[] = {"luminousFlux", "luminousIntensity",
                                                 "radiantFlux", "radiantIntensity"};
    for (const char* k : POSITIVE_BANDS)
        for (const auto& [end, val] : ends_of(o, k, lo + "." + k).ends)
            if (val <= 0)
                emit(out, ctx, "LED_POSITIVITY", Severity::Impossible, val, 0,
                     fmt(lo + "." + k + "." + end + " is not positive", val));

    // Every printed wavelength end of this emitter.
    std::vector<std::pair<std::string, double>> lambdas;
    for (const char* k : WAVELENGTHS)
        for (const auto& [end, val] : ends_of(o, k, lo + "." + k).ends)
            lambdas.emplace_back(lo + "." + k + "." + end, val);

    // CHECK LED_WAVELENGTH_RANGE. LED dies emit from the deep UV (AlN / AlGaN, ~210 nm)
    // to the mid IR (InAs(Sb), ~5 um). A wavelength outside 100 nm .. 10 um is not an
    // LED's -- it is a value in nm or um written as metres.
    for (const auto& [l, val] : lambdas)
        if (val < thr::LED_LAMBDA_IMP_LO || val > thr::LED_LAMBDA_IMP_HI)
            emit(out, ctx, "LED_WAVELENGTH_RANGE", Severity::Impossible, val,
                 val < thr::LED_LAMBDA_IMP_LO ? thr::LED_LAMBDA_IMP_LO : thr::LED_LAMBDA_IMP_HI,
                 fmt(l + " [m] is outside the span any LED die emits", val));

    // CHECK LED_EMISSION_CLASS. The emission class is a wavelength statement: an
    // infrared emitter does not peak in the visible red, an ultraviolet one not in the
    // blue, a visible one not outside the eye's response (CIE 1931: 360 .. 830 nm).
    // Read on peakWavelength (dominantWavelength is a colorimetric quantity defined for
    // visible light only). White and multiColor parts state no single class wavelength.
    if (emission && (*emission == Emission::Infrared || *emission == Emission::Ultraviolet ||
                     *emission == Emission::Visible)) {
        const Ends pk = ends_of(o, "peakWavelength", lo + ".peakWavelength");
        if (pk.empty()) {
            skipped.push_back("LED_EMISSION_CLASS");
        } else if (*emission == Emission::Infrared && pk.hi() < thr::LED_IR_LAMBDA_MIN) {
            emit(out, ctx, "LED_EMISSION_CLASS", Severity::Impossible, pk.hi(),
                 thr::LED_IR_LAMBDA_MIN,
                 fmt(lo + ".peakWavelength [m] of an infrared emitter lies in the visible", pk.hi(),
                     thr::LED_IR_LAMBDA_MIN));
        } else if (*emission == Emission::Ultraviolet && pk.lo() > thr::LED_UV_LAMBDA_MAX) {
            emit(out, ctx, "LED_EMISSION_CLASS", Severity::Impossible, pk.lo(),
                 thr::LED_UV_LAMBDA_MAX,
                 fmt(lo + ".peakWavelength [m] of an ultraviolet emitter lies in the visible",
                     pk.lo(), thr::LED_UV_LAMBDA_MAX));
        } else if (*emission == Emission::Visible &&
                   (pk.hi() < thr::LED_VIS_LAMBDA_MIN || pk.lo() > thr::LED_VIS_LAMBDA_MAX)) {
            const double v = pk.hi() < thr::LED_VIS_LAMBDA_MIN ? pk.hi() : pk.lo();
            emit(out, ctx, "LED_EMISSION_CLASS", Severity::Impossible, v,
                 pk.hi() < thr::LED_VIS_LAMBDA_MIN ? thr::LED_VIS_LAMBDA_MIN
                                                    : thr::LED_VIS_LAMBDA_MAX,
                 fmt(lo + ".peakWavelength [m] of a visible emitter lies outside the eye's "
                          "response",
                     v));
        }
    }

    // CHECK LED_VF_PHOTON_ENERGY. An electron crossing the junction gives up at most qV_F
    // plus a few kT of lattice heat, so the photon energy hc/lambda cannot exceed qV_F by
    // much (electroluminescent cooling in IR LEDs is measured at a few kT, and only at
    // currents far below the datasheet test points). Generous on both sides: the HIGHEST
    // printed V_F against the LONGEST printed wavelength (lowest photon energy; for a
    // phosphor-converted white LED the converted light has less energy than the pump, so
    // the bound still holds). Fires only when V_F is below LED_VF_PHOTON_RATIO of the
    // photon energy in volts.
    if (vf.empty() || lambdas.empty()) {
        skipped.push_back("LED_VF_PHOTON_ENERGY");
    } else {
        double lam = lambdas.front().second;
        for (const auto& p : lambdas) lam = std::max(lam, p.second);
        if (lam > 0) {
            const double e_ph = thr::PLANCK_H * thr::SPEED_OF_LIGHT /
                                (thr::ELEMENTARY_CHARGE * lam);  // photon energy in eV == V
            if (vf.hi() > 0 && vf.hi() < thr::LED_VF_PHOTON_RATIO * e_ph)
                emit(out, ctx, "LED_VF_PHOTON_ENERGY", Severity::Impossible, vf.hi(),
                     thr::LED_VF_PHOTON_RATIO * e_ph,
                     fmt(le + ".forwardVoltage [V] is far below the photon energy of the "
                              "longest printed wavelength (hc/q lambda = " +
                             std::to_string(e_ph) + " V)",
                         vf.hi(), thr::LED_VF_PHOTON_RATIO * e_ph));
        }
    }

    // CHECK LED_TEST_CURRENT. A figure stated at a current is measured at that current;
    // no rating the part carries -- continuous, pulsed or single surge -- admits a
    // current above the largest of them.
    const auto ifmax = number_at(e, "forwardCurrentMax", le + ".forwardCurrentMax");
    const auto ifm = number_at(e, "peakForwardCurrent", le + ".peakForwardCurrent");
    const auto ifsm = number_at(e, "surgeForwardCurrent", le + ".surgeForwardCurrent");
    const auto i_vf = number_at(e, "forwardVoltageCurrent", le + ".forwardVoltageCurrent");
    const auto i_op = number_at(o, "testCurrent", lo + ".testCurrent");
    std::optional<double> i_rating;
    for (const auto& r : {ifmax, ifm, ifsm})
        if (r) i_rating = i_rating ? std::max(*i_rating, *r) : *r;
    if (!i_rating || (!i_vf && !i_op)) {
        skipped.push_back("LED_TEST_CURRENT");
    } else {
        if (i_vf && *i_vf > *i_rating)
            emit(out, ctx, "LED_TEST_CURRENT", Severity::Impossible, *i_vf, *i_rating,
                 fmt(le + ".forwardVoltageCurrent [A] exceeds every current rating of the "
                          "emitter",
                     *i_vf, *i_rating));
        if (i_op && *i_op > *i_rating)
            emit(out, ctx, "LED_TEST_CURRENT", Severity::Impossible, *i_op, *i_rating,
                 fmt(lo + ".testCurrent [A] exceeds every current rating of the emitter", *i_op,
                     *i_rating));
    }

    // CHECK LED_CURRENT_RATING_ORDER. A single surge pulse heats the die less than
    // continuous operation at the same current, so I_FSM below I_F(max) is impossible;
    // a repetitive pulsed rating I_FM below I_F(max) contradicts the same thermal
    // argument but depends on the duty and pulse width the sheet chose (SUSPICIOUS).
    if (!ifmax || (!ifm && !ifsm)) {
        skipped.push_back("LED_CURRENT_RATING_ORDER");
    } else {
        if (ifsm && *ifsm < *ifmax)
            emit(out, ctx, "LED_CURRENT_RATING_ORDER", Severity::Impossible, *ifsm, *ifmax,
                 fmt(le + ".surgeForwardCurrent [A] is below the continuous forwardCurrentMax",
                     *ifsm, *ifmax));
        if (ifm && *ifm < *ifmax)
            emit(out, ctx, "LED_CURRENT_RATING_ORDER", Severity::Suspicious, *ifm, *ifmax,
                 fmt(le + ".peakForwardCurrent [A] is below the continuous forwardCurrentMax",
                     *ifm, *ifmax));
    }

    // Electrical input power at the optical test point, as an UPPER bound: V_F rises with
    // current, so the highest printed V_F at a current >= the optical test current bounds
    // V_F at the test current from above. Absent (the two checks below skip) when V_F was
    // stated at a lower current than the optical figures.
    std::optional<double> p_in_hi;
    if (!vf.empty() && i_vf && i_op && *i_vf >= *i_op) p_in_hi = vf.hi() * *i_op;

    // CHECK LED_OPTICAL_POWER_EXCEEDS_INPUT. Energy conservation: the radiant flux an LED
    // emits cannot exceed the electrical power it draws. Fires only when even the
    // smallest printed flux exceeds the largest possible input power.
    {
        const Ends phi_e = ends_of(o, "radiantFlux", lo + ".radiantFlux");
        if (phi_e.empty() || !p_in_hi) {
            skipped.push_back("LED_OPTICAL_POWER_EXCEEDS_INPUT");
        } else if (phi_e.lo() > *p_in_hi) {
            emit(out, ctx, "LED_OPTICAL_POWER_EXCEEDS_INPUT", Severity::Impossible, phi_e.lo(),
                 *p_in_hi,
                 fmt(lo + ".radiantFlux [W] exceeds the electrical input power V_F * I at the "
                          "test current",
                     phi_e.lo(), *p_in_hi));
        }
    }
    if (const auto wpe = number_at(o, "wallPlugEfficiency", lo + ".wallPlugEfficiency");
        wpe && *wpe > 1)
        emit(out, ctx, "LED_OPTICAL_POWER_EXCEEDS_INPUT", Severity::Impossible, *wpe, 1,
             fmt(lo + ".wallPlugEfficiency exceeds 1 (more light power out than electrical "
                      "power in)",
                 *wpe, 1));

    // CHECK LED_EFFICACY_LIMIT. 683 lm/W is the luminous efficacy of monochromatic 555 nm
    // light, the most any radiation can have; with optical power <= electrical power, no
    // LED produces more than 683 lm per electrical watt.
    {
        const Ends phi_v = ends_of(o, "luminousFlux", lo + ".luminousFlux");
        if (phi_v.empty() || !p_in_hi) {
            skipped.push_back("LED_EFFICACY_LIMIT");
        } else if (phi_v.lo() > thr::LUMINOUS_EFFICACY_MAX * *p_in_hi) {
            emit(out, ctx, "LED_EFFICACY_LIMIT", Severity::Impossible, phi_v.lo(),
                 thr::LUMINOUS_EFFICACY_MAX * *p_in_hi,
                 fmt(lo + ".luminousFlux [lm] exceeds 683 lm per watt of electrical input",
                     phi_v.lo(), thr::LUMINOUS_EFFICACY_MAX * *p_in_hi));
        }
    }
}

}  // namespace

void check_leds(const json& datasheet, const Ctx& ctx, std::vector<Finding>& out,
                std::vector<std::string>& skipped) {
    const std::optional<Emission> emission = emission_of(datasheet);
    // emitters[] is required by SAS led.json on every datasheetInfo, and every check
    // below reads it: a record without it is malformed, never "nothing to check".
    const json* ems = at(datasheet, "emitters");
    if (ems == nullptr || ems->is_null())
        throw MalformedField("datasheetInfo.emitters is required on an LED and is absent");
    if (!ems->is_array()) throw MalformedField("datasheetInfo.emitters is not an array");
    if (ems->empty()) throw MalformedField("datasheetInfo.emitters is empty");
    for (size_t i = 0; i < ems->size(); ++i)
        check_emitter((*ems)[i], "emitters[" + std::to_string(i) + "]", emission, ctx, out,
                      skipped);
}

}  // namespace tas
