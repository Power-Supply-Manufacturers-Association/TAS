// SPDX-License-Identifier: MIT
// Analog IC (AAS) physics checks. `datasheet` is the AAS component datasheetInfo;
// the subtype is ctx.component (the top-level discriminator). Subtype families:
//   amplifier   (operationalAmplifier, buffer, differenceAmplifier,
//                instrumentationAmplifier, programmableGainAmplifier, sampleHold)
//                -> electrical extends utils.amplifierCommon (+supply)
//   comparator  -> own offset/bias/supply + propagationDelay (required)
//   converter   (adc, dac) -> resolution, sample/update rate, referenceVoltage, dynamics
//   analogInputOutput -> an adc block and a dac block in one package
//                (electrical.adc / electrical.dac), each judged by the converter
//                checks, + the blocks the sheet prints once -> check_analog_io()
//   switch      (analogSwitch, multiplexer) -> utils.switchCore (onResistance, ...)
//   multiplier  -> own scaleFactor/totalError/bandwidth -> check_multiplier()
//   behavioral  (integrator, summer only) -> no electrical; nothing to check
//   digitalIsolator, digitalPotentiometer, currentSensor, logicGate
//               -> registered for generic checks only; no physics rules yet
// Bounds: TI/ADI op-amp portfolios (GBW 50 MHz–8 GHz; slew ≤~3500 V/µs; CMRR/PSRR 60–140 dB;
// Vos µV–10 mV), ADC ≤32 bits / ~GSPS, comparator t_PD ns–µs.
#include "tas_validator/helpers.hpp"
#include "tas_validator/thresholds.hpp"
#include "tas_validator/validator.hpp"

#include <cmath>
#include <sstream>
#include <string>

namespace tas {
namespace {

bool is_amplifier(const std::string& c) {
    return c == "operationalAmplifier" || c == "buffer" || c == "differenceAmplifier" ||
           c == "instrumentationAmplifier" || c == "programmableGainAmplifier" || c == "sampleHold";
}

// Shared dB-rating check (CMRR / PSRR / open-loop gain).
void check_db(const json& elec, const Ctx& ctx, std::vector<Finding>& out, const char* key,
              const char* code) {
    if (auto v = scalar_at(elec, {key})) {
        if (*v < 0 || *v > thr::ANA_DB_IMP)
            emit(out, ctx, code, Severity::Impossible, *v, thr::ANA_DB_IMP,
                 fmt(std::string(key) + " outside [0,200] dB", *v));
        else if (*v < thr::ANA_DB_SUS_LO || *v > thr::ANA_DB_SUS_HI)
            emit(out, ctx, code, Severity::Suspicious, *v, 0,
                 fmt(std::string(key) + " outside typical 20..180 dB", *v));
    }
}

// Shared supply checks (electrical.supply.*).
void check_supply(const json& elec, const Ctx& ctx, std::vector<Finding>& out) {
    auto lo = scalar_at(elec, {"supply", "minimumSupplyVoltage"});
    auto hi = scalar_at(elec, {"supply", "maximumSupplyVoltage"});
    if (lo && *lo <= 0)
        emit(out, ctx, "ANA_SUPPLY", Severity::Impossible, *lo, 0, "minimumSupplyVoltage <= 0");
    if (hi && *hi <= 0)  // was silently accepted when no minimum was present
        emit(out, ctx, "ANA_SUPPLY", Severity::Impossible, *hi, 0, "maximumSupplyVoltage <= 0");
    if (lo && hi && *lo > *hi)
        emit(out, ctx, "ANA_SUPPLY", Severity::Impossible, *lo, *hi,
             fmt("minimumSupplyVoltage > maximumSupplyVoltage", *lo, *hi));
    if (hi && *hi > 0) {
        if (*hi > thr::ANA_SUPPLY_IMP)
            emit(out, ctx, "ANA_SUPPLY", Severity::Impossible, *hi, thr::ANA_SUPPLY_IMP,
                 fmt("maximumSupplyVoltage implausibly high [V]", *hi, thr::ANA_SUPPLY_IMP));
        else if (*hi > thr::ANA_SUPPLY_SUS)
            emit(out, ctx, "ANA_SUPPLY", Severity::Suspicious, *hi, thr::ANA_SUPPLY_SUS,
                 fmt("maximumSupplyVoltage high for an analog IC [V]", *hi, thr::ANA_SUPPLY_SUS));
    }
    if (auto iq = scalar_at(elec, {"supply", "quiescentCurrentPerChannel"})) {
        if (*iq < 0)
            emit(out, ctx, "ANA_SUPPLY", Severity::Impossible, *iq, 0,
                 "quiescentCurrentPerChannel < 0");
        else if (*iq > thr::ANA_IQ_IMP)
            emit(out, ctx, "ANA_SUPPLY", Severity::Impossible, *iq, thr::ANA_IQ_IMP,
                 fmt("quiescentCurrentPerChannel implausibly high [A]", *iq, thr::ANA_IQ_IMP));
        else if (*iq > thr::ANA_IQ_SUS)
            emit(out, ctx, "ANA_SUPPLY", Severity::Suspicious, *iq, thr::ANA_IQ_SUS,
                 fmt("quiescentCurrentPerChannel high for an analog channel [A]", *iq,
                     thr::ANA_IQ_SUS));
    }
}

// Channel-count sanity (>=1, not absurd) — shared by all AAS subtypes.
void check_channels(const json& elec, const Ctx& ctx, std::vector<Finding>& out) {
    if (auto nch = scalar_at(elec, {"numberOfChannels"})) {
        if (*nch < 1 || *nch > thr::ANA_CHANNELS_IMP)
            emit(out, ctx, "ANA_CHANNELS", Severity::Impossible, *nch, thr::ANA_CHANNELS_IMP,
                 fmt("numberOfChannels out of range", *nch));
        else if (*nch > thr::ANA_CHANNELS_SUS)
            emit(out, ctx, "ANA_CHANNELS", Severity::Suspicious, *nch, thr::ANA_CHANNELS_SUS,
                 fmt("numberOfChannels unusually high", *nch));
    }
}

// Shared DC-input + channel-count checks (amplifiers + comparators).
void check_dc_input(const json& elec, const Ctx& ctx, std::vector<Finding>& out) {
    check_channels(elec, ctx, out);
    if (auto vos = scalar_at(elec, {"inputOffsetVoltage"})) {
        double a = std::fabs(*vos);
        if (a > thr::ANA_VOS_IMP)
            emit(out, ctx, "ANA_VOS", Severity::Impossible, a, thr::ANA_VOS_IMP,
                 fmt("|inputOffsetVoltage| implausibly large [V]", a, thr::ANA_VOS_IMP));
        else if (a > thr::ANA_VOS_SUS)
            emit(out, ctx, "ANA_VOS", Severity::Suspicious, a, thr::ANA_VOS_SUS,
                 fmt("|inputOffsetVoltage| high [V]", a, thr::ANA_VOS_SUS));
    }
    if (auto ib = scalar_at(elec, {"inputBiasCurrent"}))
        if (std::fabs(*ib) > thr::ANA_IBIAS_SUS)
            emit(out, ctx, "ANA_IBIAS", Severity::Suspicious, std::fabs(*ib), thr::ANA_IBIAS_SUS,
                 fmt("|inputBiasCurrent| high for an analog input [A]", std::fabs(*ib),
                     thr::ANA_IBIAS_SUS));
}

void check_amplifier(const json& elec, const Ctx& ctx, std::vector<Finding>& out) {
    check_dc_input(elec, ctx, out);
    check_supply(elec, ctx, out);
    check_db(elec, ctx, out, "commonModeRejectionRatio", "ANA_CMRR");
    check_db(elec, ctx, out, "powerSupplyRejectionRatio", "ANA_PSRR");
    check_db(elec, ctx, out, "openLoopGain", "ANA_OL_GAIN");
    if (auto sr = scalar_at(elec, {"slewRate"})) {
        if (*sr <= 0)
            emit(out, ctx, "ANA_SLEW", Severity::Impossible, *sr, 0, "slewRate <= 0");
        else if (*sr > thr::ANA_SLEW_IMP)
            emit(out, ctx, "ANA_SLEW", Severity::Impossible, *sr, thr::ANA_SLEW_IMP,
                 fmt("slewRate implausibly high [V/s]", *sr, thr::ANA_SLEW_IMP));
        else if (*sr > thr::ANA_SLEW_SUS)
            emit(out, ctx, "ANA_SLEW", Severity::Suspicious, *sr, thr::ANA_SLEW_SUS,
                 fmt("slewRate very high [V/s]", *sr, thr::ANA_SLEW_SUS));
    }
    if (auto vn = scalar_at(elec, {"voltageNoiseDensity"})) {
        if (*vn <= 0)
            emit(out, ctx, "ANA_VNOISE", Severity::Impossible, *vn, 0, "voltageNoiseDensity <= 0");
        else if (*vn < thr::ANA_VNOISE_SUS_LO || *vn > thr::ANA_VNOISE_SUS_HI)
            emit(out, ctx, "ANA_VNOISE", Severity::Suspicious, *vn, 0,
                 fmt("voltageNoiseDensity outside 0.1 nV..10 µV/sqrtHz", *vn));
    }
    if (auto gbw = scalar_at(elec, {"gainBandwidthProduct"})) {  // op-amp
        if (*gbw <= 0)
            emit(out, ctx, "ANA_GBW", Severity::Impossible, *gbw, 0, "gainBandwidthProduct <= 0");
        else if (*gbw > thr::ANA_GBW_IMP)
            emit(out, ctx, "ANA_GBW", Severity::Impossible, *gbw, thr::ANA_GBW_IMP,
                 fmt("gainBandwidthProduct implausibly high [Hz]", *gbw, thr::ANA_GBW_IMP));
        else if (*gbw > thr::ANA_GBW_SUS)
            emit(out, ctx, "ANA_GBW", Severity::Suspicious, *gbw, thr::ANA_GBW_SUS,
                 fmt("gainBandwidthProduct very high [Hz]", *gbw, thr::ANA_GBW_SUS));
    }
    // CHECK (NEW): gain windows / ordering (InAmp / diff-amp / PGA).
    auto gmin = scalar_at(elec, {"minimumGain"});
    auto gmax = scalar_at(elec, {"maximumGain"});
    if (gmin && gmax && *gmin > *gmax)
        emit(out, ctx, "ANA_GAIN_ORDER", Severity::Impossible, *gmin, *gmax,
             fmt("minimumGain > maximumGain", *gmin, *gmax));
    if (gmin && *gmin <= 0)
        emit(out, ctx, "ANA_GAIN_ORDER", Severity::Impossible, *gmin, 0, "minimumGain <= 0");
    if (auto g = scalar_at(elec, {"gain"}))
        if (*g <= 0)
            emit(out, ctx, "ANA_GAIN_ORDER", Severity::Impossible, *g, 0, "gain <= 0");
    if (auto ge = scalar_at(elec, {"gainError"}))
        if (*ge < 0 || *ge > 1.0)
            emit(out, ctx, "ANA_GAIN_ORDER", Severity::Suspicious, *ge, 1.0,
                 fmt("gainError outside [0,1] (fraction of full scale)", *ge, 1.0));

    // CHECK (NEW, cross-parameter): slew-rate / GBW coherence. Real op-amps span
    // SR/GBW ~ 0.23..23 V; outside a wide band the two specs were likely invented
    // independently of each other.
    auto sr2 = scalar_at(elec, {"slewRate"});
    auto gbw2 = scalar_at(elec, {"gainBandwidthProduct"});
    if (sr2 && gbw2 && *sr2 > 0 && *gbw2 > 0) {
        double ratio = *sr2 / *gbw2;
        if (ratio < thr::ANA_SR_GBW_LO || ratio > thr::ANA_SR_GBW_HI)
            emit(out, ctx, "ANA_SLEW_GBW", Severity::Suspicious, ratio, 0,
                 fmt("slewRate/GBW ratio outside typical 0.05..100 V", ratio));
    }
}

void check_comparator(const json& elec, const Ctx& ctx, std::vector<Finding>& out) {
    check_dc_input(elec, ctx, out);
    check_supply(elec, ctx, out);
    if (auto tpd = scalar_at(elec, {"propagationDelay"})) {
        if (*tpd <= 0 || *tpd > thr::CMP_TPD_IMP)
            emit(out, ctx, "CMP_TPD", Severity::Impossible, *tpd, thr::CMP_TPD_IMP,
                 fmt("propagationDelay outside (0,1ms] [s]", *tpd, thr::CMP_TPD_IMP));
        else if (*tpd < thr::CMP_TPD_SUS_LO || *tpd > thr::CMP_TPD_SUS_HI)
            emit(out, ctx, "CMP_TPD", Severity::Suspicious, *tpd, 0,
                 fmt("propagationDelay outside typical 0.1 ns..100 µs [s]", *tpd));
    }
    if (auto h = scalar_at(elec, {"hysteresis"}))
        if (*h < 0)
            emit(out, ctx, "CMP_HYST", Severity::Impossible, *h, 0, "hysteresis < 0");
}

// A converter's reference voltage, on whichever block states it: a standalone adc
// or dac, a half of an analogInputOutput, or that family's part-level block.
void check_reference_voltage(const json& elec, const Ctx& ctx, std::vector<Finding>& out) {
    if (auto vref = scalar_at(elec, {"referenceVoltage"})) {
        if (*vref <= 0 || *vref > thr::CONV_VREF_IMP)
            emit(out, ctx, "CONV_VREF", Severity::Impossible, *vref, thr::CONV_VREF_IMP,
                 fmt("referenceVoltage out of range [V]", *vref));
        else if (*vref > thr::CONV_VREF_SUS)
            emit(out, ctx, "CONV_VREF", Severity::Suspicious, *vref, thr::CONV_VREF_SUS,
                 fmt("referenceVoltage high [V]", *vref));
    }
}

// One converter's electrical block (AAS adc.json / dac.json $defs/electrical).
void check_converter(const json& elec, const Ctx& ctx, std::vector<Finding>& out) {
    check_supply(elec, ctx, out);
    check_channels(elec, ctx, out);
    if (auto res = scalar_at(elec, {"resolution"})) {
        if (*res < 1 || *res > thr::CONV_RES_IMP)
            emit(out, ctx, "CONV_RES", Severity::Impossible, *res, thr::CONV_RES_IMP,
                 fmt("resolution out of range [bits]", *res, thr::CONV_RES_IMP));
        else if (*res > thr::CONV_RES_SUS)
            emit(out, ctx, "CONV_RES", Severity::Suspicious, *res, thr::CONV_RES_SUS,
                 fmt("resolution unusually high [bits]", *res, thr::CONV_RES_SUS));
    }
    for (const char* k : {"sampleRate", "updateRate"}) {
        if (auto rate = scalar_at(elec, {k})) {
            if (*rate <= 0)
                emit(out, ctx, "CONV_RATE", Severity::Impossible, *rate, 0,
                     std::string(k) + " <= 0");
            else if (*rate > thr::CONV_RATE_IMP)
                emit(out, ctx, "CONV_RATE", Severity::Impossible, *rate, thr::CONV_RATE_IMP,
                     fmt(std::string(k) + " implausibly high [Sps]", *rate, thr::CONV_RATE_IMP));
            else if (*rate > thr::CONV_RATE_SUS)
                emit(out, ctx, "CONV_RATE", Severity::Suspicious, *rate, thr::CONV_RATE_SUS,
                     fmt(std::string(k) + " very high [Sps]", *rate, thr::CONV_RATE_SUS));
        }
    }
    check_reference_voltage(elec, ctx, out);
    if (auto snr = scalar_at(elec, {"dynamics", "signalToNoiseRatio"}))
        if (*snr < 0 || *snr > thr::ANA_DB_IMP)
            emit(out, ctx, "CONV_SNR", Severity::Impossible, *snr, thr::ANA_DB_IMP,
                 fmt("signalToNoiseRatio outside [0,200] dB", *snr));
}

// analogInputOutput (AAS analogInputOutput.json, AAS 5b48e90): one package that
// holds an ADC and one or more DACs (AD7569, AD7669, AD5590, AD7294).
// electrical.adc is the adc family's electrical block and electrical.dac the dac
// family's, by reference and unchanged, so each goes through check_converter()
// exactly as a standalone adc / dac record does: same checks, same codes, same
// thresholds. Beside them sit the blocks the sheet prints ONCE for the part
// (referenceSource, referenceVoltage, digitalInterface, supply,
// digitalSupplyVoltage, powerConsumption); of those a converter has rules for its
// supply and its reference voltage, and the part-level ones get the same two.
//
// Both halves are required by AAS ("a part with only one of the two is an adc or
// a dac, never this family") and every check here rests on them, so a record
// without one is malformed and throws, as an electronicCurrentLimiter without its
// required ratings does; it is not judged on the half it happens to carry.
//
// AIO_FACT_TWO_HOMES: AAS gives each of the six part-level keys one home. Stored
// at part level it serves both converters and is refused in a half; printed per
// converter (AD5590: ADCV_DD and DACV_DD) it is stored in the halves and not at
// part level. A record with a key in both places states one fact twice and no
// reader can tell which of the two the converter runs from.
void check_analog_io(const json& elec, const Ctx& ctx, std::vector<Finding>& out) {
    static const struct {
        const char* key;  // the half's key under electrical
        Half half;        // what a finding from that block carries as Finding::half
    } HALVES[] = {{"adc", Half::Adc}, {"dac", Half::Dac}};
    static const char* const PART_LEVEL_KEYS[] = {"referenceSource", "referenceVoltage",
                                                  "digitalInterface", "supply",
                                                  "digitalSupplyVoltage", "powerConsumption"};
    if (!elec.is_object()) throw MalformedField("electrical is not an object");
    for (const auto& h : HALVES) {
        const json* block = at(elec, h.key);
        if (block == nullptr || block->is_null())
            throw MalformedField(std::string("electrical.") + h.key +
                                 " is required on an analogInputOutput");
        if (!block->is_object())
            throw MalformedField(std::string("electrical.") + h.key + " is not an object");
    }

    // The blocks printed once for the part.
    check_supply(elec, ctx, out);
    check_reference_voltage(elec, ctx, out);
    for (const char* key : PART_LEVEL_KEYS) {
        if (!elec.contains(key)) continue;
        int homes = 1;
        std::string also;
        for (const auto& h : HALVES)
            if (elec[h.key].contains(key)) {
                ++homes;
                also += std::string(also.empty() ? "" : " and ") + "electrical." + h.key;
            }
        if (homes > 1)
            emit(out, ctx, "AIO_FACT_TWO_HOMES", Severity::Impossible, static_cast<double>(homes),
                 1, std::string(key) + " is stored at part level and again in " + also +
                        "; a key stored for the whole part is not repeated in a half");
    }

    // Each half on its own block. The findings keep the converter codes and carry
    // the half as Finding::half, the field a consumer reads; the message is
    // prefixed with the half too, for a person reading it.
    for (const auto& h : HALVES) {
        std::vector<Finding> found;
        check_converter(elec[h.key], ctx, found);
        for (auto& f : found) {
            f.half = h.half;
            f.message = std::string(h.key) + " half: " + f.message;
            out.push_back(std::move(f));
        }
    }
}

void check_switch(const json& elec, const Ctx& ctx, std::vector<Finding>& out) {
    check_supply(elec, ctx, out);
    check_channels(elec, ctx, out);
    if (auto ron = scalar_at(elec, {"onResistance"})) {
        if (*ron <= 0 || *ron > thr::SW_RON_IMP)
            emit(out, ctx, "SW_RON", Severity::Impossible, *ron, thr::SW_RON_IMP,
                 fmt("onResistance out of range [Ohm]", *ron, thr::SW_RON_IMP));
        else if (*ron > thr::SW_RON_SUS)
            emit(out, ctx, "SW_RON", Severity::Suspicious, *ron, thr::SW_RON_SUS,
                 fmt("onResistance high for an analog switch [Ohm]", *ron, thr::SW_RON_SUS));
    }
    if (auto leak = scalar_at(elec, {"offLeakageCurrent"})) {
        double a = std::fabs(*leak);
        if (a > thr::SW_LEAK_IMP)
            emit(out, ctx, "SW_LEAK", Severity::Impossible, a, thr::SW_LEAK_IMP,
                 fmt("off-state leakage far too high to be a switch [A]", a, thr::SW_LEAK_IMP));
        else if (a > thr::SW_LEAK_SUS)
            emit(out, ctx, "SW_LEAK", Severity::Suspicious, a, thr::SW_LEAK_SUS,
                 fmt("off-state leakage high for an analog switch [A]", a, thr::SW_LEAK_SUS));
    }
}

void check_multiplier(const json& elec, const Ctx& ctx, std::vector<Finding>& out) {
    check_supply(elec, ctx, out);
    if (auto sf = scalar_at(elec, {"scaleFactor"}))
        if (*sf <= 0)
            emit(out, ctx, "MULT_SCALE", Severity::Impossible, *sf, 0, "scaleFactor <= 0");
    if (auto te = scalar_at(elec, {"totalError"}))
        if (*te < 0 || *te > 1.0)
            emit(out, ctx, "MULT_ERROR", Severity::Impossible, *te, 1.0,
                 fmt("totalError outside [0,1] (fraction of full scale)", *te));
    if (auto bw = scalar_at(elec, {"bandwidth"})) {
        if (*bw <= 0)
            emit(out, ctx, "MULT_BW", Severity::Impossible, *bw, 0, "bandwidth <= 0");
        else if (*bw > 1.0e10)
            emit(out, ctx, "MULT_BW", Severity::Impossible, *bw, 1.0e10,
                 fmt("bandwidth implausibly high for an analog multiplier [Hz]", *bw, 1.0e10));
    }
}

}  // namespace

void check_analog(const json& datasheet, const Ctx& ctx, std::vector<Finding>& out,
                  std::vector<std::string>& skipped) {
    const json* elec = at(datasheet, "electrical");
    const std::string& c = ctx.component;
    // Behavioral-only blocks carry no electrical specs — nothing physical to check.
    if (c == "integrator" || c == "summer") {
        skipped.push_back("ANA_BEHAVIORAL");
        return;
    }
    if (elec == nullptr) {
        skipped.push_back("ANA_*");
        return;
    }
    if (is_amplifier(c)) check_amplifier(*elec, ctx, out);
    else if (c == "comparator") check_comparator(*elec, ctx, out);
    else if (c == "adc" || c == "dac") check_converter(*elec, ctx, out);
    else if (c == "analogInputOutput") check_analog_io(*elec, ctx, out);
    else if (c == "analogSwitch" || c == "multiplexer") check_switch(*elec, ctx, out);
    else if (c == "multiplier") check_multiplier(*elec, ctx, out);
    // digitalIsolator is registered for the generic, provenance and corpus checks
    // only; no physics rule has been written for it yet, and saying so is clearer
    // than reporting it as an unknown subtype.
    else if (c == "digitalIsolator") skipped.push_back("ANA_DIGITAL_ISOLATOR_NO_PHYSICS_RULES");
    // Same for digitalPotentiometer and currentSensor: generic checks only so far.
    else if (c == "digitalPotentiometer")
        skipped.push_back("ANA_DIGITAL_POTENTIOMETER_NO_PHYSICS_RULES");
    else if (c == "currentSensor") skipped.push_back("ANA_CURRENT_SENSOR_NO_PHYSICS_RULES");
    else if (c == "logicGate") skipped.push_back("ANA_LOGIC_GATE_NO_PHYSICS_RULES");
    else skipped.push_back("ANA_UNKNOWN_SUBTYPE");
}

}  // namespace tas
