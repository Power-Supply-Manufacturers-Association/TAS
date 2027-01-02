// SPDX-License-Identifier: MIT
// Optocoupler physics checks (SAS optocoupler.json). `datasheet` is the
// datasheetInfo object: part.subType (the output stage), electrical (LED input,
// output stage, CTR, switching, and the shared PEAS isolationRating block).
//
// Every check compares figures of the record with each other (band orderings, a test
// condition against the absolute maximum rating it must respect, a creepage against its
// clearance) or asks for the sign a quantity has by definition. No magnitude bound is
// set here: SUSPICIOUS screens of that kind (CTR range per output stage, LED forward
// voltage window, switching time vs load resistance) wait for live rows to calibrate them.
// The sheets named below are onsemi FODM453/D, FOD053L/D, HCPL0534/D, HCPL0731/D,
// HCPL2530M/D (outputs with a V_CC pin) and MCT62/D, MCT9001/D (no V_CEO rating).
#include "tas_validator/helpers.hpp"
#include "tas_validator/thresholds.hpp"
#include "tas_validator/validator.hpp"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace tas {

namespace {

// SAS optocoupler.json $defs/subType: the output stage.
enum class OutputStage {
    Phototransistor,
    Photodarlington,
    PhotodiodeTransistor,
    SplitDarlington,
    LogicOutput,
    GateDriver,
    PhotoThyristor,
    Photovoltaic,
    Linear
};

OutputStage output_stage(const std::string& s) {
    static const std::pair<const char*, OutputStage> KNOWN[] = {
        {"phototransistor", OutputStage::Phototransistor},
        {"photodarlington", OutputStage::Photodarlington},
        {"photodiodeTransistor", OutputStage::PhotodiodeTransistor},
        {"splitDarlington", OutputStage::SplitDarlington},
        {"logicOutput", OutputStage::LogicOutput},
        {"gateDriver", OutputStage::GateDriver},
        {"photoThyristor", OutputStage::PhotoThyristor},
        {"photovoltaic", OutputStage::Photovoltaic},
        {"linear", OutputStage::Linear}};
    for (const auto& [name, stage] : KNOWN)
        if (s == name) return stage;
    throw MalformedField("part.subType '" + s + "' is not a SAS optocoupler subType");
}

// The open-collector outputs with their own supply pin V_CC (SAS d07260a): rated by V_CC,
// V_O, CTR and propagation delays, not by V_CEO.
bool is_supplied_transistor(const std::optional<OutputStage>& s) {
    return s == OutputStage::PhotodiodeTransistor || s == OutputStage::SplitDarlington;
}

// The checks that hold for a photodiodeTransistor or splitDarlington output only.
void check_supplied_transistor(const json& e, const Ctx& ctx, std::vector<Finding>& out,
                               std::vector<std::string>& skipped) {
    // CHECK OPT_TEST_ABOVE_RATING. An absolute maximum rating is the stress beyond which the
    // part may be damaged, so the maker's own characteristics test cannot exceed it: the V_O
    // and V_CC of the CTR test stay within the V_O and V_CC ratings (FODM453: 0.4 V of 20 V,
    // 4.5 V of 30 V; HCPL0701: 0.4 V and 4.5 V of 18 V).
    const auto vo_max = scalar_at(e, {"outputVoltageMax"});
    const auto vcc_max = scalar_at(e, {"supplyVoltageMax"});
    const auto vo_test = scalar_at(e, {"currentTransferRatioVce"});
    const auto vcc_test = scalar_at(e, {"currentTransferRatioSupplyVoltage"});
    if (!vo_max || !vo_test)
        skipped.push_back("OPT_TEST_ABOVE_RATING:outputVoltageMax");
    else if (*vo_test > *vo_max)
        emit(out, ctx, "OPT_TEST_ABOVE_RATING", Severity::Impossible, *vo_test, *vo_max,
             fmt("CTR test output voltage (currentTransferRatioVce) above outputVoltageMax [V]",
                 *vo_test, *vo_max));
    if (!vcc_max || !vcc_test)
        skipped.push_back("OPT_TEST_ABOVE_RATING:supplyVoltageMax");
    else if (*vcc_test > *vcc_max)
        emit(out, ctx, "OPT_TEST_ABOVE_RATING", Severity::Impossible, *vcc_test, *vcc_max,
             fmt("CTR test supply voltage (currentTransferRatioSupplyVoltage) above "
                 "supplyVoltageMax [V]", *vcc_test, *vcc_max));

    // The LED current of a test may be pulsed above the DC rating, never above the transient
    // rating I_F(trans) (1 A at <= 1 us on every one of these sheets; tests run at 0.5 to
    // 16 mA). A sheet without a transient rating states no ceiling for a pulsed test.
    const auto if_surge = scalar_at(e, {"inputSurgeCurrent"});
    const auto if_ctr = scalar_at(e, {"currentTransferRatioForwardCurrent"});
    const auto if_delay = scalar_at(e, {"propagationDelayForwardCurrent"});
    if (!if_surge || (!if_ctr && !if_delay))
        skipped.push_back("OPT_TEST_ABOVE_RATING:inputSurgeCurrent");
    if (if_surge && if_ctr && *if_ctr > *if_surge)
        emit(out, ctx, "OPT_TEST_ABOVE_RATING", Severity::Impossible, *if_ctr, *if_surge,
             fmt("CTR test LED current (currentTransferRatioForwardCurrent) above "
                 "inputSurgeCurrent [A]", *if_ctr, *if_surge));
    if (if_surge && if_delay && *if_delay > *if_surge)
        emit(out, ctx, "OPT_TEST_ABOVE_RATING", Severity::Impossible, *if_delay, *if_surge,
             fmt("propagation-delay test LED current (propagationDelayForwardCurrent) above "
                 "inputSurgeCurrent [A]", *if_delay, *if_surge));

    // CHECK OPT_CTR_OUTPUT_CURRENT. CTR = I_O / I_F, so CTR x I_F is the output current that
    // flows in the CTR test, and the output current rating bounds it. The guaranteed minimum
    // (every part delivers it), else the typical, is used; a maximum alone is no evidence
    // that the current flows. Against I_O(pk) it is IMPOSSIBLE (FODM453: 0.2 x 16 mA = 3.2 mA
    // of 16 mA). Where the sheet prints only the average rating (HCPL0701: 5.0 x 1.6 mA =
    // 8 mA of 60 mA) a pulsed test could pass it, so the finding is SUSPICIOUS. This is also
    // what a CTR written in percent looks like (20 x 16 mA = 320 mA).
    const json* ctr = at(e, "currentTransferRatio");
    auto ctr_low = band_end(ctr, "minimum", "electrical.currentTransferRatio");
    if (!ctr_low) ctr_low = band_end(ctr, "nominal", "electrical.currentTransferRatio");
    const auto io_pk = scalar_at(e, {"collectorPeakCurrent"});
    const auto io_avg = scalar_at(e, {"collectorCurrent"});
    if (!ctr_low || !if_ctr || (!io_pk && !io_avg)) {
        skipped.push_back("OPT_CTR_OUTPUT_CURRENT");
    } else {
        const double io = *ctr_low * *if_ctr;
        if (io_pk) {
            if (io > *io_pk)
                emit(out, ctx, "OPT_CTR_OUTPUT_CURRENT", Severity::Impossible, io, *io_pk,
                     fmt("output current of the CTR test (CTR x I_F) above collectorPeakCurrent "
                         "[A]; a CTR in percent reads like this", io, *io_pk));
        } else if (io > *io_avg) {
            emit(out, ctx, "OPT_CTR_OUTPUT_CURRENT", Severity::Suspicious, io, *io_avg,
                 fmt("output current of the CTR test (CTR x I_F) above collectorCurrent, the "
                     "average rating [A]; a CTR in percent reads like this", io, *io_avg));
        }
    }
}

// Collector-emitter breakdown voltage BV_CEO (SAS d07260a), which states the voltage a
// phototransistor / photodarlington withstands where the sheet prints no V_CEO rating.
void check_breakdown_voltage(const json& e, const Ctx& ctx, std::vector<Finding>& out) {
    const json* bv = at(e, "collectorEmitterBreakdownVoltage");
    if (bv == nullptr || bv->is_null()) return;
    const std::string l = "electrical.collectorEmitterBreakdownVoltage";

    // CHECK OPT_BREAKDOWN_POSITIVE. A voltage withstood collector to emitter, in the
    // direction the part operates; the shared dimension admits zero and negative numbers.
    for (const auto& [end, v] : printed_ends(bv, l))
        if (v <= 0)
            emit(out, ctx, "OPT_BREAKDOWN_POSITIVE", Severity::Impossible, v, 0,
                 fmt(l + "." + end + " [V] is not positive", v));

    // CHECK OPT_BREAKDOWN_ORDER. minimum <= nominal <= maximum (MCT62: 30, 85 typical).
    for (const auto& b : band_order_violations(bv, l))
        emit(out, ctx, "OPT_BREAKDOWN_ORDER", Severity::Impossible, b.lower_value, b.upper_value,
             fmt(l + "." + b.lower + " exceeds its " + b.upper + " [V]", b.lower_value,
                 b.upper_value));

    // Never empty here: scalar_toward is empty for an absent or null field only (returned
    // above); an object without a numeric end is its MalformedField.
    const auto bv_low = scalar_toward(bv, BandEnd::Minimum, l);
    if (const auto vceo = scalar_at(e, {"collectorEmitterVoltage"})) {
        // CHECK OPT_BREAKDOWN_RATING. V_CEO may be applied without damage to every part, so
        // no part may break down below it: V_CEO <= BV_CEO. onsemi prints both equal (4N37M
        // 30 / 30, FODM8801A 75 / 75) or the breakdown above (FOD2711A 30 / 70), never below.
        if (*vceo > *bv_low)
            emit(out, ctx, "OPT_BREAKDOWN_RATING", Severity::Impossible, *bv_low, *vceo,
                 fmt("collectorEmitterBreakdownVoltage below the collectorEmitterVoltage rating "
                     "[V]", *bv_low, *vceo));
        return;
    }
    // CHECK OPT_BREAKDOWN_TEST. Without a V_CEO rating the guaranteed breakdown is the only
    // stated limit of the output, and the sheet's own dark-current and CTR tests sit at or
    // below it (MCT62: 10 V and 5 V of 30 V; MCT9001: 24 V of 55 V; FODM1009 tests the dark
    // current at exactly its 70 V). A test above it is no strict contradiction (a part may
    // exceed its guaranteed minimum), hence SUSPICIOUS. Against a printed minimum only.
    const auto bv_min = band_end(bv, "minimum", l);
    if (!bv_min) return;
    for (const char* k : {"collectorDarkCurrentVce", "currentTransferRatioVce"})
        if (const auto v = scalar_at(e, {k}))
            if (*v > *bv_min)
                emit(out, ctx, "OPT_BREAKDOWN_TEST", Severity::Suspicious, *v, *bv_min,
                     fmt(std::string("electrical.") + k +
                             " above the guaranteed collectorEmitterBreakdownVoltage [V]",
                         *v, *bv_min));
}

// Propagation delays, on any output that states them.
void check_propagation_delays(const json& e, const Ctx& ctx, std::vector<Finding>& out) {
    for (const char* k : {"propagationDelayHighToLow", "propagationDelayLowToHigh"}) {
        const std::string l = std::string("electrical.") + k;
        const json* d = at(e, k);
        // CHECK OPT_DELAY_POSITIVE. The output follows the LED, so a delay is above zero. A
        // printed minimum of exactly 0 is a vacuous bound, not a delay, and passes.
        for (const auto& [end, v] : printed_ends(d, l))
            if (v < 0 || (v == 0 && end != "minimum"))
                emit(out, ctx, "OPT_DELAY_POSITIVE", Severity::Impossible, v, 0,
                     fmt(l + "." + end + " [s] is not positive", v));
        // CHECK OPT_DELAY_ORDER. minimum <= nominal <= maximum.
        for (const auto& b : band_order_violations(d, l))
            emit(out, ctx, "OPT_DELAY_ORDER", Severity::Impossible, b.lower_value, b.upper_value,
                 fmt(l + "." + b.lower + " exceeds its " + b.upper + " [s]", b.lower_value,
                     b.upper_value));
    }
}

}  // namespace

void check_optocouplers(const json& datasheet, const Ctx& ctx, std::vector<Finding>& out,
                        std::vector<std::string>& skipped) {
    std::optional<OutputStage> stage;  // empty: the record states no output stage
    if (const json* part = at(datasheet, "part"))
        if (const auto st = string_at(*part, "subType", "part.subType"))
            stage = output_stage(*st);
    const json* e = at(datasheet, "electrical");
    if (e == nullptr || e->is_null()) {
        skipped.push_back("OPT_*");
        return;
    }
    if (!e->is_object()) throw MalformedField("electrical is not an object");

    // CHECK OPT_CTR_ORDER. A CTR band (or the bin a CTR-graded part is sold in)
    // is [minimum, maximum] around its typical: minimum <= nominal <= maximum is
    // what the three words mean. Compared on the ends the datasheet prints.
    const json* ctr = at(*e, "currentTransferRatio");
    if (ctr == nullptr || ctr->is_null()) {
        skipped.push_back("OPT_CTR_ORDER");
    } else {
        const std::string l = "electrical.currentTransferRatio";
        const auto mn = band_end(ctr, "minimum", l);
        const auto nom = band_end(ctr, "nominal", l);
        const auto mx = band_end(ctr, "maximum", l);
        if (mn && mx && *mn > *mx)
            emit(out, ctx, "OPT_CTR_ORDER", Severity::Impossible, *mn, *mx,
                 fmt(l + ".minimum exceeds its maximum", *mn, *mx));
        if (mn && nom && *mn > *nom)
            emit(out, ctx, "OPT_CTR_ORDER", Severity::Impossible, *mn, *nom,
                 fmt(l + ".minimum exceeds its nominal (typical)", *mn, *nom));
        if (nom && mx && *nom > *mx)
            emit(out, ctx, "OPT_CTR_ORDER", Severity::Impossible, *nom, *mx,
                 fmt(l + ".nominal (typical) exceeds its maximum", *nom, *mx));
    }

    // CHECK OPT_ISOLATION_POSITIVE. V_ISO (withstandVoltageRms) is the voltage
    // the barrier withstands for the qualification test -- the rating that makes
    // the part an isolator at all. The shared PEAS isolationRating admits 0
    // (minimum 0, written for blocks that are optional elsewhere); on an
    // optocoupler, whose schema requires V_ISO, a zero barrier is no barrier.
    const json* iso = at(*e, "isolation");
    const auto viso = iso != nullptr ? scalar_at(*iso, {"withstandVoltageRms"}) : std::nullopt;
    if (!viso) {
        skipped.push_back("OPT_ISOLATION_POSITIVE");
    } else if (*viso <= 0) {
        emit(out, ctx, "OPT_ISOLATION_POSITIVE", Severity::Impossible, *viso, 0,
             fmt("electrical.isolation.withstandVoltageRms [V] is not positive", *viso));
    }

    // CHECK OPT_ISOLATION_ORDER. All three are peak voltages across the same barrier (PEAS
    // isolationRating). The transient (V_IOTM) and surge (V_IOSM) ratings are short events on
    // top of the repetitive peak V_IORM the barrier sees for life, so neither is below it
    // (FODM453: 565 V working, 4000 V transient; HCPL2530M: 890 V, 6000 V).
    // V_ISO is RMS and not compared: 3750 V RMS stands beside 4000 V peak on FODM453.
    if (iso != nullptr) {
        const auto working = scalar_at(*iso, {"workingVoltage"});
        for (const char* k : {"transientVoltage", "surgeVoltage"})
            if (const auto v = scalar_at(*iso, {k}))
                if (working && *v < *working)
                    emit(out, ctx, "OPT_ISOLATION_ORDER", Severity::Impossible, *v, *working,
                         fmt(std::string("electrical.isolation.") + k +
                                 " below workingVoltage [V peak]",
                             *v, *working));

        // CHECK OPT_ISOLATION_CREEPAGE. The path along the surface is never shorter than the
        // straight path through air. SUSPICIOUS, not IMPOSSIBLE: HCPL2530M/D prints creepage
        // 8.0 mm for the package and clearance 10.16 mm for its wide-lead option alone, so a
        // record can hold two printed figures that belong to different lead forms.
        const auto creepage = scalar_at(*iso, {"creepage"});
        const auto clearance = scalar_at(*iso, {"clearance"});
        if (creepage && clearance && *creepage < *clearance)
            emit(out, ctx, "OPT_ISOLATION_CREEPAGE", Severity::Suspicious, *creepage, *clearance,
                 fmt("electrical.isolation.creepage shorter than its clearance [m]", *creepage,
                     *clearance));
    }

    // CHECK OPT_LED_CURRENT_POSITIVE. inputForwardCurrentMax is the LED's
    // absolute-maximum continuous forward current; the coupler works by driving
    // that LED, so a rating of zero or below admits no operating point. (The
    // schema's exclusiveMinimum says the same; this guards records handed to the
    // validator without schema validation.)
    const auto ifmax = scalar_at(*e, {"inputForwardCurrentMax"});
    if (!ifmax) {
        skipped.push_back("OPT_LED_CURRENT_POSITIVE");
    } else if (*ifmax <= 0) {
        emit(out, ctx, "OPT_LED_CURRENT_POSITIVE", Severity::Impossible, *ifmax, 0,
             fmt("electrical.inputForwardCurrentMax [A] is not positive", *ifmax));
    }

    check_propagation_delays(*e, ctx, out);
    check_breakdown_voltage(*e, ctx, out);
    if (is_supplied_transistor(stage)) check_supplied_transistor(*e, ctx, out, skipped);
}

}  // namespace tas
