// SPDX-License-Identifier: MIT
// C++ unit tests for the TAS physics validator. One record that passes plus
// records that trip representative IMPOSSIBLE and SUSPICIOUS branches per family.
#include "tas_validator/helpers.hpp"
#include "tas_validator/thresholds.hpp"
#include "tas_validator/validator.hpp"

#include "DimensionJson.hpp"  // PEAS::resolve_dimensional_values (ruling 236 cases)

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <limits>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace tas;
using nlohmann::json;

namespace {

PartValidator V;

bool has(const Verdict& v, const std::string& code, Severity sev) {
    return std::any_of(v.findings.begin(), v.findings.end(),
                       [&](const Finding& f) { return f.code == code && f.severity == sev; });
}
bool has_code(const Verdict& v, const std::string& code) {
    return std::any_of(v.findings.begin(), v.findings.end(),
                       [&](const Finding& f) { return f.code == code; });
}

// A real-shaped, physically sane WE-MAPI inductor (744383560R33).
json good_magnetic() {
    return json::parse(R"json({
      "magnetic": {"manufacturerInfo": {"reference": "744383560R33", "datasheetInfo": {
        "part": {"material": "Metal Alloy (Iron)"},
        "electrical": [{"inductance": {"nominal": 3.3e-7, "minimum": 2.64e-7, "maximum": 3.96e-7},
                        "dcResistance": {"maximum": 0.0085},
                        "saturationCurrentPeak": 12.4,
                        "selfResonantFrequency": 1.2e8,
                        "ratedCurrents": [{"rms": 11.0}]}],
        "mechanical": {"length": {"nominal": 0.004}, "width": {"nominal": 0.004},
                       "height": {"nominal": 0.002}},
        "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 125}}
      }}}
    })json");
}

json good_cap() {
    return json::parse(R"json({"capacitor": {"manufacturerInfo": {"reference": "UPW1H102MHD",
      "datasheetInfo": {
        "part": {"technology": "aluminum-electrolytic-wet"},
        "electrical": {"capacitance": {"nominal": 0.001}, "ratedVoltage": 50,
                       "dissipationFactor": {"nominal": 0.1}, "esr": 0.034, "leakageCurrent": 0.0015,
                       "insulationResistance": 1e8},
        "mechanical": {"shape": {"volume": {"nominal": 5.0e-6}}}
      }}}})json");
}

// A real-shaped, physically sane MEMS oscillator (SiTime SiT8008, 25 MHz —
// TDAS/examples/mems-oscillator-25mhz.json values).
json good_oscillator() {
    return json::parse(R"json({"timeBase": {"oscillator": {"manufacturerInfo": {
      "name": "SiTime", "reference": "SiT8008BI-73-33E-25.000000", "datasheetInfo": {
        "part": {"partNumber": "SiT8008BI-73-33E-25.000000", "package": "2016 4-pad"},
        "electrical": {"technology": "mems", "frequency": 25000000.0, "outputType": "cmos",
                       "frequencyStability": 2.5e-05, "agingPerYear": 1e-06,
                       "rmsPhaseJitter": 1.1e-12, "jitterBandLow": 12000.0,
                       "jitterBandHigh": 20000000.0, "startupTime": 0.005,
                       "dutyCycle": {"minimum": 0.45, "maximum": 0.55},
                       "enableFunction": "outputEnable",
                       "supply": {"minimumSupplyVoltage": 2.25, "maximumSupplyVoltage": 3.63,
                                  "currentConsumption": 0.0038}},
        "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}},
        "provenance": [{"source": "manufacturerDatasheet"}]
      }}}}})json");
}

// A real-shaped bare watch crystal (Würth 830502587, 32.768 kHz —
// TDAS/examples/watch-crystal-32768.json values).
json good_crystal() {
    return json::parse(R"json({"timeBase": {"oscillator": {"manufacturerInfo": {
      "name": "Würth Elektronik", "reference": "830502587", "datasheetInfo": {
        "part": {"partNumber": "830502587", "package": "3215"},
        "electrical": {"technology": "quartzCrystal", "frequency": 32768.0,
                       "mode": "fundamental", "outputType": "none",
                       "frequencyTolerance": 2e-05, "loadCapacitance": 1.25e-11,
                       "equivalentSeriesResistance": 70000.0},
        "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}},
        "provenance": [{"source": "manufacturerDatasheet"}]
      }}}}})json");
}

bool has_tb_finding(const Verdict& v) {
    return std::any_of(v.findings.begin(), v.findings.end(),
                       [](const Finding& f) { return f.code.rfind("TB_", 0) == 0; });
}

}  // namespace

TEST_CASE("Magnetics: GoodPartIsValid", "[magnetics]") {
    Verdict v = V.validate(good_magnetic());
    CHECK(v.valid);
    CHECK(!has_code(v, "MAG_ENERGY_DENSITY"));  // ~0.8 mJ/cm^3, well under ceiling
}

TEST_CASE("Magnetics: EnergyDensityImpossible", "[magnetics]") {
    json p = good_magnetic();
    // Absurd: 1 H at 1000 A in a 4x4x2mm body.
    p["magnetic"]["manufacturerInfo"]["datasheetInfo"]["electrical"][0]["inductance"] = 1.0;
    p["magnetic"]["manufacturerInfo"]["datasheetInfo"]["electrical"][0]["saturationCurrentPeak"] = 1000.0;
    Verdict v = V.validate(p);
    CHECK(has(v, "MAG_ENERGY_DENSITY", Severity::Impossible));
    CHECK(!v.valid);
}

TEST_CASE("Magnetics: Isat stored only in saturationCurrents still feeds MAG_ISAT_POWER",
          "[magnetics][isat_table]") {
    // Live shape of Coilcraft SLC1175-121MEC: Coilcraft prints Isat at 10/20/30 %
    // drop (80/84/88 A), stored in saturationCurrents with no scalar; the DCR was
    // stored as 0.228 ohm for a printed 0.24 mOhm (1000x). 80^2 * 0.228 = 1.46 kW.
    json p = json::parse(R"json({"magnetic": {"manufacturerInfo": {"name": "Coilcraft",
      "reference": "SLC1175-121MEC", "datasheetInfo": {
        "electrical": [{"subtype": "inductor", "inductance": {"nominal": 1.2e-07},
                        "dcResistance": {"nominal": 0.228},
                        "saturationCurrents": [
                          {"percentInductanceDrop": 10.0, "current": 80.0},
                          {"percentInductanceDrop": 20.0, "current": 84.0},
                          {"percentInductanceDrop": 30.0, "current": 88.0}]}]}}}})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "MAG_ISAT_POWER", Severity::Impossible));
    CHECK(!v.valid);

    // The same part with the DCR the sheet prints (0.24 mOhm): 80^2 * 2.4e-4 = 1.5 W.
    auto& e = p["magnetic"]["manufacturerInfo"]["datasheetInfo"]["electrical"][0];
    e["dcResistance"] = {{"nominal", 0.00024}};
    Verdict ok = V.validate(p);
    CHECK(!has_code(ok, "MAG_ISAT_POWER"));

    // The smallest table current is the one used (conservative for an upper bound):
    // 10 A at 10 % drop with 4 ohm is 400 W (< 500 W IMPOSSIBLE), even though the
    // 30 % row (100 A) alone would be 40 kW.
    e["dcResistance"] = {{"nominal", 4.0}};
    e["saturationCurrents"] = json::array({{{"percentInductanceDrop", 30.0}, {"current", 100.0}},
                                           {{"percentInductanceDrop", 10.0}, {"current", 10.0}}});
    Verdict lo = V.validate(p);
    CHECK(has(lo, "MAG_ISAT_POWER", Severity::Suspicious));
    CHECK(!has(lo, "MAG_ISAT_POWER", Severity::Impossible));

    // A scalar Isat, when present, is still the one judged.
    e["saturationCurrentPeak"] = 1.0;
    Verdict sc = V.validate(p);
    CHECK(!has_code(sc, "MAG_ISAT_POWER"));
}

TEST_CASE("Magnetics: SubtypeMismatchCmcAsInductor", "[magnetics]") {
    // The ABT #279 shape: description says common-mode choke, subtype says inductor.
    json p = good_magnetic();
    auto& ds = p["magnetic"]["manufacturerInfo"]["datasheetInfo"];
    ds["part"]["description"] = "WE-CMBH Horizontal Common Mode Power Line Choke, 1mH, 10A";
    ds["electrical"][0]["subtype"] = "inductor";
    Verdict v = V.validate(p);
    CHECK(has(v, "MAG_SUBTYPE_MISMATCH", Severity::Suspicious));

    // Correctly tagged: any electrical entry declaring the subtype clears it.
    ds["electrical"][0]["subtype"] = "commonModeChoke";
    CHECK(!has_code(V.validate(p), "MAG_SUBTYPE_MISMATCH"));
}

TEST_CASE("Magnetics: SubtypeMismatchTransformerAndBead", "[magnetics]") {
    json p = good_magnetic();
    auto& ds = p["magnetic"]["manufacturerInfo"]["datasheetInfo"];
    ds["part"]["description"] = "Gate drive transformer 1:1:1";
    ds["electrical"][0]["subtype"] = "inductor";
    CHECK(has(V.validate(p), "MAG_SUBTYPE_MISMATCH", Severity::Suspicious));
    ds["electrical"][0]["subtype"] = "transformer";
    CHECK(!has_code(V.validate(p), "MAG_SUBTYPE_MISMATCH"));

    ds["part"]["description"] = "Ferrite bead 600 ohm @ 100 MHz";
    ds["electrical"][0]["subtype"] = "inductor";
    CHECK(has(V.validate(p), "MAG_SUBTYPE_MISMATCH", Severity::Suspicious));
    ds["electrical"][0]["subtype"] = "chipBead";
    CHECK(!has_code(V.validate(p), "MAG_SUBTYPE_MISMATCH"));
}

TEST_CASE("Magnetics: SubtypeBalunIsATransformer", "[magnetics]") {
    // Vendor descriptions of 11 baluns held from publication on 2026-12-27
    // (TTM 3A412S/3W525S, Murata DXP18/DXW21): each names a balun AND says
    // "transformer". A balun is a transformer kind, so subtype balun is coherent.
    const char* balun_descriptions[] = {
        "Balun Transformers 50\xCE\xA9 to 12.5\xCE\xA9 Balanced",   // TTM 3A412S
        "Balun Transformers 50\xCE\xA9 to 25\xCE\xA9 Balanced",     // TTM 3W525S
        "Balun (unbalanced to balanced transformer), 470~790MHz, insertion loss 1.2dB max.(at Freq. Range), port impedance 50~200\xCE\xA9, CMRR min 25dB, power rating 20dBm",  // DXP18BN5014HL
        "Balun (unbalanced to balanced transformer), 50~870MHz, insertion loss 1.5dB max.(at Freq. Range), port impedance 50~200\xCE\xA9, CMRR min 25dB, power rating 20dBm",   // DXP18BN5014TL
        "Balun (unbalanced to balanced transformer), 470~870MHz, insertion loss 1.2dB max.(at Freq. Range), port impedance 50~300\xCE\xA9, CMRR min 25dB, power rating 20dBm",  // DXP18BN5016DL
        "Balun (unbalanced to balanced transformer), 50~870MHz, insertion loss 1.5dB max.(at Freq. Range), port impedance 75~300\xCE\xA9, CMRR min 25dB, power rating 20dBm",   // DXP18BN7514TL
        "Balun (unbalanced to balanced transformer), 13.56MHz, insertion loss 1.0dB max.(at Freq. Range), port impedance 25~25\xCE\xA9, CMRR min 40dB, power rating None",       // DXW21BN2511NL
        "Balun (unbalanced to balanced transformer), 1~1.5GHz, insertion loss 1.4dB max.(at Freq. Range), port impedance 75~75\xCE\xA9, CMRR min 20dB, power rating 27dBm",     // DXW21BN7511SL
        "Balun (unbalanced to balanced transformer), 50~1,800MHz, insertion loss 50 to 200MHz:0.5dB max.,200 to 1800MHz:1.5dB max., port impedance 75~75\xCE\xA9, CMRR min 50 to 200MHz:10dB.,200 to 1800MHz:20dB, power rating 27dBm",  // DXW21BN7511SL07
        "Balun (unbalanced to balanced transformer), 50~1,800MHz, insertion loss 50 to 870MHz:1.0dB max.,870 to 1200MHz:1.2dB max.,1200 to 1800MHz:2.5dB max., port impedance 75~75\xCE\xA9, CMRR min 20dB, power rating 27dBm",  // DXW21BN7511TL08
        "Balun (unbalanced to balanced transformer), 100~1,000MHz, insertion loss 1.0dB max.(at Freq. Range), port impedance 50~50\xCE\xA9, CMRR min 10dB, power rating None",   // DXW21HN5011BL
    };
    json p = good_magnetic();
    auto& ds = p["magnetic"]["manufacturerInfo"]["datasheetInfo"];
    for (const char* d : balun_descriptions) {
        INFO(d);
        ds["part"]["description"] = d;
        ds["electrical"][0]["subtype"] = "balun";
        CHECK(!has_code(V.validate(p), "MAG_SUBTYPE_MISMATCH"));
        // The balun noun still carries information: a plain transformer or an
        // inductor under balun text is flagged.
        ds["electrical"][0]["subtype"] = "transformer";
        CHECK(has(V.validate(p), "MAG_SUBTYPE_MISMATCH", Severity::Suspicious));
        ds["electrical"][0]["subtype"] = "inductor";
        CHECK(has(V.validate(p), "MAG_SUBTYPE_MISMATCH", Severity::Suspicious));
    }

    // Text that says only "transformer": balun (a transformer kind) is coherent,
    // an inductor is not.
    ds["part"]["description"] = "RF transformer 1:4, 5-1000 MHz";
    ds["electrical"][0]["subtype"] = "balun";
    CHECK(!has_code(V.validate(p), "MAG_SUBTYPE_MISMATCH"));
    ds["electrical"][0]["subtype"] = "inductor";
    CHECK(has(V.validate(p), "MAG_SUBTYPE_MISMATCH", Severity::Suspicious));

    // "unbal-bal" spelling identifies a balun as well.
    ds["part"]["description"] = "Wideband unbal-bal 1:2 50 ohm";
    ds["electrical"][0]["subtype"] = "transformer";
    CHECK(has(V.validate(p), "MAG_SUBTYPE_MISMATCH", Severity::Suspicious));
    ds["electrical"][0]["subtype"] = "balun";
    CHECK(!has_code(V.validate(p), "MAG_SUBTYPE_MISMATCH"));
}

TEST_CASE("Magnetics: SubtypeCoherencePlainInductorUnaffected", "[magnetics]") {
    // A DM "power line choke" or a plain inductor must NOT be flagged — the
    // check requires the common-mode noun, not just "choke"/"filter".
    json p = good_magnetic();
    auto& ds = p["magnetic"]["manufacturerInfo"]["datasheetInfo"];
    ds["part"]["description"] = "Power line choke for EMI filter applications";
    ds["electrical"][0]["subtype"] = "inductor";
    CHECK(!has_code(V.validate(p), "MAG_SUBTYPE_MISMATCH"));
}

TEST_CASE("Magnetics: InductanceToleranceOrdering", "[magnetics]") {
    json p = good_magnetic();
    auto& ind = p["magnetic"]["manufacturerInfo"]["datasheetInfo"]["electrical"][0]["inductance"];
    ind["minimum"] = 5e-7;  // minimum > nominal
    Verdict v = V.validate(p);
    CHECK(has(v, "MAG_L_TOLERANCE", Severity::Impossible));
}

TEST_CASE("Magnetics: MissingInductanceSkips", "[magnetics]") {
    json p = good_magnetic();
    p["magnetic"]["manufacturerInfo"]["datasheetInfo"]["electrical"][0].erase("inductance");
    Verdict v = V.validate(p);
    CHECK(v.valid);
    CHECK(!v.skipped.empty());
}

TEST_CASE("Capacitors: GoodCapValid", "[capacitors]") {
    Verdict v = V.validate(good_cap());
    CHECK(v.valid);
}

TEST_CASE("Capacitors: ToleranceOrderingImpossible", "[capacitors]") {
    json p = good_cap();
    p["capacitor"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["capacitance"] =
        json::parse(R"json({"nominal": 0.001, "minimum": 0.002})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "CAP_TOLERANCE", Severity::Impossible));
    CHECK(!v.valid);
}

// 2026-09-06. The live corpus holds 16 Taiyo Yuden rows whose capacitance block is
// {nominal: 2e-13, minimum: -4.999999999999999e-14, maximum: 4.5e-13} -- a 0.2 pF
// part whose +-0.25 pF absolute tolerance was subtracted straight past zero.
// scalar_at() resolves the block to its NOMINAL, so the pre-existing positivity
// check saw only the healthy +2e-13 and passed the record. A negative capacitance
// is not a suspicious value, it is not a value at all.
TEST_CASE("Capacitors: NegativeCapacitanceMinimumImpossible", "[capacitors]") {
    json p = good_cap();
    p["capacitor"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["capacitance"] =
        json::parse(R"json({"nominal": 2.0e-13, "minimum": -4.999999999999999e-14,
                            "maximum": 4.5e-13})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "CAP_POSITIVITY", Severity::Impossible));
    CHECK(!v.valid);
    // The ordering check is NOT what caught it: minimum < nominal < maximum here, so
    // CAP_TOLERANCE is silent and this record was clean before the rule existed.
    CHECK(!has_code(v, "CAP_TOLERANCE"));
}

// The maximum bound, with a HEALTHY nominal beside it so scalar_at() resolves to
// the nominal and the pre-existing positivity check stays silent -- otherwise this
// case would pass with the rule deleted and prove nothing.
TEST_CASE("Capacitors: NegativeCapacitanceMaximumImpossible", "[capacitors]") {
    json p = good_cap();
    p["capacitor"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["capacitance"] =
        json::parse(R"json({"nominal": 1.0e-10, "maximum": -1.0e-12})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "CAP_POSITIVITY", Severity::Impossible));
}

// The rule must not widen into a positivity rule for BOUNDS: a stated 0 F bound is
// degenerate but expressible, and a real +-tolerance block must stay clean.
TEST_CASE("Capacitors: NonNegativeCapacitanceBoundsStayClean", "[capacitors]") {
    json p = good_cap();
    p["capacitor"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["capacitance"] =
        json::parse(R"json({"nominal": 1.0e-10, "minimum": 9.0e-11, "maximum": 1.1e-10})json");
    CHECK(!has_code(V.validate(p), "CAP_POSITIVITY"));
    p["capacitor"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["capacitance"]["minimum"] =
        0.0;
    CHECK(!has_code(V.validate(p), "CAP_POSITIVITY"));
}

TEST_CASE("Capacitors: EnergyDensityImpossible", "[capacitors]") {
    json p = good_cap();
    // 1 F at 1000 V in 5 mm^3 -> astronomically high density.
    p["capacitor"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["capacitance"] = 1.0;
    p["capacitor"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["ratedVoltage"] = 1000.0;
    Verdict v = V.validate(p);
    CHECK(has(v, "CAP_ENERGY_DENSITY", Severity::Impossible));
}

// ---- Capacitor checks keyed on construction (2026-09-24) --------------------
// A capacitor record built from its stated technology and electrical block only:
// no manufacturer and no part number, because none of these rules may key on them.
json cap_rec(const char* tech, const json& elec) {
    json p;
    p["capacitor"]["manufacturerInfo"]["reference"] = "X";
    p["capacitor"]["manufacturerInfo"]["datasheetInfo"]["part"]["technology"] = tech;
    p["capacitor"]["manufacturerInfo"]["datasheetInfo"]["electrical"] = elec;
    return p;
}

// Below 10 pF capacitance is catalogued on a 0.1 pF step (codes 0R8, 9R9) with
// 0.05 pF half-steps (0R75); 5,051 live class-1 rows sit there and were flagged.
TEST_CASE("CapESeries: sub-10 pF step values are preferred values", "[capacitors][cap_relax]") {
    for (double c : {9.9e-12, 0.8e-12, 5.7e-12, 0.75e-12, 8.6e-12})
        CHECK(!has_code(V.validate(cap_rec("ceramic-class-1", {{"capacitance", c},
                                                                 {"ratedVoltage", 50.0}})),
                        "CAP_E_SERIES"));
}

TEST_CASE("CapESeries: sub-10 pF values off the step lattice still fire",
          "[capacitors][cap_relax_guard]") {
    // 1e-15 F: a femtofarad "ceramic" is a unit slip. Its mantissa (100) IS an
    // E24 member, so this used to pass the E-series test; the step lattice
    // catches it.
    CHECK(has(V.validate(cap_rec("ceramic-class-1", {{"capacitance", 1e-15},
                                                     {"ratedVoltage", 50.0}})),
              "CAP_E_SERIES", Severity::Suspicious));
    // 4.73 pF: off the 0.05 pF lattice.
    CHECK(has(V.validate(cap_rec("ceramic-class-1", {{"capacitance", 4.73e-12},
                                                     {"ratedVoltage", 50.0}})),
              "CAP_E_SERIES", Severity::Suspicious));
}

// Wound/formed bulk parts >= 1 uF are catalogued at round values: DC-link film
// 6/8/45/60 uF, MIL wet tantalum 8/60/86/290 uF, EDLC 6/8/60 F.
TEST_CASE("CapESeries: bulk round values are preferred values", "[capacitors][cap_relax]") {
    CHECK(!has_code(V.validate(cap_rec("film-polypropylene", {{"capacitance", 60e-6},
                                                              {"ratedVoltage", 900.0}})),
                    "CAP_E_SERIES"));
    CHECK(!has_code(V.validate(cap_rec("film-polypropylene", {{"capacitance", 8e-6},
                                                              {"ratedVoltage", 450.0}})),
                    "CAP_E_SERIES"));
    CHECK(!has_code(V.validate(cap_rec("tantalum-wet", {{"capacitance", 290e-6},
                                                        {"ratedVoltage", 25.0}})),
                    "CAP_E_SERIES"));
    CHECK(!has_code(V.validate(cap_rec("aluminum-electrolytic-wet", {{"capacitance", 6000e-6},
                                                                     {"ratedVoltage", 63.0}})),
                    "CAP_E_SERIES"));
    CHECK(!has_code(V.validate(cap_rec("supercapacitor-edlc", {{"capacitance", 60.0},
                                                               {"ratedVoltage", 2.7}})),
                    "CAP_E_SERIES"));
}

TEST_CASE("CapESeries: round values outside bulk construction still fire",
          "[capacitors][cap_relax_guard]") {
    // Same 8 uF, but a class-2 ceramic: MLCCs are E-series parts.
    CHECK(has(V.validate(cap_rec("ceramic-class-2", {{"capacitance", 8e-6},
                                                     {"ratedVoltage", 25.0}})),
              "CAP_E_SERIES", Severity::Suspicious));
    // Solid tantalum is an E6 family: the bulk allowance does not reach it
    // (and "tantalum" must not read as "alum"inium).
    CHECK(has(V.validate(cap_rec("tantalum-mno2", {{"capacitance", 6e-6},
                                                   {"ratedVoltage", 20.0}})),
              "CAP_E_SERIES", Severity::Suspicious));
    // Bulk film below the 1 uF gate keeps the E-series test.
    CHECK(has(V.validate(cap_rec("film-polypropylene", {{"capacitance", 0.6e-6},
                                                        {"ratedVoltage", 275.0}})),
              "CAP_E_SERIES", Severity::Suspicious));
    // A 3-figure off-grid bulk value is not a round value.
    CHECK(has(V.validate(cap_rec("film-polypropylene", {{"capacitance", 43.9e-6},
                                                        {"ratedVoltage", 900.0}})),
              "CAP_E_SERIES", Severity::Suspicious));
}

// Vishay publishes wet-tantalum DF up to 1.72 at 120 Hz (594 live rows).
TEST_CASE("CapDF: wet tantalum up to its published ceiling is quiet", "[capacitors][cap_relax]") {
    for (double df : {0.3, 0.92, 1.72})
        CHECK(!has_code(V.validate(cap_rec("tantalum-wet", {{"capacitance", 1500e-6},
                                                            {"ratedVoltage", 10.0},
                                                            {"dissipationFactor", json{{"nominal", df}}}})),
                        "CAP_DF_BOUNDS"));
}

TEST_CASE("CapDF: wet tantalum above its ceiling and percent slips still fire",
          "[capacitors][cap_relax_guard]") {
    CHECK(has(V.validate(cap_rec("tantalum-wet", {{"capacitance", 1500e-6},
                                                  {"ratedVoltage", 10.0},
                                                  {"dissipationFactor", json{{"nominal", 2.5}}}})),
              "CAP_DF_BOUNDS", Severity::Suspicious));
    // 30 (percent) for 0.30: past the hard ceiling.
    CHECK(has(V.validate(cap_rec("tantalum-wet", {{"capacitance", 1500e-6},
                                                  {"ratedVoltage", 10.0},
                                                  {"dissipationFactor", json{{"nominal", 30.0}}}})),
              "CAP_DF_BOUNDS", Severity::Impossible));
    // Solid MnO2 tantalum keeps its own (lower) 0.85 ceiling.
    CHECK(has(V.validate(cap_rec("tantalum-mno2", {{"capacitance", 100e-6},
                                                   {"ratedVoltage", 10.0},
                                                   {"dissipationFactor", json{{"nominal", 0.90}}}})),
              "CAP_DF_BOUNDS", Severity::Suspicious));
}

// CAS electrical.dissipationFactor is a dimensionWithTolerance (Alf ruling 193, 2026-12-20): read with the PEAS
// resolver. A maximum-only DF (a printed limit) is checked as that bound; minimum + maximum resolves to the mid-range
// (the old hand-read took the minimum); an object with no numeric bound is malformed, never read as absent.
TEST_CASE("CapDF: dissipationFactor read with resolve_dimensional_values", "[capacitors][cap_df193]") {
    auto rec = [](const json& df) {
        return cap_rec("ceramic-class-2", {{"capacitance", 22e-6}, {"ratedVoltage", 25.0}, {"dissipationFactor", df}});
    };
    CHECK(!has_code(V.validate(rec(json{{"maximum", 0.10}})), "CAP_DF_BOUNDS"));
    CHECK(has(V.validate(rec(json{{"maximum", 2.5}})), "CAP_DF_BOUNDS", Severity::Suspicious));
    // mid-range 0.16 is above the 0.125 high-C class-2 ceiling; the minimum 0.02 alone is not
    CHECK(has(V.validate(rec(json{{"minimum", 0.02}, {"maximum", 0.30}})), "CAP_DF_BOUNDS", Severity::Suspicious));
    // nominal wins over the maximum
    CHECK(!has_code(V.validate(rec(json{{"nominal", 0.05}, {"maximum", 0.30}})), "CAP_DF_BOUNDS"));
    CHECK_THROWS_AS(V.validate(rec(json::object())), MalformedField);
    CHECK_THROWS_AS(V.validate(rec(json{{"maximum", "0.1"}})), MalformedField);
    // null: no DF stated, the check is skipped
    CHECK(!has_code(V.validate(rec(nullptr)), "CAP_DF_BOUNDS"));
}

TEST_CASE("CapDF: aluminium polymer at 0.12-0.18 is quiet", "[capacitors][cap_relax]") {
    for (double df : {0.12, 0.15, 0.18})
        CHECK(!has_code(V.validate(cap_rec("aluminum-electrolytic-polymer",
                                           {{"capacitance", 560e-6},
                                            {"ratedVoltage", 2.5},
                                            {"dissipationFactor", json{{"nominal", df}}}})),
                        "CAP_DF_BOUNDS"));
}

TEST_CASE("CapDF: aluminium polymer above 0.20 still fires", "[capacitors][cap_relax_guard]") {
    CHECK(has(V.validate(cap_rec("aluminum-electrolytic-polymer", {{"capacitance", 560e-6},
                                                                   {"ratedVoltage", 2.5},
                                                                   {"dissipationFactor", json{{"nominal", 0.25}}}})),
              "CAP_DF_BOUNDS", Severity::Suspicious));
    // Polymer tantalum is not widened.
    CHECK(has(V.validate(cap_rec("tantalum-polymer", {{"capacitance", 100e-6},
                                                      {"ratedVoltage", 6.3},
                                                      {"dissipationFactor", json{{"nominal", 0.30}}}})),
              "CAP_DF_BOUNDS", Severity::Suspicious));
}

TEST_CASE("CapDF: high-C class-2 ceramic up to 0.125 is quiet", "[capacitors][cap_relax]") {
    for (double df : {0.035, 0.05, 0.12})
        CHECK(!has_code(V.validate(cap_rec("ceramic-class-2", {{"capacitance", 22e-6},
                                                               {"ratedVoltage", 25.0},
                                                               {"dissipationFactor", json{{"nominal", df}}}})),
                        "CAP_DF_BOUNDS"));
}

TEST_CASE("CapDF: class-2 percent slips and sub-uF class-2 still fire",
          "[capacitors][cap_relax_guard]") {
    // 2.5 for 2.5 %: the percent-vs-fraction error on an X7R.
    CHECK(has(V.validate(cap_rec("ceramic-class-2", {{"capacitance", 22e-6},
                                                     {"ratedVoltage", 25.0},
                                                     {"dissipationFactor", json{{"nominal", 2.5}}}})),
              "CAP_DF_BOUNDS", Severity::Suspicious));
    CHECK(has(V.validate(cap_rec("ceramic-class-2", {{"capacitance", 100e-9},
                                                     {"ratedVoltage", 50.0},
                                                     {"dissipationFactor", json{{"nominal", 2.5}}}})),
              "CAP_DF_BOUNDS", Severity::Suspicious));
    // Just past the widened ceiling.
    CHECK(has(V.validate(cap_rec("ceramic-class-2", {{"capacitance", 22e-6},
                                                     {"ratedVoltage", 25.0},
                                                     {"dissipationFactor", json{{"nominal", 0.15}}}})),
              "CAP_DF_BOUNDS", Severity::Suspicious));
    // Below 1 uF the class-2 ceiling is 0.10 (no high-C allowance).
    CHECK(has(V.validate(cap_rec("ceramic-class-2", {{"capacitance", 100e-9},
                                                     {"ratedVoltage", 50.0},
                                                     {"dissipationFactor", json{{"nominal", 0.11}}}})),
              "CAP_DF_BOUNDS", Severity::Suspicious));
}

// DF ceilings re-set to the largest value the makers print (2026-10-17):
// KEMET MIL-PRF-55681 C0G 0.15 % / 0.25 %, KEMET C1002 X7R 5 % at < 0.1 uF,
// KEMET C1005 Y5V 7 %, KEMET T491 30 %, KEMET EDH 35 %, Panasonic ECA0JMH223
// (22,000 uF) 1.19.
TEST_CASE("CapDF: printed vendor maxima are quiet", "[capacitors][cap_df_relax]") {
    auto df_of = [](const char* tech, double c, double df) {
        return V.validate(cap_rec(tech, {{"capacitance", c}, {"ratedVoltage", 50.0},
                                         {"dissipationFactor", json{{"nominal", df}}}}));
    };
    CHECK(!has_code(df_of("ceramic-class-1", 1e-9, 0.0015), "CAP_DF_BOUNDS"));
    CHECK(!has_code(df_of("ceramic-class-1", 1e-9, 0.0025), "CAP_DF_BOUNDS"));
    CHECK(!has_code(df_of("ceramic-class-2", 10e-9, 0.05), "CAP_DF_BOUNDS"));
    CHECK(!has_code(df_of("ceramic-class-2", 220e-9, 0.10), "CAP_DF_BOUNDS"));
    CHECK(!has_code(df_of("ceramic-class-3", 100e-9, 0.07), "CAP_DF_BOUNDS"));
    CHECK(!has_code(df_of("ceramic-class-3", 100e-9, 0.10), "CAP_DF_BOUNDS"));
    CHECK(!has_code(df_of("film-paper", 100e-9, 0.013), "CAP_DF_BOUNDS"));
    CHECK(!has_code(df_of("film-polypropylene", 100e-9, 0.02), "CAP_DF_BOUNDS"));
    CHECK(!has_code(df_of("tantalum-mno2", 100e-6, 0.30), "CAP_DF_BOUNDS"));
    CHECK(!has_code(df_of("tantalum-mno2", 220e-6, 0.80), "CAP_DF_BOUNDS"));
    CHECK(!has_code(df_of("aluminum-electrolytic-wet", 1000e-6, 0.35), "CAP_DF_BOUNDS"));
    CHECK(!has_code(df_of("aluminum-electrolytic-wet", 22000e-6, 1.19), "CAP_DF_BOUNDS"));
}

TEST_CASE("CapDF: 100x slips and over-ceiling values still fire", "[capacitors][cap_df_guard]") {
    auto df_of = [](const char* tech, double c, double df) {
        return V.validate(cap_rec(tech, {{"capacitance", c}, {"ratedVoltage", 50.0},
                                         {"dissipationFactor", json{{"nominal", df}}}}));
    };
    // KEMET R75L: datasheet prints tan delta in units of 1e-4 ("<= 4"); the
    // vendor column read it as percent and the row stored 0.04 for 0.0004.
    CHECK(has(df_of("film-polypropylene", 220e-9, 0.04), "CAP_DF_BOUNDS", Severity::Suspicious));
    CHECK(has(df_of("ceramic-class-1", 1e-9, 0.005), "CAP_DF_BOUNDS", Severity::Suspicious));
    CHECK(has(df_of("ceramic-class-3", 100e-9, 0.15), "CAP_DF_BOUNDS", Severity::Suspicious));
    CHECK(has(df_of("ceramic-class-2", 10e-9, 2.5), "CAP_DF_BOUNDS", Severity::Suspicious));
    CHECK(has(df_of("aluminum-electrolytic-wet", 1000e-6, 0.65), "CAP_DF_BOUNDS",
              Severity::Suspicious));
    // Below the 10 mF gate the DF >= 1 flag stays.
    CHECK(has(df_of("aluminum-electrolytic-wet", 1000e-6, 1.2), "CAP_DF_BOUNDS",
              Severity::Suspicious));
    // A large can keeps the IMPOSSIBLE bound (35 for 35 %).
    CHECK(has(df_of("aluminum-electrolytic-wet", 22000e-6, 35.0), "CAP_DF_BOUNDS",
              Severity::Impossible));
}

// Coin/backup EDLCs: 0.47 F with 40 ohm is 18.8 s; a 25 F cell at 38 mohm is 0.95 s.
TEST_CASE("CapESR: supercapacitor ESR*C of tens of seconds is quiet", "[capacitors][cap_relax]") {
    CHECK(!has_code(V.validate(cap_rec("supercapacitor-edlc", {{"capacitance", 0.47},
                                                               {"ratedVoltage", 5.5},
                                                               {"esr", 40.0}})),
                    "CAP_ESR_C"));
    CHECK(!has_code(V.validate(cap_rec("supercapacitor-edlc", {{"capacitance", 500.0},
                                                               {"ratedVoltage", 4.0},
                                                               {"esr", 0.08}})),
                    "CAP_ESR_C"));
}

TEST_CASE("CapESR: milliohm-as-ohm on an EDLC and >1 s on an electrolytic still fire",
          "[capacitors][cap_relax_guard]") {
    // 38 mohm stored as 38 ohm on a 25 F cell: 950 s.
    CHECK(has(V.validate(cap_rec("supercapacitor-edlc", {{"capacitance", 25.0},
                                                         {"ratedVoltage", 2.7},
                                                         {"esr", 38.0}})),
              "CAP_ESR_C", Severity::Suspicious));
    CHECK(has(V.validate(cap_rec("aluminum-electrolytic-wet", {{"capacitance", 0.01},
                                                               {"ratedVoltage", 63.0},
                                                               {"esr", 200.0}})),
              "CAP_ESR_C", Severity::Suspicious));
}

// "k*C*V or a fixed current, whichever is greater": 300 uA on a 10 uF / 10 V polymer
// part is 3 /s of C*V and is the stated floor, not a leaky part.
TEST_CASE("CapLeakage: aluminium fixed-floor leakage is quiet", "[capacitors][cap_relax]") {
    CHECK(!has_code(V.validate(cap_rec("aluminum-electrolytic-polymer",
                                       {{"capacitance", 10e-6},
                                        {"ratedVoltage", 10.0},
                                        {"leakageCurrent", 300e-6}})),
                    "CAP_LEAKAGE_CV"));
}

TEST_CASE("CapLeakage: leakage above the floor, on other families, or impossible still fires",
          "[capacitors][cap_relax_guard]") {
    // 5 mA on the same part: above every stated floor.
    CHECK(has(V.validate(cap_rec("aluminum-electrolytic-polymer", {{"capacitance", 100e-6},
                                                                   {"ratedVoltage", 10.0},
                                                                   {"leakageCurrent", 5e-3}})),
              "CAP_LEAKAGE_CV", Severity::Suspicious));
    // The floor is an aluminium convention; a ceramic is not excused.
    CHECK(has(V.validate(cap_rec("ceramic-class-1", {{"capacitance", 220e-12},
                                                     {"ratedVoltage", 50.0},
                                                     {"leakageCurrent", 1e-7}})),
              "CAP_LEAKAGE_CV", Severity::Suspicious));
    // Under the floor but > 10 /s: still impossible.
    CHECK(has(V.validate(cap_rec("aluminum-electrolytic-polymer", {{"capacitance", 1e-6},
                                                                   {"ratedVoltage", 6.3},
                                                                   {"leakageCurrent", 900e-6}})),
              "CAP_LEAKAGE_CV", Severity::Impossible));
}

TEST_CASE("Semiconductors: MosfetCapHierarchy", "[semiconductors]") {
    json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
      "reference": "X", "datasheetInfo": {"part": {"technology": "GaN"},
      "electrical": {"inputCapacitance": 1e-12, "outputCapacitance": 2e-12,
                     "reverseTransferCapacitance": 3e-12}}}}}})json");  // inverted order
    Verdict v = V.validate(p);
    CHECK(has(v, "MOS_CAP_HIERARCHY", Severity::Impossible));
    CHECK(!v.valid);
}

TEST_CASE("Semiconductors: MosfetCossEqualToCrssIsSuspicious", "[semiconductors]") {
    // onsemi FDS6673BZ-F085: Ciss 3500, Coss 600, Crss 600 pF typical. Equal after rounding
    // is SUSPICIOUS and valid; one picofarad of Crss above Coss stays IMPOSSIBLE.
    auto rec = [](double crss) {
        json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
          "reference": "X", "datasheetInfo": {"part": {"technology": "Si"},
          "electrical": {"inputCapacitance": 3500e-12, "outputCapacitance": 600e-12}}}}}})json");
        p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["electrical"]
         ["reverseTransferCapacitance"] = crss;
        return p;
    };
    const Verdict equal = V.validate(rec(600e-12));
    CHECK(has(equal, "MOS_CAP_COSS_CRSS", Severity::Suspicious));
    CHECK(!has(equal, "MOS_CAP_HIERARCHY", Severity::Impossible));
    CHECK(equal.valid);
    const Verdict above = V.validate(rec(601e-12));
    CHECK(has(above, "MOS_CAP_HIERARCHY", Severity::Impossible));
    CHECK(!has(above, "MOS_CAP_COSS_CRSS", Severity::Suspicious));
    CHECK(!has(V.validate(rec(599e-12)), "MOS_CAP_COSS_CRSS", Severity::Suspicious));
}

TEST_CASE("Semiconductors: MosfetCossAboveCissIsSuspicious", "[semiconductors]") {
    // ROHM R6003KND3 prints Ciss 185 pF, Coss 205 pF at 25 V; Crss is below both.
    // Coss >= Ciss is printed on real sheets: SUSPICIOUS, the part stays valid.
    json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
      "reference": "X", "datasheetInfo": {"part": {"technology": "Si"},
      "electrical": {"inputCapacitance": 185e-12, "outputCapacitance": 205e-12,
                     "reverseTransferCapacitance": 10e-12}}}}}})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "MOS_CAP_CISS_COSS", Severity::Suspicious));
    CHECK(!has(v, "MOS_CAP_HIERARCHY", Severity::Impossible));
    CHECK(v.valid);
}

TEST_CASE("Semiconductors: MosfetChargeHierarchy", "[semiconductors]") {
    json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
      "reference": "X", "datasheetInfo": {"part": {"technology": "Si"},
      "electrical": {"totalGateCharge": 1e-9, "gateSourceCharge": 8e-10,
                     "gateDrainCharge": 8e-10}}}}}})json");  // Qgs+Qgd > Qg
    Verdict v = V.validate(p);
    CHECK(has(v, "MOS_CHARGE_HIERARCHY", Severity::Impossible));
}

// ABT #512: SiZF680LDT carried 2 nC as its total gate charge -- an 80 V, 5.5 mohm,
// 72 A die whose own vendor grid publishes 55 nC. Ron*Qg is die-area independent,
// so 11 pOhm*C says the field is not gate charge whatever the die size.
TEST_CASE("Semiconductors: MosfetGateChargeIsAnotherColumn", "[semiconductors]") {
    json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
      "reference": "SiZF680LDT", "datasheetInfo": {"part": {"technology": "Si"},
      "electrical": {"drainSourceVoltage": 80, "onResistance": 0.0055,
                     "continuousDrainCurrent": 72, "totalGateCharge": 2e-9}}}}}})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "MOS_QG_VS_RON", Severity::Impossible));
    CHECK(!v.valid);
    // The grid's own Q_g for that row clears it.
    p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["electrical"]
     ["totalGateCharge"] = 55e-9;
    CHECK(!has(V.validate(p), "MOS_QG_VS_RON", Severity::Impossible));
}

// The floor must clear the best figure of merit either technology actually ships:
// TI's CSD17522Q5A (8.1 mohm, 3.6 nC) is the lowest of 177 published TI silicon
// parts, and EPC2370 (0.33 mohm, 26 nC) the lowest of 97 published EPC GaN parts.
TEST_CASE("Semiconductors: BestInClassFigureOfMeritValid", "[semiconductors]") {
    json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
      "reference": "CSD17522Q5A", "datasheetInfo": {"part": {"technology": "Si"},
      "electrical": {"drainSourceVoltage": 30, "onResistance": 0.0081,
                     "totalGateCharge": 3.6e-9}}}}}})json");
    CHECK(!has(V.validate(p), "MOS_QG_VS_RON", Severity::Impossible));
    json g = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
      "reference": "EPC2370", "datasheetInfo": {"part": {"technology": "GaN"},
      "electrical": {"drainSourceVoltage": 100, "onResistance": 0.00033,
                     "totalGateCharge": 26e-9}}}}}})json");
    CHECK(!has(V.validate(g), "MOS_QG_VS_RON", Severity::Impossible));
}

// ABT #494: Vishay's "On-resistance at 4.5 V" column landed in powerDissipation.
// SiRS4300DP is the real record: 680 A rated, 0.00068 stored as watts.
TEST_CASE("Semiconductors: MosfetPowerDissipationIsOnResistance", "[semiconductors]") {
    json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
      "reference": "SiRS4300DP", "datasheetInfo": {"part": {"technology": "Si"},
      "electrical": {"drainSourceVoltage": 30, "onResistance": 0.0004,
                     "continuousDrainCurrent": 680, "powerDissipation": 0.00068}}}}}})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "MOS_PD_VS_IDC", Severity::Impossible));
    CHECK(!v.valid);
    // The vendor's own P_D for that row (278 W at Tc = 25 C) is fine.
    p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["electrical"]
     ["powerDissipation"] = 278.0;
    CHECK(!has(V.validate(p), "MOS_PD_VS_IDC", Severity::Impossible));
}

// The floor must not fire on a small-signal part that genuinely dissipates under
// half a watt: 2N7002 is 0.42 W, but it is rated 0.115 A, not 20 A.
TEST_CASE("Semiconductors: SmallSignalMosfetSubWattPdValid", "[semiconductors]") {
    json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
      "reference": "2N7002", "datasheetInfo": {"part": {"technology": "Si"},
      "electrical": {"drainSourceVoltage": 60, "onResistance": 1.6,
                     "continuousDrainCurrent": 0.115, "powerDissipation": 0.42}}}}}})json");
    CHECK(!has(V.validate(p), "MOS_PD_VS_IDC", Severity::Impossible));
}

// ABT #501: the Vishay grid's watt column landed in the gate field -- IRF9540S
// carried its 150 W P_D as a 150 V gate rating. The oxide sets a hard ceiling, so
// this is impossible however the record is otherwise shaped.
TEST_CASE("Semiconductors: MosfetGateRatingIsAWattFigure", "[semiconductors]") {
    json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
      "reference": "IRF9540S, SiHF9540S", "datasheetInfo": {"part": {"technology": "Si"},
      "electrical": {"drainSourceVoltage": -100, "onResistance": 0.2,
                     "continuousDrainCurrent": -19, "gateSourceVoltageMax": 150}}}}}})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "MOS_VGS_MAX_RATING", Severity::Impossible));
    CHECK(!v.valid);
    // The datasheet's own +-20 V rating clears it.
    p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["electrical"]
     ["gateSourceVoltageMax"] = 20;
    CHECK(!has(V.validate(p), "MOS_VGS_MAX_RATING", Severity::Impossible));
}

// The ceiling must clear every real gate rating, including the 30 V Si parts that
// are the highest in this catalogue and the negative P-channel convention.
TEST_CASE("Semiconductors: RealGateRatingsValid", "[semiconductors]") {
    for (double vgs : {30.0, -30.0, 25.0, 7.0}) {
        json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
          "reference": "X", "datasheetInfo": {"part": {"technology": "Si"},
          "electrical": {"drainSourceVoltage": 600, "onResistance": 0.1}}}}}})json");
        p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["electrical"]
         ["gateSourceVoltageMax"] = vgs;
        CHECK(!has(V.validate(p), "MOS_VGS_MAX_RATING", Severity::Impossible));
    }
}

// Alf ruling 2026-12-30: the ceiling is 50 V, the highest gate rating a real sheet
// prints. onsemi SSN1N45B prints "Gate-Source Voltage +-50 V Guaranteed" and
// FCPF22N60NT V_GSS +-45 V; both were refused at the old 40 V ceiling. One volt
// past the ceiling is still not a gate rating.
TEST_CASE("Semiconductors: PrintedGateRatingsUpTo50VValid", "[semiconductors]") {
    auto part = [](double vgs) {
        json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
          "reference": "X", "datasheetInfo": {"part": {"technology": "Si"},
          "electrical": {"drainSourceVoltage": 450, "onResistance": 4.25}}}}}})json");
        p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["electrical"]
         ["gateSourceVoltageMax"] = vgs;
        return p;
    };
    for (double vgs : {45.0, -45.0, 50.0, -50.0})
        CHECK(!has(V.validate(part(vgs)), "MOS_VGS_MAX_RATING", Severity::Impossible));
    for (double vgs : {51.0, -51.0})
        CHECK(has(V.validate(part(vgs)), "MOS_VGS_MAX_RATING", Severity::Impossible));
}

// ABT #500: a TO-247 record built from a sibling package's thermal table. The
// stored pair is self-consistent -- (150-25)/3.5 = 35.7 W matches the stored
// Ptot 36 W -- so MOS_POWER_THERMAL passes it; what is impossible is conducting
// the rated 16 A through 0.28 ohm (71.7 W cold) behind that 3.5 K/W path.
TEST_CASE("Semiconductors: MosfetRatedCurrentExceedsOwnThermalPath", "[semiconductors]") {
    json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
      "reference": "IPW80R280P7", "datasheetInfo": {"part": {"technology": "Si", "case": "TO-247"},
      "electrical": {"drainSourceVoltage": 800, "onResistance": 0.28,
                     "continuousDrainCurrent": 16, "powerDissipation": 36},
      "thermal": {"thermalResistanceJunctionCase": 3.5,
                  "junctionTemperatureMax": 150}}}}}})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "MOS_IDC_VS_THERMAL", Severity::Impossible));
    CHECK(!v.valid);
    // The TO-247 datasheet's own thermal row (1.2 K/W, Ptot 101 W) reconciles it.
    p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["thermal"]
     ["thermalResistanceJunctionCase"] = 1.2;
    p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["electrical"]
     ["powerDissipation"] = 101.0;
    CHECK(!has(V.validate(p), "MOS_IDC_VS_THERMAL", Severity::Impossible));
}

// An isolated FullPAK carrying its DATASHEET's own values must not fire at all.
// Infineon IPA60R120P7's front page rates 26 A behind 4.49 K/W / 28 W, and its
// footnote 1 on that very row reads "Limited by Tj,max. Maximum Duty Cycle
// D = 0.50; TO-220 equivalent". 26^2*0.12*0.5 = 40.56 W against 27.84 W is
// 1.46x — inside Rds(on) typ-vs-max, and nothing a validator can adjudicate.
TEST_CASE("Semiconductors: FullPakSiliconRatedIdValid", "[semiconductors]") {
    json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
      "reference": "IPA60R120P7", "datasheetInfo": {"part": {"technology": "Si", "case": "TO-220 FullPAK"},
      "electrical": {"drainSourceVoltage": 600, "onResistance": 0.12,
                     "continuousDrainCurrent": 26, "powerDissipation": 28},
      "thermal": {"thermalResistanceJunctionCase": 4.49,
                  "junctionTemperatureMax": 150}}}}}})json");
    Verdict v = V.validate(p);
    CHECK_FALSE(has_code(v, "MOS_IDC_VS_THERMAL"));
    // The same 4.49 K/W table on a BARE TO-220 record is the #500 disease and
    // must stay impossible. Nothing states a duty cycle on a bare datasheet, so
    // D stays 1 there and the full 81.12 W is judged — the correction is
    // package-gated, exactly as the exemption it replaces was.
    p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["part"]
     ["case"] = "TO-220";
    CHECK(has(V.validate(p), "MOS_IDC_VS_THERMAL", Severity::Impossible));
    // And a FullPAK whose Id overcommits even AFTER the duty cycle is still
    // impossible: 26 A / 0.12 ohm behind 10 K/W is 40.56 W against 12.5 W, 3.2x.
    // This is the same bar the 4x-on-uncorrected-loss rule used to draw.
    p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["part"]
     ["case"] = "TO-220 FullPAK";
    p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["thermal"]
     ["thermalResistanceJunctionCase"] = 10.0;
    CHECK(has(V.validate(p), "MOS_IDC_VS_THERMAL", Severity::Impossible));
}

// A small SiC die genuinely sits above 2 K/W in TO-247 and must not fire:
// Wolfspeed C3M0280090D is 2.8 K/W / 45 W, rated 11.5 A through 0.28 ohm.
TEST_CASE("Semiconductors: SmallDieTo247HighRthjcValid", "[semiconductors]") {
    json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
      "reference": "C3M0280090D", "datasheetInfo": {"part": {"technology": "SiC", "case": "TO-247-3"},
      "electrical": {"drainSourceVoltage": 900, "onResistance": 0.28,
                     "continuousDrainCurrent": 11.5, "powerDissipation": 45},
      "thermal": {"thermalResistanceJunctionCase": 2.8,
                  "junctionTemperatureMax": 175}}}}}})json");
    CHECK(!has(V.validate(p), "MOS_IDC_VS_THERMAL", Severity::Impossible));
}

TEST_CASE("Semiconductors: DiodeSurgeBelowForward", "[semiconductors]") {
    json p = json::parse(R"json({"semiconductor": {"diode": {"manufacturerInfo": {
      "reference": "X", "datasheetInfo": {"part": {"technology": "Schottky"},
      "electrical": {"reverseVoltage": 60, "forwardCurrent": 30, "surgeCurrent": 10,
                     "forwardVoltage": 0.42}}}}}})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "DIO_SURGE_VS_IF", Severity::Impossible));
}

TEST_CASE("Semiconductors: IgbtVcesatExceedsVces", "[semiconductors]") {
    json p = json::parse(R"json({"semiconductor": {"igbt": {"manufacturerInfo": {
      "reference": "X", "datasheetInfo": {
      "electrical": {"collectorEmitterVoltage": 2.0, "continuousCollectorCurrent": 100,
                     "collectorEmitterSaturation": 3.0}}}}}})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "IGBT_VCESAT_VS_VCES", Severity::Impossible));
}

// Regression tests for the 2026-06-24 recalibration (P0/P1/P2).

// MOS-1: a real SiC MOSFET whose gateThresholdVoltage carries the recommended
// gate-DRIVE window (9/15/19.5 V) must NOT be invalidated.
TEST_CASE("Recalibration: SicDriveWindowVthNotInvalid", "[recalibration]") {
    json p = json::parse(R"json({"semiconductor":{"mosfet":{"manufacturerInfo":{
      "reference":"SCT60","datasheetInfo":{"part":{"technology":"SiC"},
      "electrical":{"gateSourceVoltageMax":18,"onResistanceVgs":15,
        "gateThresholdVoltage":{"minimum":9,"nominal":15,"maximum":19.5}}}}}}})json");
    Verdict v = V.validate(p);
    CHECK(v.valid);
    CHECK(!has(v, "MOS_VGS_VS_VTH", Severity::Impossible));
}

// MOS-2: P-channel Vth labelled by magnitude (min -2, max -4) is valid; a
// nominal outside the [min,max] bracket is impossible (convention-agnostic).
TEST_CASE("Recalibration: PchannelVthBracketOk", "[recalibration]") {
    json p = json::parse(R"json({"semiconductor":{"mosfet":{"manufacturerInfo":{
      "reference":"IRF5305","datasheetInfo":{"part":{"technology":"Si"},
      "electrical":{"gateThresholdVoltage":{"minimum":-2.0,"nominal":-3.0,"maximum":-4.0}}}}}}})json");
    CHECK(!has(V.validate(p), "MOS_VTH_WINDOW", Severity::Impossible));
}

TEST_CASE("Recalibration: VthNominalOutsideBracketImpossible", "[recalibration]") {
    json p = json::parse(R"json({"semiconductor":{"mosfet":{"manufacturerInfo":{
      "reference":"X","datasheetInfo":{"part":{"technology":"Si"},
      "electrical":{"gateThresholdVoltage":{"minimum":2.0,"nominal":6.0,"maximum":4.0}}}}}}})json");
    CHECK(has(V.validate(p), "MOS_VTH_WINDOW", Severity::Impossible));
}

// IGBT-1: PN-digit-leak garbage current is caught.
TEST_CASE("Recalibration: IgbtGarbageCurrentImpossible", "[recalibration]") {
    json p = json::parse(R"json({"semiconductor":{"igbt":{"manufacturerInfo":{
      "reference":"FD16001200","datasheetInfo":{"electrical":{
        "collectorEmitterVoltage":1200,"continuousCollectorCurrent":16001200}}}}}})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "IGBT_IC_RANGE", Severity::Impossible));
    CHECK(!v.valid);
}

// SAS igbt.json: continuousCollectorCurrent is a bare number (the Tc = 25 C rating)
// or a list of {value, temperature} points (collectorCurrentPoint). Infineon modules
// print IC only at Tc = 80/95/100 C; the points form records that without inventing
// a 25 C figure (Alf approved 2026-12-06). Blade Runner threw "got array" on it.
TEST_CASE("IGBT: the points form of continuousCollectorCurrent is read, not thrown",
          "[igbt][ic-points]") {
    json p = json::parse(R"json({"semiconductor":{"igbt":{"manufacturerInfo":{
      "reference":"FP50R12KT4","datasheetInfo":{"electrical":{
        "collectorEmitterVoltage":1200,"collectorEmitterSaturation":1.85,
        "continuousCollectorCurrent":[{"value":50,"temperature":95}]}}}}}})json");
    Verdict v;
    REQUIRE_NOTHROW(v = V.validate(p));
    CHECK(v.valid);
    CHECK(!has(v, "IGBT_IC_RANGE", Severity::Impossible));
    CHECK(!has(v, "IGBT_IC_RANGE", Severity::Suspicious));
    CHECK(!has(v, "IGBT_POSITIVITY", Severity::Impossible));
}

TEST_CASE("IGBT: a points list still fails the bounds a bare number fails", "[igbt][ic-points]") {
    // One sound point does not launder a garbage one: every point is bounded.
    json p = json::parse(R"json({"semiconductor":{"igbt":{"manufacturerInfo":{
      "reference":"FD16001200","datasheetInfo":{"electrical":{"collectorEmitterVoltage":1200,
        "continuousCollectorCurrent":[{"value":50,"temperature":95},
                                      {"value":16001200,"temperature":25}]}}}}}})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "IGBT_IC_RANGE", Severity::Impossible));
    CHECK(!v.valid);

    json s = json::parse(R"json({"semiconductor":{"igbt":{"manufacturerInfo":{
      "reference":"X","datasheetInfo":{"electrical":{"collectorEmitterVoltage":4500,
        "continuousCollectorCurrent":[{"value":6000,"temperature":80}]}}}}}})json");
    CHECK(has(V.validate(s), "IGBT_IC_RANGE", Severity::Suspicious));

    json z = json::parse(R"json({"semiconductor":{"igbt":{"manufacturerInfo":{
      "reference":"X","datasheetInfo":{"electrical":{"collectorEmitterVoltage":1200,
        "continuousCollectorCurrent":[{"value":75,"temperature":25},
                                      {"value":0,"temperature":100}]}}}}}})json");
    CHECK(has(V.validate(z), "IGBT_POSITIVITY", Severity::Impossible));
}

TEST_CASE("IGBT: case_rated_points reads both branches and refuses a malformed point",
          "[igbt][ic-points]") {
    // The bare number is the schema's Tc = 25 C rating: one point at 25 C.
    json n = json::parse("75");
    auto pn = case_rated_points(&n, "ic");
    REQUIRE(pn.size() == 1);
    CHECK(pn[0].value == 75.0);
    CHECK(pn[0].temperature == 25.0);

    // A list keeps each point's own temperature; nothing is moved to 25 C.
    json l = json::parse(R"([{"value":50,"temperature":95},{"value":75,"temperature":80}])");
    auto pl = case_rated_points(&l, "ic");
    REQUIRE(pl.size() == 2);
    CHECK(pl[0].value == 50.0);
    CHECK(pl[0].temperature == 95.0);
    CHECK(pl[1].value == 75.0);
    CHECK(pl[1].temperature == 80.0);

    json absent = nullptr;
    CHECK(case_rated_points(&absent, "ic").empty());
    CHECK(case_rated_points(nullptr, "ic").empty());

    for (const char* bad : {R"([])", R"([{"temperature":95}])",
                            R"([{"value":"50","temperature":95}])",
                            R"([{"value":50,"temperature":"95"}])",
                            R"([{"value":true,"temperature":95}])", R"([50])",
                            R"([null])", R"("50 A")"}) {
        json b = json::parse(bad);
        CHECK_THROWS_AS(case_rated_points(&b, "ic"), MalformedField);
    }

    // REVERSED CASE (SAS 126f669; Alf 2026-12-31, "Reverse that one assertion"): the point
    // without a temperature, [{"value":50}], stood in the list above and had to throw. The
    // schema now defines it as a figure the sheet prints with no temperature, so it is
    // accepted and skipped: it is no case-rated point and never the 25 C rating...
    json no_temperature = json::parse(R"([{"value":50}])");
    CHECK(case_rated_points(&no_temperature, "ic").empty());
    CHECK_FALSE(case_rating_at_25c(&no_temperature, "ic").has_value());

    // ...and through the validator: the same point is read, not thrown. (That a malformed
    // point is a typed error through the validator is asserted on [{"temperature":95}] in
    // the [currentRatingKinds] tests.)
    json p = json::parse(R"json({"semiconductor":{"igbt":{"manufacturerInfo":{
      "reference":"X","datasheetInfo":{"electrical":{"collectorEmitterVoltage":1200,
        "continuousCollectorCurrent":[{"value":50}]}}}}}})json");
    CHECK_NOTHROW(V.validate(p));
}

// A 0-ohm jumper (resistance == 0) is a real part, not a violation.
TEST_CASE("Recalibration: ZeroOhmJumperValid", "[recalibration]") {
    json p = json::parse(R"json({"resistor":{"manufacturerInfo":{"reference":"YC162-JR-070RL",
      "datasheetInfo":{"electrical":{"resistance":0.0,"powerRating":0.0625}}}}})json");
    Verdict v = V.validate(p);
    CHECK(v.valid);
    CHECK(!has(v, "RES_R_RANGE", Severity::Impossible));
}

// A 0-ohm jumper has a maximum resistance, not a tolerance: TE prints NEOHM
// CRG0805ZR (1623401-1) as "0 ohm ... 0 %". tolerance 0 on a 0-ohm nominal must
// not be RES_TOLERANCE IMPOSSIBLE, with or without a stated resistance.maximum;
// tolerance 0 on a non-zero part, and a negative tolerance, still are.
TEST_CASE("Recalibration: ZeroOhmJumperZeroTolerance", "[recalibration][res_tolerance]") {
    json te = json::parse(R"json({"resistor":{"manufacturerInfo":{"reference":"1623401-1",
      "datasheetInfo":{"part":{"partNumber":"1623401-1","technology":"thickFilm"},
      "electrical":{"resistance":{"nominal":0.0},"tolerance":0.0,"powerRating":0.125,
                    "temperatureCoefficient":200.0}}}}})json");
    Verdict vte = V.validate(te);
    CHECK(!has_code(vte, "RES_TOLERANCE"));
    CHECK(vte.valid);

    json withMax = json::parse(R"json({"resistor":{"manufacturerInfo":{"reference":"J",
      "datasheetInfo":{"electrical":{"resistance":{"nominal":0.0,"maximum":0.05},
                    "tolerance":0.0,"powerRating":0.125}}}}})json");
    Verdict vmax = V.validate(withMax);
    CHECK(!has_code(vmax, "RES_TOLERANCE"));
    CHECK(vmax.valid);

    json nonZero = json::parse(R"json({"resistor":{"manufacturerInfo":{"reference":"X",
      "datasheetInfo":{"electrical":{"resistance":{"nominal":1000.0},"tolerance":0.0,
                    "powerRating":0.125}}}}})json");
    Verdict vnz = V.validate(nonZero);
    CHECK(has(vnz, "RES_TOLERANCE", Severity::Impossible));
    CHECK(!vnz.valid);

    json negJumper = json::parse(R"json({"resistor":{"manufacturerInfo":{"reference":"X",
      "datasheetInfo":{"electrical":{"resistance":{"nominal":0.0},"tolerance":-0.01,
                    "powerRating":0.125}}}}})json");
    CHECK(has(V.validate(negJumper), "RES_TOLERANCE", Severity::Impossible));
}

TEST_CASE("Recalibration: NegativeResistanceImpossible", "[recalibration]") {
    json p = json::parse(R"json({"resistor":{"manufacturerInfo":{"reference":"X",
      "datasheetInfo":{"electrical":{"resistance":-5.0}}}}})json");
    CHECK(has(V.validate(p), "RES_R_RANGE", Severity::Impossible));
}

// DIO-1: device type from part.subType re-enables the Schottky band.
TEST_CASE("Recalibration: SchottkyDetectedFromSubType", "[recalibration]") {
    json p = json::parse(R"json({"semiconductor":{"diode":{"manufacturerInfo":{
      "reference":"X","datasheetInfo":{"part":{"technology":"Si","subType":"schottky"},
      "electrical":{"reverseVoltage":40,"forwardCurrent":3,"forwardVoltage":0.35}}}}}})json");
    // 0.35 V is fine for a Schottky (band 0.2..1.3) but would trip the Si-PN LO (0.4).
    CHECK(!has(V.validate(p), "DIO_VF_RANGE", Severity::Suspicious));
}

// Provenance warning fires on every part that lacks a provenance trail.
TEST_CASE("AntiSynthesis: ProvenanceMissingWarns", "[antisynthesis]") {
    json p = json::parse(R"json({"resistor":{"manufacturerInfo":{"reference":"X",
      "datasheetInfo":{"electrical":{"resistance":1000}}}}})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "GEN_PROVENANCE_MISSING", Severity::Suspicious));
    CHECK(v.valid);  // a warning must not invalidate
}

TEST_CASE("AntiSynthesis: ProvenancePresentNoWarning", "[antisynthesis]") {
    json p = json::parse(R"json({"resistor":{"manufacturerInfo":{"reference":"X",
      "datasheetInfo":{"provenance":[{"source":"manufacturerDatasheet"}],
      "electrical":{"resistance":1000}}}}})json");
    CHECK(!has_code(V.validate(p), "GEN_PROVENANCE_MISSING"));
}

// Cross-family contamination: an inductor filed as a connector.
TEST_CASE("AntiSynthesis: FamilyMismatchWarns", "[antisynthesis]") {
    json p = json::parse(R"json({"connector":{"manufacturerInfo":{"reference":"X",
      "datasheetInfo":{"part":{"description":"SMD power inductor 10 uH shielded"},
      "electrical":{"ratedVoltage":50}}}}})json");
    CHECK(has(V.validate(p), "GEN_FAMILY_MISMATCH", Severity::Suspicious));
}

TEST_CASE("AntiSynthesis: MultiDiscriminatorImpossible", "[antisynthesis]") {
    json p = json::parse(R"json({"magnetic":{},"capacitor":{}})json");
    CHECK(has(V.validate(p), "GEN_MULTI_DISCRIMINATOR", Severity::Impossible));
}

// ABT #507: a package outline's mount class is definitional. TO-252 (DPAK) is
// surface mount; tagging it "tht" made a THT->SMT substitution invisible to
// cross-reference, which reported only "different land pattern".
TEST_CASE("AntiSynthesis: PackageMountContradictionImpossible", "[antisynthesis]") {
    auto diode = [](const char* kase, const char* mount) {
        return json::parse(std::string(R"json({"semiconductor":{"diode":{"manufacturerInfo":{
          "reference":"X","datasheetInfo":{"provenance":[{"source":"manufacturerDatasheet"}],
          "electrical":{"reverseVoltage":1200,"forwardCurrent":10},
          "mechanical":{"case":")json") + kase + R"json(","assemblyType":")json" + mount +
                          R"json("}}}}}})json");
    };
    CHECK(has(V.validate(diode("TO-252", "tht")), "GEN_PACKAGE_MOUNT", Severity::Impossible));
    CHECK(has(V.validate(diode("DPAK", "tht")), "GEN_PACKAGE_MOUNT", Severity::Impossible));
    CHECK(has(V.validate(diode("SMA", "tht")), "GEN_PACKAGE_MOUNT", Severity::Impossible));
    // The mirror direction: a leaded outline filed as surface mount.
    CHECK(has(V.validate(diode("TO-220", "smt")), "GEN_PACKAGE_MOUNT", Severity::Impossible));
    CHECK(has(V.validate(diode("TO-247-4", "smt")), "GEN_PACKAGE_MOUNT", Severity::Impossible));
    // TO-251/IPAK and TO-262/I2PAK are the through-hole relatives of TO-252/TO-263.
    CHECK(has(V.validate(diode("TO-251 (IPAK)", "smt")), "GEN_PACKAGE_MOUNT", Severity::Impossible));
    // Correct pairings stay silent.
    CHECK(!has_code(V.validate(diode("TO-252", "smt")), "GEN_PACKAGE_MOUNT"));
    CHECK(!has_code(V.validate(diode("TO-263 (D2PAK)", "smt")), "GEN_PACKAGE_MOUNT"));
    CHECK(!has_code(V.validate(diode("TO-220AB", "tht")), "GEN_PACKAGE_MOUNT"));
    CHECK(!has_code(V.validate(diode("TO-251 (IPAK)", "tht")), "GEN_PACKAGE_MOUNT"));
    // The surface-mount outlines the first pass missed (ABT #507 follow-up): the
    // Nexperia clip-bond FlatPower body and the three bridge-rectifier outlines the
    // Bourns extractor's through-hole list named.
    CHECK(has(V.validate(diode("CFP15", "tht")), "GEN_PACKAGE_MOUNT", Severity::Impossible));
    CHECK(has(V.validate(diode("TO-269AA", "tht")), "GEN_PACKAGE_MOUNT", Severity::Impossible));
    CHECK(has(V.validate(diode("DFS-4", "tht")), "GEN_PACKAGE_MOUNT", Severity::Impossible));
    CHECK(has(V.validate(diode("MBLS", "tht")), "GEN_PACKAGE_MOUNT", Severity::Impossible));
    CHECK(!has_code(V.validate(diode("CFP15", "smt")), "GEN_PACKAGE_MOUNT"));
    CHECK(!has_code(V.validate(diode("MBS", "smt")), "GEN_PACKAGE_MOUNT"));
    // IQD's CFPS-/CFPX- crystal outlines are a different family — CFP\d+ must not
    // reach them, or the rule would be judging 242 records it was never checked on.
    CHECK(!has_code(V.validate(diode("CFPS-39", "tht")), "GEN_PACKAGE_MOUNT"));
    CHECK(!has_code(V.validate(diode("CFPX-180", "tht")), "GEN_PACKAGE_MOUNT"));
    // Screw-terminal / module bricks are neither smt nor tht — never flagged.
    CHECK(!has_code(V.validate(diode("SOT-227", "chassis")), "GEN_PACKAGE_MOUNT"));
    CHECK(!has_code(V.validate(diode("SOT-227", "smt")), "GEN_PACKAGE_MOUNT"));
    CHECK(!has_code(V.validate(diode("Module", "smt")), "GEN_PACKAGE_MOUNT"));
    CHECK(!has_code(V.validate(diode("Unknown", "smt")), "GEN_PACKAGE_MOUNT"));
}

// ABT #508: a small-outline body cannot be a power package's. 58 diodes filed as
// SO-8 carried their DPAK sibling's 10 x 8 x 4 mm body; cross-reference then
// rendered that envelope as the part's real footprint.
TEST_CASE("AntiSynthesis: PackageEnvelopeImpossible", "[antisynthesis]") {
    auto diode = [](const char* kase, double l, double w, double h) {
        json p = json::parse(R"json({"semiconductor":{"diode":{"manufacturerInfo":{
          "reference":"X","datasheetInfo":{"provenance":[{"source":"manufacturerDatasheet"}],
          "electrical":{"reverseVoltage":1200,"forwardCurrent":10},
          "mechanical":{}}}}}})json");
        json& m = p["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"]["mechanical"];
        m["case"] = kase;
        m["length"]["nominal"] = l;
        m["width"]["nominal"] = w;
        m["height"]["nominal"] = h;
        return p;
    };
    // The reported record, and the same body under its sibling package names.
    CHECK(has(V.validate(diode("SO-8", 0.01, 0.008, 0.004)), "GEN_PACKAGE_ENVELOPE",
              Severity::Impossible));
    CHECK(has(V.validate(diode("SOIC-8", 0.01, 0.008, 0.004)), "GEN_PACKAGE_ENVELOPE",
              Severity::Impossible));
    CHECK(has(V.validate(diode("DPAK", 0.01, 0.008, 0.004)), "GEN_PACKAGE_ENVELOPE",
              Severity::Impossible));
    CHECK(has(V.validate(diode("SOT-23", 0.003, 0.003, 0.0025)), "GEN_PACKAGE_ENVELOPE",
              Severity::Impossible));
    // Orientation-free: the catalogue fixes no axis convention, so the offending
    // 4 mm is caught whichever field holds it.
    CHECK(has(V.validate(diode("SO-8", 0.004, 0.01, 0.008)), "GEN_PACKAGE_ENVELOPE",
              Severity::Impossible));
    // Real bodies stay silent — narrow SOIC-8, wide-body SOIC-8 (2.65 mm, 10.3 mm
    // lead span), DPAK, D2PAK.
    CHECK(!has_code(V.validate(diode("SO-8", 0.006, 0.0049, 0.00175)), "GEN_PACKAGE_ENVELOPE"));
    CHECK(!has_code(V.validate(diode("SO-8", 0.0103, 0.0075, 0.00265)), "GEN_PACKAGE_ENVELOPE"));
    CHECK(!has_code(V.validate(diode("TO-252", 0.006, 0.0061, 0.0023)), "GEN_PACKAGE_ENVELOPE"));
    CHECK(!has_code(V.validate(diode("TO-263 (D2PAK)", 0.0103, 0.0089, 0.0045)),
                    "GEN_PACKAGE_ENVELOPE"));
    // Outlines with no single legal thickness are not listed, and neither are
    // packages the table does not know.
    CHECK(!has_code(V.validate(diode("QFN (12x12)", 0.012, 0.012, 0.002)),
                    "GEN_PACKAGE_ENVELOPE"));
    CHECK(!has_code(V.validate(diode("SOT-227", 0.038, 0.025, 0.012)), "GEN_PACKAGE_ENVELOPE"));
    CHECK(!has_code(V.validate(diode("TO-220", 0.0157, 0.0102, 0.0045)), "GEN_PACKAGE_ENVELOPE"));
    CHECK(!has_code(V.validate(diode("Unknown", 0.01, 0.008, 0.004)), "GEN_PACKAGE_ENVELOPE"));
    // A partial dimension set is not enough to know the thickness.
    json partial = json::parse(R"json({"semiconductor":{"diode":{"manufacturerInfo":{
      "reference":"X","datasheetInfo":{"provenance":[{"source":"manufacturerDatasheet"}],
      "electrical":{"reverseVoltage":1200,"forwardCurrent":10},
      "mechanical":{"case":"SO-8","height":{"nominal":0.004}}}}}}})json");
    CHECK(!has_code(V.validate(partial), "GEN_PACKAGE_ENVELOPE"));
}

// ABT #506: TE's parametric brand column repeats the house name for every part that
// belongs to no sub-brand, and the importer copied it into series/family on 12,914
// connectors. A manufacturer name in the series slot is a silent ingestion fallback
// where the honest value is null.
TEST_CASE("AntiSynthesis: SeriesIsManufacturerSuspicious", "[antisynthesis]") {
    // series/family: nullptr leaves the key absent, so the repaired shape can be
    // tested as well as the reported one.
    auto conn = [](const char* series, const char* family, const char* name) {
        json p = json::parse(R"json({"connector":{"manufacturerInfo":{
          "name":"X","reference":"1-2","datasheetInfo":{
          "provenance":[{"source":"manufacturerParametric"}],
          "part":{"partNumber":"1-2"},"electrical":{"ratedCurrentPerContact":25},
          "mechanical":{"positions":9,"pitch":0.00953},
          "familyDetails":{"family":"terminalBlock"}}}}})json");
        json& mi = p["connector"]["manufacturerInfo"];
        mi["name"] = name;
        if (series != nullptr) mi["datasheetInfo"]["part"]["series"] = series;
        if (family != nullptr) mi["family"] = family;
        return p;
    };
    // The reported shape: both slots carrying the manufacturer's own name.
    CHECK(has(V.validate(conn("TE Connectivity", "TE Connectivity", "TE Connectivity")),
              "GEN_SERIES_IS_MANUFACTURER", Severity::Suspicious));
    // Either slot alone is enough, and case/spacing do not launder the copy.
    CHECK(has(V.validate(conn("TE Connectivity", nullptr, "TE Connectivity")),
              "GEN_SERIES_IS_MANUFACTURER", Severity::Suspicious));
    CHECK(has(V.validate(conn(nullptr, "TE Connectivity", "TE Connectivity")),
              "GEN_SERIES_IS_MANUFACTURER", Severity::Suspicious));
    CHECK(has(V.validate(conn("te connectivity", nullptr, "TE Connectivity")),
              "GEN_SERIES_IS_MANUFACTURER", Severity::Suspicious));
    CHECK(has(V.validate(conn("Würth Elektronik ", nullptr, "Würth Elektronik")),
              "GEN_SERIES_IS_MANUFACTURER", Severity::Suspicious));
    // A real series stays silent, including TE's own acquired sub-brands — the
    // criterion is equality with the record's manufacturer, not a vendor list.
    CHECK(!has_code(V.validate(conn("Buchanan", "Buchanan", "TE Connectivity")),
                    "GEN_SERIES_IS_MANUFACTURER"));
    CHECK(!has_code(V.validate(conn("AMP", "AMP", "TE Connectivity")),
                    "GEN_SERIES_IS_MANUFACTURER"));
    // A sub-brand that merely CONTAINS the house name is a series, not a copy.
    CHECK(!has_code(V.validate(conn("Amphenol RF", nullptr, "Amphenol")),
                    "GEN_SERIES_IS_MANUFACTURER"));
    // The repaired shape: withdrawn, not invented — absent, and explicitly null.
    CHECK(!has_code(V.validate(conn(nullptr, nullptr, "TE Connectivity")),
                    "GEN_SERIES_IS_MANUFACTURER"));
    json nulled = conn(nullptr, nullptr, "TE Connectivity");
    nulled["connector"]["manufacturerInfo"]["datasheetInfo"]["part"]["series"] = nullptr;
    CHECK(!has_code(V.validate(nulled), "GEN_SERIES_IS_MANUFACTURER"));
}

// ABT #524: a uA/mA leakage figure left in the amps field. 54 Infineon records
// carried their finder's "40 uA" as 40 -- 5x an 8 A part's own forward rating, i.e.
// 26 kW dissipated while blocking -- and 129 Bourns records carried a column
// labelled mA that is really uA.
TEST_CASE("AntiSynthesis: DiodeLeakageUnitsSuspicious", "[antisynthesis]") {
    auto diode = [](double leak, double iff) {
        json p = json::parse(R"json({"semiconductor":{"diode":{"manufacturerInfo":{
          "reference":"X","datasheetInfo":{"provenance":[{"source":"manufacturerDatasheet"}],
          "part":{"subType":"rectifier","technology":"Si"},
          "electrical":{"reverseVoltage":650,"forwardVoltage":1.6}}}}}})json");
        json& e = p["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
        e["reverseLeakageCurrent"] = leak;
        e["forwardCurrent"] = iff;
        return p;
    };
    // The reported record: IDV08E65D2, 40 uA read as 40 A on an 8 A part. Flagged,
    // never condemned -- the ratio proves the pair disagrees, not which half is bad.
    CHECK(has(V.validate(diode(40.0, 8.0)), "DIO_LEAKAGE_VS_IF", Severity::Suspicious));
    // The rest of the Infineon cohort: 20 uA and 100 uA, on their own ratings.
    CHECK(has(V.validate(diode(20.0, 150.0)), "DIO_LEAKAGE_VS_IF", Severity::Suspicious));
    CHECK(has(V.validate(diode(100.0, 50.0)), "DIO_LEAKAGE_VS_IF", Severity::Suspicious));
    // The Bourns cohort: a mA-labelled uA column, 1e3 out (CD2010-B160, CD-HD004).
    CHECK(has(V.validate(diode(0.5, 1.0)), "DIO_LEAKAGE_VS_IF", Severity::Suspicious));
    CHECK(has(V.validate(diode(0.2, 1.0)), "DIO_LEAKAGE_VS_IF", Severity::Suspicious));
    // No Impossible tier exists: ratio > 1 is not a diode, yet 20 live records sit
    // there today on a bad forwardCurrent (ABT #550), so it cannot condemn.
    CHECK(!has(V.validate(diode(1.9e-03, 1.0e-03)), "DIO_LEAKAGE_VS_IF", Severity::Impossible));
    CHECK(has(V.validate(diode(1.9e-03, 1.0e-03)), "DIO_LEAKAGE_VS_IF", Severity::Suspicious));
    // The repaired values are silent.
    CHECK(!has_code(V.validate(diode(4.0e-05, 8.0)), "DIO_LEAKAGE_VS_IF"));
    CHECK(!has_code(V.validate(diode(1.0e-04, 50.0)), "DIO_LEAKAGE_VS_IF"));
    CHECK(!has_code(V.validate(diode(5.0e-04, 1.0)), "DIO_LEAKAGE_VS_IF"));
    // Real leaky parts stay silent: the ceiling among the 3,665 non-Nexperia diodes
    // carrying both fields is 0.0167 (onsemi RB751V40T1G, 0.5 mA on a 30 mA
    // small-signal Schottky), and CD2010-B160 is 0.5 mA on a 1 A part.
    CHECK(!has_code(V.validate(diode(5.0e-04, 0.03)), "DIO_LEAKAGE_VS_IF"));
    CHECK(!has_code(V.validate(diode(1.0e-02, 1.0)), "DIO_LEAKAGE_VS_IF"));
    // Just over the line is still only a flag.
    CHECK(has(V.validate(diode(0.03, 1.0)), "DIO_LEAKAGE_VS_IF", Severity::Suspicious));
    // Nothing to compare against: no finding, never a guessed rating.
    json no_if = json::parse(R"json({"semiconductor":{"diode":{"manufacturerInfo":{
      "reference":"X","datasheetInfo":{"provenance":[{"source":"manufacturerDatasheet"}],
      "electrical":{"reverseVoltage":650,"reverseLeakageCurrent":40}}}}}})json");
    CHECK(!has_code(V.validate(no_if), "DIO_LEAKAGE_VS_IF"));
}

// 2026-10-30 local-model pilot: Ministral 3 8B stored zener test currents in mA
// (PLZ39A 5 for 0.005) or from the I_ZK column, and a TVS clamp from the I_PP column
// (SM8S11A 363 V on a 13.5 V breakdown). Every existing check accepted them.
TEST_CASE("AntiSynthesis: ZenerTestPowerAndTvsClampRatio", "[antisynthesis]") {
    auto zener = [](double vz, double izt, double pd) {
        json p = json::parse(R"json({"semiconductor":{"diode":{"manufacturerInfo":{
          "reference":"X","datasheetInfo":{"provenance":[{"source":"manufacturerDatasheet"}],
          "part":{"subType":"zener","technology":"Si"},"electrical":{}}}}}})json");
        json& e = p["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
        e["breakdownVoltage"] = {{"minimum", vz * 0.95}, {"maximum", vz * 1.05}};
        e["zenerTestCurrent"] = izt;
        e["powerDissipation"] = pd;
        return p;
    };
    // PLZ39A: 5 (mA left as A) on a 0.5 W part; SMPZ3921B: I_ZK 1 instead of 0.0551.
    CHECK(has(V.validate(zener(36.5, 5.0, 0.5)), "DIO_ZENER_TEST_POWER", Severity::Suspicious));
    CHECK(has(V.validate(zener(7.1, 1.0, 1.5)), "DIO_ZENER_TEST_POWER", Severity::Suspicious));
    // The real values are silent, and so is the catalogue's own top (1.5x: a 5 mA
    // test on a small-package 51 V part).
    CHECK(!has_code(V.validate(zener(36.5, 0.005, 0.5)), "DIO_ZENER_TEST_POWER"));
    CHECK(!has_code(V.validate(zener(7.1, 0.0551, 1.5)), "DIO_ZENER_TEST_POWER"));
    CHECK(!has_code(V.validate(zener(51.0, 0.005, 0.17)), "DIO_ZENER_TEST_POWER"));
    // Flag only, never condemn.
    CHECK(!has(V.validate(zener(36.5, 5.0, 0.5)), "DIO_ZENER_TEST_POWER", Severity::Impossible));

    auto tvs = [](double vbr, double vc) {
        json p = json::parse(R"json({"semiconductor":{"diode":{"manufacturerInfo":{
          "reference":"X","datasheetInfo":{"provenance":[{"source":"manufacturerDatasheet"}],
          "part":{"subType":"tvs","technology":"Si"},"electrical":{"standoffVoltage":11.0}}}}}})json");
        json& e = p["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
        e["breakdownVoltage"] = {{"minimum", vbr * 0.9}, {"maximum", vbr}};
        e["clampingVoltage"] = vc;
        return p;
    };
    // SM8S11A: the I_PP column (363) stored as the clamp.
    CHECK(has(V.validate(tvs(13.5, 363.0)), "DIO_TVS_CLAMP_RATIO", Severity::Suspicious));
    // Its real 18.2 V clamp, and the catalogue maximum (Bourns CDSOD323-T03C, 19 V
    // on 4 V), are silent.
    CHECK(!has_code(V.validate(tvs(13.5, 18.2)), "DIO_TVS_CLAMP_RATIO"));
    CHECK(!has_code(V.validate(tvs(4.0, 19.0)), "DIO_TVS_CLAMP_RATIO"));
    // Littelfuse SP2502LBTG, the esd-array top: 20 V on a 3.3 V minimum breakdown.
    CHECK(!has_code(V.validate(tvs(3.3, 20.0)), "DIO_TVS_CLAMP_RATIO"));
}

// ABT #507: the wave-2 SiC-diode ladder generator's MPN template.
TEST_CASE("AntiSynthesis: Wave2SicDiodeLadderMpn", "[antisynthesis]") {
    auto ref = [](const char* r) {
        return json::parse(std::string(R"json({"semiconductor":{"diode":{"manufacturerInfo":{
          "reference":")json") + r + R"json(","datasheetInfo":{
          "provenance":[{"source":"manufacturerDatasheet"}],
          "electrical":{"reverseVoltage":1200,"forwardCurrent":10}}}}}})json");
    };
    CHECK(has(V.validate(ref("IDH30SG22C")), "GEN_FABRICATED_MPN", Severity::Impossible));
    CHECK(has(V.validate(ref("IDH02S10C")), "GEN_FABRICATED_MPN", Severity::Impossible));
    CHECK(has(V.validate(ref("IDH30SO22C")), "GEN_FABRICATED_MPN", Severity::Impossible));
    // Real Infineon numbering (60/65/120 voltage tokens) must not match.
    CHECK(!has_code(V.validate(ref("IDH06S60C")), "GEN_FABRICATED_MPN"));
    CHECK(!has_code(V.validate(ref("IDH40S120C")), "GEN_FABRICATED_MPN"));
    CHECK(!has_code(V.validate(ref("IDH03G65C6")), "GEN_FABRICATED_MPN"));
}

// P3: IEC 60063 E-series preferred-value membership (resistors / capacitors).
TEST_CASE("AntiSynthesis: EseriesPreferredValueOk", "[antisynthesis]") {
    json p = json::parse(R"json({"resistor":{"manufacturerInfo":{"reference":"X",
      "datasheetInfo":{"electrical":{"resistance":4700.0}}}}})json");
    CHECK(!has_code(V.validate(p), "RES_E_SERIES"));
}

TEST_CASE("AntiSynthesis: EseriesOffGridFlags", "[antisynthesis]") {
    // 9370 sits off E24, E96 AND E192 (9400 used to serve here, but it is
    // within 0.3 % of E192 942: with no tolerance it is now recorded as skipped).
    json p = json::parse(R"json({"resistor":{"manufacturerInfo":{"reference":"X",
      "datasheetInfo":{"electrical":{"resistance":9370.0}}}}})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "RES_E_SERIES", Severity::Suspicious));
    CHECK(v.valid);  // anti-synthesis signal must not invalidate
}

json res_rec(const char* tech, const char* series, const char* pn, double r,
             std::optional<double> tol) {
    json p;
    json& ds = p["resistor"]["manufacturerInfo"]["datasheetInfo"];
    p["resistor"]["manufacturerInfo"]["reference"] = pn;
    ds["part"]["technology"] = tech;
    if (series != nullptr) ds["part"]["series"] = series;
    ds["part"]["partNumber"] = pn;
    ds["electrical"]["resistance"] = {{"nominal", r}};
    if (tol) ds["electrical"]["tolerance"] = *tol;
    return p;
}

// E192 for <= 0.5 % parts (Vishay TNPW 28758: "+-0.1 % ... E24; E192"),
// free-valued wirewound/metal-oxide, and qualified ordering-code series whose
// stored value equals the value in their own code.
TEST_CASE("ResESeries: E192, free-valued and code-matched values are quiet",
          "[resistors][res_eseries_relax]") {
    // 5.97 kohm (E192, not E96) at 0.1 %.
    CHECK(!has_code(V.validate(res_rec("thinFilm", nullptr, "NT0603BRD075K97L", 5970.0, 0.001)),
                    "RES_E_SERIES"));
    CHECK(!has_code(V.validate(res_rec("thinFilm", nullptr, "X", 98800.0, 0.005)),
                    "RES_E_SERIES"));
    // Wirewound / metal oxide at ordering-code values.
    CHECK(!has_code(V.validate(res_rec("wirewound", "RWR81", "RWR81S3R20BSB12", 3.2, 0.001)),
                    "RES_E_SERIES"));
    CHECK(!has_code(V.validate(res_rec("metalOxide", "ROX100", "ROX100157KFKLB", 157000.0, 0.01)),
                    "RES_E_SERIES"));
    // CMF558K7150F = 8.715 kohm, CMF60654R30F = 654.3 ohm, at 1 %.
    CHECK(!has_code(V.validate(res_rec("metalFilm", "CMF55", "CMF558K7150FKEK", 8715.0, 0.01)),
                    "RES_E_SERIES"));
    CHECK(!has_code(V.validate(res_rec("metalFilm", "CMF60", "CMF60654R30FLEB", 654.3, 0.01)),
                    "RES_E_SERIES"));
    // RN60D3483F = 348 kohm; RN65D12R5F = 12.5 ohm; RLR07C6003G = 600 kohm.
    CHECK(!has_code(V.validate(res_rec("metalFilm", "RN60", "RN60D3483FB14", 348000.0, 0.01)),
                    "RES_E_SERIES"));
    CHECK(!has_code(V.validate(res_rec("metalFilm", "RN65", "RN65D12R5FB14", 12.5, 0.01)),
                    "RES_E_SERIES"));
    CHECK(!has_code(V.validate(res_rec("metalFilm", "RLR07", "RLR07C6003GSR36", 600000.0, 0.02)),
                    "RES_E_SERIES"));
    // D55342E07B11E2RWS: "11E2" = 11.2 kohm (E = kilohm, 1 % letter set).
    CHECK(!has_code(V.validate(res_rec("thinFilm", "D55342/07", "D55342E07B11E2RWS", 11200.0, 0.01)),
                    "RES_E_SERIES"));
    // TNPW special value at 1 %: 1K45... is E192, but the code matches.
    CHECK(!has_code(V.validate(res_rec("thinFilm", "TNPW0805", "TNPW08051K45FKEA", 1450.0, 0.01)),
                    "RES_E_SERIES"));
}

TEST_CASE("ResESeries: dropped digits and unbacked off-series values still fire",
          "[resistors][res_eseries_guard]") {
    // ROHM ESR01MZPF5601: code 5601 = 5.6 kohm, stored 600 (thousands digit lost).
    CHECK(has(V.validate(res_rec("thickFilm", nullptr, "ESR01MZPF5601", 600.0, 0.01)),
              "RES_E_SERIES", Severity::Suspicious));
    // Even with a series named, a ROHM code is not a qualified ordering code.
    CHECK(has(V.validate(res_rec("thickFilm", "ESR01", "ESR01MZPF5601", 600.0, 0.01)),
              "RES_E_SERIES", Severity::Suspicious));
    // Off-series value at 1 % with no code match (code says 8.715 k, stored 8.716 k).
    CHECK(has(V.validate(res_rec("metalFilm", "CMF55", "CMF558K7150FKEK", 8716.0, 0.01)),
              "RES_E_SERIES", Severity::Suspicious));
    CHECK(has(V.validate(res_rec("metalFilm", nullptr, "X", 9400.0, 0.01)),
              "RES_E_SERIES", Severity::Suspicious));
    // An E192 value at 1 % is not on E96: E192 needs <= 0.5 %.
    CHECK(has(V.validate(res_rec("thinFilm", nullptr, "X", 5970.0, 0.01)),
              "RES_E_SERIES", Severity::Suspicious));
    // A code that does not decode leaves the check running (M55342 letter 'Z').
    CHECK(has(V.validate(res_rec("thinFilm", "M55342/06", "M55342K06B94Z0RWS", 9400.0, 0.01)),
              "RES_E_SERIES", Severity::Suspicious));
}

// Alf 2026-10-18: any series, an R/K/M letter-point token in the part number that
// spells the stored value exactly (Vishay PTF65 glues the value to the series
// digits, Yageo to its "-07" packaging code).
TEST_CASE("ResESeries: letter-point token in the part number accepts its exact value",
          "[resistors][res_eseries_token]") {
    CHECK(!has_code(V.validate(res_rec("metalFilm", "PTF65", "PTF6511K600AZBF", 11600.0, 0.0005)),
                    "RES_E_SERIES"));
    CHECK(!has_code(V.validate(res_rec("metalFilm", "PTF65", "PTF65125R00AXBF", 125.0, 0.01)),
                    "RES_E_SERIES"));
    CHECK(!has_code(V.validate(res_rec("thickFilm", nullptr, "RL0805FR-070R6L", 0.6, 0.01)),
                    "RES_E_SERIES"));
    CHECK(!has_code(V.validate(res_rec("thickFilm", "PWR220T-20", "PWR220T-20-8R00F", 8.0, 0.01)),
                    "RES_E_SERIES"));
    CHECK(!has_code(V.validate(res_rec("thinFilm", nullptr, "RT0603BRE078KL", 8000.0, 0.01)),
                    "RES_E_SERIES"));
    // No part.partNumber: the reference is decoded instead.
    json p = res_rec("metalFilm", nullptr, "PTF6512R500BZEB", 12.5, 0.01);
    p["resistor"]["manufacturerInfo"]["datasheetInfo"]["part"].erase("partNumber");
    CHECK(!has_code(V.validate(p), "RES_E_SERIES"));
}

TEST_CASE("ResESeries: a token that does not spell the stored value still fires",
          "[resistors][res_eseries_token]") {
    // 11K600 spells 11.6 kohm; 11.7 kohm is not it.
    CHECK(has(V.validate(res_rec("metalFilm", "PTF65", "PTF6511K600AZBF", 11700.0, 0.01)),
              "RES_E_SERIES", Severity::Suspicious));
    // 8R00 spells 8 ohm, not 80 (a dropped/added digit is not a decode).
    CHECK(has(V.validate(res_rec("thickFilm", "PWR220T-20", "PWR220T-20-8R00F", 80.0, 0.01)),
              "RES_E_SERIES", Severity::Suspicious));
    // A series prefix is not a token: "PWR235T" is not R235 = 0.235 ohm (off-grid).
    CHECK(has(V.validate(res_rec("thickFilm", nullptr, "PWR235T", 0.235, 0.01)),
              "RES_E_SERIES", Severity::Suspicious));
    // Letters other than R/K/M are not decimal points: "8L6" is not 8.6.
    CHECK(has(V.validate(res_rec("thickFilm", nullptr, "AB-8L6", 8.6, 0.01)),
              "RES_E_SERIES", Severity::Suspicious));
}

json res_rec_by(const char* maker, const char* tech, const char* series, const char* pn, double r,
                double tol) {
    json p = res_rec(tech, series, pn, r, tol);
    p["resistor"]["manufacturerInfo"]["name"] = maker;
    return p;
}

// Alf, ruling 48 (2026-12-12): KOA RN73H/RN73R and SN3 print the resistance in the
// part number, and KOA sells E192 values at 1 % (RN73H sheet: "E-24, E-96, E-192").
TEST_CASE("ResESeries: a KOA value equal to its own ordering code is quiet",
          "[resistors][res_eseries_koa]") {
    auto quiet = [](const char* tech, const char* series, const char* pn, double r, double tol) {
        INFO(pn);
        CHECK(!has_code(V.validate(res_rec_by("KOA Speer", tech, series, pn, r, tol)),
                        "RES_E_SERIES"));
    };
    quiet("thinFilm", "RN73H2BTTD", "RN73H2BTTD1641F25", 1640.0, 0.01);     // 164 x 10^1
    quiet("thinFilm", "RN73H1ETTP", "RN73H1ETTP1040F25", 104.0, 0.01);      // 104 x 10^0
    quiet("thinFilm", "RN73R2ATTE", "RN73R2ATTE1453F100", 145000.0, 0.01);  // 145 x 10^3
    quiet("thinFilm", "RN73H2ATTD", "RN73H2ATTD98R8F10", 98.8, 0.01);       // R below 100 ohm
    quiet("thinFilm", nullptr, "RN73R1JTTD49R3F25", 49.3, 0.01);            // no series stored
    quiet("metalFilm", "SN3DD", "SN3DDC1040F", 104.0, 0.01);
    quiet("metalFilm", "SN3AL", "SN3ALC5R97F", 5.97, 0.01);
    quiet("metalFilm", "SN3AD", "SN3ADC604G", 600000.0, 0.02);              // G: two figures
}

TEST_CASE("ResESeries: a KOA value that disagrees with its own ordering code still fires",
          "[resistors][res_eseries_koa]") {
    auto fires = [](const char* tech, const char* series, const char* pn, double r, double tol) {
        INFO(pn);
        CHECK(has(V.validate(res_rec_by("KOA Speer", tech, series, pn, r, tol)), "RES_E_SERIES",
                  Severity::Suspicious));
    };
    fires("thinFilm", "RN73H2BTTD", "RN73H2BTTD1641F25", 16400.0, 0.01);  // wrong decade
    fires("thinFilm", "RN73H2BTTD", "RN73H2BTTD1641F25", 1670.0, 0.01);   // wrong digits (E192)
    fires("thinFilm", "RN73H2ATTD", "RN73H2ATTD98R8F10", 988.0, 0.01);    // R point lost
    fires("metalFilm", "SN3DD", "SN3DDC1040F", 1040.0, 0.01);
    fires("metalFilm", "SN3AD", "SN3ADC604G", 800000.0, 0.02);
    // Outside the sheet's ordering table (no tolerance letter E): not decoded.
    fires("thinFilm", "RN73H2BTTD", "RN73H2BTTD1641E25", 1640.0, 0.01);
    // The series and size are not a value: "3R2" in RN73R2B is not 3.2 ohm.
    fires("thinFilm", "RN73R2BTTD", "RN73R2BTTD1641F25", 3.2, 0.01);
}

TEST_CASE("ResESeries: another maker's part with a KOA-looking code is not decoded",
          "[resistors][res_eseries_koa]") {
    CHECK(has(V.validate(res_rec_by("Acme", "thinFilm", "RN73H2BTTD", "RN73H2BTTD1641F25", 1640.0,
                                    0.01)),
              "RES_E_SERIES", Severity::Suspicious));
    CHECK(has(V.validate(res_rec_by("Acme", "metalFilm", "SN3DD", "SN3DDC1040F", 104.0, 0.01)),
              "RES_E_SERIES", Severity::Suspicious));
    // No maker stored at all.
    CHECK(has(V.validate(res_rec("thinFilm", "RN73H2BTTD", "RN73H2BTTD1641F25", 1640.0, 0.01)),
              "RES_E_SERIES", Severity::Suspicious));
}

TEST_CASE("ResESeries: E192 value without a tolerance is recorded as skipped",
          "[resistors][res_eseries_relax]") {
    Verdict v = V.validate(res_rec("thinFilm", nullptr, "X", 5970.0, std::nullopt));
    CHECK(!has_code(v, "RES_E_SERIES"));
    CHECK(std::find(v.skipped.begin(), v.skipped.end(), "RES_E_SERIES") != v.skipped.end());
}

TEST_CASE("AntiSynthesis: EseriesShuntAllowlisted", "[antisynthesis]") {
    json p = json::parse(R"json({"resistor":{"manufacturerInfo":{"reference":"X",
      "datasheetInfo":{"electrical":{"resistance":0.008}}}}})json");
    CHECK(!has_code(V.validate(p), "RES_E_SERIES"));  // sub-0.1 ohm shunt skipped
}

TEST_CASE("AntiSynthesis: EseriesCapFloatBoundaryOk", "[antisynthesis]") {
    // 10 uF stored with float error (9.999...e-6) must read as on-grid.
    json p = json::parse(R"json({"capacitor":{"manufacturerInfo":{"reference":"X",
      "datasheetInfo":{"electrical":{"capacitance":9.999999999999999e-06,"ratedVoltage":50}}}}})json");
    CHECK(!has_code(V.validate(p), "CAP_E_SERIES"));
}

TEST_CASE("AntiSynthesis: OverPrecisionFlags", "[antisynthesis]") {
    json p = json::parse(R"json({"resistor":{"manufacturerInfo":{"reference":"X",
      "datasheetInfo":{"electrical":{"resistance":4701.23}}}}})json");
    CHECK(has(V.validate(p), "GEN_OVERPRECISION", Severity::Suspicious));
}

// P4: cross-parameter physics correlations.
TEST_CASE("AntiSynthesis: TvsVoltageOrderingImpossible", "[antisynthesis]") {
    // Avalanche TVS: standoff >= clamp is physically impossible.
    json p = json::parse(R"json({"semiconductor":{"diode":{"manufacturerInfo":{
      "reference":"X","datasheetInfo":{"part":{"subType":"tvs"},
      "electrical":{"standoffVoltage":24.0,"clampingVoltage":24.0}}}}}})json");
    CHECK(has(V.validate(p), "DIO_TVS_ORDERING", Severity::Impossible));
    // ESD steering array: the spec'd clamp may be the steering path's forward
    // VF (Eaton STS142700UL55: VRWM 70 V, "Forward Clamping voltage" 9 V max),
    // so the same inversion is Suspicious, not impossible. Was pinned as
    // Impossible-on-esd before the ABT #507 gate work; the Eaton datasheet is
    // the evidence the old pin captured a wrong assumption.
    json q = json::parse(R"json({"semiconductor":{"diode":{"manufacturerInfo":{
      "reference":"STS142700UL55","datasheetInfo":{"part":{"subType":"esd"},
      "electrical":{"standoffVoltage":70.0,"breakdownVoltage":85.0,
                    "clampingVoltage":9.0}}}}}})json");
    Verdict v = V.validate(q);
    CHECK(!has(v, "DIO_TVS_ORDERING", Severity::Impossible));
    CHECK(has(v, "DIO_TVS_ORDERING", Severity::Suspicious));
}

// A snapback ESD diode whose 1 mA breakdown LIMIT is guard-banded just below
// the working voltage is the vendor's own table, not a defect: Toshiba
// DF2B26M4SL publishes VRWM 24 V / VBR min 21.0 V / VC 33 V. Suspicious at
// most; a breakdown at half the standoff (wrong column) stays impossible.
TEST_CASE("AntiSynthesis: TvsSnapbackGuardBandValid", "[antisynthesis]") {
    json p = json::parse(R"json({"semiconductor":{"diode":{"manufacturerInfo":{
      "reference":"DF2B26M4SL","datasheetInfo":{"part":{"subType":"esd"},
      "electrical":{"standoffVoltage":24.0,"breakdownVoltage":{"minimum":21.0},
                    "clampingVoltage":33.0}}}}}})json");
    Verdict v = V.validate(p);
    CHECK(!has(v, "DIO_TVS_ORDERING", Severity::Impossible));
    CHECK(has(v, "DIO_TVS_ORDERING", Severity::Suspicious));
    p["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"]["electrical"]
     ["breakdownVoltage"]["minimum"] = 12.0;
    CHECK(has(V.validate(p), "DIO_TVS_ORDERING", Severity::Impossible));
}

// ---- TVS pulse ratings at stated waveforms (2026-10-17) ----------------------
// SAS diode.json: peakPulsePower@peakPulsePowerWaveform, peakPulseCurrent@
// peakPulseCurrentWaveform, clampingVoltage@clampingCurrent+clampingWaveform.
// Revert check for each code (must-fire RED, must-stay-quiet GREEN):
//     TAS_VALIDATOR_SUPPRESS=DIO_TVS_PULSE_PRODUCT ./build/tas_validator_tests_revert "[tvs_pulse_product]"
//     TAS_VALIDATOR_SUPPRESS=DIO_TVS_WAVEFORM_ORDER ./build/tas_validator_tests_revert "[tvs_waveform_order]"
namespace {
json tvs_rec(const json& elec) {
    json p = json::parse(R"json({"semiconductor":{"diode":{"manufacturerInfo":{
      "name":"ACME","reference":"X","datasheetInfo":{"part":{"subType":"tvs","technology":"Si"},
      "electrical":{}}}}}})json");
    p["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"]["electrical"] = elec;
    return p;
}
bool skipped_has(const Verdict& v, const char* code) {
    return std::find(v.skipped.begin(), v.skipped.end(), code) != v.skipped.end();
}
}  // namespace

// Vishay P6KE200A as its datasheet states it: 600 W at 10/1000, I_PP 2.2 A, V_C
// 274 V at I_PP -> 274 x 2.2 / 600 = 1.005, closes.
TEST_CASE("TvsPulseProduct: one-pulse triple that closes is quiet",
          "[diodes][tvs_pulse_product]") {
    json e = {{"standoffVoltage", 171.0}, {"clampingVoltage", 274.0},
              {"peakPulsePower", 600.0}, {"peakPulsePowerWaveform", "10/1000"},
              {"peakPulseCurrent", 2.2}, {"peakPulseCurrentWaveform", "10/1000"},
              {"clampingCurrent", 2.2}, {"clampingWaveform", "10/1000"}};
    Verdict v = V.validate(tvs_rec(e));
    CHECK(!has_code(v, "DIO_TVS_PULSE_PRODUCT"));
    CHECK(!skipped_has(v, "DIO_TVS_PULSE_PRODUCT"));
    // Littelfuse SA10 vendor convention, V_C max x I_PP = 1.128 x P_PP: still quiet.
    e["peakPulsePower"] = 500.0; e["peakPulseCurrent"] = 30.0; e["clampingVoltage"] = 18.8;
    e["clampingCurrent"] = 30.0; e["standoffVoltage"] = 10.0;
    CHECK(!has_code(V.validate(tvs_rec(e)), "DIO_TVS_PULSE_PRODUCT"));
}

TEST_CASE("TvsPulseProduct: same-waveform triple that does not close fires",
          "[diodes][tvs_pulse_product]") {
    // P_PP 1000 W but V_C x I_PP = 13.6 x 58.8 = 800 W (ratio 0.7997).
    json e = {{"standoffVoltage", 8.0}, {"clampingVoltage", 13.6},
              {"peakPulsePower", 1000.0}, {"peakPulsePowerWaveform", "10/1000"},
              {"peakPulseCurrent", 58.8}, {"peakPulseCurrentWaveform", "10/1000"},
              {"clampingWaveform", "10/1000"}};  // clampingCurrent absent: allowed
    CHECK(has(V.validate(tvs_rec(e)), "DIO_TVS_PULSE_PRODUCT", Severity::Suspicious));
    e["clampingCurrent"] = 58.8;                  // equal to I_PP: same verdict
    CHECK(has(V.validate(tvs_rec(e)), "DIO_TVS_PULSE_PRODUCT", Severity::Suspicious));
    // High side: TI TSD24C-like 250 W, 9 A, 39 V (1.404) all at 8/20.
    json h = {{"standoffVoltage", 24.0}, {"clampingVoltage", 39.0},
              {"peakPulsePower", 250.0}, {"peakPulsePowerWaveform", "8/20"},
              {"peakPulseCurrent", 9.0}, {"peakPulseCurrentWaveform", "8/20"},
              {"clampingWaveform", "8/20"}};
    CHECK(has(V.validate(tvs_rec(h)), "DIO_TVS_PULSE_PRODUCT", Severity::Suspicious));
}

TEST_CASE("TvsPulseProduct: never judged without one stated common pulse",
          "[diodes][tvs_pulse_product]") {
    json base = {{"standoffVoltage", 8.0}, {"clampingVoltage", 13.6},
                 {"peakPulsePower", 1000.0}, {"peakPulseCurrent", 58.8}};
    // No waveform anywhere (every live row today): skipped, never assumed 10/1000.
    Verdict v0 = V.validate(tvs_rec(base));
    CHECK(!has_code(v0, "DIO_TVS_PULSE_PRODUCT"));
    CHECK(skipped_has(v0, "DIO_TVS_PULSE_PRODUCT"));
    // Mixed waveforms: P_PP at 10/1000, I_PP and V_C at 8/20 -- not one pulse.
    json m = base;
    m["peakPulsePowerWaveform"] = "10/1000";
    m["peakPulseCurrentWaveform"] = "8/20";
    m["clampingWaveform"] = "8/20";
    Verdict v1 = V.validate(tvs_rec(m));
    CHECK(!has_code(v1, "DIO_TVS_PULSE_PRODUCT"));
    CHECK(skipped_has(v1, "DIO_TVS_PULSE_PRODUCT"));
    // Same waveform, but V_C stated at another current (1 A): not V_C at I_PP.
    json c = base;
    c["peakPulsePowerWaveform"] = "10/1000";
    c["peakPulseCurrentWaveform"] = "10/1000";
    c["clampingWaveform"] = "10/1000";
    c["clampingCurrent"] = 1.0;
    Verdict v2 = V.validate(tvs_rec(c));
    CHECK(!has_code(v2, "DIO_TVS_PULSE_PRODUCT"));
    CHECK(skipped_has(v2, "DIO_TVS_PULSE_PRODUCT"));
    // clampingWaveform missing while the other two agree: skipped.
    c.erase("clampingCurrent");
    c.erase("clampingWaveform");
    CHECK(!has_code(V.validate(tvs_rec(c)), "DIO_TVS_PULSE_PRODUCT"));
}

// An 8/20 I_PP below the part's own 10/1000 current. P_PP 600 W at 10/1000 with
// V_C 12 V at 50 A, 10/1000: I_c x V_C = 600 = P_PP, so the 10/1000 rating is
// >= min(50, 600/12) = 50 A, and an 8/20 rating of 30 A is impossible.
TEST_CASE("TvsWaveformOrder: 8/20 IPP below the 10/1000 current is impossible",
          "[diodes][tvs_waveform_order]") {
    json e = {{"standoffVoltage", 6.5}, {"clampingVoltage", 12.0},
              {"clampingCurrent", 50.0}, {"clampingWaveform", "10/1000"},
              {"peakPulsePower", 600.0}, {"peakPulsePowerWaveform", "10/1000"},
              {"peakPulseCurrent", 30.0}, {"peakPulseCurrentWaveform", "8/20"}};
    Verdict v = V.validate(tvs_rec(e));
    CHECK(has(v, "DIO_TVS_WAVEFORM_ORDER", Severity::Impossible));
    CHECK(!v.valid);
}

TEST_CASE("TvsWaveformOrder: a plausible 8/20 rating and unusable inputs stay quiet",
          "[diodes][tvs_waveform_order]") {
    json e = {{"standoffVoltage", 6.5}, {"clampingVoltage", 12.0},
              {"clampingCurrent", 50.0}, {"clampingWaveform", "10/1000"},
              {"peakPulsePower", 600.0}, {"peakPulsePowerWaveform", "10/1000"},
              {"peakPulseCurrent", 300.0}, {"peakPulseCurrentWaveform", "8/20"}};
    Verdict ok = V.validate(tvs_rec(e));
    CHECK(!has_code(ok, "DIO_TVS_WAVEFORM_ORDER"));
    CHECK(!skipped_has(ok, "DIO_TVS_WAVEFORM_ORDER"));
    // Within the rounding allowance (46 A against 50 A): not an IMPOSSIBLE verdict.
    e["peakPulseCurrent"] = 46.0;
    CHECK(!has_code(V.validate(tvs_rec(e)), "DIO_TVS_WAVEFORM_ORDER"));
    e["peakPulseCurrent"] = 30.0;
    // V_C at a LOW stated current (9 V at 1 A): the lower bound is min(1, 66.7)
    // = 1 A, so 30 A is no contradiction.
    json low = e;
    low["clampingVoltage"] = 9.0;
    low["clampingCurrent"] = 1.0;
    CHECK(!has_code(V.validate(tvs_rec(low)), "DIO_TVS_WAVEFORM_ORDER"));
    // clampingCurrent unstated: P_PP/V_C is not a bound, skipped.
    json noic = e;
    noic.erase("clampingCurrent");
    Verdict v1 = V.validate(tvs_rec(noic));
    CHECK(!has_code(v1, "DIO_TVS_WAVEFORM_ORDER"));
    CHECK(skipped_has(v1, "DIO_TVS_WAVEFORM_ORDER"));
    // V_C measured at 8/20, not 10/1000: skipped.
    json vc820 = e;
    vc820["clampingWaveform"] = "8/20";
    CHECK(!has_code(V.validate(tvs_rec(vc820)), "DIO_TVS_WAVEFORM_ORDER"));
    // P_PP waveform unstated: never assumed to be 10/1000.
    json nopw = e;
    nopw.erase("peakPulsePowerWaveform");
    CHECK(!has_code(V.validate(tvs_rec(nopw)), "DIO_TVS_WAVEFORM_ORDER"));
    // I_PP waveform unstated: never assumed to be 8/20.
    json noiw = e;
    noiw.erase("peakPulseCurrentWaveform");
    CHECK(!has_code(V.validate(tvs_rec(noiw)), "DIO_TVS_WAVEFORM_ORDER"));
}

TEST_CASE("AntiSynthesis: IgbtVcesatRatioIncoherent", "[antisynthesis]") {
    // Vces=100, Vcesat=4: each individually plausible, ratio 0.04 is incoherent.
    json p = json::parse(R"json({"semiconductor":{"igbt":{"manufacturerInfo":{
      "reference":"X","datasheetInfo":{"electrical":{
        "collectorEmitterVoltage":100,"collectorEmitterSaturation":4.0}}}}}})json");
    CHECK(has(V.validate(p), "IGBT_VCESAT_RATIO", Severity::Suspicious));
}

TEST_CASE("AntiSynthesis: SlewGbwIncoherent", "[antisynthesis]") {
    json p = json::parse(R"json({"operationalAmplifier":{"manufacturerInfo":{
      "reference":"X","datasheetInfo":{"electrical":{"slewRate":10,"gainBandwidthProduct":1e6}}}}})json");
    CHECK(has(V.validate(p), "ANA_SLEW_GBW", Severity::Suspicious));
}

// CTAS structural invariants
TEST_CASE("Controllers: UvloOrderImpossible", "[controllers]") {
    json p = json::parse(R"json({"controller":{"manufacturerInfo":{"reference":"X",
      "datasheetInfo":{"function":{"category":"pwmController"},
      "electrical":{"uvlo":[{"startThreshold":8,"stopThreshold":12}]}}}}})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "CTL_UVLO_ORDER", Severity::Impossible));
    CHECK(!v.valid);
}

TEST_CASE("Controllers: IsolationOrderImpossible", "[controllers]") {
    json p = json::parse(R"json({"controller":{"manufacturerInfo":{"reference":"X",
      "datasheetInfo":{"function":{"category":"isolatedGateDriver"},
      "electrical":{"isolation":{"workingVoltage":1500,"withstandVoltageRms":5000,"surgeVoltage":3000}}}}}})json");
    CHECK(has(V.validate(p), "CTL_ISO_ORDER", Severity::Impossible));
}

TEST_CASE("Controllers: ThermalOrderImpossible", "[controllers]") {
    const auto part = [](double junctionCase) {
        json p = json::parse(R"json({"controller":{"manufacturerInfo":{"reference":"X",
            "datasheetInfo":{"thermal":{"thermalResistanceJunctionAmbient":40.0}}}}})json");
        p["controller"]["manufacturerInfo"]["datasheetInfo"]["thermal"]
         ["thermalResistanceJunctionCase"] = junctionCase;
        return p;
    };
    CHECK(has(V.validate(part(60.0)), "CTL_THERMAL_ORDER", Severity::Impossible));
    CHECK(!has(V.validate(part(5.0)), "CTL_THERMAL_ORDER", Severity::Impossible));
}

TEST_CASE("Controllers: PhaseCountImpossible", "[controllers]") {
    json p = json::parse(R"json({"controller":{"manufacturerInfo":{"reference":"X",
      "datasheetInfo":{"function":{"category":"multiphaseController","channelCount":4,"maxPhaseCount":2}}}}})json");
    CHECK(has(V.validate(p), "CTL_PHASE_COUNT", Severity::Impossible));
}

// ---------------------------------------------------------------------------
// CTL_CS_THRESHOLD is a MAGNITUDE bound on a SIGNED datasheet value.
//
// currentMode.maxThresholdVoltage is a comparator threshold, not a magnitude:
// positive when the sense element sits in the source/series path (UC384x +1.0 V),
// negative when it sits in the return path so the CS pin swings down with current
// (UCC28060/28061/28065 and ICE3PCS01G all print -0.2 V). The old rule tested
// `cs <= 0` and therefore called every return-path PFC controller IMPOSSIBLE.
// Only |cs| is bounded now; zero remains impossible (a comparator that trips at
// no current is not a comparator).
// ---------------------------------------------------------------------------
static json cs_part(double cs) {
    json p = json::parse(R"json({"controller":{"manufacturerInfo":{"reference":"X",
      "datasheetInfo":{"function":{"category":"pfcController"},
      "electrical":{"currentMode":{"maxThresholdVoltage":0}}}}}})json");
    p["controller"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["currentMode"]
     ["maxThresholdVoltage"] = cs;
    return p;
}

TEST_CASE("Controllers: CsThresholdNegativeIsReal", "[controllers][cs_threshold]") {
    // The four real parts the old sign test rejected or forced a sign-flip on.
    for (double cs : {-0.2, -0.166, -0.015, -1.0}) {
        Verdict v = V.validate(cs_part(cs));
        CHECK(!has(v, "CTL_CS_THRESHOLD", Severity::Impossible));
        CHECK(!has(v, "CTL_CS_THRESHOLD", Severity::Suspicious));
        CHECK(v.valid);
    }
    // ... and the positive side still passes unchanged (UC384x 1.0 V).
    CHECK(!has(V.validate(cs_part(1.0)), "CTL_CS_THRESHOLD", Severity::Impossible));
}

TEST_CASE("Controllers: CsThresholdMagnitudeBounds", "[controllers][cs_threshold]") {
    // Zero is still impossible in either sign convention.
    CHECK(has(V.validate(cs_part(0.0)), "CTL_CS_THRESHOLD", Severity::Impossible));
    // The magnitude bound fires symmetrically: a mV/V unit error either way.
    CHECK(has(V.validate(cs_part(200.0)), "CTL_CS_THRESHOLD", Severity::Impossible));
    CHECK(has(V.validate(cs_part(-200.0)), "CTL_CS_THRESHOLD", Severity::Impossible));
    CHECK(!V.validate(cs_part(-200.0)).valid);
    // Suspicious band (2.5 < |cs| <= 5.0), also symmetric.
    CHECK(has(V.validate(cs_part(3.0)), "CTL_CS_THRESHOLD", Severity::Suspicious));
    CHECK(has(V.validate(cs_part(-3.0)), "CTL_CS_THRESHOLD", Severity::Suspicious));
    // Just inside each bound stays clean.
    CHECK(!has(V.validate(cs_part(-2.4)), "CTL_CS_THRESHOLD", Severity::Suspicious));
    CHECK(!has(V.validate(cs_part(2.4)), "CTL_CS_THRESHOLD", Severity::Suspicious));
}

// ---------------------------------------------------------------------------
// CTL_FREQ_RANGE / CTL_SUPPLY_RANGE are keyed on function.category.
//
// Before the fix a single global bound (f_sw SUS 3 MHz / IMP 10 MHz, VabsMax
// SUS 120 V / IMP 400 V) judged every control IC identically. Its ENTIRE live
// output on data/controllers.ndjson was three rows, and all three were correct
// datasheet extractions: 1EDN7136U (IMPOSSIBLE), IRS25751L (IMPOSSIBLE) and
// UC1901-SP (SUSPICIOUS). The three are used verbatim as negative fixtures.
//
// Each threshold is pinned from BOTH sides (just under -> silent, just over ->
// fires), so moving a number in CTL_CATEGORY_LIMITS fails a test rather than
// quietly re-calibrating the check.
namespace {
json controller_row(const char* reference, const char* category, const char* field,
                    double value) {
    json p = json::parse(R"json({"controller":{"manufacturerInfo":{"reference":"",
      "datasheetInfo":{"function":{"category":""},"electrical":{}}}}})json");
    json& ds = p["controller"]["manufacturerInfo"]["datasheetInfo"];
    p["controller"]["manufacturerInfo"]["reference"] = reference;
    ds["function"]["category"] = category;
    ds["electrical"][field] = value;
    return p;
}
}  // namespace

TEST_CASE("Controllers: category-keyed frequency bound clears the real gate driver",
          "[controllers][ctl_category]") {
    // Infineon 1EDN7136U, EiceDRIVER 1EDN single-channel low-side driver.
    // Datasheet AC characteristics: "Operating switching frequency FSW - - 15 MHz".
    // A driver's ceiling is its propagation delay, not a power-stage f_sw, so
    // 15 MHz is real -- and the old global 10 MHz IMPOSSIBLE bound withheld it.
    Verdict v = V.validate(controller_row("1EDN7136U", "gateDriver", "switchingFrequencyMax", 15e6));
    CHECK(!has_code(v, "CTL_FREQ_RANGE"));
    CHECK(v.valid);
}

TEST_CASE("Controllers: category-keyed frequency bound clears the real feedback carrier",
          "[controllers][ctl_category]") {
    // TI UC1901-SP isolated-feedback generator: a 5 MHz carrier-amplifier
    // oscillator, not a power-stage switching frequency.
    Verdict v = V.validate(controller_row("UC1901-SP", "pwmController", "switchingFrequencyMax", 5e6));
    CHECK(!has_code(v, "CTL_FREQ_RANGE"));
    CHECK(v.valid);
}

TEST_CASE("Controllers: category-keyed supply bound clears the real HV start-up IC",
          "[controllers][ctl_category]") {
    // Infineon IRS25751L HV start-up IC: it sits on the rectified-mains bulk
    // rail, so a 625 V absolute-max supply is the part working as designed.
    Verdict v =
        V.validate(controller_row("IRS25751L", "gateDriver", "supplyVoltageAbsoluteMax", 625.0));
    CHECK(!has_code(v, "CTL_SUPPLY_RANGE"));
    CHECK(v.valid);
}

TEST_CASE("Controllers: the SAME value fires or not depending on the category",
          "[controllers][ctl_category]") {
    // This is the defect itself: 5 MHz is routine for a gate driver's carrier
    // and impossible-looking for a PFC boost stage. One bound cannot say both.
    CHECK(!has_code(V.validate(controller_row("X", "gateDriver", "switchingFrequencyMax", 5e6)),
                    "CTL_FREQ_RANGE"));
    CHECK(has(V.validate(controller_row("X", "pfcController", "switchingFrequencyMax", 5e6)),
              "CTL_FREQ_RANGE", Severity::Suspicious));
    // ...and 625 V is a bulk-rail HVIC or a broken supervisor extraction.
    CHECK(!has_code(V.validate(controller_row("X", "gateDriver", "supplyVoltageAbsoluteMax", 625.0)),
                    "CTL_SUPPLY_RANGE"));
    CHECK(has(V.validate(controller_row("X", "supervisor", "supplyVoltageAbsoluteMax", 625.0)),
              "CTL_SUPPLY_RANGE", Severity::Suspicious));
}

TEST_CASE("Controllers: per-category thresholds are pinned from both sides",
          "[controllers][ctl_category]") {
    // gateDriver f_sw SUSPICIOUS at 30 MHz.
    CHECK(!has_code(V.validate(controller_row("X", "gateDriver", "switchingFrequencyMax", 29.9e6)),
                    "CTL_FREQ_RANGE"));
    CHECK(has(V.validate(controller_row("X", "gateDriver", "switchingFrequencyMax", 30.1e6)),
              "CTL_FREQ_RANGE", Severity::Suspicious));
    // pwmController f_sw SUSPICIOUS at 10 MHz.
    CHECK(!has_code(V.validate(controller_row("X", "pwmController", "switchingFrequencyMax", 9.9e6)),
                    "CTL_FREQ_RANGE"));
    CHECK(has(V.validate(controller_row("X", "pwmController", "switchingFrequencyMax", 10.1e6)),
              "CTL_FREQ_RANGE", Severity::Suspicious));
    // pfcController f_sw SUSPICIOUS at 2 MHz.
    CHECK(!has_code(V.validate(controller_row("X", "pfcController", "switchingFrequencyMax", 1.9e6)),
                    "CTL_FREQ_RANGE"));
    CHECK(has(V.validate(controller_row("X", "pfcController", "switchingFrequencyMax", 2.1e6)),
              "CTL_FREQ_RANGE", Severity::Suspicious));
    // gateDriver VabsMax SUSPICIOUS at 1300 V (above every HVIC class).
    CHECK(!has_code(V.validate(controller_row("X", "gateDriver", "supplyVoltageAbsoluteMax", 1290.0)),
                    "CTL_SUPPLY_RANGE"));
    CHECK(has(V.validate(controller_row("X", "gateDriver", "supplyVoltageAbsoluteMax", 1310.0)),
              "CTL_SUPPLY_RANGE", Severity::Suspicious));
    // supervisor VabsMax SUSPICIOUS at 250 V.
    CHECK(!has_code(V.validate(controller_row("X", "supervisor", "supplyVoltageAbsoluteMax", 240.0)),
                    "CTL_SUPPLY_RANGE"));
    CHECK(has(V.validate(controller_row("X", "supervisor", "supplyVoltageAbsoluteMax", 260.0)),
              "CTL_SUPPLY_RANGE", Severity::Suspicious));
}

TEST_CASE("Controllers: an unknown or absent category falls to the widest row",
          "[controllers][ctl_category]") {
    // Missing information is not evidence of a defect: an unrecognised category
    // must not be judged by a narrow bound.
    CHECK(!has_code(
        V.validate(controller_row("X", "isolatedGateDriver", "switchingFrequencyMax", 15e6)),
        "CTL_FREQ_RANGE"));
    json p = json::parse(R"json({"controller":{"manufacturerInfo":{"reference":"X",
      "datasheetInfo":{"electrical":{"switchingFrequencyMax":15e6,
      "supplyVoltageAbsoluteMax":625}}}}})json");
    Verdict v = V.validate(p);
    CHECK(!has_code(v, "CTL_FREQ_RANGE"));
    CHECK(!has_code(v, "CTL_SUPPLY_RANGE"));
}

TEST_CASE("Controllers: the IMPOSSIBLE tier is a category-independent unit-error backstop",
          "[controllers][ctl_category]") {
    // Nothing a real control IC can reach is IMPOSSIBLE -- only a unit error is.
    // Pinned from both sides so the backstop cannot be moved silently either.
    CHECK(!has(V.validate(controller_row("X", "gateDriver", "switchingFrequencyMax", 0.9e9)),
               "CTL_FREQ_RANGE", Severity::Impossible));  // SUSPICIOUS below 1 GHz, not withheld
    CHECK(V.validate(controller_row("X", "gateDriver", "switchingFrequencyMax", 0.9e9)).valid);
    CHECK(has(V.validate(controller_row("X", "gateDriver", "switchingFrequencyMax", 1.1e9)),
              "CTL_FREQ_RANGE", Severity::Impossible));
    CHECK(has(V.validate(controller_row("X", "pfcController", "switchingFrequencyMax", 1.1e9)),
              "CTL_FREQ_RANGE", Severity::Impossible));  // same bound for every category
    CHECK(!has(V.validate(controller_row("X", "supervisor", "supplyVoltageAbsoluteMax", 1900.0)),
               "CTL_SUPPLY_RANGE", Severity::Impossible));
    CHECK(has(V.validate(controller_row("X", "supervisor", "supplyVoltageAbsoluteMax", 2100.0)),
              "CTL_SUPPLY_RANGE", Severity::Impossible));
    CHECK(has(V.validate(controller_row("X", "gateDriver", "supplyVoltageAbsoluteMax", 2100.0)),
              "CTL_SUPPLY_RANGE", Severity::Impossible));
}

// --- negative linear regulators (CTAS 9c1127e; Alf 2026-12-29) -------------------
// CTAS stores the voltages of a negative linear regulator signed to the part's
// ground. Blade Runner called a negative supplyVoltageAbsoluteMax and a negative
// referenceVoltage IMPOSSIBLE for every controller, so both CTAS worked examples
// were withheld. The sign is now accepted for a record that states
// electrical.linearRegulator and whose rail voltages are all at or below zero --
// decided from those typed fields only; every other controller keeps its verdict.
// Fixtures are the two CTAS worked examples, read from the sibling CTAS checkout
// (the PSMA layout every TAS schema test already requires). A missing file FAILS
// the test -- it never skips.
namespace {

json ctas_example(const std::string& file) {
    const std::string path = std::string(TAS_VALIDATOR_ROOT_DIR) + "/../../CTAS/examples/" + file;
    std::ifstream in(path);
    INFO("CTAS example fixture: " << path);
    REQUIRE(in.good());
    json doc = json::parse(in);
    REQUIRE(doc.contains("controller"));
    return doc;
}
json l7908cv() { return ctas_example("l7908cv-negative-fixed-regulator.json"); }
json adp7182() { return ctas_example("adp7182-negative-adjustable-ldo.json"); }
json& ctl_elec(json& p) {
    return p["controller"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
}
bool any_impossible(const Verdict& v) {
    return std::any_of(v.findings.begin(), v.findings.end(),
                       [](const Finding& f) { return f.severity == Severity::Impossible; });
}
// A controller with the given electrical block and category (no linearRegulator
// block unless the caller's JSON carries one).
json ctl_with(const char* category, const char* electrical_json) {
    json p = json::parse(R"json({"controller":{"manufacturerInfo":{"reference":"X",
      "datasheetInfo":{"function":{"category":""},"electrical":{}}}}})json");
    p["controller"]["manufacturerInfo"]["datasheetInfo"]["function"]["category"] = category;
    ctl_elec(p) = json::parse(electrical_json);
    return p;
}

}  // namespace

TEST_CASE("Controllers: the L7908CV example (-8 V out, -35 V absolute maximum) has no IMPOSSIBLE finding",
          "[controllers][negative_regulator]") {
    json p = l7908cv();
    // the premise: the fixture really states negative values
    REQUIRE(ctl_elec(p)["supplyVoltageAbsoluteMax"].get<double>() == -35.0);
    REQUIRE(ctl_elec(p)["linearRegulator"]["outputVoltage"].get<double>() == -8.0);
    Verdict v = V.validate(p);
    CHECK(v.valid);
    CHECK(!any_impossible(v));
    CHECK(!has_code(v, "CTL_POSITIVITY"));
    CHECK(!has_code(v, "CTL_SUPPLY_RANGE"));  // 35 V is inside the 250 V linear-regulator row
}

TEST_CASE("Controllers: the ADP7182 example (-28..-2.7 V in, -1.22 V reference) has no IMPOSSIBLE finding",
          "[controllers][negative_regulator]") {
    json p = adp7182();
    REQUIRE(ctl_elec(p)["supplyVoltage"]["minimum"].get<double>() == -28.0);
    REQUIRE(ctl_elec(p)["supplyVoltage"]["maximum"].get<double>() == -2.7);
    REQUIRE(ctl_elec(p)["supplyVoltageAbsoluteMax"].get<double>() == -30.0);
    REQUIRE(ctl_elec(p)["referenceVoltage"]["nominal"].get<double>() == -1.22);
    REQUIRE(ctl_elec(p)["linearRegulator"]["adjustableRange"]["minimum"].get<double>() == -27.0);
    Verdict v = V.validate(p);
    CHECK(v.valid);
    CHECK(!any_impossible(v));
    CHECK(!has_code(v, "CTL_POSITIVITY"));
    CHECK(!has_code(v, "CTL_REF_RANGE"));      // |-1.22 V| is inside the typical 0.4..12 V
    CHECK(!has_code(v, "CTL_SUPPLY_ORDER"));   // -28 <= -2.7: numeric order
    CHECK(!has_code(v, "CTL_SUPPLY_ABSMAX"));  // -30 V lies beyond the -28 V operating minimum
    CHECK(!has_code(v, "CTL_SUPPLY_RANGE"));
}

TEST_CASE("Controllers: negative supply or reference on a part that is not a linear regulator stays IMPOSSIBLE",
          "[controllers][negative_regulator]") {
    // The ADP7182's own numbers on a buck controller: no linearRegulator block.
    const char* neg = R"json({"supplyVoltage":{"minimum":-28,"maximum":-2.7},
      "supplyVoltageAbsoluteMax":-30,"referenceVoltage":{"nominal":-1.22}})json";
    Verdict buck = V.validate(ctl_with("pwmController", neg));
    CHECK(!buck.valid);
    CHECK(has(buck, "CTL_POSITIVITY", Severity::Impossible));
    CHECK(has(buck, "CTL_REF_RANGE", Severity::Impossible));
    // The category word alone decides nothing: the typed block must be there.
    Verdict category_only = V.validate(ctl_with("linearRegulator", neg));
    CHECK(has(category_only, "CTL_POSITIVITY", Severity::Impossible));
    CHECK(has(category_only, "CTL_REF_RANGE", Severity::Impossible));
    // An inverting switching converter with a negative fixedOutput is not one either.
    Verdict inverting = V.validate(ctl_with("pwmController", R"json({
      "fixedOutput":{"voltage":{"nominal":-5},"sensePin":"FB"},
      "supplyVoltageAbsoluteMax":-30,"referenceVoltage":{"nominal":-1.22}})json"));
    CHECK(has(inverting, "CTL_POSITIVITY", Severity::Impossible));
    CHECK(has(inverting, "CTL_REF_RANGE", Severity::Impossible));
    // A chargePump block is not a linearRegulator block.
    Verdict pump = V.validate(ctl_with("chargePump", R"json({
      "chargePump":{"outputVoltage":-5},"supplyVoltageAbsoluteMax":-6})json"));
    CHECK(has(pump, "CTL_POSITIVITY", Severity::Impossible));
}

TEST_CASE("Controllers: a positive linear regulator with a negative reference or supply is still flagged",
          "[controllers][negative_regulator]") {
    // Positive rails, negative reference: a lost-sign reference, not a negative part.
    Verdict pos = V.validate(ctl_with("linearRegulator", R"json({
      "supplyVoltage":{"minimum":2.5,"maximum":20},"supplyVoltageAbsoluteMax":22,
      "referenceVoltage":{"nominal":-1.22},
      "linearRegulator":{"outputType":"fixed","outputVoltage":5}})json"));
    CHECK(has(pos, "CTL_REF_RANGE", Severity::Impossible));
    CHECK(!has_code(pos, "CTL_POSITIVITY"));
    // No rail voltage stated at all: the negative reference is not evidence by itself.
    Verdict bare = V.validate(ctl_with("linearRegulator", R"json({
      "referenceVoltage":{"nominal":-1.22},
      "linearRegulator":{"outputType":"adjustable","maxOutputCurrent":0.2}})json"));
    CHECK(has(bare, "CTL_REF_RANGE", Severity::Impossible));
    // Rails on both sides of ground (+5 V out, -20 V absolute maximum): not a negative
    // regulator, so the negative value is flagged exactly as before.
    Verdict mixed = V.validate(ctl_with("linearRegulator", R"json({
      "supplyVoltageAbsoluteMax":-20,
      "linearRegulator":{"outputType":"fixed","outputVoltage":5}})json"));
    CHECK(has(mixed, "CTL_POSITIVITY", Severity::Impossible));
    // fixedOutput counts as a rail: +5 V there beside a -35 V absolute maximum is mixed.
    Verdict mixed_fixed = V.validate(ctl_with("linearRegulator", R"json({
      "fixedOutput":{"voltage":{"nominal":5},"sensePin":"OUT"},
      "supplyVoltageAbsoluteMax":-35,
      "linearRegulator":{"outputType":"fixed"}})json"));
    CHECK(has(mixed_fixed, "CTL_POSITIVITY", Severity::Impossible));
    // An adjustable range that crosses zero (-33..33 V) is mixed as well.
    Verdict crossing = V.validate(ctl_with("linearRegulator", R"json({
      "supplyVoltageAbsoluteMax":-36,
      "linearRegulator":{"outputType":"adjustable",
                         "adjustableRange":{"minimum":-33,"maximum":33}}})json"));
    CHECK(has(crossing, "CTL_POSITIVITY", Severity::Impossible));
}

TEST_CASE("Controllers: a negative regulator stated through fixedOutput alone (the waiting L7908CV shape)",
          "[controllers][negative_regulator]") {
    // -8 V in fixedOutput.voltage, no linearRegulator.outputVoltage, no supply fields.
    const char* shape = R"json({
      "fixedOutput":{"voltage":{"minimum":-8.3,"nominal":-8.0,"maximum":-7.7},"sensePin":"OUT"},
      "linearRegulator":{"outputType":"fixed","maxOutputCurrent":1.5,
                         "dropoutVoltage":{"nominal":1.1}}})json";
    json p = ctl_with("linearRegulator", shape);
    CHECK(!any_impossible(V.validate(p)));
    // fixedOutput is the only negative rail here: it must be enough to accept a
    // negative reference beside it.
    ctl_elec(p)["referenceVoltage"] = json{{"nominal", -1.25}};
    Verdict v = V.validate(p);
    CHECK(!has_code(v, "CTL_REF_RANGE"));
    CHECK(!any_impossible(v));
}

TEST_CASE("Controllers: the magnitude bounds hold for a negative regulator's values",
          "[controllers][negative_regulator]") {
    auto with_absmax = [](double v) {
        json p = adp7182();
        ctl_elec(p)["supplyVoltageAbsoluteMax"] = v;
        return p;
    };
    auto with_vref = [](double v) {
        json p = adp7182();
        ctl_elec(p)["referenceVoltage"] = json{{"nominal", v}};
        return p;
    };
    // absolute maximum: the 2 kV unit-error backstop and the 250 V linear-regulator row
    CHECK(has(V.validate(with_absmax(-2100.0)), "CTL_SUPPLY_RANGE", Severity::Impossible));
    CHECK(!V.validate(with_absmax(-30000.0)).valid);  // -30 V written in mV
    CHECK(has(V.validate(with_absmax(-260.0)), "CTL_SUPPLY_RANGE", Severity::Suspicious));
    CHECK(!has_code(V.validate(with_absmax(-240.0)), "CTL_SUPPLY_RANGE"));
    CHECK(has(V.validate(with_absmax(0.0)), "CTL_POSITIVITY", Severity::Impossible));
    // reference: |Vref| above 20 V impossible, outside 0.4..12 V suspicious, 0 impossible
    CHECK(has(V.validate(with_vref(-25.0)), "CTL_REF_RANGE", Severity::Impossible));
    CHECK(has(V.validate(with_vref(-1220.0)), "CTL_REF_RANGE", Severity::Impossible));  // mV as V
    CHECK(has(V.validate(with_vref(-15.0)), "CTL_REF_RANGE", Severity::Suspicious));
    CHECK(has(V.validate(with_vref(-0.2)), "CTL_REF_RANGE", Severity::Suspicious));
    CHECK(!has_code(V.validate(with_vref(-1.22)), "CTL_REF_RANGE"));
    CHECK(has(V.validate(with_vref(0.0)), "CTL_REF_RANGE", Severity::Impossible));
    // a positive reference on a negative regulator is judged as a positive one always was
    CHECK(!has_code(V.validate(with_vref(1.22)), "CTL_REF_RANGE"));
    CHECK(has(V.validate(with_vref(25.0)), "CTL_REF_RANGE", Severity::Impossible));
}

TEST_CASE("Controllers: a negative rail's absolute maximum lies at or beyond its operating minimum",
          "[controllers][negative_regulator]") {
    auto with_absmax = [](double v) {
        json p = adp7182();  // operating range -28 .. -2.7 V
        ctl_elec(p)["supplyVoltageAbsoluteMax"] = v;
        return p;
    };
    CHECK(has(V.validate(with_absmax(-20.0)), "CTL_SUPPLY_ABSMAX", Severity::Impossible));
    CHECK(!has_code(V.validate(with_absmax(-28.0)), "CTL_SUPPLY_ABSMAX"));
    CHECK(!has_code(V.validate(with_absmax(-30.0)), "CTL_SUPPLY_ABSMAX"));
    // the positive-rail check is untouched: 20 V absolute maximum under a 28 V operating maximum
    Verdict pos = V.validate(ctl_with("linearRegulator", R"json({
      "supplyVoltage":{"minimum":2.7,"maximum":28},"supplyVoltageAbsoluteMax":20,
      "linearRegulator":{"outputType":"fixed","outputVoltage":5}})json"));
    CHECK(has(pos, "CTL_SUPPLY_ABSMAX", Severity::Impossible));
}

TEST_CASE("Controllers: a signed supply range keeps numeric order (minimum is the most negative)",
          "[controllers][negative_regulator]") {
    // "-2.7 V to -28 V" copied in the order printed (by magnitude) is minimum > maximum.
    json p = adp7182();
    ctl_elec(p)["supplyVoltage"] = json{{"minimum", -2.7}, {"maximum", -28.0}};
    Verdict v = V.validate(p);
    CHECK(has(v, "CTL_SUPPLY_ORDER", Severity::Impossible));
    CHECK(!v.valid);
}

TEST_CASE("Controllers: GoodControllerValid", "[controllers]") {
    json p = json::parse(R"json({"controller":{"manufacturerInfo":{"reference":"UCC28730",
      "datasheetInfo":{"function":{"category":"pwmController"},
      "electrical":{"uvlo":[{"startThreshold":21,"stopThreshold":8.5}],
      "referenceVoltage":{"nominal":4.04}}}}}})json");
    Verdict v = V.validate(p);
    CHECK(v.valid);
    CHECK(!has_code(v, "CTL_UVLO_ORDER"));
}

// ABT #1015: 78% of live controller rows (1,665/2,133) carry ONLY identity +
// function.category + provenance -- no datasheetInfo.electrical object at all --
// and core_fields() had no "controller" manifest, so compute_completeness()
// returned -1 unconditionally and GEN_SPARSE could never fire regardless of how
// empty a row was. A full validator sweep of that catalog therefore reported 0
// findings, indistinguishable from "checked and sound". These two tests pin the
// fix: a category-only parametric-tagging stub IS flagged; a row that actually
// carries a real controller electrical field is NOT (the false-positive risk a
// per-category AND'd manifest would have -- pwmController and gateDriver rows
// carry disjoint field sets by design, so the manifest is a single '|' OR list).
TEST_CASE("Controllers: GEN_SPARSE fires for a category-only parametric stub",
          "[controllers]") {
    // Real shape (ABT #1015 sample): Infineon ICE3PCS01G-style stub -- category +
    // identity + provenance, NO electrical object whatsoever.
    json p = json::parse(R"json({"controller":{"manufacturerInfo":{"name":"Infineon",
      "reference":"ICE3PCS01G","datasheetInfo":{"function":{"category":"pfcController",
      "intendedTopologies":["boostConverter"]},"part":{"partNumber":"ICE3PCS01G"}}}}})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "GEN_SPARSE", Severity::Suspicious));
    CHECK(v.valid);  // Suspicious only -- a stub is a data-quality flag, not IMPOSSIBLE
}

TEST_CASE("Controllers: GEN_SPARSE does not fire for a sparsely-but-really populated row",
          "[controllers]") {
    // A real gate driver carries gateDrive + isolation but legitimately NOT
    // switchingFrequencyMax/currentMode/referenceVoltage (those are PWM-controller
    // fields) -- the OR manifest must not penalize a category for lacking a SIBLING
    // category's fields.
    json p = json::parse(R"json({"controller":{"manufacturerInfo":{"reference":"X",
      "datasheetInfo":{"function":{"category":"gateDriver"},
      "electrical":{"gateDrive":{"sourceCurrentPeak":4.0,"sinkCurrentPeak":6.0}}}}}})json");
    Verdict v = V.validate(p);
    CHECK(!has_code(v, "GEN_SPARSE"));
}

// Time bases (TDAS): oscillators / crystals / timers / latches + behavioral atoms.
TEST_CASE("TimeBases: GoodMemsOscillatorValid", "[timebases]") {
    Verdict v = V.validate(good_oscillator());
    CHECK(v.valid);
    CHECK(!has_tb_finding(v));  // SiT8008 datasheet values fire nothing
}

TEST_CASE("TimeBases: GoodBareCrystalValid", "[timebases]") {
    Verdict v = V.validate(good_crystal());
    CHECK(v.valid);
    CHECK(!has_tb_finding(v));  // outputType none + no supply is coherent for a bare crystal
}

TEST_CASE("TimeBases: QuartzStabilityTooGoodImpossible", "[timebases]") {
    // A plain (uncompensated) quartz crystal claiming 0.1 ppm over temperature:
    // that is TCXO/OCXO physics, below the 0.5 ppm IMPOSSIBLE floor.
    json p = good_crystal();
    p["timeBase"]["oscillator"]["manufacturerInfo"]["datasheetInfo"]["electrical"]
     ["frequencyStability"] = 0.1e-6;
    Verdict v = V.validate(p);
    CHECK(has(v, "TB_OSC_STABILITY", Severity::Impossible));
    CHECK(!v.valid);
}

TEST_CASE("TimeBases: OcxoUndercurrentImpossible", "[timebases]") {
    // 5 mA cannot keep an oven at temperature (real OCXOs draw 0.3-1.5 W steady).
    json p = json::parse(R"json({"timeBase": {"oscillator": {"manufacturerInfo": {
      "name": "X", "reference": "OCX-10M", "datasheetInfo": {"part": {},
      "electrical": {"technology": "ocxo", "frequency": 10000000.0, "outputType": "sine",
                     "supply": {"minimumSupplyVoltage": 4.75, "maximumSupplyVoltage": 5.25,
                                "currentConsumption": 0.005}}}}}}})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "TB_OSC_SUPPLY", Severity::Impossible));
    CHECK(!v.valid);
}

TEST_CASE("TimeBases: CmosOutputTooFastImpossible", "[timebases]") {
    // Single-ended CMOS at 600 MHz: above the 500 MHz format ceiling.
    json p = good_oscillator();
    auto& elec = p["timeBase"]["oscillator"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
    elec["frequency"] = 600.0e6;
    Verdict v = V.validate(p);
    CHECK(has(v, "TB_OSC_OUTPUT_TYPE", Severity::Impossible));
    CHECK(!v.valid);
}

TEST_CASE("TimeBases: JitterBelowThermalFloorImpossible", "[timebases]") {
    json p = good_oscillator();
    p["timeBase"]["oscillator"]["manufacturerInfo"]["datasheetInfo"]["electrical"]
     ["rmsPhaseJitter"] = 1.0e-15;  // below the 5 fs thermal floor
    Verdict v = V.validate(p);
    CHECK(has(v, "TB_OSC_JITTER", Severity::Impossible));
    CHECK(!v.valid);
}

TEST_CASE("TimeBases: ZeroJitterSkipsNotFires", "[timebases]") {
    // Exactly 0 for aging/jitter/startup is vendor-CSV missing data, not a value.
    json p = good_oscillator();
    auto& elec = p["timeBase"]["oscillator"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
    elec["rmsPhaseJitter"] = 0.0;
    elec["agingPerYear"] = 0.0;
    elec["startupTime"] = 0.0;
    Verdict v = V.validate(p);
    CHECK(v.valid);
    CHECK(!has_code(v, "TB_OSC_JITTER"));
    CHECK(!has_code(v, "TB_OSC_AGING"));
    CHECK(!has_code(v, "TB_OSC_STARTUP"));
}

TEST_CASE("TimeBases: Bipolar555TooFastImpossible", "[timebases]") {
    json p = json::parse(R"json({"timeBase": {"timer": {"manufacturerInfo": {
      "name": "X", "reference": "NE555X", "datasheetInfo": {"part": {},
      "electrical": {"technology": "bipolar555", "maximumFrequency": 6000000.0,
                     "supply": {"minimumSupplyVoltage": 4.5, "maximumSupplyVoltage": 16.0}}}}}}})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "TB_TMR_FREQ", Severity::Impossible));
    CHECK(!v.valid);
}

TEST_CASE("TimeBases: BareResonatorWithSupplyContradiction", "[timebases]") {
    json p = good_crystal();
    p["timeBase"]["oscillator"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["supply"] =
        json::parse(R"json({"minimumSupplyVoltage": 1.8, "maximumSupplyVoltage": 3.3})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "TB_OSC_RESONATOR_SUPPLY", Severity::Suspicious));
    CHECK(v.valid);  // contradiction is a warning, not a physics violation
}

TEST_CASE("TimeBases: LatchSubHundredPsImpossible", "[timebases]") {
    json p = json::parse(R"json({"timeBase": {"latch": {"manufacturerInfo": {
      "name": "X", "reference": "74HC279X", "datasheetInfo": {"part": {},
      "electrical": {"technology": "CMOS", "propagationDelay": 5e-11,
                     "numberOfChannels": 4}}}}}})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "TB_LATCH_TPD", Severity::Impossible));
    CHECK(!v.valid);
}

TEST_CASE("TimeBases: BehavioralOscillatorUnitSlipSuspicious", "[timebases]") {
    // Part-less behavioral atom (design intent): light screening only.
    json p = json::parse(R"json({"timeBase": {"oscillator": {"behavioral": {
      "shape": "sawtooth", "frequency": 5.0e10, "amplitude": 1.0, "offset": 0.0}}}})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "TB_BEHAVIORAL", Severity::Suspicious));
    CHECK(v.valid);  // behavioral atoms are never invalidated
}

TEST_CASE("TimeBases: BehavioralMonostableHourPlusSuspicious", "[timebases]") {
    json p = json::parse(R"json({"timeBase": {"timer": {"behavioral": {
      "mode": "monostable", "outputHigh": 5.0, "outputLow": 0.0, "threshold": 2.5,
      "polarity": "risingEdge", "onTime": 7200.0, "retriggerable": false}}}})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "TB_BEHAVIORAL", Severity::Suspicious));
    CHECK(v.valid);
}

TEST_CASE("TimeBases: BehavioralOnlyRecordSkipsDatasheetChecks", "[timebases]") {
    json p = json::parse(R"json({"timeBase": {"latch": {"behavioral": {
      "setThreshold": 2.5, "resetThreshold": 1.0, "outputHigh": 5.0, "outputLow": 0.0,
      "dominance": "reset"}}}})json");
    Verdict v = V.validate(p);
    CHECK(v.valid);
    CHECK(v.findings.empty());  // no datasheet, no physics claims, nothing to flag
}

// A wildly-out-of-cohort value (1 GOhm among kOhm parts of the same series) is
// surfaced by the batch screen.
TEST_CASE("Corpus: CohortOutlierDetected", "[corpus]") {
    std::vector<json> recs;
    const double vals[] = {1000, 1100, 1200, 1300, 1500, 1600, 1800, 2000, 2200, 2400};
    for (double R : vals) {
        json r = json::parse(R"json({"resistor":{"manufacturerInfo":{"name":"ACME","reference":"R",
          "datasheetInfo":{"part":{"series":"S"},"electrical":{"powerRating":0.1}}}}})json");
        r["resistor"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["resistance"] = R;
        recs.push_back(r);
    }
    json bad = json::parse(R"json({"resistor":{"manufacturerInfo":{"name":"ACME","reference":"BAD",
      "datasheetInfo":{"part":{"series":"S"},"electrical":{"resistance":1.0e9,"powerRating":0.1}}}}})json");
    recs.push_back(bad);
    auto f = validate_corpus(recs);
    CHECK(std::any_of(f.begin(), f.end(), [](const CorpusFinding& c) {
        return c.reference == "BAD" && c.code == "GEN_COHORT_OUTLIER";
    }));
}

TEST_CASE("Corpus: SmallCohortNotScreened", "[corpus]") {
    std::vector<json> recs;  // below MIN_COHORT -> no findings
    for (int i = 0; i < 3; ++i)
        recs.push_back(json::parse(R"json({"resistor":{"manufacturerInfo":{"name":"ACME",
          "datasheetInfo":{"electrical":{"resistance":1000.0}}}}})json"));
    CHECK(validate_corpus(recs).empty());
}

// ---- 2026-09-06: dispatcher coverage for the four previously-dark catalogues --
//
// GEN_COHORT_* are the only checks that can see cohort-level fabrication, and they
// are reachable ONLY through validate_corpus(), whose find_component() dispatcher
// (src/corpus.cpp) decides which discriminators exist at all. Until 2026-09-06 it
// knew nothing of `controller`, `thermistor` or `timeBase`, and looked for the AAS
// analog subtypes only at the TOP level while TAS/data/analog_ics.ndjson stores
// every row PEAS-wrapped under `analog`. All four catalogues therefore reported a
// perfectly clean zero, which is indistinguishable from "screened and found
// nothing" -- the exact failure mode this file exists to prevent.
//
// Each case below plants the SAME shape the resistor test above uses (a cohort of
// ten sane parts plus one wild outlier) inside one of those four wrappers. Delete
// the corresponding dispatcher entry and find_component() returns nullptr for every
// record, no cohort forms, and the case fails on an empty finding list.

namespace {
// Build a cohort of `vals` records plus one BAD outlier, all sharing manufacturer
// ACME and series S, with the component object placed at `path` inside the record.
// `path` is the chain of wrapper keys, e.g. {"analog", "operationalAmplifier"}.
std::vector<json> cohort_at(const std::vector<std::string>& path, const char* field,
                            double bad_value) {
    const double vals[] = {1000, 1100, 1200, 1300, 1500, 1600, 1800, 2000, 2200, 2400};
    std::vector<json> recs;
    auto make = [&](const std::string& ref, double v) {
        json comp = json::parse(R"json({"manufacturerInfo":{"name":"ACME","reference":"R",
          "datasheetInfo":{"part":{"series":"S"},"electrical":{}}}})json");
        comp["manufacturerInfo"]["reference"] = ref;
        comp["manufacturerInfo"]["datasheetInfo"]["electrical"][field] = v;
        json rec = comp;
        for (auto it = path.rbegin(); it != path.rend(); ++it) {
            json wrap = json::object();
            wrap[*it] = rec;
            rec = wrap;
        }
        return rec;
    };
    for (double v : vals) recs.push_back(make("R", v));
    recs.push_back(make("BAD", bad_value));
    return recs;
}

bool found_outlier_on_bad(const std::vector<json>& recs) {
    auto f = validate_corpus(recs);
    return std::any_of(f.begin(), f.end(), [](const CorpusFinding& c) {
        return c.reference == "BAD" && c.code == "GEN_COHORT_OUTLIER";
    });
}
}  // namespace

TEST_CASE("Corpus: ControllerCatalogueIsScreened", "[corpus][dispatcher]") {
    CHECK(found_outlier_on_bad(cohort_at({"controller"}, "switchingFrequencyMax", 1.0e12)));
}

TEST_CASE("Corpus: ThermistorCatalogueIsScreened", "[corpus][dispatcher]") {
    CHECK(found_outlier_on_bad(cohort_at({"thermistor"}, "resistanceAt25C", 1.0e9)));
}

// TAS/data/timing_devices.ndjson is {"timeBase": {"oscillator"|"timer"|"latch": ...}}.
TEST_CASE("Corpus: TimeBaseCatalogueIsScreened", "[corpus][dispatcher]") {
    CHECK(found_outlier_on_bad(
        cohort_at({"timeBase", "oscillator"}, "equivalentSeriesResistance", 1.0e9)));
    CHECK(found_outlier_on_bad(cohort_at({"timeBase", "timer"}, "supplyVoltage", 1.0e9)));
}

// The subtle one: analog rows are stored PEAS-wrapped, and the old dispatcher only
// looked at the top level. Both shapes must screen -- bare (the AAS schema examples)
// and wrapped (what the catalogue actually holds).
TEST_CASE("Corpus: AnalogCatalogueIsScreenedWrappedAndBare", "[corpus][dispatcher]") {
    CHECK(found_outlier_on_bad(
        cohort_at({"analog", "operationalAmplifier"}, "gainBandwidthProduct", 1.0e12)));
    CHECK(found_outlier_on_bad(cohort_at({"adc"}, "sampleRate", 1.0e12)));
}

// digitalPotentiometer and currentSensor (registered 2026-11-08) must reach the
// cohort screens too, in both shapes.
TEST_CASE("Corpus: DigitalPotentiometerAndCurrentSensorAreScreened", "[corpus][dispatcher]") {
    CHECK(found_outlier_on_bad(
        cohort_at({"analog", "digitalPotentiometer"}, "supplyCurrent", 1.0e12)));
    CHECK(found_outlier_on_bad(cohort_at({"currentSensor"}, "bandwidth", 1.0e12)));
}

// ---- 2026-10-17: surge-waveform sub-cohorts for TVS pulse ratings -----------
// peakPulseCurrent / peakPulsePower are screened only against rows stating the
// SAME waveform for them; rows stating none form their own "unstated" cohort.
// Revert check (corpus findings are push_back, not emit(), so the SUPPRESS
// harness cannot switch them off): restore HEAD's corpus.cpp, rebuild, and the
// two "[surge_waveform]" must-stay-quiet cases go RED.
namespace {
json tvs_cohort_row(const std::string& ref, double ipp, const char* wave) {
    json r = json::parse(R"json({"semiconductor":{"diode":{"manufacturerInfo":{
      "name":"ACME","reference":"R","datasheetInfo":{"part":{"technology":"Si",
      "subType":"tvs"},"electrical":{"standoffVoltage":24.0}}}}}})json");
    auto& mi = r["semiconductor"]["diode"]["manufacturerInfo"];
    mi["reference"] = ref;
    mi["datasheetInfo"]["electrical"]["peakPulseCurrent"] = ipp;
    if (wave != nullptr) mi["datasheetInfo"]["electrical"]["peakPulseCurrentWaveform"] = wave;
    return r;
}
const double SMAJ_IPP[] = {8.0, 10.3, 12.5, 15.4, 17.9, 21.0, 24.0, 28.6, 33.0, 38.0, 41.7, 47.0};
bool flagged(const std::vector<json>& recs, const char* ref, const char* code) {
    auto f = validate_corpus(recs);
    return std::any_of(f.begin(), f.end(), [&](const CorpusFinding& c) {
        return c.reference == ref && c.code == code;
    });
}
}  // namespace

TEST_CASE("Corpus: an 8/20 kA rating is not an outlier of a 10/1000 cohort",
          "[corpus][surge_waveform]") {
    std::vector<json> recs;
    for (double v : SMAJ_IPP) recs.push_back(tvs_cohort_row("R", v, "10/1000"));
    recs.push_back(tvs_cohort_row("PTVS", 1.0e4, "8/20"));
    CHECK(!flagged(recs, "PTVS", "GEN_COHORT_OUTLIER"));
    // Must-fire twin: the same 10 kA stated at 10/1000 IS judged against its peers.
    recs.back() = tvs_cohort_row("PTVS", 1.0e4, "10/1000");
    CHECK(flagged(recs, "PTVS", "GEN_COHORT_OUTLIER"));
}

TEST_CASE("Corpus: unstated waveform is its own cohort, never merged into a stated one",
          "[corpus][surge_waveform]") {
    std::vector<json> recs;
    for (double v : SMAJ_IPP) recs.push_back(tvs_cohort_row("R", v, "10/1000"));
    recs.push_back(tvs_cohort_row("NOWAVE", 1.0e4, nullptr));
    CHECK(!flagged(recs, "NOWAVE", "GEN_COHORT_OUTLIER"));
    // Unstated rows are still screened among themselves.
    std::vector<json> bare;
    for (double v : SMAJ_IPP) bare.push_back(tvs_cohort_row("R", v, nullptr));
    bare.push_back(tvs_cohort_row("NOWAVE", 1.0e4, nullptr));
    CHECK(flagged(bare, "NOWAVE", "GEN_COHORT_OUTLIER"));
}

// Ceiling pile-up: five PTVS-class 8/20 rows at 20 kA beside 10/1000 SMAJ rows
// are 400x the pooled median; within their own 8/20 cohort they are ordinary.
TEST_CASE("Corpus: 8/20 kA ratings are not a ceiling of a 10/1000 cohort",
          "[corpus][surge_waveform]") {
    std::vector<json> recs;
    for (double v : SMAJ_IPP) recs.push_back(tvs_cohort_row("R", v, "10/1000"));
    for (double v : {1.0e3, 2.0e3, 3.0e3, 6.0e3})
        recs.push_back(tvs_cohort_row("PTVS", v, "8/20"));
    for (int i = 0; i < 5; ++i) recs.push_back(tvs_cohort_row("PTVS20", 2.0e4, "8/20"));
    CHECK(!flagged(recs, "PTVS20", "GEN_COHORT_CEILING"));
    // Must-fire twin: the same pile-up stated at 10/1000 is a ceiling.
    std::vector<json> same;
    for (double v : SMAJ_IPP) same.push_back(tvs_cohort_row("R", v, "10/1000"));
    for (double v : {1.0e3, 2.0e3, 3.0e3, 6.0e3})
        same.push_back(tvs_cohort_row("PTVS", v, "10/1000"));
    for (int i = 0; i < 5; ++i) same.push_back(tvs_cohort_row("PTVS20", 2.0e4, "10/1000"));
    CHECK(flagged(same, "PTVS20", "GEN_COHORT_CEILING"));
}

// ---- 2026-10-17: varistor peakSurgeCurrent grouped by surgeWaveform ----------
// RAS varistor.json: peakSurgeCurrent is rated AT surgeWaveform (PEAS enum).
// Live data mixes '8/20' and '10/350' (Bourns ZOVx Class I) inside one
// (manufacturer, varistor, technology) cohort. Revert check: restore HEAD's
// corpus.cpp, rebuild, and the must-stay-quiet CHECKs below go RED.
namespace {
json varistor_cohort_row(const std::string& ref, double ipp, const char* wave) {
    json r = json::parse(R"json({"varistor":{"manufacturerInfo":{"name":"ACME",
      "reference":"R","datasheetInfo":{"part":{"technology":"metalOxide"},
      "electrical":{"varistorVoltage":{"nominal":430.0},"clampingVoltage":710.0}}}}})json");
    auto& mi = r["varistor"]["manufacturerInfo"];
    mi["reference"] = ref;
    mi["datasheetInfo"]["electrical"]["peakSurgeCurrent"] = ipp;
    if (wave != nullptr) mi["datasheetInfo"]["electrical"]["surgeWaveform"] = wave;
    return r;
}
// A tight 8/20 multilayer/small-disc family: 100-400 A.
const double MOV_820[] = {100.0, 120.0, 150.0, 150.0, 200.0, 200.0,
                          250.0, 250.0, 300.0, 300.0, 400.0, 400.0};
std::string message_for(const std::vector<json>& recs, const char* ref, const char* code) {
    for (const auto& c : validate_corpus(recs))
        if (c.reference == ref && c.code == code) return c.message;
    return "";
}
}  // namespace

TEST_CASE("Corpus: a 10/350 varistor surge rating is not an outlier of an 8/20 cohort",
          "[corpus][varistor_waveform]") {
    std::vector<json> recs;
    for (double v : MOV_820) recs.push_back(varistor_cohort_row("R", v, "8/20"));
    recs.push_back(varistor_cohort_row("CLASS1", 2.5e4, "10/350"));
    CHECK(!flagged(recs, "CLASS1", "GEN_COHORT_OUTLIER"));
    // Must-fire twin: the same 25 kA stated at 8/20 IS judged against its 8/20
    // peers -- proving the quiet verdict above comes from the grouping, not from
    // the value being unremarkable.
    recs.back() = varistor_cohort_row("CLASS1", 2.5e4, "8/20");
    CHECK(flagged(recs, "CLASS1", "GEN_COHORT_OUTLIER"));
}

TEST_CASE("Corpus: a true outlier inside one surge waveform is still flagged",
          "[corpus][varistor_waveform]") {
    // 8/20 cohort with a 10/350 group beside it; one 8/20 row at 100 kA.
    std::vector<json> recs;
    for (double v : MOV_820) recs.push_back(varistor_cohort_row("R", v, "8/20"));
    for (double v : {4.0e3, 5.0e3, 6.5e3}) recs.push_back(varistor_cohort_row("Z", v, "10/350"));
    recs.push_back(varistor_cohort_row("TYPO820", 1.0e5, "8/20"));
    CHECK(flagged(recs, "TYPO820", "GEN_COHORT_OUTLIER"));
    std::string m = message_for(recs, "TYPO820", "GEN_COHORT_OUTLIER");
    CHECK(m.find("surgeWaveform=8/20") != std::string::npos);
    // ...and a 10/350 cohort large enough to screen catches its own outlier.
    std::vector<json> c1;
    for (double v : MOV_820) c1.push_back(varistor_cohort_row("R", v, "8/20"));
    for (double v : {4.0e3, 4.0e3, 5.0e3, 5.0e3, 5.0e3, 6.5e3, 6.5e3, 6.5e3, 1.25e4})
        c1.push_back(varistor_cohort_row("Z", v, "10/350"));
    c1.push_back(varistor_cohort_row("TYPO350", 5.0, "10/350"));
    CHECK(flagged(c1, "TYPO350", "GEN_COHORT_OUTLIER"));
    CHECK(message_for(c1, "TYPO350", "GEN_COHORT_OUTLIER").find("surgeWaveform=10/350") !=
          std::string::npos);
}

TEST_CASE("Corpus: a varistor with no surgeWaveform is screened only among unstated rows",
          "[corpus][varistor_waveform]") {
    std::vector<json> recs;
    for (double v : MOV_820) recs.push_back(varistor_cohort_row("R", v, "8/20"));
    recs.push_back(varistor_cohort_row("NOWAVE", 2.5e4, nullptr));
    CHECK(!flagged(recs, "NOWAVE", "GEN_COHORT_OUTLIER"));  // never defaulted to 8/20
    std::vector<json> bare;
    for (double v : MOV_820) bare.push_back(varistor_cohort_row("R", v, nullptr));
    bare.push_back(varistor_cohort_row("NOWAVE", 2.5e4, nullptr));
    CHECK(flagged(bare, "NOWAVE", "GEN_COHORT_OUTLIER"));
    CHECK(message_for(bare, "NOWAVE", "GEN_COHORT_OUTLIER").find("surgeWaveform=unstated") !=
          std::string::npos);
}

// ---- 2026-10-17: TVS/zener/ESD leakage screened per standoff-voltage band ----
// reverseLeakageCurrent of tvs/esd parts is grouped by standoffVoltage band
// (<7 V, 7-10 V, >=10 V; zener: breakdownVoltage), absent voltage = "unstated",
// and those cohorts use a 0.30-decade MAD floor (thresholds.hpp CORPUS_LEAK_*).
// Revert check: restore HEAD's corpus.cpp, rebuild, and the first three
// "[leakage_band]" cases go RED.
namespace {
json leak_row(const std::string& ref, const char* subtype, std::optional<json> volts,
              double ir) {
    json r = json::parse(R"json({"semiconductor":{"diode":{"manufacturerInfo":{
      "name":"ACME","reference":"R","datasheetInfo":{"part":{"technology":"Si"},
      "electrical":{}}}}}})json");
    auto& mi = r["semiconductor"]["diode"]["manufacturerInfo"];
    mi["reference"] = ref;
    mi["datasheetInfo"]["part"]["subType"] = subtype;
    auto& e = mi["datasheetInfo"]["electrical"];
    e["reverseLeakageCurrent"] = ir;
    if (volts) e[std::string(subtype) == "zener" ? "breakdownVoltage" : "standoffVoltage"] = *volts;
    return r;
}
// The live Bourns shape: >=10 V parts at 1-2 uA dominate the cohort.
void add_high_voltage_tvs(std::vector<json>& recs) {
    const double vrwm[] = {12, 13, 14, 15, 16, 17, 18, 20, 22, 24,
                           26, 28, 30, 33, 36, 40, 43, 45, 48, 51};
    for (int i = 0; i < 20; ++i)
        recs.push_back(leak_row("HV", "tvs", json(vrwm[i]), i % 2 ? 2e-6 : 1e-6));
}
}  // namespace

TEST_CASE("Corpus: a 5 V TVS at 1 mA among 5 V parts is not a leakage outlier",
          "[corpus][leakage_band]") {
    std::vector<json> recs;
    add_high_voltage_tvs(recs);
    for (int i = 0; i < 9; ++i) recs.push_back(leak_row("LV", "tvs", json(5.0), i % 2 ? 1e-3 : 8e-4));
    recs.push_back(leak_row("SMAJ5.0A", "tvs", json(5.0), 1e-3));
    CHECK(!flagged(recs, "SMAJ5.0A", "GEN_COHORT_OUTLIER"));
    // A row stating no standoffVoltage is its own "unstated" band, never pooled
    // with the >=10 V rows...
    recs.push_back(leak_row("NOVRWM", "tvs", std::nullopt, 1e-3));
    CHECK(!flagged(recs, "NOVRWM", "GEN_COHORT_OUTLIER"));
    // ...while the same 1 mA stated at 24 V IS judged against the >=10 V band.
    recs.back() = leak_row("NOVRWM", "tvs", json(24.0), 1e-3);
    CHECK(flagged(recs, "NOVRWM", "GEN_COHORT_OUTLIER"));
}

TEST_CASE("Corpus: a 10 V part at 1 mA among 10 V parts at 5 uA is flagged",
          "[corpus][leakage_band]") {
    // Pooled with 5 V parts at 1 mA, the 10 V typo hid inside the spread; in
    // its own band it stands 2.3 decades above ten identical 5 uA mates (raw
    // MAD 0, so only the floor lets the band be judged at all).
    std::vector<json> recs;
    for (int i = 0; i < 10; ++i) recs.push_back(leak_row("V10", "tvs", json(10.0), 5e-6));
    for (int i = 0; i < 9; ++i) recs.push_back(leak_row("V5", "tvs", json(5.0), 1e-3));
    recs.push_back(leak_row("TYPO10V", "tvs", json(10.0), 1e-3));
    CHECK(flagged(recs, "TYPO10V", "GEN_COHORT_OUTLIER"));
    CHECK(message_for(recs, "TYPO10V", "GEN_COHORT_OUTLIER").find("standoffVoltage=>=10V") !=
          std::string::npos);
    CHECK(!flagged(recs, "V5", "GEN_COHORT_OUTLIER"));
}

TEST_CASE("Corpus: banded leakage needs more than a 0.3-decade MAD to fire",
          "[corpus][leakage_band]") {
    // Nine >=10 V rows on near-identical values (raw MAD ~0.04 decades): a part
    // at 10 uA is 0.96 decades up -- z ~16 on the raw MAD, ~2.2 on the floor.
    std::vector<json> recs;
    const double tight[] = {1.0e-6, 1.0e-6, 1.0e-6, 1.1e-6, 1.1e-6, 1.1e-6, 1.2e-6, 1.2e-6, 1.2e-6};
    for (double ir : tight) recs.push_back(leak_row("T", "esd", json(24.0), ir));
    recs.push_back(leak_row("TENX", "esd", json(24.0), 1e-5));
    CHECK(!flagged(recs, "TENX", "GEN_COHORT_OUTLIER"));
    // The floor is confined to banded leakage: the same tight spread in another
    // log-scaled field is still judged on its raw MAD.
    for (std::size_t i = 0; i < recs.size(); ++i)
        recs[i]["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"]["electrical"]
            ["junctionCapacitance"] = i + 1 < recs.size() ? tight[i] * 1e-6 : 1e-11;
    CHECK(flagged(recs, "TENX", "GEN_COHORT_OUTLIER"));
    CHECK(message_for(recs, "TENX", "GEN_COHORT_OUTLIER").find("junctionCapacitance=") == 0);
}

TEST_CASE("Corpus: a zener's leakage band comes from its breakdownVoltage",
          "[corpus][leakage_band]") {
    // breakdownVoltage is a dimensionWithTolerance; {2.2, 2.6} resolves to 2.4 V.
    std::vector<json> recs;
    for (int i = 0; i < 10; ++i)
        recs.push_back(leak_row("Z24", "zener", json{{"nominal", 24.0}}, i % 2 ? 2e-7 : 1e-7));
    for (int i = 0; i < 9; ++i)
        recs.push_back(leak_row("Z2V4", "zener", json{{"minimum", 2.2}, {"maximum", 2.6}},
                                i % 2 ? 2e-5 : 5e-5));
    recs.push_back(leak_row("BZT52C2V4", "zener", json{{"minimum", 2.2}, {"maximum", 2.6}}, 5e-5));
    CHECK(!flagged(recs, "BZT52C2V4", "GEN_COHORT_OUTLIER"));
    recs.back() = leak_row("BZT52C2V4", "zener", json{{"nominal", 24.0}}, 5e-5);
    CHECK(flagged(recs, "BZT52C2V4", "GEN_COHORT_OUTLIER"));
    CHECK(message_for(recs, "BZT52C2V4", "GEN_COHORT_OUTLIER").find("breakdownVoltage=>=10V") !=
          std::string::npos);
}

// ---- 2026-09-04 fabrication-shape checks -------------------------------------

// ABT #531 shape: outputCapacitance = onResistance^2*10^k EXACTLY and
// reverseTransferCapacitance = outputCapacitance/10 EXACTLY, AND a search-query
// citation (see the check's comment for why the citation is required). Real
// specimen: Microsemi SJD45R1200 as quarantined (Ron=0.2, Coss=4e-8=0.2^2*1e-6,
// Crss=4e-9, cited via datasheetpdf.com/search?q=...).
TEST_CASE("Semiconductors: MosfetCapacitanceFormulaSuspicious", "[semiconductors]") {
    json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
      "reference": "SJD45R1200",
      "datasheetUrl": "https://datasheetpdf.com/search?q=SJD45R1200",
      "datasheetInfo": {"part": {"technology": "SiC"},
      "electrical": {"onResistance": 0.2, "outputCapacitance": 4e-08,
                     "reverseTransferCapacitance": 4e-09}}}}}})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "MOS_CAP_FORMULA", Severity::Suspicious));
    CHECK(v.valid);  // cohort-shaped signature, not a physics violation on its own

    // Counter-check: a real part's messy ratio (Coss/Ron^2 = 5.101, not a power of
    // ten) must NOT fire, even with the same citation shape.
    json real = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
      "reference": "REAL1",
      "datasheetUrl": "https://datasheetpdf.com/search?q=REAL1",
      "datasheetInfo": {"part": {"technology": "SiC"},
      "electrical": {"onResistance": 0.2, "outputCapacitance": 2.0404e-07,
                     "reverseTransferCapacitance": 3.1e-08}}}}}})json");
    CHECK(!has(V.validate(real), "MOS_CAP_FORMULA", Severity::Suspicious));

    // Counter-check: an exact Coss=Ron^2*10^k power-of-ten WITHOUT the matching
    // Crss=Coss/10 must also not fire -- measured on the live 9,341-part mosfet
    // corpus, this half-condition alone hits 12 real parts (GaN Systems, Infineon,
    // onsemi, Nexperia); requiring both together is what makes this precise.
    json half = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
      "reference": "REAL2",
      "datasheetUrl": "https://datasheetpdf.com/search?q=REAL2",
      "datasheetInfo": {"part": {"technology": "GaN"},
      "electrical": {"onResistance": 0.3, "outputCapacitance": 9e-12,
                     "reverseTransferCapacitance": 4e-13}}}}}})json");
    CHECK(!has(V.validate(half), "MOS_CAP_FORMULA", Severity::Suspicious));
}

// ABT (adversarial review, 2026-09-04): a false positive was CONSTRUCTED, not
// hypothetical -- Ron=0.1 ohm, Coss=100 pF, Crss=10 pF are ordinary 1-sig-fig
// datasheet typicals for a small 100 V/100 mOhm SMD part, and they satisfy the
// formula EXACTLY. Nothing in the record's own Ron/Coss/Crss triplet can tell
// this apart from a generator's output -- the citation requirement is what does,
// and this pins that a REAL manufacturer citation clears it.
TEST_CASE("Semiconductors: MosfetCapacitanceFormulaRealTypicalNotFlagged", "[semiconductors]") {
    json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
      "reference": "IRF530NPBF",
      "datasheetUrl": "https://www.vishay.com/docs/91019/irf530n.pdf",
      "datasheetInfo": {"part": {"technology": "Si"},
      "electrical": {"onResistance": 0.1, "outputCapacitance": 1e-10,
                     "reverseTransferCapacitance": 1e-11}}}}}})json");
    Verdict v = V.validate(p);
    CHECK(!has(v, "MOS_CAP_FORMULA", Severity::Suspicious));

    // The exact same triplet WITH a search-query citation still fires -- the
    // formula match alone was never the false positive; an unverified citation
    // making it actionable is the point.
    p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetUrl"] =
        "https://datasheetpdf.com/search?q=IRF530NPBF";
    CHECK(has(V.validate(p), "MOS_CAP_FORMULA", Severity::Suspicious));
}

// The 2026-09-04 sweep found this shape co-occurring with nearly every fabricated
// batch: a citation that is a search-engine query, not a document.
TEST_CASE("Generic: CitationSearchQuerySuspicious", "[generic]") {
    json p = json::parse(R"json({"semiconductor": {"diode": {"manufacturerInfo": {
      "name": "onsemi", "reference": "FFSP2012T",
      "datasheetUrl": "https://datasheetpdf.com/search?q=FFSP2012T",
      "datasheetInfo": {"part": {}, "electrical": {"forwardVoltage": 1.45}}}}}})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "GEN_CITATION_SEARCH_QUERY", Severity::Suspicious));
    CHECK(v.valid);

    // Counter-check: a real per-part manufacturer URL must not fire.
    json real = json::parse(R"json({"semiconductor": {"diode": {"manufacturerInfo": {
      "name": "onsemi", "reference": "FFSP2012A",
      "datasheetUrl": "https://www.onsemi.com/pdf/datasheet/ffsp2012a-d.pdf",
      "datasheetInfo": {"part": {}, "electrical": {"forwardVoltage": 1.7}}}}}})json");
    CHECK(!has(V.validate(real), "GEN_CITATION_SEARCH_QUERY", Severity::Suspicious));
}

// ABT (adversarial review, 2026-09-04): 276 of 872 live matches cite the
// MANUFACTURER'S OWN domain (213 sitime.com/products?search=, 63
// vishay.com/search?searchText=, including IRF530NPBF/IRFP250NPBF/SIR158DP).
// The old wording ("not verified against a source") was a false statement for a
// real Vishay part cited by Vishay. This pins the fix: still SUSPICIOUS, but the
// message must no longer claim the record is unverified when it plainly names
// its own maker, and must instead read as a product-finder query.
TEST_CASE("Generic: CitationSearchQueryFirstPartyWordingIsAccurate", "[generic]") {
    json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
      "name": "Vishay", "reference": "IRF530NPBF",
      "datasheetUrl": "https://www.vishay.com/search?searchText=IRF530NPBF",
      "datasheetInfo": {"part": {}, "electrical": {"onResistance": 0.1}}}}}})json");
    Verdict v = V.validate(p);
    auto it = std::find_if(v.findings.begin(), v.findings.end(),
                           [](const Finding& f) { return f.code == "GEN_CITATION_SEARCH_QUERY"; });
    REQUIRE(it != v.findings.end());
    CHECK(it->severity == Severity::Suspicious);
    CHECK(it->message.find("not verified against a source") == std::string::npos);
    CHECK(it->message.find("product-finder") != std::string::npos);

    // A genuine third-party aggregator on the SAME part keeps the old wording.
    json third_party = p;
    third_party["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetUrl"] =
        "https://datasheetpdf.com/search?q=IRF530NPBF";
    Verdict v2 = V.validate(third_party);
    auto it2 = std::find_if(v2.findings.begin(), v2.findings.end(),
                            [](const Finding& f) { return f.code == "GEN_CITATION_SEARCH_QUERY"; });
    REQUIRE(it2 != v2.findings.end());
    CHECK(it2->message.find("not verified against a source") != std::string::npos);
}

// Alf, 2026-12-07: a FIRST-PARTY search URL whose query is the record's exact part
// number, on a record whose datasheetUrl is a per-part document naming that part,
// is the maker's own exact-part listing and is not flagged. The live shape is the
// 295,421 EDAC connectors (edac.net/search?terms=<pn> + files.edac.net/<pn> PDF).
// Every other search citation stays flagged; each guard below removes one leg.
namespace {
json edac_connector() {
    return json::parse(R"json({"connector": {"manufacturerInfo": {
      "name": "EDAC", "reference": "345-005-500-101",
      "datasheetUrl": "https://files.edac.net/edac/content/345/345-005-500-101%20-%20EDAC%20Card%20Edge%20Connector.PDF",
      "datasheetInfo": {"part": {"partNumber": "345-005-500-101", "series": "345"},
        "mechanical": {"positions": 5, "rows": 1, "pitch": 0.00254},
        "familyDetails": {"family": "cardEdge"},
        "provenance": [
          {"source": "manufacturerDatabase", "sourceName": "EDAC part search",
           "sourceUrl": "https://edac.net/search?terms=345-005-500-101", "retrievedDate": "2026-12-05",
           "fields": ["part.partNumber", "mechanical.positions"], "verification": "partNamed"},
          {"source": "manufacturerDatasheet", "sourceName": "EDAC series page",
           "sourceUrl": "https://edac.net/series/345", "retrievedDate": "2026-12-05",
           "fields": ["environmental.operatingTemperature"], "verification": "seriesConfirmed"}]}}}})json");
}
json& edac_mi(json& p) { return p["connector"]["manufacturerInfo"]; }
json& edac_search(json& p) { return edac_mi(p)["datasheetInfo"]["provenance"][0]["sourceUrl"]; }
}  // namespace

TEST_CASE("Generic: CitationSearchQuery first-party exact-part listing is quiet", "[generic][citation-search]") {
    json p = edac_connector();
    CHECK(!has(V.validate(p), "GEN_CITATION_SEARCH_QUERY", Severity::Suspicious));
}

TEST_CASE("Generic: CitationSearchQuery third-party search stays flagged", "[generic][citation-search]") {
    json p = edac_connector();
    edac_search(p) = "https://datasheetpdf.com/search?q=345-005-500-101";
    CHECK(has(V.validate(p), "GEN_CITATION_SEARCH_QUERY", Severity::Suspicious));
    // a host that merely CONTAINS the maker's name is not the maker's domain
    edac_search(p) = "https://partsedac.com/search?terms=345-005-500-101";
    CHECK(has(V.validate(p), "GEN_CITATION_SEARCH_QUERY", Severity::Suspicious));
}

TEST_CASE("Generic: CitationSearchQuery for a different part stays flagged", "[generic][citation-search]") {
    json p = edac_connector();
    edac_search(p) = "https://edac.net/search?terms=345-005-500-102";
    CHECK(has(V.validate(p), "GEN_CITATION_SEARCH_QUERY", Severity::Suspicious));
    // a prefix of the part number is a different query, not the exact part
    edac_search(p) = "https://edac.net/search?terms=345-005-500";
    CHECK(has(V.validate(p), "GEN_CITATION_SEARCH_QUERY", Severity::Suspicious));
    // a second parameter makes it a filtered search, not the exact-part listing
    edac_search(p) = "https://edac.net/search?terms=345-005-500-101&series=345";
    CHECK(has(V.validate(p), "GEN_CITATION_SEARCH_QUERY", Severity::Suspicious));
}

TEST_CASE("Generic: CitationSearchQuery without a per-part datasheetUrl stays flagged", "[generic][citation-search]") {
    json missing = edac_connector();
    edac_mi(missing).erase("datasheetUrl");
    CHECK(has(V.validate(missing), "GEN_CITATION_SEARCH_QUERY", Severity::Suspicious));

    json series_pdf = edac_connector();   // a series document does not name the part
    edac_mi(series_pdf)["datasheetUrl"] = "https://files.edac.net/edac/content/345/345%20Series.PDF";
    CHECK(has(V.validate(series_pdf), "GEN_CITATION_SEARCH_QUERY", Severity::Suspicious));

    json sibling = edac_connector();      // names a longer sibling code, not this part
    edac_mi(sibling)["datasheetUrl"] =
        "https://files.edac.net/edac/content/345/345-005-500-1012%20-%20EDAC%20Card%20Edge%20Connector.PDF";
    CHECK(has(V.validate(sibling), "GEN_CITATION_SEARCH_QUERY", Severity::Suspicious));

    json folder_only = edac_connector();  // the part in a folder name, not the document's own name
    edac_mi(folder_only)["datasheetUrl"] = "https://files.edac.net/edac/content/345-005-500-101/catalog.PDF";
    CHECK(has(V.validate(folder_only), "GEN_CITATION_SEARCH_QUERY", Severity::Suspicious));

    json search_ds = edac_connector();    // a search URL is never the per-part document
    edac_mi(search_ds)["datasheetUrl"] = "https://edac.net/search?terms=345-005-500-101";
    CHECK(has(V.validate(search_ds), "GEN_CITATION_SEARCH_QUERY", Severity::Suspicious));

    json no_pn = edac_connector();        // no typed part number to compare against
    edac_mi(no_pn)["datasheetInfo"]["part"].erase("partNumber");
    CHECK(has(V.validate(no_pn), "GEN_CITATION_SEARCH_QUERY", Severity::Suspicious));
}

// Alf, 2026-12-21: a search URL on the maker's own host (subdomains included,
// judged by the registrable-domain label) whose single query value is exactly one
// of the record's manufacturerInfo.orderableCodes[].code is not flagged, with no
// datasheetUrl condition. A partNumber query stays under the 2026-12-07 rule.
// Live shape: 29,346 Molex connectors citing Molex's data API
// search.molex.com/api/search/productdetails?q=<SAP code> for orderableCodes.
namespace {
json molex_connector() {
    return json::parse(R"json({"connector": {"manufacturerInfo": {
      "name": "Molex", "reference": "459851412",
      "datasheetUrl": "https://www.molex.com/content/dam/molex/molex-dot-com/products/automated/en-us/salesdrawingpdf/459/45985/459851412_sd.pdf",
      "orderableCodes": [{"code": "0459851412"}],
      "datasheetInfo": {"part": {"partNumber": "459851412", "series": "EXTreme LPHPower"},
        "mechanical": {"positions": 22},
        "provenance": [
          {"source": "manufacturerParametric", "sourceName": "Molex product catalogue (part detail)",
           "sourceUrl": "https://www.molex.com/en-us/products/part-detail/459851412",
           "retrievedDate": "2026-10-17", "fields": ["part.partNumber"],
           "verification": "valuesReadFromSource"},
          {"source": "manufacturerParametric",
           "sourceName": "Molex product data (search.molex.com productdetails)",
           "sourceUrl": "https://search.molex.com/api/search/productdetails?q=0459851412",
           "retrievedDate": "2026-10-17", "fields": ["manufacturerInfo.orderableCodes"],
           "verification": "partNamed"}]}}}})json");
}
json& molex_mi(json& p) { return p["connector"]["manufacturerInfo"]; }
json& molex_search(json& p) { return molex_mi(p)["datasheetInfo"]["provenance"][1]["sourceUrl"]; }
}  // namespace

TEST_CASE("Generic: CitationSearchQuery maker API record for an orderable code is quiet", "[generic][citation-search]") {
    json p = molex_connector();
    CHECK(!has(V.validate(p), "GEN_CITATION_SEARCH_QUERY", Severity::Suspicious));
    // no datasheetUrl condition applies to the orderable-code exemption
    molex_mi(p).erase("datasheetUrl");
    CHECK(!has(V.validate(p), "GEN_CITATION_SEARCH_QUERY", Severity::Suspicious));
}

TEST_CASE("Generic: CitationSearchQuery maker subdomain partNumber query without a per-part datasheetUrl stays flagged", "[generic][citation-search]") {
    json p = molex_connector();
    molex_mi(p).erase("datasheetUrl");
    molex_search(p) = "https://search.molex.com/api/search/productdetails?q=459851412";
    CHECK(has(V.validate(p), "GEN_CITATION_SEARCH_QUERY", Severity::Suspicious));
}

TEST_CASE("Generic: CitationSearchQuery maker API query for a different code stays flagged", "[generic][citation-search]") {
    json p = molex_connector();
    molex_search(p) = "https://search.molex.com/api/search/productdetails?q=0459851413";
    CHECK(has(V.validate(p), "GEN_CITATION_SEARCH_QUERY", Severity::Suspicious));
    // a prefix of the code is a different query
    molex_search(p) = "https://search.molex.com/api/search/productdetails?q=045985141";
    CHECK(has(V.validate(p), "GEN_CITATION_SEARCH_QUERY", Severity::Suspicious));
}

TEST_CASE("Generic: CitationSearchQuery third-party host for an orderable code stays flagged", "[generic][citation-search]") {
    json p = molex_connector();
    molex_search(p) = "https://datasheetpdf.com/search?q=0459851412";
    CHECK(has(V.validate(p), "GEN_CITATION_SEARCH_QUERY", Severity::Suspicious));
    // the maker's name as a SUBDOMAIN of someone else's domain is not the maker's host
    molex_search(p) = "https://molex.datasheetpdf.com/search?q=0459851412";
    CHECK(has(V.validate(p), "GEN_CITATION_SEARCH_QUERY", Severity::Suspicious));
    // another maker's search page stays flagged
    molex_search(p) = "https://search.amphenol.com/search?q=0459851412";
    CHECK(has(V.validate(p), "GEN_CITATION_SEARCH_QUERY", Severity::Suspicious));
}

TEST_CASE("Generic: CitationSearchQuery two-parameter maker API query stays flagged", "[generic][citation-search]") {
    json p = molex_connector();
    molex_search(p) = "https://search.molex.com/api/search/productdetails?q=0459851412&lang=en";
    CHECK(has(V.validate(p), "GEN_CITATION_SEARCH_QUERY", Severity::Suspicious));
}

// ABT #1014/#1011-class letter-suffix cohort: a part-number stem + a run of
// trailing letters, byte-identical on EVERY member of the family, forming a
// contiguous alphabet run that includes 'I' or 'O'. Real specimen shape: onsemi
// FFSP2012B..T (19 rows, all cloned from one spec) vs. the real FFSP2012A
// sibling.
namespace {
json letter_suffix_diode(const std::string& ref) {
    json p = json::parse(R"json({"semiconductor": {"diode": {"manufacturerInfo": {
      "name": "onsemi",
      "datasheetInfo": {"part": {"technology": "SiC"},
      "electrical": {"reverseVoltage": 1200, "forwardVoltage": 1.45,
                     "junctionCapacitanceVr": 5}}}}}})json");
    auto& mi = p["semiconductor"]["diode"]["manufacturerInfo"];
    mi["reference"] = ref;
    mi["datasheetUrl"] = "https://datasheetpdf.com/search?q=" + ref;
    return p;
}
}  // namespace

TEST_CASE("Corpus: LetterSuffixCloneDetected", "[corpus]") {
    std::vector<json> recs;
    // G..K: contiguous, includes 'I'.
    for (char c : {'G', 'H', 'I', 'J', 'K'}) recs.push_back(letter_suffix_diode("FFSP2012" + std::string(1, c)));
    auto f = validate_corpus(recs);
    CHECK(f.size() == recs.size());
    for (auto& c : f) {
        CHECK(c.code == "GEN_COHORT_LETTER_SUFFIX");
        CHECK(c.severity == Severity::Suspicious);
    }
}

TEST_CASE("Corpus: LetterSuffixNotClonedNotFlagged", "[corpus]") {
    // Real vendor letter grades legitimately differ electrically -- vary one field.
    std::vector<json> recs;
    double vf = 1.0;
    for (char c : {'G', 'H', 'I', 'J', 'K'}) {
        json r = letter_suffix_diode("FFSP2012" + std::string(1, c));
        r["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"]["electrical"]
         ["forwardVoltage"] = vf;
        vf += 0.01;
        recs.push_back(r);
    }
    CHECK(validate_corpus(recs).empty());
}

TEST_CASE("Corpus: LetterSuffixNonContiguousRunNotFlagged", "[corpus]") {
    // Vishay PLZ10A..D: real, byte-identical Zener tolerance-grade cohort -- but
    // A..D never reaches 'I' or 'O', so it must NOT be flagged regardless of
    // citation shape (this is the live TLZ39A..G-class trap this check exists to
    // avoid).
    std::vector<json> recs;
    for (char c : {'A', 'B', 'C', 'D'}) {
        json r = letter_suffix_diode("PLZ10" + std::string(1, c));
        r["semiconductor"]["diode"]["manufacturerInfo"].erase("datasheetUrl");
        recs.push_back(r);
    }
    CHECK(validate_corpus(recs).empty());
}

// ABT (adversarial review, 2026-09-04): the false positive that mattered most --
// KEMET T222A105K020+{CS,BS,PS,SS} (real packaging-code cohort, 4,315 rows total
// across the catalogue) is byte-identical AND, unlike the fixture above, DOES
// carry a real manufacturer citation (yageogroup.com), so this pins the
// realistic case rather than one with the citation erased. The varying
// character (C/B/P/S) is non-contiguous, so this must not fire.
TEST_CASE("Corpus: LetterSuffixTwoLetterArbitraryCodeNotFlagged", "[corpus]") {
    std::vector<json> recs;
    for (const char* suffix : {"CS", "BS", "PS", "SS"}) {
        json r = letter_suffix_diode(std::string("T222A105K020") + suffix);
        r["semiconductor"]["diode"]["manufacturerInfo"]["datasheetUrl"] =
            "https://yageogroup.com/content/datasheet/asset/file/KEM_T2033_T222_AXIAL";
        recs.push_back(r);
    }
    CHECK(validate_corpus(recs).empty());
}

// ABT (adversarial review, 2026-09-04): the check was screening the rows that
// happen to have data, not the family -- a real cohort where one sibling has no
// electrical data yet must not be judged on the remaining subset.
TEST_CASE("Corpus: LetterSuffixPartialFamilyCoverageNotFlagged", "[corpus]") {
    std::vector<json> recs;
    for (char c : {'G', 'H', 'I', 'J', 'K'}) recs.push_back(letter_suffix_diode("FFSP2012" + std::string(1, c)));
    // A 6th sibling, same stem, contiguous letter -- but not yet sourced.
    json unsourced = json::parse(R"json({"semiconductor": {"diode": {"manufacturerInfo": {
      "name": "onsemi", "reference": "FFSP2012L"}}}})json");
    recs.push_back(unsourced);
    CHECK(validate_corpus(recs).empty());
}

// ABT #560 shape: onResistance*continuousDrainCurrent EXACTLY one constant per
// voltage class. Real specimen: ROHM SCT60125AL/SCT60xxxAL cohort, Ron*Id=0.75
// ohm*A across every 650 V member.
TEST_CASE("Corpus: MosfetRonIdcCollapseDetected", "[corpus]") {
    std::vector<json> recs;
    double ron = 0.1;
    for (int i = 0; i < 8; ++i) {
        json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
          "name": "ROHM", "datasheetInfo": {"electrical": {"drainSourceVoltage": 650}}}}}})json");
        auto& elec = p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
        elec["onResistance"] = ron;
        elec["continuousDrainCurrent"] = 0.75 / ron;  // constant product 0.75 ohm*A
        p["semiconductor"]["mosfet"]["manufacturerInfo"]["reference"] = "SCT" + std::to_string(i);
        recs.push_back(p);
        ron += 0.05;
    }
    auto f = validate_corpus(recs);
    CHECK(f.size() == recs.size());
    for (auto& c : f) {
        CHECK(c.code == "MOS_RON_IDC_COLLAPSE");
        CHECK(c.severity == Severity::Suspicious);
    }
}

// ABT (adversarial review, 2026-09-04): the check fired for the wrong reason on
// every live hit at the time -- distinctRon=1 AND distinctIdc=1, i.e. a
// duplicate-row / same-die-many-references artifact, not a derived quantity
// collapsing while its operands vary. The failure mode never tested: package
// variants of ONE real die (TO-220/D2PAK/TO-263 listings of the same part)
// legitimately share identical Ron AND Idc too -- this must NOT fire.
TEST_CASE("Corpus: MosfetRonIdcDuplicateDieNotFlagged", "[corpus]") {
    std::vector<json> recs;
    const char* packages[] = {"TO-220", "D2PAK", "TO-263", "TO-220F",
                              "TO-220-A", "D2PAK-B", "TO-263-C", "TO-220-D"};
    for (const char* pkg : packages) {
        json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
          "name": "Infineon", "datasheetInfo": {"electrical": {"drainSourceVoltage": 650}}}}}})json");
        auto& elec = p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
        elec["onResistance"] = 0.18;             // SAME die every time
        elec["continuousDrainCurrent"] = 20.0;   // SAME die every time
        p["semiconductor"]["mosfet"]["manufacturerInfo"]["reference"] = std::string("IPP60R180") + pkg;
        recs.push_back(p);
    }
    auto f = validate_corpus(recs);
    CHECK(!std::any_of(f.begin(), f.end(),
                       [](const CorpusFinding& c) { return c.code == "MOS_RON_IDC_COLLAPSE"; }));
}

// ABT (adversarial review, 2026-09-04): continuousDrainCurrent is signed on
// P-channel parts. A guard on the raw sign (*idc <= 0) silently drops those 746
// live records (~8% of the catalogue) from ever being screened; this pins that a
// negative-Idc cohort collapses on magnitude just like a positive one.
TEST_CASE("Corpus: MosfetRonIdcCollapsePChannelNegativeCurrentDetected", "[corpus]") {
    std::vector<json> recs;
    double ron = 0.1;
    for (int i = 0; i < 8; ++i) {
        json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
          "name": "Vishay", "datasheetInfo": {"electrical": {"drainSourceVoltage": -30}}}}}})json");
        auto& elec = p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
        elec["onResistance"] = ron;
        elec["continuousDrainCurrent"] = -0.75 / ron;  // P-channel: negative, magnitude 0.75/ron
        p["semiconductor"]["mosfet"]["manufacturerInfo"]["reference"] = "SIP" + std::to_string(i);
        recs.push_back(p);
        ron += 0.05;
    }
    auto f = validate_corpus(recs);
    CHECK(f.size() == recs.size());
    for (auto& c : f) CHECK(c.code == "MOS_RON_IDC_COLLAPSE");
}

// ABT (adversarial review, 2026-09-04): two mutations kept the OLD suite green --
// relaxing "every member in ONE bucket" to two buckets, and relaxing the 100%
// bar to a 60% majority -- because the only negative fixture (GaN Systems, 56%)
// sits below even that relaxed bar. This fixture sits at 95% (19/20), well above
// any "majority" bar, and must still NOT fire: pins that the rule is 100% or
// nothing, not a threshold.
TEST_CASE("Corpus: MosfetRonIdcNinetyFivePercentCollapseNotFlagged", "[corpus]") {
    std::vector<json> recs;
    double ron = 0.1;
    for (int i = 0; i < 19; ++i) {
        json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
          "name": "ROHM", "datasheetInfo": {"electrical": {"drainSourceVoltage": 650}}}}}})json");
        auto& elec = p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
        elec["onResistance"] = ron;
        elec["continuousDrainCurrent"] = 0.75 / ron;  // 19 of 20 share product 0.75
        p["semiconductor"]["mosfet"]["manufacturerInfo"]["reference"] = "SCT95_" + std::to_string(i);
        recs.push_back(p);
        ron += 0.03;
    }
    // The 20th member: same voltage class, a genuinely different product.
    json odd = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
      "name": "ROHM", "reference": "SCT95_ODD",
      "datasheetInfo": {"electrical": {"drainSourceVoltage": 650, "onResistance": 1.0,
                                       "continuousDrainCurrent": 0.80}}}}}})json");
    recs.push_back(odd);
    auto f = validate_corpus(recs);
    CHECK(!std::any_of(f.begin(), f.end(),
                       [](const CorpusFinding& c) { return c.code == "MOS_RON_IDC_COLLAPSE"; }));
}

TEST_CASE("Corpus: MosfetRonIdcRealSpreadNotFlagged", "[corpus]") {
    // GaN Systems' real 650 V die-sharing family: several members DO hit the
    // family's design constant (1.5 ohm*A) but not ALL of them -- a real spread
    // (1.35-1.8 ohm*A) sits alongside the repeats. Requiring 100% collapse, not a
    // majority, is what keeps this cohort clear.
    struct { double ron, idc; } dice[] = {
        {0.1, 15}, {0.067, 22.5}, {0.05, 30}, {0.025, 60}, {0.15, 11},
        {0.05, 30}, {0.067, 22.5}, {0.05, 30}, {0.05, 30}, {0.025, 60},
        {0.15, 12}, {0.2, 7.5}, {0.4, 3.5}, {0.2, 8}, {0.3, 4.5}, {0.6, 2.5},
    };
    std::vector<json> recs;
    int i = 0;
    for (auto& d : dice) {
        json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
          "name": "GaN Systems", "datasheetInfo": {"electrical": {"drainSourceVoltage": 650}}}}}})json");
        auto& elec = p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
        elec["onResistance"] = d.ron;
        elec["continuousDrainCurrent"] = d.idc;
        p["semiconductor"]["mosfet"]["manufacturerInfo"]["reference"] = "GS" + std::to_string(i++);
        recs.push_back(p);
    }
    auto f = validate_corpus(recs);
    CHECK(!std::any_of(f.begin(), f.end(),
                       [](const CorpusFinding& c) { return c.code == "MOS_RON_IDC_COLLAPSE"; }));
}

// ABT #390/#391-class ESR clamp: esr*capacitance EXACTLY one constant across a
// cohort because esr was generated as min(DF/(2*pi*f*C), a ceiling), not measured.
TEST_CASE("Corpus: CapacitorEsrCapacitanceCollapseDetected", "[corpus]") {
    std::vector<json> recs;
    double cap = 1e-9;
    for (int i = 0; i < 8; ++i) {
        json p = json::parse(R"json({"capacitor": {"manufacturerInfo": {"name": "TDK",
          "datasheetInfo": {"part": {"technology": "ceramic-class-2"},
                            "electrical": {}}}}})json");
        auto& elec = p["capacitor"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
        elec["capacitance"] = cap;
        elec["esr"] = 1.0e-6 / cap;  // constant esr*C product = 1e-6
        p["capacitor"]["manufacturerInfo"]["reference"] = "C" + std::to_string(i);
        recs.push_back(p);
        cap *= 2.0;
    }
    auto f = validate_corpus(recs);
    CHECK(f.size() == recs.size());
    for (auto& c : f) CHECK(c.code == "CAP_ESR_CAPACITANCE_COLLAPSE");
}

// ABT (adversarial review, 2026-09-04): the real KEMET T495D107M010ATE0..49 hit
// has NO manufacturerInfo.reference at all (only datasheetInfo.part.partNumber)
// -- unlike letter_suffix_screen, this rule had no empty-ref guard, so its only
// live findings were unactionable by part number. describe() now falls back to
// partNumber; this pins that the CorpusFinding.reference is populated from it,
// not left blank.
TEST_CASE("Corpus: CapacitorEsrCapacitanceCollapseUsesPartNumberFallback", "[corpus]") {
    std::vector<json> recs;
    double cap = 1e-9;
    for (int i = 0; i < 8; ++i) {
        json p = json::parse(R"json({"capacitor": {"manufacturerInfo": {"name": "KEMET",
          "datasheetInfo": {"part": {"technology": "aluminum-electrolytic-wet"},
                            "electrical": {}}}}})json");
        auto& elec = p["capacitor"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
        elec["capacitance"] = cap;
        elec["esr"] = 1.0e-6 / cap;
        p["capacitor"]["manufacturerInfo"]["datasheetInfo"]["part"]["partNumber"] =
            "T495D107M010ATE" + std::to_string(i);
        recs.push_back(p);
        cap *= 2.0;
    }
    auto f = validate_corpus(recs);
    CHECK(f.size() == recs.size());
    for (auto& c : f) CHECK(c.reference.rfind("T495D107M010ATE", 0) == 0);  // not empty/blank
}

TEST_CASE("Corpus: CapacitorEsrCapacitanceRealSpreadNotFlagged", "[corpus]") {
    std::vector<json> recs;
    double cap = 1e-9;
    double esr = 0.5;
    for (int i = 0; i < 8; ++i) {
        json p = json::parse(R"json({"capacitor": {"manufacturerInfo": {"name": "TDK",
          "datasheetInfo": {"part": {"technology": "ceramic-class-2"},
                            "electrical": {}}}}})json");
        auto& elec = p["capacitor"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
        elec["capacitance"] = cap;
        elec["esr"] = esr;  // independently varying, no shared product
        p["capacitor"]["manufacturerInfo"]["reference"] = "C" + std::to_string(i);
        recs.push_back(p);
        cap *= 2.0;
        esr *= 0.7;
    }
    auto f = validate_corpus(recs);
    CHECK(!std::any_of(f.begin(), f.end(), [](const CorpusFinding& c) {
        return c.code == "CAP_ESR_CAPACITANCE_COLLAPSE";
    }));
}

TEST_CASE("Framework: UnknownDiscriminatorThrows", "[framework]") {
    CHECK_THROWS_AS(V.validate(json::parse(R"json({"widget": {}})json")), std::invalid_argument);
}

TEST_CASE("Framework: MalformedScalarThrows", "[framework]") {
    json p = json::parse(R"json({"resistor": {"manufacturerInfo": {"reference": "X",
      "datasheetInfo": {"electrical": {"resistance": "not-a-number"}}}}})json");
    CHECK_THROWS_AS(V.validate(p), MalformedField);
}

TEST_CASE("Framework: CheckCodesNonEmpty", "[framework]") {
    CHECK(PartValidator::check_codes().size() > 20);
}

// ABT #549: check_codes()/circuit_check_codes() are generated at build time
// (tools/gen_check_codes.py, wired into CMakeLists.txt) from the emit() call
// sites, instead of being hand-typed literals -- a hand-typed list had already
// drifted from the real emitting sites twice (GEN_PACKAGE_ENVELOPE,
// GEN_FABRICATED_MPN) and a third addition (DIO_LEAKAGE_VS_IF) was mid-flight
// when the drift was found. This test independently re-invokes the SAME
// generator at TEST time and asserts its output still equals the compiled-in
// inventory, so a stale generated .inc (the custom command didn't re-run, or
// someone hand-edited the .inc) fails the suite instead of only drifting the
// documentation again silently.
namespace {
std::string run_capture(const std::string& cmd) {
    std::string out;
    FILE* pipe = popen(cmd.c_str(), "r");
    REQUIRE(pipe != nullptr);
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), pipe)) > 0) out.append(buf, n);
    int rc = pclose(pipe);
    INFO("command: " << cmd);
    INFO("output: " << out);
    REQUIRE(rc == 0);
    return out;
}

std::set<std::string> lines_to_set(const std::string& text) {
    std::set<std::string> out;
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (!line.empty()) out.insert(line);
    }
    return out;
}

std::set<std::string> as_set(const std::vector<std::string>& v) {
    return std::set<std::string>(v.begin(), v.end());
}
}  // namespace

TEST_CASE("Framework: check_codes matches emit() call sites", "[framework]") {
    const std::string script = TAS_VALIDATOR_GEN_SCRIPT;
    const std::string src_dir = TAS_VALIDATOR_SRC_DIR;

    SECTION("PartValidator::check_codes()") {
        std::string cmd = "python3 \"" + script + "\" --src-dir \"" + src_dir +
                           "\" --exclude circuits.cpp --aggregate push_back:1";
        std::set<std::string> derived = lines_to_set(run_capture(cmd));
        std::set<std::string> compiled = as_set(PartValidator::check_codes());
        INFO("derived-but-not-compiled (a real check the inventory is missing): "
             << [&] { std::ostringstream o; for (auto& c : derived)
                          if (!compiled.count(c)) o << c << ' ';
                       return o.str(); }());
        INFO("compiled-but-not-derived (a dead entry, or the scraper missed a shape): "
             << [&] { std::ostringstream o; for (auto& c : compiled)
                          if (!derived.count(c)) o << c << ' ';
                       return o.str(); }());
        CHECK(derived == compiled);
    }

    SECTION("circuit_check_codes()") {
        std::string cmd = "python3 \"" + script + "\" --src-dir \"" + src_dir +
                           "\" --file circuits.cpp";
        std::set<std::string> derived = lines_to_set(run_capture(cmd));
        std::set<std::string> compiled = as_set(circuit_check_codes());
        CHECK(derived == compiled);
    }
}

// ABT #397: several out-of-source build-* directories all configure against
// this SAME validator/src, and nothing stopped a consumer from importing a
// .so that was hours stale relative to the tree (a real ABT #552 false
// investigation, and the actual bug that broke #549's own validate_circuit()
// rollout the same day). tas::build_fingerprint() bakes a content hash of
// validator/src + validator/include into the compiled module at build time
// (tools/gen_build_fingerprint.py, wired into CMakeLists.txt); this test
// independently re-invokes the SAME script at TEST time against the same
// tree the binary was just built from and asserts the two hashes agree --
// catching a custom command that silently didn't re-run, or a hand-edited
// generated header, the same way the check_codes guard above does.
TEST_CASE("Framework: build_fingerprint matches on-disk source", "[framework]") {
    const std::string script = TAS_VALIDATOR_FINGERPRINT_SCRIPT;
    const std::string root_dir = TAS_VALIDATOR_ROOT_DIR;
    std::string cmd = "python3 \"" + script + "\" --validator-dir \"" + root_dir + "\" --print";
    std::string fresh = run_capture(cmd);
    while (!fresh.empty() && (fresh.back() == '\n' || fresh.back() == '\r')) fresh.pop_back();
    std::string compiled = build_fingerprint();
    INFO("compiled-in fingerprint: " << compiled);
    INFO("freshly recomputed:      " << fresh);
    CHECK(compiled == fresh);
    CHECK(compiled.size() == 64);  // sha256 hex
}

// ---- Thermistors (THERM_*) -------------------------------------------------
namespace {
// A real-shaped NTC (Vishay NTCLE100E3, 10 kOhm, B25/85 = 3977 K).
json good_thermistor() {
    return json::parse(R"json({
      "thermistor": {"manufacturerInfo": {"name": "Vishay", "reference": "NTCLE100E3103",
        "datasheetInfo": {
          "part": {"technology": "ntc"},
          "electrical": {"resistanceAt25C": {"nominal": 10000.0}, "resistanceTolerance": 0.01,
                         "bConstant": 3977.0, "bConstantTemperatures": [25, 85],
                         "dissipationConstant": 0.007, "thermalTimeConstant": 15.0},
          "thermal": {"operatingTemperature": {"minimum": -55, "maximum": 125}},
          "provenance": [{"source": "manufacturerDatasheet"}]}}}})json");
}
}  // namespace

TEST_CASE("Thermistor: good part passes", "[thermistor]") {
    Verdict v = V.validate(good_thermistor());
    CHECK(v.valid);
    CHECK(!has_code(v, "THERM_R25_RANGE"));
    CHECK(!has_code(v, "THERM_BETA_RANGE"));
    CHECK(!has_code(v, "THERM_HEAT_CAPACITY"));
}

TEST_CASE("Thermistor: R25 out of range impossible", "[thermistor]") {
    json p = good_thermistor();
    p["thermistor"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["resistanceAt25C"]["nominal"] = 1e9;
    Verdict v = V.validate(p);
    CHECK(has(v, "THERM_R25_RANGE", Severity::Impossible));
    CHECK(!v.valid);
}

TEST_CASE("Thermistor: negative R25 impossible", "[thermistor]") {
    json p = good_thermistor();
    p["thermistor"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["resistanceAt25C"]["nominal"] = -5.0;
    CHECK(has(V.validate(p), "THERM_POSITIVITY", Severity::Impossible));
}

TEST_CASE("Thermistor: beta out of range impossible", "[thermistor]") {
    json p = good_thermistor();
    p["thermistor"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["bConstant"] = 12000.0;
    CHECK(has(V.validate(p), "THERM_BETA_RANGE", Severity::Impossible));
}

TEST_CASE("Thermistor: percent-as-fraction tolerance impossible", "[thermistor]") {
    json p = good_thermistor();
    p["thermistor"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["resistanceTolerance"] = 200.0;
    CHECK(has(V.validate(p), "THERM_TOLERANCE", Severity::Impossible));
}

namespace {
// A Murata PRF18-shaped PTC: no beta, 470 Ohm R25, tolerance set by the caller.
json ptc_with_tolerance(double tol) {
    json p = good_thermistor();
    auto& ds = p["thermistor"]["manufacturerInfo"]["datasheetInfo"];
    ds["part"]["technology"] = "ptc";
    ds["electrical"].erase("bConstant");
    ds["electrical"].erase("bConstantTemperatures");
    ds["electrical"]["resistanceAt25C"]["nominal"] = 470.0;
    ds["electrical"]["resistanceTolerance"] = tol;
    return p;
}
}  // namespace

// Murata prints +/-50 % R25 tolerance for the PRF18 PTCs (code Q), so exactly 0.5
// on a PTC is a real, loose grade -- SUSPICIOUS, not IMPOSSIBLE.
TEST_CASE("Thermistor: PTC at 50% tolerance is suspicious, not impossible", "[thermistor][therm_tol_ptc]") {
    Verdict v = V.validate(ptc_with_tolerance(0.5));
    CHECK(has(v, "THERM_TOLERANCE", Severity::Suspicious));
    CHECK(!has(v, "THERM_TOLERANCE", Severity::Impossible));
    CHECK(v.valid);
}

TEST_CASE("Thermistor: PTC beyond 50% tolerance is impossible", "[thermistor][therm_tol_ptc]") {
    Verdict v = V.validate(ptc_with_tolerance(0.6));
    CHECK(has(v, "THERM_TOLERANCE", Severity::Impossible));
    CHECK(!v.valid);
}

TEST_CASE("Thermistor: NTC at 50% tolerance stays impossible", "[thermistor][therm_tol_ptc]") {
    json p = good_thermistor();
    p["thermistor"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["resistanceTolerance"] = 0.5;
    Verdict v = V.validate(p);
    CHECK(has(v, "THERM_TOLERANCE", Severity::Impossible));
    CHECK(!v.valid);
}

TEST_CASE("Thermistor: PTC carrying a beta is suspicious", "[thermistor]") {
    json p = good_thermistor();
    p["thermistor"]["manufacturerInfo"]["datasheetInfo"]["part"]["technology"] = "ptc";
    CHECK(has(V.validate(p), "THERM_PTC_HAS_BETA", Severity::Suspicious));
}

TEST_CASE("Thermistor: excessive time constant impossible", "[thermistor]") {
    json p = good_thermistor();
    p["thermistor"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["thermalTimeConstant"] = 7200.0;
    CHECK(has(V.validate(p), "THERM_TIME_CONSTANT", Severity::Impossible));
}

TEST_CASE("Thermistor: implausible implied heat capacity suspicious", "[thermistor]") {
    json p = good_thermistor();
    auto& el = p["thermistor"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
    el["thermalTimeConstant"] = 100.0;
    el["dissipationConstant"] = 5.0;  // C_th = 500 J/K -> absurd for a bead
    CHECK(has(V.validate(p), "THERM_HEAT_CAPACITY", Severity::Suspicious));
}

TEST_CASE("Thermistor: operating temperature below absolute zero impossible", "[thermistor]") {
    json p = good_thermistor();
    p["thermistor"]["manufacturerInfo"]["datasheetInfo"]["thermal"]["operatingTemperature"]["minimum"] = -300.0;
    CHECK(has(V.validate(p), "THERM_ABS_ZERO", Severity::Impossible));
}

// ---- AAS analog ICs: wrapped-format dispatch + switch leakage --------------
TEST_CASE("AAS: PEAS-wrapped {analog:{...}} record dispatches to check_analog", "[analog]") {
    // TAS/data/analog_ics.ndjson stores the AAS subtype nested under `analog`.
    json p = json::parse(R"json({"analog": {"operationalAmplifier": {"manufacturerInfo": {
      "name": "TI", "reference": "OPAX", "datasheetInfo": {
        "part": {"partNumber": "OPAX"},
        "electrical": {"numberOfChannels": 1, "maximumSupplyVoltage": 36.0},
        "provenance": [{"source": "manufacturerDatasheet"}]}}}}})json");
    CHECK_NOTHROW(V.validate(p));           // must NOT throw "no known discriminator"
    Verdict v = V.validate(p);
    CHECK(v.valid);
}

// ---- AAS digitalIsolator: registered for the generic checks only ---------
// Toshiba DCL320C00 as the vendor pull stored it (2 forward / 0 reverse channels,
// 3 kVrms / 60 s barrier, -40..125 C). Schema-valid against AAS/digitalIsolator.json.
// Before digitalIsolator was registered, validate() threw "no known component
// discriminator" on every such row, so the gate could not judge it at all.
json good_digital_isolator() {
    return json::parse(R"json({"analog": {"digitalIsolator": {"manufacturerInfo": {
      "name": "Toshiba Electronic Devices & Storage", "reference": "DCL320C00",
      "datasheetInfo": {
        "part": {"partNumber": "DCL320C00"},
        "electrical": {"forwardChannels": 2, "reverseChannels": 0,
                       "isolation": {"withstandVoltageRms": 3000.0,
                                     "withstandVoltageDuration": 60.0}},
        "thermal": {"operatingTemperature": {"minimum": -40.0, "maximum": 125.0}},
        "provenance": [{"source": "manufacturerParametric"}]}}}}})json");
}

TEST_CASE("AAS: digitalIsolator is a known discriminator and gets the generic checks",
          "[analog][digitalIsolator]") {
    json p = good_digital_isolator();
    CHECK_NOTHROW(V.validate(p));  // must NOT throw "no known component discriminator"
    Verdict v = V.validate(p);
    CHECK(v.valid);
    CHECK(v.findings.empty());
    // Dispatched to check_analog under its own name, not as an unknown subtype.
    CHECK(std::find(v.skipped.begin(), v.skipped.end(),
                    "ANA_DIGITAL_ISOLATOR_NO_PHYSICS_RULES") != v.skipped.end());
    CHECK(std::find(v.skipped.begin(), v.skipped.end(), "ANA_UNKNOWN_SUBTYPE") ==
          v.skipped.end());
    // Bare (un-wrapped) AAS document shape is accepted too.
    json bare = {{"digitalIsolator", p["analog"]["digitalIsolator"]}};
    CHECK_NOTHROW(V.validate(bare));
}

TEST_CASE("AAS: digitalIsolator generic rules fire (temperature order, provenance)",
          "[analog][digitalIsolator]") {
    json p = good_digital_isolator();
    auto& ds = p["analog"]["digitalIsolator"]["manufacturerInfo"]["datasheetInfo"];
    ds["thermal"]["operatingTemperature"] = {{"minimum", 125.0}, {"maximum", -40.0}};
    Verdict v = V.validate(p);
    CHECK(has(v, "GEN_TEMP_ORDER", Severity::Impossible));
    CHECK(!v.valid);

    json q = good_digital_isolator();
    q["analog"]["digitalIsolator"]["manufacturerInfo"]["datasheetInfo"].erase("provenance");
    CHECK(has(V.validate(q), "GEN_PROVENANCE_MISSING", Severity::Suspicious));
}

TEST_CASE("AAS: digitalIsolator counts toward GEN_MULTI_DISCRIMINATOR", "[analog][digitalIsolator]") {
    // Bare AAS shape: the discriminator count looks at top-level keys.
    json p = {{"digitalIsolator", good_digital_isolator()["analog"]["digitalIsolator"]},
              {"operationalAmplifier", json::object()}};
    CHECK(has(V.validate(p), "GEN_MULTI_DISCRIMINATOR", Severity::Impossible));
}

// ---- AAS digitalPotentiometer / currentSensor: generic checks only ---------
// Same registration as digitalIsolator above. TAS/data holds no row of either
// family yet, so the fixtures are minimal records written from the vendor
// datasheets; both validate against AAS/AAS.json (digitalPotentiometer.json /
// currentSensor.json). Before these discriminators were registered, validate()
// threw "no known component discriminator" on every such record.
//
// Microchip MCP4131-103E/P (datasheet DS22060, MCP413X/415X/423X/425X,
// https://ww1.microchip.com/downloads/en/DeviceDoc/22060b.pdf): single 7-bit
// potentiometer, 129 wiper positions, R_AB 10 kOhm +/-20 %, SPI, volatile wiper
// that resets to mid-scale at power-on, E temperature grade -40..125 C.
json good_digital_potentiometer() {
    return json::parse(R"json({"analog": {"digitalPotentiometer": {"manufacturerInfo": {
      "name": "Microchip Technology", "reference": "MCP4131-103E/P",
      "datasheetInfo": {
        "part": {"partNumber": "MCP4131-103E/P"},
        "electrical": {"numberOfChannels": 1, "configuration": "potentiometer",
                       "numberOfPositions": 129,
                       "totalResistance": {"nominal": 10000.0, "minimum": 8000.0,
                                           "maximum": 12000.0},
                       "digitalInterface": ["SPI"],
                       "memory": {"type": "volatile", "powerOnPosition": 0.5}},
        "thermal": {"operatingTemperature": {"minimum": -40.0, "maximum": 125.0}},
        "provenance": [{"source": "manufacturerDatasheet"}]}}}}})json");
}

// Allegro ACS712ELCTR-20A-T (ACS712 datasheet,
// https://www.allegromicro.com/-/media/files/datasheets/acs712-datasheet.ashx):
// open-loop Hall sensor, +/-20 A, 100 mV/A, 2.1 kVrms isolation, E grade -40..85 C.
json good_current_sensor() {
    return json::parse(R"json({"analog": {"currentSensor": {"manufacturerInfo": {
      "name": "Allegro MicroSystems", "reference": "ACS712ELCTR-20A-T",
      "datasheetInfo": {
        "part": {"partNumber": "ACS712ELCTR-20A-T"},
        "electrical": {"numberOfChannels": 1, "sensingElement": "hall",
                       "loopType": "openLoop",
                       "measuringRange": {"minimum": -20.0, "maximum": 20.0},
                       "output": {"type": "analogVoltage", "sensitivity": 0.1},
                       "isolation": {"withstandVoltageRms": 2100.0}},
        "thermal": {"operatingTemperature": {"minimum": -40.0, "maximum": 85.0}},
        "provenance": [{"source": "manufacturerDatasheet"}]}}}}})json");
}

// TI SN74LVC1G17DCKR (SCES351Y, https://www.ti.com/lit/ds/symlink/sn74lvc1g17.pdf): single
// Schmitt-trigger buffer, V_CC 1.65..5.5 V, -40..125 C free air. Schema-valid against
// AAS/logicGate.json (the family landed 2026-12-05).
json good_logic_gate() {
    return json::parse(R"json({"analog": {"logicGate": {"manufacturerInfo": {
      "name": "Texas Instruments", "reference": "SN74LVC1G17",
      "datasheetInfo": {
        "part": {"partNumber": "SN74LVC1G17DCKR"},
        "electrical": {"function": "buffer", "inputStage": "schmittTrigger",
                       "outputStage": "pushPull",
                       "supplyVoltage": {"minimum": 1.65, "maximum": 5.5}},
        "thermal": {"operatingTemperature": {"minimum": -40.0, "maximum": 125.0}},
        "provenance": [{"source": "manufacturerDatasheet"}]}}}}})json");
}

namespace {
struct NewAasKind {
    const char* disc;
    const char* skip_code;
    json (*make)();
};
const NewAasKind NEW_AAS_KINDS[] = {
    {"digitalPotentiometer", "ANA_DIGITAL_POTENTIOMETER_NO_PHYSICS_RULES",
     good_digital_potentiometer},
    {"currentSensor", "ANA_CURRENT_SENSOR_NO_PHYSICS_RULES", good_current_sensor},
    {"logicGate", "ANA_LOGIC_GATE_NO_PHYSICS_RULES", good_logic_gate},
};
}  // namespace

TEST_CASE("AAS: digitalPotentiometer, currentSensor and logicGate are known discriminators and "
          "get the generic checks",
          "[analog][digitalPotentiometer][currentSensor][logicGate]") {
    for (const auto& k : NEW_AAS_KINDS) {
        INFO(k.disc);
        json p = k.make();
        CHECK_NOTHROW(V.validate(p));  // must NOT throw "no known component discriminator"
        Verdict v = V.validate(p);
        CHECK(v.valid);
        CHECK(v.findings.empty());
        // Dispatched to check_analog under its own name, not as an unknown subtype.
        CHECK(std::find(v.skipped.begin(), v.skipped.end(), k.skip_code) != v.skipped.end());
        CHECK(std::find(v.skipped.begin(), v.skipped.end(), "ANA_UNKNOWN_SUBTYPE") ==
              v.skipped.end());
        // Bare (un-wrapped) AAS document shape is accepted too.
        json bare = {{k.disc, p["analog"][k.disc]}};
        CHECK_NOTHROW(V.validate(bare));
    }
}

TEST_CASE("AAS: digitalPotentiometer, currentSensor and logicGate generic rules fire "
          "(temperature order, provenance)",
          "[analog][digitalPotentiometer][currentSensor][logicGate]") {
    for (const auto& k : NEW_AAS_KINDS) {
        INFO(k.disc);
        json p = k.make();
        auto& ds = p["analog"][k.disc]["manufacturerInfo"]["datasheetInfo"];
        const double tmin = ds["thermal"]["operatingTemperature"]["minimum"];
        const double tmax = ds["thermal"]["operatingTemperature"]["maximum"];
        ds["thermal"]["operatingTemperature"] = {{"minimum", tmax}, {"maximum", tmin}};
        Verdict v = V.validate(p);
        CHECK(has(v, "GEN_TEMP_ORDER", Severity::Impossible));
        CHECK(!v.valid);

        json q = k.make();
        q["analog"][k.disc]["manufacturerInfo"]["datasheetInfo"].erase("provenance");
        CHECK(has(V.validate(q), "GEN_PROVENANCE_MISSING", Severity::Suspicious));
    }
}

TEST_CASE("AAS: digitalPotentiometer, currentSensor and logicGate count toward "
          "GEN_MULTI_DISCRIMINATOR",
          "[analog][digitalPotentiometer][currentSensor][logicGate]") {
    for (const auto& k : NEW_AAS_KINDS) {
        INFO(k.disc);
        // Bare AAS shape: the discriminator count looks at top-level keys.
        json p = {{k.disc, k.make()["analog"][k.disc]}, {"operationalAmplifier", json::object()}};
        CHECK(has(V.validate(p), "GEN_MULTI_DISCRIMINATOR", Severity::Impossible));
    }
}

// ---- AAS analogInputOutput: an ADC and DAC(s) in one package (AAS 5b48e90) ----
// AD7569JN: the analogInputOutput object of AAS/examples/ad7569-analog-io.json,
// unchanged, PEAS-wrapped as the catalogue stores an analog row. Its two halves are
// the adc and dac families' own electrical blocks, so check_analog() hands each to
// check_converter(), the function a standalone adc / dac record goes through; the
// cases below hold the two shapes against each other finding for finding.
// Before the family was registered validate() threw "no known component
// discriminator" on every such record.
// Revert check, both run: with the analogInputOutput branch of check_analog()
// removed, the six "[analogInputOutput]" cases about the halves, the part-level
// blocks, the two homes and the missing half go RED; with the family also taken
// out of the discriminator lists and compute_completeness(), all nine do. The
// unknown-family case ("[unknown-analog-family]") is GREEN in every state.
json good_analog_io() {
    return json::parse(R"json({
 "analog": {
  "analogInputOutput": {
   "manufacturerInfo": {
    "name": "Analog Devices",
    "reference": "AD7569JN",
    "description": "LC2MOS Complete, 8-Bit Analog I/O Systems",
    "datasheetUrl": "https://www.analog.com/media/en/technical-documentation/data-sheets/AD7569_7669.pdf",
    "datasheetInfo": {
     "part": {
      "partNumber": "AD7569JN",
      "series": "AD7569",
      "package": "24-Pin Plastic (N-24)"
     },
     "electrical": {
      "adc": {
       "resolution": 8,
       "architecture": "SAR",
       "sampleRate": 400000,
       "integralNonlinearity": 1,
       "differentialNonlinearity": 1,
       "dynamics": {
        "signalToNoiseRatio": 44,
        "measurementFrequency": 100000
       }
      },
      "dac": {
       "resolution": 8,
       "numberOfChannels": 1,
       "architecture": "r2r",
       "outputType": "voltageBuffered",
       "integralNonlinearity": 1,
       "differentialNonlinearity": 1,
       "guaranteedMonotonic": true,
       "dynamics": {
        "signalToNoiseRatio": 44,
        "measurementFrequency": 20000
       }
      },
      "referenceSource": "internal",
      "referenceVoltage": {
       "nominal": 1.25
      },
      "digitalInterface": [
       "parallel"
      ],
      "supply": {
       "minimumSupplyVoltage": 4.75,
       "dualSupply": true
      }
     },
     "thermal": {
      "operatingTemperature": {
       "minimum": 0,
       "maximum": 70
      },
      "storageTemperature": {
       "minimum": -65,
       "maximum": 150
      },
      "maximumPowerDissipation": 0.45
     },
     "provenance": [
      {
       "source": "manufacturerDatasheet",
       "sourceName": "Analog Devices datasheet AD7569/AD7669 Rev. B",
       "sourceUrl": "https://www.analog.com/media/en/technical-documentation/data-sheets/AD7569_7669.pdf",
       "retrievedDate": "2025-03-20",
       "fields": [
        "datasheetInfo.part",
        "datasheetInfo.electrical.adc.resolution",
        "datasheetInfo.electrical.adc.sampleRate",
        "datasheetInfo.electrical.adc.integralNonlinearity",
        "datasheetInfo.electrical.adc.differentialNonlinearity",
        "datasheetInfo.electrical.adc.dynamics",
        "datasheetInfo.electrical.dac.resolution",
        "datasheetInfo.electrical.dac.numberOfChannels",
        "datasheetInfo.electrical.dac.outputType",
        "datasheetInfo.electrical.dac.integralNonlinearity",
        "datasheetInfo.electrical.dac.differentialNonlinearity",
        "datasheetInfo.electrical.dac.guaranteedMonotonic",
        "datasheetInfo.electrical.dac.dynamics",
        "datasheetInfo.electrical.referenceSource",
        "datasheetInfo.electrical.referenceVoltage",
        "datasheetInfo.electrical.digitalInterface",
        "datasheetInfo.electrical.supply",
        "datasheetInfo.thermal",
        "manufacturerInfo.description"
       ],
       "verification": "valuesReadFromSource",
       "verificationDate": "2026-12-30",
       "verificationMethod": "J version column. Relative accuracy and differential nonlinearity +/-1 LSB max, both converters; SNR 44 dB min (ADC: 100 kHz input, DAC: 20 kHz output, 400 kHz sampling); V_DD 4.75 V min for specified performance with V_SS = 0 V; 450 mW any package to +75 C. Read from the Internet Archive capture of 2025-03-20 of the maker's PDF (archived copy): https://web.archive.org/web/20250320181715id_/https://www.analog.com/media/en/technical-documentation/data-sheets/AD7569_7669.pdf"
      },
      {
       "source": "manufacturerDatasheet",
       "sourceName": "Analog Devices datasheet AD7569/AD7669 Rev. B, pages 1 and 9",
       "sourceUrl": "https://www.analog.com/media/en/technical-documentation/data-sheets/AD7569_7669.pdf",
       "retrievedDate": "2025-03-20",
       "fields": [
        "datasheetInfo.electrical.adc.architecture",
        "datasheetInfo.electrical.dac.architecture"
       ],
       "verification": "valuesReadFromSource",
       "verificationDate": "2026-12-30",
       "verificationMethod": "Page 1 prints \"a high speed successive approximation ADC with 2 us conversion time\"; page 9 prints \"an 8-bit, voltage-mode, D/A converter that uses eight equally weighted current sources switched into an R-2R ladder network\". Read from the Internet Archive capture of 2025-03-20 of the maker's PDF (archived copy): https://web.archive.org/web/20250320181715id_/https://www.analog.com/media/en/technical-documentation/data-sheets/AD7569_7669.pdf"
      }
     ]
    }
   }
  }
 }
})json");
}

namespace {
json& aio_electrical(json& rec) {
    return rec["analog"]["analogInputOutput"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
}

// A standalone adc / dac record with the AD7569's identity, thermal block and
// provenance and `elec` as its electrical block: only the family differs.
json standalone_converter(const std::string& family, const json& elec) {
    json body = good_analog_io()["analog"]["analogInputOutput"];
    body["manufacturerInfo"]["datasheetInfo"]["electrical"] = elec;
    json inner = json::object();
    inner[family] = body;
    json rec = json::object();
    rec["analog"] = inner;
    return rec;
}

// What a consumer reads of the physics findings: (code, severity, value, threshold),
// sorted. The record-level GEN_* findings are left out; messages are for people.
using Fired = std::tuple<std::string, Severity, double, double>;
std::vector<Fired> fired(const Verdict& v) {
    std::vector<Fired> out;
    for (const auto& f : v.findings)
        if (f.code.rfind("GEN_", 0) != 0) out.emplace_back(f.code, f.severity, f.value, f.threshold);
    std::sort(out.begin(), out.end());
    return out;
}

std::size_t aio_count_code(const Verdict& v, const std::string& code) {
    return static_cast<std::size_t>(std::count_if(
        v.findings.begin(), v.findings.end(), [&](const Finding& f) { return f.code == code; }));
}

// The half of every finding with `code`, sorted (None < Adc < Dac). The half is
// read from Finding::half, the typed field; no case here reads it from the message.
std::vector<Half> aio_halves(const Verdict& v, const std::string& code) {
    std::vector<Half> out;
    for (const auto& f : v.findings)
        if (f.code == code) out.push_back(f.half);
    std::sort(out.begin(), out.end());
    return out;
}

// The same, narrowed to one severity.
std::vector<Half> aio_halves(const Verdict& v, const std::string& code, Severity sev) {
    std::vector<Half> out;
    for (const auto& f : v.findings)
        if (f.code == code && f.severity == sev) out.push_back(f.half);
    std::sort(out.begin(), out.end());
    return out;
}

// How many findings of the verdict carry `half`.
std::size_t aio_count_half(const Verdict& v, Half half) {
    return static_cast<std::size_t>(std::count_if(
        v.findings.begin(), v.findings.end(), [&](const Finding& f) { return f.half == half; }));
}

// The Half of a fixture's half key ("adc" | "dac", the key under electrical).
Half aio_half_of_key(const std::string& key) {
    if (key == "adc") return Half::Adc;
    if (key == "dac") return Half::Dac;
    throw std::logic_error("fixture names a half that is neither adc nor dac: " + key);
}

using Halves = std::vector<Half>;

// The keys AAS analogInputOutput.json stores once for the whole part, each with a
// value a sheet could print.
const std::vector<std::pair<std::string, json>>& aio_part_level_keys() {
    static const std::vector<std::pair<std::string, json>> K = {
        {"referenceSource", "internal"},
        {"referenceVoltage", json::parse(R"({"nominal": 1.25})")},
        {"digitalInterface", json::parse(R"(["parallel"])")},
        {"supply", json::parse(R"({"minimumSupplyVoltage": 4.75})")},
        {"digitalSupplyVoltage", 5.0},
        {"powerConsumption", 0.06},
    };
    return K;
}

// One violation of an EXISTING converter check, written into one half.
struct HalfViolation {
    const char* name;
    const char* half;   // "adc" | "dac": the half, and the standalone family it is held against
    const char* patch;  // merged into that half's electrical block
    const char* code;
    Severity severity;
};
const HalfViolation HALF_VIOLATIONS[] = {
    // the ADC half
    {"adc: 64-bit resolution", "adc", R"({"resolution": 64})", "CONV_RES", Severity::Impossible},
    {"adc: 36-bit resolution", "adc", R"({"resolution": 36})", "CONV_RES", Severity::Suspicious},
    {"adc: negative sample rate", "adc", R"({"sampleRate": -400000.0})", "CONV_RATE",
     Severity::Impossible},
    {"adc: 500 GSPS", "adc", R"({"sampleRate": 5.0e11})", "CONV_RATE", Severity::Suspicious},
    {"adc: SNR of 250 dB", "adc", R"({"dynamics": {"signalToNoiseRatio": 250.0}})", "CONV_SNR",
     Severity::Impossible},
    {"adc: zero channels", "adc", R"({"numberOfChannels": 0})", "ANA_CHANNELS",
     Severity::Impossible},
    {"adc: its own 50 V reference", "adc", R"({"referenceVoltage": {"nominal": 50.0}})",
     "CONV_VREF", Severity::Impossible},
    {"adc: its own rail, minimum above maximum", "adc",
     R"({"supply": {"minimumSupplyVoltage": 5.25, "maximumSupplyVoltage": 4.75}})", "ANA_SUPPLY",
     Severity::Impossible},
    // the DAC half
    {"dac: 0-bit resolution", "dac", R"({"resolution": 0})", "CONV_RES", Severity::Impossible},
    {"dac: zero update rate", "dac", R"({"updateRate": 0.0})", "CONV_RATE", Severity::Impossible},
    {"dac: 2 THz update rate", "dac", R"({"updateRate": 2.0e12})", "CONV_RATE",
     Severity::Impossible},
    {"dac: negative SNR", "dac", R"({"dynamics": {"signalToNoiseRatio": -3.0}})", "CONV_SNR",
     Severity::Impossible},
    {"dac: 100 channels", "dac", R"({"numberOfChannels": 100})", "ANA_CHANNELS",
     Severity::Suspicious},
    {"dac: its own 15 V reference", "dac", R"({"referenceVoltage": {"nominal": 15.0}})",
     "CONV_VREF", Severity::Suspicious},
    {"dac: its own 2 kV rail", "dac", R"({"supply": {"maximumSupplyVoltage": 2000.0}})",
     "ANA_SUPPLY", Severity::Impossible},
};

// The combined record with `v` written into its half. A key the example stores at
// part level moves into the half (the per-converter layout of an AD5590), so the
// record states it once.
json aio_with(const HalfViolation& v) {
    json rec = good_analog_io();
    json& el = aio_electrical(rec);
    const json patch = json::parse(v.patch);
    for (auto it = patch.begin(); it != patch.end(); ++it) el.erase(it.key());
    el[v.half].merge_patch(patch);
    return rec;
}
}  // namespace

TEST_CASE("AAS: analogInputOutput is a known family and the AD7569 example carries no finding",
          "[analog][analogInputOutput]") {
    json p = good_analog_io();
    CHECK_NOTHROW(V.validate(p));  // must NOT throw "no known component discriminator"
    Verdict v = V.validate(p);
    CHECK(v.valid);
    CHECK(std::none_of(v.findings.begin(), v.findings.end(),
                       [](const Finding& f) { return f.severity == Severity::Impossible; }));
    CHECK(v.findings.empty());
    CHECK(v.completeness == 1.0);
    // Dispatched to check_analog under its own name, not as an unknown subtype.
    CHECK(std::find(v.skipped.begin(), v.skipped.end(), "ANA_UNKNOWN_SUBTYPE") == v.skipped.end());
    // Bare (un-wrapped) AAS document shape is accepted too.
    json bare = {{"analogInputOutput", p["analog"]["analogInputOutput"]}};
    CHECK(V.validate(bare).findings.empty());
    CHECK(V.validate(bare).completeness == 1.0);
}

TEST_CASE("AAS: analogInputOutput halves fire the codes of the standalone adc and dac families",
          "[analog][analogInputOutput]") {
    // The clean halves are clean as standalone records too.
    json clean = good_analog_io();
    CHECK(fired(V.validate(standalone_converter("adc", aio_electrical(clean)["adc"]))).empty());
    CHECK(fired(V.validate(standalone_converter("dac", aio_electrical(clean)["dac"]))).empty());

    for (const auto& hv : HALF_VIOLATIONS) {
        INFO(hv.name);
        json combined = aio_with(hv);
        const Verdict vc = V.validate(combined);
        const Verdict va =
            V.validate(standalone_converter(hv.half, aio_electrical(combined)[hv.half]));
        // the standalone family fires the code ...
        CHECK(has(va, hv.code, hv.severity));
        // ... and so does the half, with the same severity, value and threshold,
        // once (not once per half), and nothing else.
        CHECK(has(vc, hv.code, hv.severity));
        CHECK(aio_count_code(vc, hv.code) == 1);
        CHECK(fired(vc) == fired(va));
        CHECK(vc.valid == va.valid);
        // The half's finding carries its half, and it is the only finding of the
        // record that carries one; the standalone record's findings carry none.
        const Half want = aio_half_of_key(hv.half);
        const Half other = want == Half::Adc ? Half::Dac : Half::Adc;
        CHECK(aio_halves(vc, hv.code) == Halves{want});
        CHECK(aio_count_half(vc, want) == 1);
        CHECK(aio_count_half(vc, other) == 0);
        CHECK(aio_halves(va, hv.code) == Halves{Half::None});
        CHECK(aio_count_half(va, Half::None) == va.findings.size());
    }
}

TEST_CASE("AAS: analogInputOutput judges each half on its own block",
          "[analog][analogInputOutput]") {
    // The same violation in both halves fires once per half ...
    json both = good_analog_io();
    aio_electrical(both)["adc"]["resolution"] = 64;
    aio_electrical(both)["dac"]["resolution"] = 64;
    CHECK(aio_count_code(V.validate(both), "CONV_RES") == 2);
    CHECK(aio_halves(V.validate(both), "CONV_RES") == Halves{Half::Adc, Half::Dac});
    // ... a rate each half names differently is read from its own half ...
    json rates = good_analog_io();
    aio_electrical(rates)["adc"]["sampleRate"] = 5.0e11;   // suspicious
    aio_electrical(rates)["dac"]["updateRate"] = 2.0e12;   // impossible
    const Verdict vr = V.validate(rates);
    CHECK(aio_count_code(vr, "CONV_RATE") == 2);
    CHECK(has(vr, "CONV_RATE", Severity::Suspicious));
    CHECK(has(vr, "CONV_RATE", Severity::Impossible));
    CHECK(aio_halves(vr, "CONV_RATE", Severity::Suspicious) == Halves{Half::Adc});
    CHECK(aio_halves(vr, "CONV_RATE", Severity::Impossible) == Halves{Half::Dac});
    // ... and a clean half stays quiet beside a bad one.
    json one = good_analog_io();
    aio_electrical(one)["dac"]["numberOfChannels"] = 0;
    CHECK(aio_count_code(V.validate(one), "ANA_CHANNELS") == 1);
    CHECK(aio_halves(V.validate(one), "ANA_CHANNELS") == Halves{Half::Dac});
    CHECK(aio_count_half(V.validate(one), Half::Adc) == 0);
}

TEST_CASE("AAS: analogInputOutput part-level supply and reference get the converter rules",
          "[analog][analogInputOutput]") {
    // A rail or reference the sheet prints once for the part is judged once, by the
    // rule a standalone converter's own supply / reference gets.
    const json bad_supply =
        json::parse(R"({"minimumSupplyVoltage": 5.25, "maximumSupplyVoltage": 4.75})");
    const json bad_ref = json::parse(R"({"nominal": 50.0})");

    json p = good_analog_io();
    aio_electrical(p)["supply"] = bad_supply;
    Verdict v = V.validate(p);
    CHECK(has(v, "ANA_SUPPLY", Severity::Impossible));
    CHECK(aio_count_code(v, "ANA_SUPPLY") == 1);
    CHECK(aio_halves(v, "ANA_SUPPLY") == Halves{Half::None});  // the part's rail, no half
    json adc = aio_electrical(p)["adc"];
    adc["supply"] = bad_supply;
    CHECK(fired(v) == fired(V.validate(standalone_converter("adc", adc))));

    json q = good_analog_io();
    aio_electrical(q)["referenceVoltage"] = bad_ref;
    v = V.validate(q);
    CHECK(has(v, "CONV_VREF", Severity::Impossible));
    CHECK(aio_count_code(v, "CONV_VREF") == 1);
    CHECK(aio_halves(v, "CONV_VREF") == Halves{Half::None});  // the part's reference, no half
    json dac = aio_electrical(q)["dac"];
    dac["referenceVoltage"] = bad_ref;
    CHECK(fired(v) == fired(V.validate(standalone_converter("dac", dac))));
}

TEST_CASE("AAS: analogInputOutput states a fact once: at part level or in the halves",
          "[analog][analogInputOutput]") {
    for (const auto& kv : aio_part_level_keys()) {
        for (const char* half : {"adc", "dac"}) {
            INFO(kv.first << " at part level and in " << half);
            json p = good_analog_io();
            json& el = aio_electrical(p);
            el[kv.first] = kv.second;
            el[half][kv.first] = kv.second;
            const Verdict v = V.validate(p);
            CHECK(has(v, "AIO_FACT_TWO_HOMES", Severity::Impossible));
            CHECK(aio_count_code(v, "AIO_FACT_TWO_HOMES") == 1);
            // a finding about the part's layout, not about one converter
            CHECK(aio_halves(v, "AIO_FACT_TWO_HOMES") == Halves{Half::None});
            CHECK(!v.valid);
        }
        // Part level only, or in each half only (per-converter layout): one home.
        INFO(kv.first);
        json part_only = good_analog_io();
        aio_electrical(part_only)[kv.first] = kv.second;
        CHECK(!has_code(V.validate(part_only), "AIO_FACT_TWO_HOMES"));
        json halves_only = good_analog_io();
        aio_electrical(halves_only).erase(kv.first);
        aio_electrical(halves_only)["adc"][kv.first] = kv.second;
        aio_electrical(halves_only)["dac"][kv.first] = kv.second;
        CHECK(!has_code(V.validate(halves_only), "AIO_FACT_TWO_HOMES"));
        CHECK(V.validate(halves_only).valid);
    }
}

TEST_CASE("AAS: analogInputOutput without one of its halves is malformed",
          "[analog][analogInputOutput]") {
    for (const char* half : {"adc", "dac"}) {
        INFO(half);
        json missing = good_analog_io();
        aio_electrical(missing).erase(half);
        CHECK_THROWS_AS(V.validate(missing), MalformedField);
        json null_half = good_analog_io();
        aio_electrical(null_half)[half] = nullptr;
        CHECK_THROWS_AS(V.validate(null_half), MalformedField);
        json scalar_half = good_analog_io();
        aio_electrical(scalar_half)[half] = 8;
        CHECK_THROWS_AS(V.validate(scalar_half), MalformedField);
    }
}

TEST_CASE("AAS: analogInputOutput completeness counts each half on its family's core fields",
          "[analog][analogInputOutput]") {
    // A DAC half that states none of the dac family's core fields is half the record.
    json p = good_analog_io();
    json& el = aio_electrical(p);
    el.erase("supply");
    el.erase("referenceVoltage");
    el["dac"] = json::parse(R"({"architecture": "r2r", "outputType": "voltageBuffered"})");
    Verdict v = V.validate(p);
    CHECK(v.completeness == 0.5);
    CHECK(has(v, "GEN_SPARSE", Severity::Suspicious));
    CHECK(aio_halves(v, "GEN_SPARSE") == Halves{Half::None});  // a record-level finding
    // The same block as a standalone dac carries none of them.
    CHECK(V.validate(standalone_converter("dac", el["dac"])).completeness == 0.0);
    // A rail printed once for the part is the rail of both converters.
    el["supply"] = json::parse(R"({"minimumSupplyVoltage": 4.75})");
    v = V.validate(p);
    CHECK(v.completeness == 1.0);
    CHECK(!has_code(v, "GEN_SPARSE"));
}

TEST_CASE("AAS: analogInputOutput counts toward GEN_MULTI_DISCRIMINATOR",
          "[analog][analogInputOutput]") {
    // Bare AAS shape: the discriminator count looks at top-level keys.
    json p = {{"analogInputOutput", good_analog_io()["analog"]["analogInputOutput"]},
              {"operationalAmplifier", json::object()}};
    CHECK(has(V.validate(p), "GEN_MULTI_DISCRIMINATOR", Severity::Impossible));
    CHECK(aio_halves(V.validate(p), "GEN_MULTI_DISCRIMINATOR") == Halves{Half::None});
}

// Finding::half is the typed answer to "which converter of the package is this
// finding about". Revert check, three states, each rebuilt and run:
//   R1  the line that sets the half in check_analog_io() removed: every assertion
//       that expects Adc or Dac on a finding goes RED, the None ones stay GREEN;
//   R2  every finding leaving validate() tagged Dac: every assertion that expects
//       None on a finding and every one that expects Adc on one goes RED;
//   R3  the adc / dac mapping swapped and to_string(Half) writing other names: the
//       "no finding carries the other half" counts and the three names go RED.
// Every assertion on Finding::half in the "[analogInputOutput]" cases is RED in at
// least one of the three states.
TEST_CASE("AAS: analogInputOutput tells a half's finding from the part's by Finding::half",
          "[analog][analogInputOutput]") {
    // The same code from three places in one record: the rail printed for the part
    // and the rail of each converter, all three with minimum above maximum. Code,
    // severity, value and threshold are identical; the half is what tells them apart.
    const json bad_supply =
        json::parse(R"({"minimumSupplyVoltage": 5.25, "maximumSupplyVoltage": 4.75})");
    json p = good_analog_io();
    aio_electrical(p)["supply"] = bad_supply;
    aio_electrical(p)["adc"]["supply"] = bad_supply;
    aio_electrical(p)["dac"]["supply"] = bad_supply;
    const Verdict v = V.validate(p);
    CHECK(aio_halves(v, "ANA_SUPPLY") == Halves{Half::None, Half::Adc, Half::Dac});
    CHECK(aio_halves(v, "AIO_FACT_TWO_HOMES") == Halves{Half::None});

    // A part-level finding beside a half's finding of another code.
    json q = good_analog_io();
    aio_electrical(q)["referenceVoltage"] = json::parse(R"({"nominal": 50.0})");
    aio_electrical(q)["dac"]["resolution"] = 0;
    const Verdict vq = V.validate(q);
    CHECK(aio_halves(vq, "CONV_VREF") == Halves{Half::None});
    CHECK(aio_halves(vq, "CONV_RES") == Halves{Half::Dac});
    CHECK(aio_count_half(vq, Half::Adc) == 0);

    // The bare (un-wrapped) AAS shape carries the half too.
    json bare = {{"analogInputOutput", q["analog"]["analogInputOutput"]}};
    CHECK(aio_halves(V.validate(bare), "CONV_RES") == Halves{Half::Dac});

    // A standalone adc and a standalone dac record: the same violation, no half.
    for (const char* family : {"adc", "dac"}) {
        INFO(family);
        json elec = aio_electrical(q)[family];
        elec["resolution"] = 64;
        const Verdict vs = V.validate(standalone_converter(family, elec));
        CHECK(aio_halves(vs, "CONV_RES") == Halves{Half::None});
        CHECK(aio_count_half(vs, Half::None) == vs.findings.size());
    }

    // Another analog family and a non-analog family: no half either.
    json sw = json::parse(R"json({"analog": {"analogSwitch": {"manufacturerInfo": {
      "name": "X", "reference": "SW", "datasheetInfo": {
        "part": {"partNumber": "SW"},
        "electrical": {"switchConfiguration": "SPDT", "onResistance": 50.0,
                       "offLeakageCurrent": 0.05},
        "provenance": [{"source": "manufacturerDatasheet"}]}}}}})json");
    CHECK(aio_halves(V.validate(sw), "SW_LEAK") == Halves{Half::None});
    json cap = json::parse(R"json({"capacitor": {"manufacturerInfo": {
      "reference": "MLCC123456", "datasheetInfo": {
        "part": {"technology": "ceramic-class-2"},
        "electrical": {"capacitance": {"nominal": 1e-7}, "ratedVoltage": 50.0},
        "provenance": [{"source": "manufacturerDatasheet"}]}}}})json");
    const Verdict vcap = V.validate(cap);
    CHECK(aio_halves(vcap, "GEN_FABRICATED_MPN") == Halves{Half::None});
    CHECK(aio_count_half(vcap, Half::None) == vcap.findings.size());

    // The enum's fixed names, as a serializer writes them.
    CHECK(std::string(to_string(Half::None)) == "none");
    CHECK(std::string(to_string(Half::Adc)) == "adc");
    CHECK(std::string(to_string(Half::Dac)) == "dac");
}

TEST_CASE("AAS: an unknown analog family is still refused", "[analog][unknown-analog-family]") {
    // The same body under a name AAS does not define: wrapped and bare.
    const json body = good_analog_io()["analog"]["analogInputOutput"];
    json wrapped = json::object();
    wrapped["analog"]["analogOutputInput"] = body;
    CHECK_THROWS_AS(V.validate(wrapped), std::invalid_argument);
    json bare = json::object();
    bare["analogOutputInput"] = body;
    CHECK_THROWS_AS(V.validate(bare), std::invalid_argument);
}

// The family must reach the cohort screens too, in both shapes. They read the
// scalars of the part-level electrical block (see find_component in corpus.cpp).
TEST_CASE("Corpus: AnalogInputOutputIsScreened", "[corpus][dispatcher][analogInputOutput]") {
    CHECK(found_outlier_on_bad(
        cohort_at({"analog", "analogInputOutput"}, "powerConsumption", 1.0e12)));
    CHECK(found_outlier_on_bad(cohort_at({"analogInputOutput"}, "powerConsumption", 1.0e12)));
}

TEST_CASE("AAS: analog switch with mA off-leakage is impossible", "[analog]") {
    json p = json::parse(R"json({"analog": {"analogSwitch": {"manufacturerInfo": {
      "name": "X", "reference": "SW", "datasheetInfo": {
        "part": {"partNumber": "SW"},
        "electrical": {"switchConfiguration": "SPDT", "onResistance": 50.0,
                       "offLeakageCurrent": 0.05},
        "provenance": [{"source": "manufacturerDatasheet"}]}}}}})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "SW_LEAK", Severity::Impossible));
    CHECK(!v.valid);
}

TEST_CASE("AAS: multiplexer with absurd on-resistance is impossible", "[analog]") {
    json p = json::parse(R"json({"analog": {"multiplexer": {"manufacturerInfo": {
      "name": "X", "reference": "MUX", "datasheetInfo": {
        "part": {"partNumber": "MUX"},
        "electrical": {"multiplexerConfiguration": "8:1", "onResistance": 5.0e6},
        "provenance": [{"source": "manufacturerDatasheet"}]}}}}})json");
    CHECK(has(V.validate(p), "SW_RON", Severity::Impossible));
}

// ABT #1015: 11 of the 14 AAS discriminators had NO core_fields() manifest, so
// GEN_SPARSE could never fire for an analog IC no matter how empty. Also pins the
// specific field-name bug the counter-check caught while adding the fix: an
// analogSwitch's channel-count field is `numberOfSwitches`, NOT `numberOfChannels`
// (that's multiplexer's field) -- using the wrong name in the manifest false-fired
// GEN_SPARSE on all 7 real TI TMDS/DisplayPort switch rows in the live catalog
// (numberOfSwitches + switchConfiguration only, no onResistance/supply extracted)
// before the field name was corrected against live-catalog data.
TEST_CASE("AAS: GEN_SPARSE fires for an analog IC with datasheetInfo but no real spec",
          "[analog]") {
    json p = json::parse(R"json({"analog": {"operationalAmplifier": {"manufacturerInfo": {
      "name": "X", "reference": "STUB", "datasheetInfo": {
        "part": {"partNumber": "STUB"},
        "provenance": [{"source": "manufacturerDatasheet"}]}}}}})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "GEN_SPARSE", Severity::Suspicious));
    CHECK(v.valid);
}

TEST_CASE("AAS: analog switch with only numberOfSwitches is NOT sparse", "[analog]") {
    // Real shape (ABT #1015 sample: TI SN75DP126) -- numberOfSwitches +
    // switchConfiguration only, no onResistance/offLeakageCurrent/supply.
    json p = json::parse(R"json({"analog": {"analogSwitch": {"manufacturerInfo": {
      "name": "TI", "reference": "SN75DP126", "datasheetInfo": {
        "part": {"partNumber": "SN75DP126"},
        "electrical": {"numberOfSwitches": 2, "switchConfiguration": "SPST-NO"},
        "provenance": [{"source": "manufacturerDatasheet"}]}}}}})json");
    CHECK(!has_code(V.validate(p), "GEN_SPARSE"));
}

// --- Connectors (CONAS) -------------------------------------------------------
// Every threshold exercised below was calibrated against all 392,346 records of
// TAS/data/connectors.ndjson; the fire counts quoted in connectors.cpp are the
// measured ones. See that file's header for the three checks that were designed,
// measured and REJECTED for firing on 45-85% of the catalog.

namespace {
// A real, physically sane 2.54 mm gold-plated pin header.
json good_connector() {
    return json::parse(R"json({"connector": {"manufacturerInfo": {
      "name": "Harwin", "reference": "M20-9760246", "datasheetInfo": {
        "part": {"partNumber": "M20-9760246", "matingPolarity": "male"},
        "electrical": {"ratedCurrentPerContact": 3.0, "ratedVoltage": 250.0,
                       "contactResistance": {"maximum": 0.02},
                       "insulationResistance": 1.0e10},
        "mechanical": {"pitch": 0.00254, "positions": 4, "rows": 2, "matingCycles": 500},
        "material": {"contactPlating": {"matingAreaMaterialRef": "au-gold",
                                        "matingAreaThickness": 7.62e-7}},
        "environmental": {"operatingTemperature": {"minimum": -55.0, "maximum": 105.0}},
        "familyDetails": {"family": "pinHeaderSocket", "tailLength": 0.003},
        "provenance": [{"source": "manufacturerDatasheet"}]}}}})json");
}
}  // namespace

TEST_CASE("CONN: a real pin header fires no connector finding", "[connector]") {
    Verdict v = V.validate(good_connector());
    CHECK(v.valid);
    for (const auto& f : v.findings) CHECK(f.code.rfind("CONN_", 0) != 0);
}

// 2026-09-06. electrical.insulationPaths is an ARRAY of per-path objects, and no
// check reached inside an array element before -- which is how a single 11,111,000 V
// ratedImpulseVoltage (Weidmueller SL2C 16 BL, an 800 V terminal block) survived
// every automated scan of the connector catalogue. Calibration for the 100 kV
// ceiling is at thr::CONN_IMPULSE_IMP: 39,797 live values, median 4 kV, largest
// genuine 30 kV (Weidmueller HV4000 M12 high-voltage connectors).
TEST_CASE("CONN: an impulse rating beyond any insulation path is impossible", "[connector]") {
    json p = good_connector();
    p["connector"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["insulationPaths"] =
        json::parse(R"json([{"from": "contact1", "to": "contact2", "workingVoltage": 800.0,
                             "ratedImpulseVoltage": 11111000.0}])json");
    Verdict v = V.validate(p);
    CHECK(has(v, "CONN_IMPULSE_VOLTAGE", Severity::Impossible));
    CHECK(!v.valid);
}

// The field is only ever reachable through the array, so a defect in a LATER
// element must fire too -- a rule that reads element [0] and stops would pass this.
TEST_CASE("CONN: impulse rating is read from every insulation path, not just the first",
          "[connector]") {
    json p = good_connector();
    p["connector"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["insulationPaths"] =
        json::parse(R"json([{"from": "a", "to": "b", "ratedImpulseVoltage": 6000.0},
                            {"from": "b", "to": "shell", "ratedImpulseVoltage": 4000.0},
                            {"from": "a", "to": "shell", "ratedImpulseVoltage": 11111000.0}])json");
    Verdict v = V.validate(p);
    CHECK(has(v, "CONN_IMPULSE_VOLTAGE", Severity::Impossible));
    CHECK(v.findings.size() >= 1);
}

// The whole live tail must stay clean: 12 kV is the top of the IEC 60664-1 table
// (hundreds of WAGO terminal blocks) and 30 kV is a real Weidmueller HV4000 M12.
TEST_CASE("CONN: genuine high-voltage impulse ratings stay clean", "[connector]") {
    for (double kv : {6000.0, 8000.0, 12000.0, 25000.0, 30000.0}) {
        json p = good_connector();
        p["connector"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["insulationPaths"] =
            json::parse(R"json([{"from": "a", "to": "b", "ratedImpulseVoltage": 0}])json");
        p["connector"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["insulationPaths"][0]
         ["ratedImpulseVoltage"] = kv;
        CHECK(!has_code(V.validate(p), "CONN_IMPULSE_VOLTAGE"));
    }
}

TEST_CASE("CONN: a non-positive impulse rating is impossible", "[connector]") {
    json p = good_connector();
    p["connector"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["insulationPaths"] =
        json::parse(R"json([{"from": "a", "to": "b", "ratedImpulseVoltage": 0.0}])json");
    CHECK(has(V.validate(p), "CONN_POSITIVITY", Severity::Impossible));
}

// Holm voltage-temperature relation. 20 A through a stated 20 mOhm is 0.400 V,
// 3.1x the 0.13 V melting voltage of tin — the two specs cannot describe the
// same measurement. SUSPICIOUS, not IMPOSSIBLE: the largest ratio in the whole
// catalog is 3.08x, which a bulk-LLCR-vs-mated-pair convention mismatch explains.
TEST_CASE("CONN: rated current through stated resistance melts its own tin plating", "[connector]") {
    json p = good_connector();
    auto& d = p["connector"]["manufacturerInfo"]["datasheetInfo"];
    // 5.08 mm, not the fixture's 2.54 mm: a 20 A terminal is a real part only on a
    // power pitch, and on a signal pitch it would fire CONN_CURRENT_VS_PITCH and
    // mask the resistance defect this case is about.
    d["mechanical"]["pitch"] = 0.00508;
    d["electrical"]["ratedCurrentPerContact"] = 20.0;
    d["electrical"]["contactResistance"] = 0.02;
    d["material"]["contactPlating"]["matingAreaMaterialRef"] = "sn-tin";
    Verdict v = V.validate(p);
    CHECK(has(v, "CONN_CONTACT_VOLTAGE", Severity::Suspicious));
    CHECK(v.valid);  // a provenance defect, not an impossible part
}

TEST_CASE("CONN: contact voltage past every metal's melting voltage is impossible", "[connector]") {
    json p = good_connector();
    auto& d = p["connector"]["manufacturerInfo"]["datasheetInfo"];
    d["electrical"]["ratedCurrentPerContact"] = 100.0;
    d["electrical"]["contactResistance"] = 0.1;  // 10 V across a "contact"
    d["material"]["contactPlating"].erase("matingAreaMaterialRef");
    Verdict v = V.validate(p);
    CHECK(has(v, "CONN_CONTACT_VOLTAGE", Severity::Impossible));
    CHECK(!v.valid);
}

TEST_CASE("CONN: gold plating tolerates a voltage that would melt tin", "[connector]") {
    json p = good_connector();
    auto& d = p["connector"]["manufacturerInfo"]["datasheetInfo"];
    d["electrical"]["ratedCurrentPerContact"] = 3.0;
    d["electrical"]["contactResistance"] = 0.02;  // 0.06 V: under gold's 0.08 V softening
    CHECK(!has_code(V.validate(p), "CONN_CONTACT_VOLTAGE"));
}

// Paschen, not a linear kV/mm rule. A 1 mm gap breaks down at 5.03 kV ideal, so
// 4 kV across 1 mm must NOT fire (the old 3 kV/mm rule would have called it
// impossible) while 8 kV must.
TEST_CASE("CONN: clearance uses the Paschen curve, not a linear kV/mm rule", "[connector]") {
    json p = good_connector();
    auto& e = p["connector"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
    e["clearance"] = 0.001;
    e["ratedVoltage"] = 4000.0;
    e["dielectricWithstandingVoltage"] = 4000.0;
    CHECK(!has_code(V.validate(p), "CONN_CLEARANCE_BREAKDOWN"));
    e["ratedVoltage"] = 8000.0;
    e["dielectricWithstandingVoltage"] = 8000.0;
    Verdict v = V.validate(p);
    CHECK(has(v, "CONN_CLEARANCE_BREAKDOWN", Severity::Impossible));
    CHECK(has(v, "CONN_DWV_VS_CLEARANCE", Severity::Impossible));
}

TEST_CASE("CONN: sub-Paschen-minimum gaps decline to fire rather than guess", "[connector]") {
    json p = good_connector();
    auto& e = p["connector"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
    e["clearance"] = 1.0e-6;  // left of the Paschen minimum: undefined, must not fire
    e["ratedVoltage"] = 250.0;
    CHECK(!has_code(V.validate(p), "CONN_CLEARANCE_BREAKDOWN"));
}

// Unit slip: a pitch of 2.54 is 2.54 METRES.
TEST_CASE("CONN: a pitch stored in millimetres is impossible", "[connector]") {
    json p = good_connector();
    p["connector"]["manufacturerInfo"]["datasheetInfo"]["mechanical"]["pitch"] = 2.54;
    Verdict v = V.validate(p);
    CHECK(has(v, "CONN_UNIT_SCALE", Severity::Impossible));
    CHECK(!v.valid);
}

TEST_CASE("CONN: a plating thickness stored in micrometres is impossible", "[connector]") {
    json p = good_connector();
    p["connector"]["manufacturerInfo"]["datasheetInfo"]["material"]["contactPlating"]
     ["matingAreaThickness"] = 0.762;
    CHECK(has(V.validate(p), "CONN_UNIT_SCALE", Severity::Impossible));
}

// The contact cross-section a 0.5 mm pitch allows cannot carry 20 A. The part is
// the legitimate case this check exists to tolerate — a wide power blade inside a
// fine signal field — so it carries the contactSystem entry that SAYS which
// contact the 20 A belongs to. Without that declaration the same numbers are
// CONN_CURRENT_VS_PITCH/IMPOSSIBLE (next test): the density is suspicious either
// way, what separates them is whether the record identifies the contact.
TEST_CASE("CONN: current density beyond any contact cross-section is suspicious", "[connector]") {
    json p = good_connector();
    auto& d = p["connector"]["manufacturerInfo"]["datasheetInfo"];
    d["mechanical"]["pitch"] = 0.0005;
    d["electrical"]["ratedCurrentPerContact"] = 20.0;
    d["electrical"]["contactResistance"] = 0.001;
    p["connector"]["contactSystem"] = json::parse(
        R"json({"contacts": [{"id": "P1", "signalRole": "power", "currentRating": 20.0},
                             {"id": "S1", "signalRole": "signal", "currentRating": 0.5}]})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "CONN_CURRENT_DENSITY", Severity::Suspicious));
    CHECK(!has_code(v, "CONN_CURRENT_VS_PITCH"));
    CHECK(v.valid);  // a declared hybrid power+signal connector is a real part
}

// ABT #486. TE 5-6450120-9 shipped "ratedCurrentPerContact": 42 with
// "pitch": 0.00254 — a power-blade rating against the signal centerline of a
// multi-pitch header — and the cross-reference ranker read it as a verified 10x
// current upgrade over a 3.9 A part. Nothing in the record said the 42 A belonged
// to a different contact, so nothing downstream could know.
TEST_CASE("CONN: a power-terminal current on a signal pitch is impossible", "[connector]") {
    json p = good_connector();
    auto& d = p["connector"]["manufacturerInfo"]["datasheetInfo"];
    d["mechanical"]["pitch"] = 0.00254;
    d["electrical"]["ratedCurrentPerContact"] = 42.0;
    Verdict v = V.validate(p);
    CHECK(has(v, "CONN_CURRENT_VS_PITCH", Severity::Impossible));
    CHECK(!v.valid);
}

// The boundary is the vendors' own: >10 A is 0.04-3.26% of parts at or below
// 2.54 mm pitch and 21-93% above it. Neither side of it may drift.
TEST_CASE("CONN: 10 A on a 2.54 mm pitch, and 42 A on a 3.96 mm one, both stand", "[connector]") {
    json p = good_connector();
    auto& d = p["connector"]["manufacturerInfo"]["datasheetInfo"];
    d["mechanical"]["pitch"] = 0.00254;
    d["electrical"]["ratedCurrentPerContact"] = 10.0;
    CHECK(!has_code(V.validate(p), "CONN_CURRENT_VS_PITCH"));

    d["mechanical"]["pitch"] = 0.00396;  // MATE-N-LOK territory: a real power terminal
    d["electrical"]["ratedCurrentPerContact"] = 42.0;
    CHECK(!has_code(V.validate(p), "CONN_CURRENT_VS_PITCH"));
}

// The exemption is the currentRating, not the mere presence of a contact list:
// a contactSystem that never states a per-contact current explains nothing.
TEST_CASE("CONN: a contactSystem without currentRating does not excuse the conflict", "[connector]") {
    json p = good_connector();
    auto& d = p["connector"]["manufacturerInfo"]["datasheetInfo"];
    d["mechanical"]["pitch"] = 0.00254;
    d["electrical"]["ratedCurrentPerContact"] = 42.0;
    p["connector"]["contactSystem"] = json::parse(
        R"json({"contacts": [{"id": "A1", "pinName": "1"}, {"id": "A2", "pinName": "2"}]})json");
    CHECK(has(V.validate(p), "CONN_CURRENT_VS_PITCH", Severity::Impossible));
}

// 392 degC is 200 degC read off a Fahrenheit datasheet. 260 degC is a real PTFE part.
TEST_CASE("CONN: an unconverted Fahrenheit maximum is caught", "[connector]") {
    json p = good_connector();
    p["connector"]["manufacturerInfo"]["datasheetInfo"]["environmental"]["operatingTemperature"]
     ["maximum"] = 392.0;
    CHECK(has(V.validate(p), "CONN_TEMPERATURE_UNIT", Severity::Suspicious));
}

TEST_CASE("CONN: a genuine 260 degC PTFE part is not called Fahrenheit", "[connector]") {
    json p = good_connector();
    p["connector"]["manufacturerInfo"]["datasheetInfo"]["environmental"]["operatingTemperature"]
     ["maximum"] = 260.0;
    CHECK(!has_code(V.validate(p), "CONN_TEMPERATURE_UNIT"));
}

TEST_CASE("CONN: inverted operating temperature range is impossible", "[connector]") {
    json p = good_connector();
    auto& t = p["connector"]["manufacturerInfo"]["datasheetInfo"]["environmental"]
               ["operatingTemperature"];
    t["minimum"] = 125.0;
    t["maximum"] = -40.0;
    Verdict v = V.validate(p);
    CHECK(has(v, "CONN_TEMPERATURE_RANGE", Severity::Impossible));
    CHECK(!v.valid);
}

TEST_CASE("CONN: more rows than positions is suspicious", "[connector]") {
    json p = good_connector();
    auto& m = p["connector"]["manufacturerInfo"]["datasheetInfo"]["mechanical"];
    m["positions"] = 2;
    m["rows"] = 3;
    CHECK(has(V.validate(p), "CONN_ROWS_POSITIONS", Severity::Suspicious));
}

TEST_CASE("CONN: durability beyond a tin mating surface is suspicious", "[connector]") {
    json p = good_connector();
    auto& d = p["connector"]["manufacturerInfo"]["datasheetInfo"];
    d["material"]["contactPlating"]["matingAreaMaterialRef"] = "sn-tin";
    d["mechanical"]["matingCycles"] = 5000;
    CHECK(has(V.validate(p), "CONN_DURABILITY", Severity::Suspicious));
}

TEST_CASE("CONN: durability beyond a gold flash is suspicious", "[connector]") {
    json p = good_connector();
    auto& d = p["connector"]["manufacturerInfo"]["datasheetInfo"];
    d["material"]["contactPlating"]["matingAreaThickness"] = 5.0e-8;  // 0.05 um flash
    d["mechanical"]["matingCycles"] = 5000;
    CHECK(has(V.validate(p), "CONN_DURABILITY", Severity::Suspicious));
}

TEST_CASE("CONN: 30 uin gold at 500 cycles is fine", "[connector]") {
    CHECK(!has_code(V.validate(good_connector()), "CONN_DURABILITY"));
}

TEST_CASE("CONN: a VSWR below unity is impossible", "[connector]") {
    json p = good_connector();
    auto& f = p["connector"]["manufacturerInfo"]["datasheetInfo"]["familyDetails"];
    f["family"] = "rf";
    f["characteristicImpedance"] = 50.0;
    f["maxVswr"] = 0.8;
    Verdict v = V.validate(p);
    CHECK(has(v, "CONN_RF_BAND", Severity::Impossible));
    CHECK(!v.valid);
}

TEST_CASE("CONN: an inverted RF frequency range is impossible", "[connector]") {
    json p = good_connector();
    auto& f = p["connector"]["manufacturerInfo"]["datasheetInfo"]["familyDetails"];
    f["family"] = "rf";
    f["characteristicImpedance"] = 50.0;
    f["frequencyRange"] = json::parse(R"json({"minimum": 1.8e10, "maximum": 6.0e9})json");
    CHECK(has(V.validate(p), "CONN_RF_BAND", Severity::Impossible));
}

TEST_CASE("CONN: a 50 Ohm SMA fires no RF finding", "[connector]") {
    json p = good_connector();
    auto& f = p["connector"]["manufacturerInfo"]["datasheetInfo"]["familyDetails"];
    f["family"] = "rf";
    f["interface"] = "SMA";
    f["characteristicImpedance"] = 50.0;
    f["frequencyRange"] = json::parse(R"json({"maximum": 1.8e10})json");
    f["maxVswr"] = 1.3;
    CHECK(!has_code(V.validate(p), "CONN_RF_BAND"));
}

TEST_CASE("CONN: mated heights spanning an order of magnitude are suspicious", "[connector]") {
    json p = good_connector();
    p["connector"]["manufacturerInfo"]["datasheetInfo"]["mating"] = json::parse(R"json(
      {"matesWith": [{"series": "A", "relation": "mates", "matedHeight": 0.005},
                     {"series": "B", "relation": "mates", "matedHeight": 0.09}]})json");
    CHECK(has(V.validate(p), "CONN_MATED_HEIGHT", Severity::Suspicious));
}

TEST_CASE("CONN: a connector with no electrical block skips rather than passes", "[connector]") {
    json p = json::parse(R"json({"connector": {"manufacturerInfo": {
      "name": "X", "reference": "Y", "datasheetInfo": {"part": {"partNumber": "Y"}}}}})json");
    Verdict v = V.validate(p);
    CHECK(std::find(v.skipped.begin(), v.skipped.end(), "CONN_ELECTRICAL_*") != v.skipped.end());
}


// ---------------------------------------------------------------------------
// Adversarial physics review, 2026-09-04: four blocks of impossible
// semiconductor rows that Blade Runner had no check for. Every one of these
// checks is SUSPICIOUS -- see each rule's own comment for why -- so each test
// asserts the SEVERITY too: a later "promotion" to Impossible would silently
// start withholding real parts from a shard build, and must fail here.
//
// Each block gets (a) the record from the review that must fire and (b) a
// negative fixture built from a REAL part, sitting as close to the threshold as
// the live population actually gets. The negatives are the point: they are what
// turns "the rule exists" into "the rule is calibrated", and they FAIL if the
// threshold is mutated in the tightening direction.
// ---------------------------------------------------------------------------

namespace {
json mosfet_fom(const char* ref, const char* tech, double vds, double ron, double qg) {
    json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
      "reference": "", "datasheetInfo": {"part": {"technology": ""},
      "electrical": {}}}}}})json");
    auto& mi = p["semiconductor"]["mosfet"]["manufacturerInfo"];
    mi["reference"] = ref;
    mi["datasheetInfo"]["part"]["technology"] = tech;
    auto& e = mi["datasheetInfo"]["electrical"];
    e["drainSourceVoltage"] = vds;
    e["onResistance"] = ron;
    e["totalGateCharge"] = qg;
    return p;
}

json sic_schottky(const char* ref, const char* tech, const char* sub, double vf) {
    json p = json::parse(R"json({"semiconductor": {"diode": {"manufacturerInfo": {
      "reference": "", "datasheetInfo": {"part": {"technology": "", "subType": ""},
      "electrical": {"reverseVoltage": 650}}}}}})json");
    auto& mi = p["semiconductor"]["diode"]["manufacturerInfo"];
    mi["reference"] = ref;
    mi["datasheetInfo"]["part"]["technology"] = tech;
    mi["datasheetInfo"]["part"]["subType"] = sub;
    mi["datasheetInfo"]["electrical"]["forwardVoltage"] = vf;
    return p;
}
}  // namespace

// --- 1. Figure-of-merit floor per voltage class ----------------------------

// FDP22N50: a 500 V onsemi part recorded at 22 mohm with 2.5 nC -- 55 mohm*nC,
// where the whole 400-700 V silicon population starts at 2,400 (p1). The
// pre-existing global MOS_QG_VS_RON floor (15 mohm*nC, set by the best 30 V
// logic-level die) cleared it, which is exactly the gap this class floor closes.
TEST_CASE("FOM: a 500 V silicon part at 55 mohm*nC is flagged", "[semiconductors][fom]") {
    Verdict v = V.validate(mosfet_fom("FDP22N50", "Si", 500, 0.022, 2.5e-9));
    CHECK(has(v, "MOS_FOM_VCLASS", Severity::Suspicious));
    CHECK(!has(v, "MOS_FOM_VCLASS", Severity::Impossible));
    CHECK(v.valid);                                   // SUSPICIOUS must not invalidate
    CHECK(!has_code(v, "MOS_QG_VS_RON"));             // the old global floor is blind to it
}

// STL240N6F7 -- a 60 V family recorded at 650 V. 6 mohm / 40 nC is coherent
// silicon at 60 V and impossible at 650, and only the class floor can tell those
// apart, because the FOM itself is identical in both records.
TEST_CASE("FOM: the same Ron*Qg passes at 60 V and fails at 650 V", "[semiconductors][fom]") {
    CHECK(has(V.validate(mosfet_fom("STL240N6F7", "Si", 650, 0.006, 4e-8)),
              "MOS_FOM_VCLASS", Severity::Suspicious));
    // The same die at the voltage its family actually blocks: below
    // MOS_FOM_VCLASS_MIN_VDS the global floor governs and this must be silent.
    Verdict lo = V.validate(mosfet_fom("STL240N6F7", "Si", 60, 0.006, 4e-8));
    CHECK(!has_code(lo, "MOS_FOM_VCLASS"));
    CHECK(lo.valid);
}

// IXTX3N250L: a 2500 V IXYS part whose datasheet says "under 10 OHMS", recorded
// at 8.3 mohm -- a 1000x slip. The >1200 V silicon population's next-lowest FOM
// is 215,000 mohm*nC, a hundredfold gap above this row's 1,909.
TEST_CASE("FOM: a 2500 V part recorded at 8.3 mohm is flagged", "[semiconductors][fom]") {
    CHECK(has(V.validate(mosfet_fom("IXTX3N250L", "Si", 2500, 0.0083, 2.3e-7)),
              "MOS_FOM_VCLASS", Severity::Suspicious));
}

// NEGATIVE FIXTURES, all real parts, each the closest live approach to its
// class floor. If any of these starts firing, the floor has been tightened past
// the population and the rule has become worse than no rule.
TEST_CASE("FOM: the best real part in each class does not fire", "[semiconductors][fom]") {
    // Infineon IPW60R017G7 -- the lowest FOM of the 1,709 live 400-700 V silicon
    // records at 1,649 mohm*nC, 1.37x above the 1,200 floor.
    CHECK(!has_code(V.validate(mosfet_fom("IPW60R017G7", "Si", 600, 0.017, 9.7e-8)),
                    "MOS_FOM_VCLASS"));
    // ST STD10N80K5 -- lowest defensible 701-1200 V silicon, 4,080 vs a 2,000 floor.
    CHECK(!has_code(V.validate(mosfet_fom("STD10N80K5", "Si", 800, 0.34, 1.2e-8)),
                    "MOS_FOM_VCLASS"));
    // Littelfuse IXTK20N150 -- lowest real >1200 V silicon, 215,000 vs 20,000.
    CHECK(!has_code(V.validate(mosfet_fom("IXTK20N150", "Si", 1500, 1.0, 2.15e-7)),
                    "MOS_FOM_VCLASS"));
    // ST SCT4040DR -- lowest SiC in the corpus, 880 mohm*nC vs a 400 SiC floor.
    // A SILICON floor would condemn it, which is why SiC has its own.
    CHECK(!has_code(V.validate(mosfet_fom("SCT4040DR", "SiC", 1200, 0.04, 2.2e-8)),
                    "MOS_FOM_VCLASS"));
    // TI GAN032-650WSB -- lowest GaN at 650 V, 198 mohm*nC. A better FOM is the
    // entire point of GaN; the silicon floor is 6x above this real part.
    CHECK(!has_code(V.validate(mosfet_fom("GAN032-650WSB", "GaN", 650, 0.033, 6e-9)),
                    "MOS_FOM_VCLASS"));
    // ... and the same numbers labelled silicon DO fire -- proof the technology
    // gate is what separates them, not the voltage.
    CHECK(has(V.validate(mosfet_fom("GAN032-650WSB", "Si", 650, 0.033, 6e-9)),
              "MOS_FOM_VCLASS", Severity::Suspicious));
}

// --- 2. SiC Schottky barrier floor -----------------------------------------

// ST STPSC0206: 0.62 V on a 600 V SiC Schottky, below the 1.0-1.35 eV Ni/Ti
// barrier the junction cannot conduct below. The pre-existing DIO_VF_RANGE SiC
// band starts at 0.5 V and never sees it.
TEST_CASE("SiC barrier: 0.62 V on a SiC Schottky is flagged", "[semiconductors][sicvf]") {
    Verdict v = V.validate(sic_schottky("STPSC0206", "SiC", "schottky", 0.62));
    CHECK(has(v, "DIO_VF_SIC_BARRIER", Severity::Suspicious));
    CHECK(v.valid);
    CHECK(!has_code(v, "DIO_VF_RANGE"));
}

// THE TRAP. A silicon Schottky's barrier is ~0.7 eV, so 0.3-0.5 V is its correct
// forward drop -- onsemi MBR0520L is 0.385 V at 0.5 A. Keying this rule on "is a
// Schottky" instead of on the SiC technology would condemn every one of them.
TEST_CASE("SiC barrier: a real silicon Schottky at 0.385 V is untouched",
          "[semiconductors][sicvf]") {
    Verdict v = V.validate(sic_schottky("MBR0520L", "Si", "schottky", 0.385));
    CHECK(!has_code(v, "DIO_VF_SIC_BARRIER"));
    CHECK(v.valid);
}

TEST_CASE("SiC barrier: real SiC parts at and above the bound do not fire",
          "[semiconductors][sicvf]") {
    // Wolfspeed C4D17065 sat at exactly 0.80 V at calibration time -- the largest
    // cluster in the corpus then (127 rows), and a real published minimum-Vf
    // figure. The bound is strictly-less-than, so the cluster is untouched. (Those
    // rows have since been re-sourced upward by a parallel session; the boundary
    // behaviour this pins is what matters, not that value's current presence.)
    CHECK(!has_code(V.validate(sic_schottky("C4D17065", "SiC", "sicSchottky", 0.80)),
                    "DIO_VF_SIC_BARRIER"));
    // Wolfspeed C4D20120A, an ordinary traced SiC Schottky at 1.5 V.
    CHECK(!has_code(V.validate(sic_schottky("C4D20120A", "SiC", "sicSchottky", 1.5)),
                    "DIO_VF_SIC_BARRIER"));
}

// --- 3. powerDissipation vs the record's own thermal path ------------------

namespace {
json thermal_diode(const char* ref, double pd, double rjc, double rja, double tj,
                   bool tvs) {
    json p = json::parse(R"json({"semiconductor": {"diode": {"manufacturerInfo": {
      "reference": "", "datasheetInfo": {"part": {"technology": "Si"},
      "electrical": {"reverseVoltage": 600},
      "thermal": {}}}}}})json");
    auto& di = p["semiconductor"]["diode"]["manufacturerInfo"];
    di["reference"] = ref;
    auto& e = di["datasheetInfo"]["electrical"];
    e["powerDissipation"] = pd;
    if (tvs) e["standoffVoltage"] = 200.0;
    auto& t = di["datasheetInfo"]["thermal"];
    if (rjc > 0) t["thermalResistanceJunctionCase"] = rjc;
    if (rja > 0) t["thermalResistanceJunctionAmbient"] = rja;
    t["junctionTemperatureMax"] = tj;
    return p;
}
}  // namespace

// Wolfspeed CSD06060A stores 360 W behind a path good for 75 W -- a 4.8x
// self-contradiction inside one record.
TEST_CASE("Pd vs Rth: a diode contradicting its own thermal path is flagged",
          "[semiconductors][pdrth]") {
    Verdict v = V.validate(thermal_diode("CSD06060A", 360.0, 2.0, 0, 175.0, false));
    CHECK(has(v, "DIO_POWER_THERMAL", Severity::Suspicious));
    CHECK(v.valid);
}

// THE TRAP, first half. A TVS's powerDissipation is the PEAK PULSE power over
// 10/1000 us, ~100x its steady-state rating by design. Vishay P6KE200A really is
// a 600 W part. An un-gated version of this rule accused it and seven siblings --
// eight real parts out of ten hits.
TEST_CASE("Pd vs Rth: a real TVS peak-pulse rating is not accused",
          "[semiconductors][pdrth]") {
    Verdict v = V.validate(thermal_diode("P6KE200A", 600.0, 10.0, 0, 175.0, true));
    CHECK(!has_code(v, "DIO_POWER_THERMAL"));
    CHECK(v.valid);
}

// THE TRAP, second half, and the review's own near-miss false accusation:
// powerDissipation mixes case- and ambient-referenced values with no
// discriminator field. Vishay SIHP065N60E-GE3 stores a real 250 W Ptot (Tc=25 C)
// with only a 62 K/W junction-to-AMBIENT path, i.e. 124x the 2.0 W that reference
// implies. Judging it by the ambient path condemns a correct record, so a record
// with no junction-to-case reference must SKIP, not fire.
TEST_CASE("Pd vs Rth: an ambient-only record skips instead of firing",
          "[semiconductors][pdrth]") {
    json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
      "reference": "SIHP065N60E-GE3", "datasheetInfo": {"part": {"technology": "Si"},
      "electrical": {"drainSourceVoltage": 600, "powerDissipation": 250},
      "thermal": {"thermalResistanceJunctionAmbient": 62, "junctionTemperatureMax": 150}
      }}}}})json");
    Verdict v = V.validate(p);
    CHECK(!has_code(v, "MOS_POWER_THERMAL"));
    CHECK(std::find(v.skipped.begin(), v.skipped.end(), "MOS_POWER_THERMAL") !=
          v.skipped.end());
    CHECK(v.valid);
    // And a record whose j-c and j-a values were written into each other's fields
    // is judged by the SMALLER resistance -- the most generous reference -- rather
    // than accused: 250 W against a swapped-in 0.5 K/W path is 250 W of headroom.
    p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["thermal"]
     ["thermalResistanceJunctionCase"] = 62.0;
    p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["thermal"]
     ["thermalResistanceJunctionAmbient"] = 0.5;
    CHECK(!has_code(V.validate(p), "MOS_POWER_THERMAL"));
}

// A real diode at the top of the defensible band: ST STPS30L60CW, 126 W against
// the 75 W its own 2.0 K/W path implies -- 1.68x, and it must stay silent.
TEST_CASE("Pd vs Rth: the highest defensible real ratio does not fire",
          "[semiconductors][pdrth]") {
    CHECK(!has_code(V.validate(thermal_diode("STPS30L60CW", 126.0, 2.0, 0, 175.0, false)),
                    "DIO_POWER_THERMAL"));
}

// --- 4. Surge-to-average ratio ---------------------------------------------

namespace {
json surge_diode(const char* ref, double iff, double ifsm, bool tvs) {
    json p = json::parse(R"json({"semiconductor": {"diode": {"manufacturerInfo": {
      "reference": "", "datasheetInfo": {"part": {"technology": "Si",
      "subType": "rectifier"}, "electrical": {"reverseVoltage": 600}}}}}})json");
    auto& di = p["semiconductor"]["diode"]["manufacturerInfo"];
    di["reference"] = ref;
    auto& e = di["datasheetInfo"]["electrical"];
    e["forwardCurrent"] = iff;
    e["surgeCurrent"] = ifsm;
    if (tvs) {
        e["standoffVoltage"] = 24.0;
        di["datasheetInfo"]["part"]["subType"] = "tvs";
    }
    return p;
}
}  // namespace

// Vishay VS-80CPU02-N3 is an 80 A part whose forwardCurrent is the constant 2.0 A
// of a wrong grid column: 330 A / 2 A = 165, where real rectifiers run 10-40.
// DIO_SURGE_VS_IF (surge < forward) is perfectly happy with this pair, which is
// why the whole scale block was invisible.
TEST_CASE("Surge ratio: a 165x surge-to-average ratio is flagged",
          "[semiconductors][surge]") {
    Verdict v = V.validate(surge_diode("VS-80CPU02-N3", 2.0, 330.0, false));
    CHECK(has(v, "DIO_SURGE_RATIO", Severity::Suspicious));
    CHECK(!has_code(v, "DIO_SURGE_VS_IF"));
    CHECK(v.valid);
}

// NEGATIVE FIXTURE, and the tightest margin in this whole change: Nexperia
// BAS70VY -- the very part the review cited at 71,000 -- is, with its
// forwardCurrent repaired, a REAL 70 mA / 5 A small-signal Schottky at 71.4x.
// It is the highest datasheet-verified ratio in the corpus and must not fire.
TEST_CASE("Surge ratio: the repaired BAS70VY at 71x is a real part",
          "[semiconductors][surge]") {
    CHECK(!has_code(V.validate(surge_diode("BAS70VY", 0.07, 5.0, false)),
                    "DIO_SURGE_RATIO"));
    // Vishay 1N5400: 3 A average, 200 A single-cycle surge = 66.7x, straight off
    // the datasheet.
    CHECK(!has_code(V.validate(surge_diode("1N5400", 3.0, 200.0, false)),
                    "DIO_SURGE_RATIO"));
    // Nexperia BAS16DY at 90.9x is the closest live non-firing row of all.
    CHECK(!has_code(V.validate(surge_diode("BAS16DY", 0.11, 10.0, false)),
                    "DIO_SURGE_RATIO"));
}

// A TVS's surgeCurrent is a peak PULSE current against a standoff voltage, not a
// single-cycle rectifier surge: Littelfuse SMAJ24A clamps 8/20 us pulses at tens
// of amps while its steady forward rating is well under an amp. Different pair,
// excluded by construction.
TEST_CASE("Surge ratio: a TVS peak pulse current is excluded",
          "[semiconductors][surge]") {
    CHECK(!has_code(V.validate(surge_diode("SMAJ24A", 0.05, 40.0, true)),
                    "DIO_SURGE_RATIO"));
}

// ---------------------------------------------------------------------------
// CIAS circuit bricks — validate_circuit (the "Blade Runner for circuits").
// A brick is not a part: no discriminator, no manufacturerInfo, own entry point.
// ---------------------------------------------------------------------------

namespace {

// Minimal two-winding brick carrying one coupledInductors component. `matrix` is
// substituted verbatim so a test can hand it a deliberately broken one.
json coupled_brick(const std::string& matrix, const std::string& extra = "") {
    return json::parse(R"json({"name":"t","ports":[{"name":"a"},{"name":"b"}],
      "components":[{"name":"LM","data":{"behavioral":{"nature":"coupledInductors",
        "inductanceMatrix":)json" + matrix + extra + R"json(},
        "inputs":{"designRequirements":{"name":"t"}}}}],
      "connections":[
        {"name":"n1","endpoints":[{"component":"LM","pin":"winding1_start"},{"port":"a"}]},
        {"name":"n2","endpoints":[{"component":"LM","pin":"winding1_end"},{"port":"b"}]}]})json");
}

bool has(const Verdict& v, const std::string& code) {
    for (const Finding& f : v.findings)
        if (f.code == code) return true;
    return false;
}

}  // namespace

TEST_CASE("circuit: a well-formed coupled-inductor brick is valid", "[circuits]") {
    Verdict v = validate_circuit(coupled_brick("[[1e-9,2e-10],[2e-10,1e-9]]"));
    CHECK(v.valid);
    CHECK(v.findings.empty());
}

TEST_CASE("circuit: pairwise |k| <= 1 does NOT imply positive-definite", "[circuits]") {
    // Every off-diagonal |k| is exactly 0.9, so the converter's pairwise coupling bound
    // passes and it emits the netlist happily. The eigenvalues are {-0.8, 1.9, 1.9}: the
    // current vector [1,-1,1] stores 0.5*i^T L i = -1.2 J. Negative stored energy.
    // This case is the entire reason CIR_L_NOT_PD exists.
    Verdict v = validate_circuit(
        coupled_brick("[[1.0,0.9,-0.9],[0.9,1.0,0.9],[-0.9,0.9,1.0]]"));
    CHECK_FALSE(v.valid);
    REQUIRE(has(v, "CIR_L_NOT_PD"));
    for (const Finding& f : v.findings)
        if (f.code == "CIR_L_NOT_PD") {
            CHECK(f.severity == Severity::Impossible);
            CHECK(f.value == 3.0);   // Cholesky fails at the 3rd leading minor
        }
    // and it must NOT be reported as a pairwise-coupling problem, because it is not one
    CHECK_FALSE(has(v, "CIR_L_ASYMMETRIC"));
}

TEST_CASE("circuit: a positive-definite 3x3 with strong coupling stays valid", "[circuits]") {
    // Same magnitudes, consistent signs — physically realizable, must not fire.
    Verdict v = validate_circuit(
        coupled_brick("[[1.0,0.9,0.81],[0.9,1.0,0.9],[0.81,0.9,1.0]]"));
    CHECK(v.valid);
    CHECK_FALSE(has(v, "CIR_L_NOT_PD"));
}

TEST_CASE("circuit: mutual inductance must be reciprocal", "[circuits]") {
    Verdict v = validate_circuit(coupled_brick("[[1e-9,3e-10],[2e-10,1e-9]]"));
    CHECK_FALSE(v.valid);
    CHECK(has(v, "CIR_L_ASYMMETRIC"));
}

TEST_CASE("circuit: a winding with no self inductance is a short", "[circuits]") {
    Verdict v = validate_circuit(coupled_brick("[[1e-9,0],[0,0]]"));
    CHECK_FALSE(v.valid);
    CHECK(has(v, "CIR_L_NONPOS_DIAG"));
    // Cholesky says nothing new once the diagonal is already bad — no double report
    CHECK_FALSE(has(v, "CIR_L_NOT_PD"));
}

TEST_CASE("circuit: seriesResistance must have one entry per winding", "[circuits]") {
    Verdict v = validate_circuit(
        coupled_brick("[[1e-9,2e-10],[2e-10,1e-9]]", R"json(,"seriesResistance":[1e-3])json"));
    CHECK_FALSE(v.valid);
    CHECK(has(v, "CIR_L_R_LENGTH"));
}

// One-element bricks for the degenerate-value tests. `family` is the PEAS
// discriminator and `key` its designRequirements value field, so the R, L and C
// cases differ ONLY in the two strings that should make them behave differently.
json one_element_brick(const char* family, const char* key, const char* value) {
    return json::parse(std::string(R"json({"name":"z","ports":[{"name":"a"},{"name":"b"}],
      "components":[{"name":"X1","data":{")json") + family + R"json(":{},
        "inputs":{"designRequirements":{")json" + key + R"json(":{"nominal":)json" +
                       value + R"json(}}}}}],
      "connections":[
        {"name":"n1","endpoints":[{"component":"X1","pin":"1"},{"port":"a"}]},
        {"name":"n2","endpoints":[{"component":"X1","pin":"2"},{"port":"b"}]}]})json");
}

TEST_CASE("circuit: a zero-farad capacitor is an open, not a short", "[circuits]") {
    // Live case: bricks 750811612 and 750315229 each carry one, and both are
    // faithful — WE-OLEFD.lib and WE-PPTI_1209.lib declare `.param Cprm2=0pf`.
    // Zero farads removes the branch; it is not a short and not impossible.
    Verdict v = validate_circuit(one_element_brick("capacitor", "capacitance", "0"));
    CHECK(v.valid);
    CHECK_FALSE(has_code(v, "CIR_NONPOSITIVE"));
    REQUIRE(has(v, "CIR_ZERO_CAPACITANCE"));
    for (const Finding& f : v.findings)
        if (f.code == "CIR_ZERO_CAPACITANCE") {
            CHECK(f.severity == Severity::Suspicious);
            CHECK(f.message.find("short") == std::string::npos);
        }
    CHECK_FALSE(has_code(v, "CIR_VALUE_RANGE"));  // diagnosed once, not twice
}

TEST_CASE("circuit: a zero-ohm resistor and a zero-henry inductor are shorts",
          "[circuits]") {
    for (const Verdict& v : {validate_circuit(one_element_brick("resistor", "resistance", "0")),
                             validate_circuit(one_element_brick(
                                 "magnetic", "magnetizingInductance", "0"))}) {
        CHECK_FALSE(v.valid);
        REQUIRE(has(v, "CIR_NONPOSITIVE"));
        for (const Finding& f : v.findings)
            if (f.code == "CIR_NONPOSITIVE") {
                CHECK(f.severity == Severity::Impossible);
                CHECK(f.message.find("short") != std::string::npos);
            }
    }
}

TEST_CASE("circuit: a negative value is an energy source whatever the kind",
          "[circuits]") {
    for (const Verdict& v :
         {validate_circuit(one_element_brick("resistor", "resistance", "-1")),
          validate_circuit(one_element_brick("capacitor", "capacitance", "-1e-9")),
          validate_circuit(one_element_brick("magnetic", "magnetizingInductance", "-1e-6"))}) {
        CHECK_FALSE(v.valid);
        REQUIRE(has(v, "CIR_NONPOSITIVE"));
        for (const Finding& f : v.findings)
            if (f.code == "CIR_NONPOSITIVE") {
                CHECK(f.severity == Severity::Impossible);
                CHECK(f.message.find("energy source") != std::string::npos);
                CHECK(f.message.find("short") == std::string::npos);
            }
    }
}

TEST_CASE("circuit: 1e100 ohm is an in-band sentinel, not a measurement", "[circuits]") {
    // Live case: SC70_82400274 carries 1,196 of them. Suspicious, not impossible — it is
    // a widespread modelling idiom for "open", and it simulates.
    json b = json::parse(R"json({"name":"s","ports":[{"name":"a"},{"name":"b"}],
      "components":[{"name":"R1","data":{"resistor":{},
        "inputs":{"designRequirements":{"resistance":{"nominal":1e100}}}}}],
      "connections":[
        {"name":"n1","endpoints":[{"component":"R1","pin":"1"},{"port":"a"}]},
        {"name":"n2","endpoints":[{"component":"R1","pin":"2"},{"port":"b"}]}]})json");
    Verdict v = validate_circuit(b);
    CHECK(v.valid);                       // suspicious does not invalidate
    REQUIRE(has(v, "CIR_SENTINEL_VALUE"));
    for (const Finding& f : v.findings)
        if (f.code == "CIR_SENTINEL_VALUE") CHECK(f.severity == Severity::Suspicious);
    CHECK_FALSE(has(v, "CIR_VALUE_RANGE"));  // diagnosed as a sentinel, not a range slip
}

TEST_CASE("circuit: a supercapacitor is not out of range", "[circuits]") {
    // Calibration case: a 1 F ceiling fired on 87 real bricks (851617031001_100F is a
    // 100 F cell). Correct physics must not trip a range check.
    json b = json::parse(R"json({"name":"sc","ports":[{"name":"a"},{"name":"b"}],
      "components":[{"name":"C1","data":{"capacitor":{},
        "inputs":{"designRequirements":{"capacitance":{"nominal":350}}}}}],
      "connections":[
        {"name":"n1","endpoints":[{"component":"C1","pin":"1"},{"port":"a"}]},
        {"name":"n2","endpoints":[{"component":"C1","pin":"2"},{"port":"b"}]}]})json");
    Verdict v = validate_circuit(b);
    CHECK(v.valid);
    CHECK(v.findings.empty());
}

TEST_CASE("circuit: a net reachable only through C but exposed at a port does not float",
          "[circuits]") {
    // The connector pin-field shape: `ref` is reached only through capacitors inside the
    // brick, and the consumer ties it to the board return plane. Ignoring the port
    // exemption fired this check on 38.84% of the live corpus.
    json b = json::parse(R"json({"name":"pf","ports":[{"name":"a"},{"name":"b"},{"name":"ref"}],
      "components":[
        {"name":"L1","data":{"magnetic":{},
          "inputs":{"designRequirements":{"magnetizingInductance":{"nominal":1e-9},
                                          "turnsRatios":[]}}}},
        {"name":"Cref","data":{"capacitor":{},
          "inputs":{"designRequirements":{"capacitance":{"nominal":1e-13}}}}}],
      "connections":[
        {"name":"na","endpoints":[{"component":"L1","pin":"primary_start"},{"port":"a"},
                                  {"component":"Cref","pin":"1"}]},
        {"name":"nb","endpoints":[{"component":"L1","pin":"primary_end"},{"port":"b"}]},
        {"name":"nref","endpoints":[{"port":"ref"},{"component":"Cref","pin":"2"}]}]})json");
    Verdict v = validate_circuit(b);
    CHECK(v.valid);
    CHECK_FALSE(has(v, "CIR_FLOATING_NODE"));
}

TEST_CASE("circuit: a net reachable only through C and NOT ported does float", "[circuits]") {
    json b = json::parse(R"json({"name":"fl","ports":[{"name":"a"},{"name":"b"}],
      "components":[
        {"name":"R1","data":{"resistor":{},
          "inputs":{"designRequirements":{"resistance":{"nominal":50}}}}},
        {"name":"C1","data":{"capacitor":{},
          "inputs":{"designRequirements":{"capacitance":{"nominal":1e-9}}}}}],
      "connections":[
        {"name":"na","endpoints":[{"component":"R1","pin":"1"},{"port":"a"}]},
        {"name":"nb","endpoints":[{"component":"R1","pin":"2"},{"port":"b"},
                                  {"component":"C1","pin":"1"}]},
        {"name":"norphan","endpoints":[{"component":"C1","pin":"2"},
                                       {"component":"C1","pin":"2b"}]}]})json");
    Verdict v = validate_circuit(b);
    REQUIRE(has(v, "CIR_FLOATING_NODE"));
    for (const Finding& f : v.findings)
        if (f.code == "CIR_FLOATING_NODE") CHECK(f.severity == Severity::Suspicious);
    CHECK(v.valid);   // suspicious: this rule was wrong about a third of the corpus once
}

TEST_CASE("circuit: a non-object brick is rejected, not coerced", "[circuits]") {
    CHECK_THROWS_AS(validate_circuit(json::parse("[]")), std::invalid_argument);
}

TEST_CASE("circuit: check codes are unique and non-empty", "[circuits]") {
    std::vector<std::string> codes = circuit_check_codes();
    CHECK_FALSE(codes.empty());
    std::sort(codes.begin(), codes.end());
    CHECK(std::adjacent_find(codes.begin(), codes.end()) == codes.end());
}

// ---------------------------------------------------------------------------
// Threshold-boundary and normalisation regressions (2026-09-04 audit)
// ---------------------------------------------------------------------------

// Amphenol 88980-002LF carried 20 A x 0.055 ohm = EXACTLY 1.100 V, the melting
// voltage of tungsten and the plating-agnostic ceiling, and returned NO findings
// because the comparison was a strict >. Placeholder resistances are round
// numbers, so a round threshold is one they land on precisely, not above.
TEST_CASE("CONN: contact voltage EXACTLY on the melting-voltage ceiling fires", "[connector]") {
    json p = good_connector();
    auto& d = p["connector"]["manufacturerInfo"]["datasheetInfo"];
    d["mechanical"]["pitch"] = 0.00508;
    d["electrical"]["ratedCurrentPerContact"] = 20.0;
    d["electrical"]["contactResistance"] = 0.055;   // 20 * 0.055 == 1.100 V exactly
    if (d.contains("material") && d["material"].contains("contactPlating"))
        d["material"]["contactPlating"].erase("matingAreaMaterialRef");
    REQUIRE(20.0 * 0.055 == thr::CONN_UMELT_MAX_ANY);   // the boundary, not above it
    Verdict v = V.validate(p);
    CHECK(has(v, "CONN_CONTACT_VOLTAGE", Severity::Suspicious));
}

// Same boundary against a TABULATED plating: tin melts at exactly 0.13 V.
// Same boundary against a TABULATED plating. Tin's SOFTENING voltage (0.07 V) is
// the lowest rung: a value sitting exactly on it escaped the check entirely under
// a strict >, because the melting rung above it did not fire either.
TEST_CASE("CONN: contact voltage EXACTLY on a plating's softening voltage fires", "[connector]") {
    json p = good_connector();
    auto& d = p["connector"]["manufacturerInfo"]["datasheetInfo"];
    d["electrical"]["ratedCurrentPerContact"] = 1.0;
    d["electrical"]["contactResistance"] = 0.07;    // 1 * 0.07 == 0.07 V, tin's softening
    d["material"]["contactPlating"]["matingAreaMaterialRef"] = "sn-tin";
    REQUIRE(1.0 * 0.07 == 0.07);   // exactly ON the tabulated threshold, not above it
    Verdict v = V.validate(p);
    CHECK(has(v, "CONN_CONTACT_VOLTAGE", Severity::Suspicious));
}

// norm_tech deleted non-ASCII bytes, so an accented brand name and the
// ASCII-folded twin a vendor feed produces normalised to different strings and
// every equality test built on it lost the pair.
TEST_CASE("norm_tech transliterates accents instead of deleting them", "[helpers]") {
    auto n = [](const char* s) { json j = s; return norm_tech(&j); };
    CHECK(n("Würth Elektronik") == n("Wurth Elektronik"));
    CHECK(n("Würth Elektronik") == "wurthelektronik");
    CHECK(n("Weidmüller") == n("Weidmuller"));
    CHECK(n("Weidmüller") == "weidmuller");
    CHECK(n("Schaffner Élektronik") == n("Schaffner Elektronik"));
    CHECK(n("Bourns Ångström") == n("Bourns Angstrom"));
    CHECK(n("Groß") == "gross");
    CHECK(n("Łódź") == "lodz");           // Latin Extended-A
    CHECK(n("TE Connectivity") == "teconnectivity");   // ASCII path unchanged
}

// The check the transliteration exists to protect.
TEST_CASE("GEN_SERIES_IS_MANUFACTURER sees an ASCII-folded brand name", "[general]") {
    json p = good_connector();
    p["connector"]["manufacturerInfo"]["name"] = "Würth Elektronik";
    p["connector"]["manufacturerInfo"]["datasheetInfo"]["part"]["series"] = "Wurth Elektronik";
    CHECK(has(V.validate(p), "GEN_SERIES_IS_MANUFACTURER", Severity::Suspicious));
}

// ===========================================================================
// Electromechanical + potentiometer + connector-accessory families
//
// These four discriminators used to make PartValidator::validate() THROW
// "no known component discriminator" — on 25,940 live rows (relays 4,693,
// switches 2,914, potentiometers 106, connector accessories 18,227). A gate
// that cannot run reads as a pass, so every one of those parts had been
// reported clean without ever being looked at.
//
// Each check below has BOTH a must-fire and a must-stay-quiet case. To prove
// the pair is measuring the check and not something else, run the same cases
// against the revert harness with the check switched off:
//     TAS_VALIDATOR_SUPPRESS=<CODE> ./build/tas_validator_tests_revert "<name>"
// the must-fire case must go RED and the must-stay-quiet case must stay GREEN.
// ===========================================================================

// Omron G2R-1-E, 24 VDC coil: 1 Form C, 16 A / 250 VAC contacts, 1,152 ohm coil
// (24^2/1152 = 0.500 W against the datasheet's 0.53 W — the ~6% gap between a
// cold DC resistance and the rated coil power is what REL_COIL_OHMS_SUS = 1.6
// is set wide enough to tolerate).
json good_relay() {
    return json::parse(R"json({"relay": {"manufacturerInfo": {
      "name": "Omron", "reference": "G2R-1-E-DC24", "datasheetInfo": {
        "part": {"partNumber": "G2R-1-E-DC24", "technology": "electromechanical",
                 "subType": "generalPurposePower", "actuationMode": "monostable",
                 "description": "General Purpose Power Relay, 1 Form C, 16 A, 24 VDC coil"},
        "electrical": {
          "input": {"inputType": "coil", "coilVoltage": {"nominal": 24.0},
                    "coilVoltageType": "dc", "coilResistance": 1152.0, "coilPower": 0.53,
                    "coilCount": 1},
          "contacts": {"form": {"poles": 1, "form": "C", "throw": "changeover"},
                       "ratedCurrent": 16.0, "ratedVoltage": 250.0, "ratedVoltageType": "ac",
                       "carryCurrent": 16.0, "contactResistance": 0.1,
                       "electricalLife": 100000, "mechanicalLife": 20000000},
          "operateTime": 0.015, "releaseTime": 0.01},
        "provenance": [{"source": "manufacturerDatasheet"}]
      }}}})json");
}

// C&K 7101 toggle: 1 Form C, 5 A / 120 VAC, two maintained positions.
json good_switch() {
    return json::parse(R"json({"switch": {"manufacturerInfo": {
      "name": "C&K", "reference": "7101SYZQE", "datasheetInfo": {
        "part": {"partNumber": "7101SYZQE", "technology": "toggle",
                 "subType": "generalPurpose", "description": "Toggle Switch, SPDT, 5 A"},
        "electrical": {"contacts": {"form": {"poles": 1, "form": "C", "throw": "changeover"},
                                    "ratedCurrent": 5.0, "ratedVoltage": 120.0,
                                    "ratedVoltageType": "ac", "plating": "silver"}},
        "mechanical": {"positions": 2, "positionSequence": ["on", "off"], "detented": true},
        "provenance": [{"source": "manufacturerDatasheet"}]
      }}}})json");
}

// Bourns 3296W-1-103, 10 kohm cermet trimmer, 0.5 W. Its maximum working
// voltage is the datasheet's own "200 VDC or sqrt(P*R), whichever is LESS" —
// sqrt(0.5 * 10000) = 70.7 V here, which is exactly the relation
// POT_VOLTAGE_POWER tests.
json good_pot() {
    return json::parse(R"json({"potentiometer": {"manufacturerInfo": {
      "name": "Bourns", "reference": "3296W-1-103LF", "datasheetInfo": {
        "part": {"partNumber": "3296W-1-103LF", "technology": "cermet",
                 "adjustmentAccess": "trimmer",
                 "description": "Trimmer Potentiometer, 10 kOhm, 0.5 W, cermet"},
        "electrical": {"totalResistance": {"nominal": 10000.0}, "resistanceTolerance": 0.1,
                       "powerRating": 0.5, "maximumWorkingVoltage": 70.0, "gangs": 1,
                       "endResistance": 2.0, "independentLinearity": 0.005,
                       "taper": {"law": "linear", "exponent": 1.0},
                       "wiper": {"resistance": 3.0, "maximumCurrent": 0.005}},
        "mechanical": {"case": "3296W", "mounting": "board",
                       "actuation": {"turns": 25, "mechanicalTravel": 9000.0,
                                     "electricalTravel": 8640.0}},
        "provenance": [{"source": "manufacturerDatasheet"}]
      }}}})json");
}

// TE 350550-2, Universal MATE-N-LOK pin contact: 18-24 AWG / 0.205-0.823 mm^2,
// 5 A. The published AWG range and the published area range agree gauge for
// gauge (AWG 24 = 0.2047 mm^2, AWG 18 = 0.8231 mm^2).
json good_accessory() {
    return json::parse(R"json({"connectorAccessory": {"manufacturerInfo": {
      "name": "TE Connectivity", "reference": "350550-2X", "datasheetInfo": {
        "part": {"partNumber": "350550-2X",
                 "description": "Pin Contact, 18 - 24 AWG, Crimp, Universal MATE-N-LOK"},
        "accessoryDetails": {"kind": "contact", "terminationStyle": "crimp",
                             "wireGaugeRange": {"minimumAwg": 18, "maximumAwg": 24,
                                                "minimumArea": 2.047e-7,
                                                "maximumArea": 8.231e-7}},
        "electrical": {"ratedCurrentPerContact": 5.0, "ratedVoltage": 600.0},
        "provenance": [{"source": "manufacturerDatasheet"}]
      }}}})json");
}

json& rel_elec(json& p) {
    return p["relay"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
}
json& swt_ds(json& p) { return p["switch"]["manufacturerInfo"]["datasheetInfo"]; }
json& pot_elec(json& p) {
    return p["potentiometer"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
}
json& acc_ds(json& p) { return p["connectorAccessory"]["manufacturerInfo"]["datasheetInfo"]; }

// --- dispatch --------------------------------------------------------------

TEST_CASE("the four formerly undispatchable families are judged, not thrown at",
          "[dispatch][relay][switch][potentiometer][accessory]") {
    for (const json& p : {good_relay(), good_switch(), good_pot(), good_accessory()}) {
        Verdict v;
        REQUIRE_NOTHROW(v = V.validate(p));
        INFO("record: " << p.dump());
        for (const Finding& f : v.findings) INFO(f.code << " " << f.message);
        CHECK(v.valid);
        CHECK(v.findings.empty());
    }
}

TEST_CASE("a CIAS brick handed to validate() says so instead of 'unknown discriminator'",
          "[dispatch][circuits]") {
    json brick = json::parse(R"json({"name":"half-bridge","ports":[{"name":"a"}],
                                     "components":[],"connections":[]})json");
    REQUIRE_THROWS_AS(V.validate(brick), std::invalid_argument);
    try {
        V.validate(brick);
    } catch (const std::invalid_argument& e) {
        CHECK(std::string(e.what()).find("validate_circuit") != std::string::npos);
    }
}

TEST_CASE("a TAS converter document handed to validate() says so", "[dispatch]") {
    json doc = json::parse(R"json({"inputs":{},"topology":{"stages":[]}})json");
    REQUIRE_THROWS_AS(V.validate(doc), std::invalid_argument);
    try {
        V.validate(doc);
    } catch (const std::invalid_argument& e) {
        CHECK(std::string(e.what()).find("converter document") != std::string::npos);
    }
}

// --- shared contact set (contacts.cpp) -------------------------------------

TEST_CASE("CONTACT_FORM_THROW: form letter contradicting throw fires", "[relay][contacts]") {
    json p = good_relay();
    // TE 1618406-1 / K1124232 / 5-1617802-5 carry exactly this: "1 Form X
    // SPST-NC". Form X is SPST-NO-DM, a MAKE contact; the throw says break.
    rel_elec(p)["contacts"]["form"]["form"] = "X";
    rel_elec(p)["contacts"]["form"]["throw"] = "normallyClosed";
    CHECK(has(V.validate(p), "CONTACT_FORM_THROW", Severity::Suspicious));
}

TEST_CASE("CONTACT_FORM_THROW: a matching Form C / changeover pair stays quiet",
          "[relay][contacts]") {
    CHECK_FALSE(has_code(V.validate(good_relay()), "CONTACT_FORM_THROW"));
}

TEST_CASE("CONTACT_FORM_THROW: an unmappable letter (P, bridging) is not judged",
          "[relay][contacts]") {
    json p = good_relay();
    rel_elec(p)["contacts"]["form"]["form"] = "P";
    rel_elec(p)["contacts"]["form"]["throw"] = "normallyOpen";
    CHECK_FALSE(has_code(V.validate(p), "CONTACT_FORM_THROW"));
}

TEST_CASE("CONTACT_VOLTAGE_RANGE: minimumVoltage above ratedVoltage fires",
          "[relay][contacts]") {
    json p = good_relay();
    rel_elec(p)["contacts"]["minimumVoltage"] = 400.0;   // rated is 250 V
    CHECK(has(V.validate(p), "CONTACT_VOLTAGE_RANGE", Severity::Impossible));
}

TEST_CASE("CONTACT_VOLTAGE_RANGE: a real 12 V lower bound stays quiet", "[relay][contacts]") {
    json p = good_relay();
    rel_elec(p)["contacts"]["minimumVoltage"] = 12.0;
    CHECK_FALSE(has_code(V.validate(p), "CONTACT_VOLTAGE_RANGE"));
}

TEST_CASE("CONTACT_CARRY_VS_SWITCH: carry below the switching rating fires",
          "[relay][contacts]") {
    json p = good_relay();
    rel_elec(p)["contacts"]["carryCurrent"] = 10.0;   // switches 16 A
    CHECK(has(V.validate(p), "CONTACT_CARRY_VS_SWITCH", Severity::Suspicious));
}

TEST_CASE("CONTACT_CARRY_VS_SWITCH: carry above the switching rating stays quiet",
          "[relay][contacts]") {
    json p = good_relay();
    rel_elec(p)["contacts"]["carryCurrent"] = 20.0;
    CHECK_FALSE(has_code(V.validate(p), "CONTACT_CARRY_VS_SWITCH"));
}

TEST_CASE("CONTACT_LIFE_ORDER: loaded life outlasting unloaded life fires",
          "[relay][contacts]") {
    json p = good_relay();
    rel_elec(p)["contacts"]["electricalLife"] = 50000000;   // mechanical is 2e7
    CHECK(has(V.validate(p), "CONTACT_LIFE_ORDER", Severity::Suspicious));
}

TEST_CASE("CONTACT_LIFE_ORDER: 1e5 electrical under 2e7 mechanical stays quiet",
          "[relay][contacts]") {
    CHECK_FALSE(has_code(V.validate(good_relay()), "CONTACT_LIFE_ORDER"));
}

TEST_CASE("CONTACT_SWITCHING_POWER: P above ratedVoltage*ratedCurrent fires",
          "[relay][contacts]") {
    json p = good_relay();
    rel_elec(p)["contacts"]["maximumSwitchingPower"] = 5000.0;   // 250 V * 16 A = 4000 W
    CHECK(has(V.validate(p), "CONTACT_SWITCHING_POWER", Severity::Impossible));
}

TEST_CASE("CONTACT_SWITCHING_POWER: a DC power rating inside the envelope stays quiet",
          "[relay][contacts]") {
    json p = good_relay();
    rel_elec(p)["contacts"]["maximumSwitchingPower"] = 240.0;
    CHECK_FALSE(has_code(V.validate(p), "CONTACT_SWITCHING_POWER"));
}

TEST_CASE("CONTACT_RESISTANCE: a 'contact' resistance of kiloohms fires",
          "[relay][contacts]") {
    json p = good_relay();
    rel_elec(p)["contacts"]["contactResistance"] = 1000.0;
    CHECK(has(V.validate(p), "CONTACT_RESISTANCE", Severity::Impossible));
}

TEST_CASE("CONTACT_RESISTANCE: 100 milliohm stays quiet", "[relay][contacts]") {
    CHECK_FALSE(has_code(V.validate(good_relay()), "CONTACT_RESISTANCE"));
}

// Alf ruling 2026-12-26: a solid-state / PhotoMOS relay's closed-state
// resistance is a MOSFET on-resistance, legitimately above 100 ohm on signal
// parts. The discriminator is the typed part.technology enum.
TEST_CASE("CONTACT_RESISTANCE: a 150 ohm solid-state (PhotoMOS) output is not judged as a "
          "metallic contact, a 150 ohm electromechanical contact still is",
          "[relay][contacts]") {
    json ssr = json::parse(R"json({"relay": {"manufacturerInfo": {
      "name": "Panasonic", "reference": "AQY210EH", "datasheetInfo": {
        "part": {"partNumber": "AQY210EH", "technology": "solidState"},
        "electrical": {
          "input": {"inputType": "optoIsolated"},
          "contacts": {"form": {"poles": 1, "form": "A", "throw": "normallyOpen"},
                       "ratedCurrent": 0.13, "ratedVoltage": 350.0,
                       "contactResistance": 150.0}},
        "provenance": [{"source": "manufacturerDatasheet"}]
      }}}})json");
    CHECK_FALSE(has(V.validate(ssr), "CONTACT_RESISTANCE", Severity::Impossible));

    json mech = good_relay();
    rel_elec(mech)["contacts"]["contactResistance"] = 150.0;
    CHECK(has(V.validate(mech), "CONTACT_RESISTANCE", Severity::Impossible));
}

TEST_CASE("CONTACT_POSITIVITY: a zero contact current rating fires", "[relay][contacts]") {
    json p = good_relay();
    rel_elec(p)["contacts"]["ratedCurrent"] = 0.0;
    CHECK(has(V.validate(p), "CONTACT_POSITIVITY", Severity::Impossible));
}

TEST_CASE("CONTACT_POSITIVITY: a 1 mA dry-circuit rating stays quiet", "[switch][contacts]") {
    json p = good_switch();
    swt_ds(p)["electrical"]["contacts"]["ratedCurrent"] = 0.001;
    CHECK_FALSE(has_code(V.validate(p), "CONTACT_POSITIVITY"));
}

TEST_CASE("CONTACT_ISOLATION: clearance longer than creepage fires", "[relay][contacts]") {
    json p = good_relay();
    rel_elec(p)["isolation"] = {{"creepage", 0.004}, {"clearance", 0.008}};
    CHECK(has(V.validate(p), "CONTACT_ISOLATION", Severity::Impossible));
}

TEST_CASE("CONTACT_ISOLATION: creepage above clearance stays quiet", "[relay][contacts]") {
    json p = good_relay();
    rel_elec(p)["isolation"] = {{"creepage", 0.008}, {"clearance", 0.004}};
    CHECK_FALSE(has_code(V.validate(p), "CONTACT_ISOLATION"));
}

// --- relays ----------------------------------------------------------------

TEST_CASE("REL_COIL_OHMS_LAW: a coil power that is not V^2/R fires", "[relay]") {
    json p = good_relay();
    rel_elec(p)["input"]["coilPower"] = 12.0;   // 24^2/1152 = 0.5 W
    CHECK(has(V.validate(p), "REL_COIL_OHMS_LAW", Severity::Impossible));
}

TEST_CASE("REL_COIL_OHMS_LAW: the datasheet's own 0.53 W against 0.50 W implied stays quiet",
          "[relay]") {
    CHECK_FALSE(has_code(V.validate(good_relay()), "REL_COIL_OHMS_LAW"));
}

TEST_CASE("REL_COIL_OHMS_LAW: an AC coil is skipped, not accused", "[relay]") {
    // An AC coil's current is set by its impedance, not its DC resistance, so
    // P = V^2/R_dc is the wrong relation and must not be applied.
    json p = good_relay();
    rel_elec(p)["input"]["coilVoltageType"] = "ac";
    rel_elec(p)["input"]["coilPower"] = 12.0;
    Verdict v = V.validate(p);
    CHECK_FALSE(has_code(v, "REL_COIL_OHMS_LAW"));
    CHECK(std::find(v.skipped.begin(), v.skipped.end(), "REL_COIL_OHMS_LAW") != v.skipped.end());
}

TEST_CASE("REL_COIL_ORDER: a pickup voltage above the rated coil voltage fires", "[relay]") {
    json p = good_relay();
    rel_elec(p)["input"]["pickupVoltage"] = 30.0;   // rated coil is 24 V
    CHECK(has(V.validate(p), "REL_COIL_ORDER", Severity::Impossible));
}

TEST_CASE("REL_COIL_ORDER: a 75%-of-rated pickup with a lower dropout stays quiet", "[relay]") {
    json p = good_relay();
    rel_elec(p)["input"]["pickupVoltage"] = 18.0;
    rel_elec(p)["input"]["dropoutVoltage"] = 2.4;
    rel_elec(p)["input"]["maximumContinuousVoltage"] = 26.4;
    CHECK_FALSE(has_code(V.validate(p), "REL_COIL_ORDER"));
}

TEST_CASE("REL_COIL_ORDER: dropout above pickup fires", "[relay]") {
    json p = good_relay();
    rel_elec(p)["input"]["pickupVoltage"] = 18.0;
    rel_elec(p)["input"]["dropoutVoltage"] = 20.0;
    CHECK(has(V.validate(p), "REL_COIL_ORDER", Severity::Impossible));
}

TEST_CASE("REL_POSITIVITY: a zero coil resistance fires", "[relay]") {
    json p = good_relay();
    rel_elec(p)["input"]["coilResistance"] = 0.0;
    CHECK(has(V.validate(p), "REL_POSITIVITY", Severity::Impossible));
}

TEST_CASE("REL_POSITIVITY: a 15 ms operate time stays quiet", "[relay]") {
    CHECK_FALSE(has_code(V.validate(good_relay()), "REL_POSITIVITY"));
}

TEST_CASE("REL_TECH_INPUT: a solid-state relay with a coil input fires", "[relay]") {
    json p = good_relay();
    p["relay"]["manufacturerInfo"]["datasheetInfo"]["part"]["technology"] = "solidState";
    CHECK(has(V.validate(p), "REL_TECH_INPUT", Severity::Suspicious));
}

TEST_CASE("REL_TECH_INPUT: an electromechanical relay with a coil input stays quiet",
          "[relay]") {
    CHECK_FALSE(has_code(V.validate(good_relay()), "REL_TECH_INPUT"));
}

TEST_CASE("REL_REED_CURRENT: a reed relay with a contactor's rating fires", "[relay]") {
    json p = good_relay();
    p["relay"]["manufacturerInfo"]["datasheetInfo"]["part"]["technology"] = "reed";
    rel_elec(p)["contacts"]["ratedCurrent"] = 300.0;
    CHECK(has(V.validate(p), "REL_REED_CURRENT", Severity::Impossible));
}

TEST_CASE("REL_REED_CURRENT: the catalogue's real 3 A reed maximum stays quiet", "[relay]") {
    json p = good_relay();
    p["relay"]["manufacturerInfo"]["datasheetInfo"]["part"]["technology"] = "reed";
    rel_elec(p)["contacts"]["ratedCurrent"] = 3.0;
    CHECK_FALSE(has_code(V.validate(p), "REL_REED_CURRENT"));
}

TEST_CASE("REL_REED_CURRENT: a 16 A ELECTROMECHANICAL relay is not judged as a reed",
          "[relay]") {
    CHECK_FALSE(has_code(V.validate(good_relay()), "REL_REED_CURRENT"));
}

// --- switches --------------------------------------------------------------

TEST_CASE("SWT_POSITION_SEQUENCE: a sequence shorter than the position count fires",
          "[switch]") {
    json p = good_switch();
    swt_ds(p)["mechanical"]["positions"] = 3;   // sequence lists two
    CHECK(has(V.validate(p), "SWT_POSITION_SEQUENCE", Severity::Suspicious));
}

TEST_CASE("SWT_POSITION_SEQUENCE: two positions listed as two stays quiet", "[switch]") {
    CHECK_FALSE(has_code(V.validate(good_switch()), "SWT_POSITION_SEQUENCE"));
}

TEST_CASE("SWT_POSITIVITY: zero positions fires", "[switch]") {
    json p = good_switch();
    swt_ds(p)["mechanical"]["positions"] = 0;
    swt_ds(p)["mechanical"].erase("positionSequence");
    CHECK(has(V.validate(p), "SWT_POSITIVITY", Severity::Impossible));
}

TEST_CASE("SWT_POSITIVITY: a 1.27 mm terminal pitch stays quiet", "[switch]") {
    json p = good_switch();
    swt_ds(p)["mechanical"]["terminalPitch"] = 0.00127;
    CHECK_FALSE(has_code(V.validate(p), "SWT_POSITIVITY"));
}

// A circuit breaker, the only switch technology with a trip element.
json good_breaker() {
    json p = good_switch();
    swt_ds(p)["part"]["technology"] = "circuitBreaker";
    swt_ds(p)["part"]["description"] = "Thermal Circuit Breaker, 10 A, 250 VAC";
    swt_ds(p)["electrical"]["contacts"]["ratedCurrent"] = 15.0;
    swt_ds(p)["electrical"]["contacts"]["ratedVoltage"] = 250.0;
    swt_ds(p)["electrical"]["trip"] = json::parse(R"json({
      "mechanism": "thermal", "sensingConfiguration": "series", "ratedCurrent": 10.0,
      "interruptingCapacity": 1000.0, "tripFree": true,
      "tripCurve": {"currentMultiple": [2.0, 2.0, 4.0, 4.0], "time": [4.0, 40.0, 1.0, 8.0],
                    "bound": "nominal"}})json");
    return p;
}

TEST_CASE("SWT_BREAKER_TRIP: a circuitBreaker with no trip element fires", "[switch]") {
    json p = good_breaker();
    swt_ds(p)["electrical"].erase("trip");
    CHECK(has(V.validate(p), "SWT_BREAKER_TRIP", Severity::Suspicious));
}

TEST_CASE("SWT_BREAKER_TRIP: a toggle switch with no trip element stays quiet", "[switch]") {
    CHECK_FALSE(has_code(V.validate(good_switch()), "SWT_BREAKER_TRIP"));
}

TEST_CASE("SWT_BREAKER_TRIP: a breaker WITH its trip element stays quiet", "[switch]") {
    CHECK_FALSE(has_code(V.validate(good_breaker()), "SWT_BREAKER_TRIP"));
}

TEST_CASE("SWT_INTERRUPT_CAPACITY: a breaker that cannot break its own rating fires",
          "[switch]") {
    json p = good_breaker();
    swt_ds(p)["electrical"]["trip"]["interruptingCapacity"] = 5.0;   // rated 10 A
    CHECK(has(V.validate(p), "SWT_INTERRUPT_CAPACITY", Severity::Impossible));
}

TEST_CASE("SWT_INTERRUPT_CAPACITY: 1 kA against a 10 A handle stays quiet", "[switch]") {
    CHECK_FALSE(has_code(V.validate(good_breaker()), "SWT_INTERRUPT_CAPACITY"));
}

TEST_CASE("SWT_TRIP_VS_CONTACT: tripping above the contact rating fires", "[switch]") {
    json p = good_breaker();
    swt_ds(p)["electrical"]["trip"]["ratedCurrent"] = 30.0;   // contacts rated 15 A
    CHECK(has(V.validate(p), "SWT_TRIP_VS_CONTACT", Severity::Suspicious));
}

TEST_CASE("SWT_TRIP_VS_CONTACT: a 10 A handle inside 15 A contacts stays quiet", "[switch]") {
    CHECK_FALSE(has_code(V.validate(good_breaker()), "SWT_TRIP_VS_CONTACT"));
}

TEST_CASE("SWT_TRIP_CURVE: a curve that trips LATER at a higher overload fires", "[switch]") {
    json p = good_breaker();
    // 4x now trips slower than 2x on both edges of the band.
    swt_ds(p)["electrical"]["trip"]["tripCurve"]["time"] = {4.0, 40.0, 60.0, 80.0};
    CHECK(has(V.validate(p), "SWT_TRIP_CURVE", Severity::Impossible));
}

TEST_CASE("SWT_TRIP_CURVE: the live band-at-one-multiple shape stays quiet", "[switch]") {
    // Every one of the 108 live tripCurve rows stores the two EDGES of a band at
    // ONE multiple ("4 to 40 s at 200%"). A naive monotonicity test over the raw
    // arrays condemns all 108; this is the regression that shape must not cause.
    json p = good_breaker();
    swt_ds(p)["electrical"]["trip"]["tripCurve"] =
        json::parse(R"json({"currentMultiple":[2.0,2.0],"time":[4.0,40.0],
                            "bound":"nominal"})json");
    CHECK_FALSE(has_code(V.validate(p), "SWT_TRIP_CURVE"));
}

TEST_CASE("SWT_TRIP_CURVE: a real falling two-point band stays quiet", "[switch]") {
    CHECK_FALSE(has_code(V.validate(good_breaker()), "SWT_TRIP_CURVE"));
}

TEST_CASE("SWT_TRIP_CURVE: index-aligned arrays of different lengths fire", "[switch]") {
    json p = good_breaker();
    swt_ds(p)["electrical"]["trip"]["tripCurve"]["time"] = {4.0, 40.0, 1.0};
    CHECK(has(V.validate(p), "SWT_TRIP_CURVE", Severity::Impossible));
}

// --- protection (EMAS protection.json) ----------------------------------------
// The good records are the five EMAS protection examples, verbatim (each read
// from its manufacturer datasheet): Littelfuse 0451001.MRL fuse, Bourns
// MF-MSMF050-2 PPTC, Bourns 2038-15-SM GDT, Schurter 0031.8201 fuse holder,
// Multicomp MP001618 thermal cut-off.
json good_prot_fuse() {
    return json::parse(R"json({"protection":{"manufacturerInfo":{"name":"Littelfuse","reference":"0451001.MRL","status":"production","family":"451","description":"NANO2 very fast-acting surface-mount fuse, 1 A, 125 V","datasheetUrl":"https://www.littelfuse.com/assetdocs/fuse-451-and-453-datasheet?assetguid=533cd5cc-956c-4243-867f-6ab5a62f6ba1","datasheetInfo":{"part":{"partNumber":"0451001.MRL","series":"451","family":"fuse","formFactor":"surfaceMount","application":"generalPurpose","description":"451/453 Series Very Fast-Acting Fuse (Nano2 SMF), 1.00 A, amp code 001., gold-plated caps, 1000 pcs tape and reel"},"electrical":{"ratedCurrent":1.0,"ratedVoltageAc":125,"ratedVoltageDc":125,"breakingCapacities":[{"current":50,"voltage":125,"voltageType":"acDc"},{"current":300,"voltage":32,"voltageType":"dc"},{"current":100,"voltage":100,"voltageType":"ac","standard":"PSE"}],"speed":"veryFastActing","meltingI2t":{"nominal":0.6029},"meltingI2tTime":0.008,"coldResistance":0.078,"coldResistanceTestCurrent":0.1,"openingTimes":[{"currentMultiple":1.0,"minimumTime":14400},{"currentMultiple":2.0,"maximumTime":5}]},"thermal":{"operatingTemperature":{"minimum":-55,"maximum":125}},"mechanical":{"length":{"nominal":0.0061,"minimum":0.0059,"maximum":0.0063},"width":{"nominal":0.00269,"minimum":0.00244,"maximum":0.00294},"height":{"nominal":0.00269,"minimum":0.00244,"maximum":0.00294}},"provenance":[{"source":"manufacturerDatasheet","verification":"valuesReadFromSource","verificationDate":"2026-10-18","sourceName":"Littelfuse 451/453 Series datasheet, revised GD. 12/01/25","sourceUrl":"https://www.littelfuse.com/assetdocs/fuse-451-and-453-datasheet?assetguid=533cd5cc-956c-4243-867f-6ab5a62f6ba1","retrievedDate":"2026-10-18"}]}}}})json");
}
json good_prot_pptc() {
    return json::parse(R"json({"protection":{"manufacturerInfo":{"name":"Bourns","reference":"MF-MSMF050-2","status":"production","family":"MF-MSMF","description":"PTC resettable fuse, 1812, I_hold 0.50 A, V_max 15 V","datasheetUrl":"https://www.bourns.com/docs/Product-Datasheets/mf-msmf.pdf","datasheetInfo":{"part":{"partNumber":"MF-MSMF050-2","series":"MF-MSMF","case":"1812","family":"resettableFuse","formFactor":"surfaceMount","description":"MF-MSMF Series PTC Resettable Fuse, model MF-MSMF050, tape and reel (-2)"},"electrical":{"holdCurrent":0.5,"tripCurrent":1.0,"maximumVoltage":15,"maximumFaultCurrent":100,"timeToTrip":{"current":8.0,"time":0.15},"trippedPowerDissipation":0.8,"minimumResistance":0.15,"maximumResistanceAfterTrip":1.0,"ratingTemperature":23},"thermal":{"operatingTemperature":{"minimum":-40,"maximum":85}},"mechanical":{"length":{"minimum":0.00437,"maximum":0.00473},"width":{"minimum":0.00307,"maximum":0.00341},"height":{"minimum":0.00055,"maximum":0.00085}},"provenance":[{"source":"manufacturerDatasheet","verification":"valuesReadFromSource","verificationDate":"2026-10-18","sourceName":"Bourns MF-MSMF Series datasheet, REV. BE, 09/26","sourceUrl":"https://www.bourns.com/docs/Product-Datasheets/mf-msmf.pdf","retrievedDate":"2026-10-18"}]}}}})json");
}
json good_prot_gdt() {
    return json::parse(R"json({"protection":{"manufacturerInfo":{"name":"Bourns","reference":"2038-15-SM","status":"production","family":"2038","description":"Miniature symmetrical 3-electrode surface-mount gas discharge tube, 150 V","datasheetUrl":"https://www.bourns.com/docs/product-datasheets/2038-xx-sm.pdf","datasheetInfo":{"part":{"partNumber":"2038-15-SM","series":"2038","family":"gasDischargeTube","formFactor":"surfaceMount","application":"telecom","description":"2038 Series Miniature Symmetrical 3-Electrode Surface Mount Gas Discharge Tube (Mini-TRIGARD)"},"electrical":{"electrodeCount":3,"dcSparkoverVoltage":{"nominal":150,"minimum":112.5,"maximum":187.5},"dcSparkoverRampRate":100,"impulseSparkoverVoltages":[{"voltage":350,"rampRate":100000000.0,"bound":"typical"},{"voltage":500,"rampRate":1000000000.0,"bound":"typical"}],"impulseDischargeCurrents":[{"current":10000,"waveform":"8/20","operations":1},{"current":5000,"waveform":"8/20","operations":10},{"current":200,"waveform":"10/1000","operations":300},{"current":200,"waveform":"10/700","operations":500},{"current":10,"waveform":"10/1000","operations":1500}],"acDischargeCurrents":[{"current":10,"duration":1,"operations":1},{"current":5,"duration":1,"operations":10}],"insulationResistance":1000000000.0,"insulationResistanceTestVoltage":100,"capacitance":1e-12,"capacitanceTestFrequency":1000000.0,"arcVoltage":10,"glowVoltage":70,"glowArcTransitionCurrent":0.5,"dcHoldoverVoltage":80,"impulseTransverseDelay":5e-08},"thermal":{"operatingTemperature":{"minimum":-40,"maximum":90}},"mechanical":{"length":{"nominal":0.0075,"minimum":0.00724,"maximum":0.00776},"diameter":{"nominal":0.005,"minimum":0.0047,"maximum":0.0053}},"provenance":[{"source":"manufacturerDatasheet","verification":"valuesReadFromSource","verificationDate":"2026-10-18","sourceName":"Bourns 2038 Series datasheet, REV. Q 10/26","sourceUrl":"https://www.bourns.com/docs/product-datasheets/2038-xx-sm.pdf","retrievedDate":"2026-10-18"}]}}}})json");
}
json good_prot_holder() {
    return json::parse(R"json({"protection":{"manufacturerInfo":{"name":"Schurter","reference":"0031.8201","status":"production","family":"OGN","description":"Fuseholder open design, 5 x 20 mm, THT, pin distance 22.5 mm, tin-plated, bulk 100 pcs","datasheetUrl":"https://www.schurter.com/en/datasheet/typ_OGN.pdf","datasheetInfo":{"part":{"partNumber":"0031.8201","series":"OGN","family":"fuseHolder","formFactor":"throughHole","application":"acPower","description":"OGN Fuseholder Open Design, 5 x 20 mm, THT, IEC 60335-1"},"electrical":{"fuseLink":{"format":"cartridge","designation":"5 x 20 mm","diameter":0.005,"length":0.02},"ratedCurrent":16,"ratedVoltageAc":500,"ratedVoltageDc":500,"ratedPowerAcceptance":4,"ratedPowerAcceptanceCurrent":16,"ratedPowerAcceptanceAmbientTemperature":23,"contactResistance":0.01,"shockSafeCategory":"PC1"},"thermal":{"operatingTemperature":{"minimum":-40,"maximum":85}},"mechanical":{"weight":0.0017,"assemblyType":"tht"},"provenance":[{"source":"manufacturerDatasheet","verification":"valuesReadFromSource","verificationDate":"2026-10-18","sourceName":"Schurter OGN datasheet, 01.09.2025","sourceUrl":"https://www.schurter.com/en/datasheet/typ_OGN.pdf","retrievedDate":"2026-10-18"}]}}}})json");
}
json good_prot_tco() {
    return json::parse(R"json({"protection":{"manufacturerInfo":{"name":"Multicomp Pro","reference":"MP001618","status":"production","family":"BTT","description":"Thermal Fuse, 73\u00b0C, 15A, 250V AC, Axial Leaded","datasheetUrl":"https://www.farnell.com/datasheets/2877838.pdf","datasheetInfo":{"part":{"partNumber":"MP001618","series":"BTT","family":"thermalCutoff","formFactor":"throughHoleAxial","description":"BTT thermal cutoff fuse, axial leaded, metal casing, epoxy sealing"},"electrical":{"ratedFunctioningTemperature":73,"functioningTemperature":{"nominal":69,"minimum":67,"maximum":71},"holdingTemperature":50,"maximumTemperatureLimit":150,"ratedCurrent":15,"ratedVoltageAc":250,"sensingElement":"pellet","reset":"nonResettable"},"mechanical":{"diameter":{"nominal":0.004},"length":{"nominal":0.01}},"provenance":[{"source":"manufacturerDatasheet","verification":"valuesReadFromSource","verificationDate":"2026-10-18","sourceName":"Multicomp Pro BTT thermal fuse datasheet, V1.0 16/12/19","sourceUrl":"https://www.farnell.com/datasheets/2877838.pdf","retrievedDate":"2026-10-18"}]}}}})json");
}
json& prt_ds(json& p) { return p["protection"]["manufacturerInfo"]["datasheetInfo"]; }
json& prt_el(json& p) { return prt_ds(p)["electrical"]; }

TEST_CASE("protection: the five datasheet examples carry no IMPOSSIBLE finding",
          "[protection]") {
    for (const json& p : {good_prot_fuse(), good_prot_pptc(), good_prot_gdt(),
                          good_prot_holder(), good_prot_tco()}) {
        const Verdict v = V.validate(p);
        CHECK(v.valid);
        for (const auto& f : v.findings) {
            INFO(f.code << ": " << f.message);
            CHECK(f.severity != Severity::Impossible);
        }
    }
}

TEST_CASE("protection: a family outside the EMAS enum is malformed, not skipped",
          "[protection]") {
    json p = good_prot_fuse();
    prt_ds(p)["part"]["family"] = "circuitBreaker";
    CHECK_THROWS_AS(V.validate(p), MalformedField);
}

TEST_CASE("protection: a record with two discriminators fires GEN_MULTI_DISCRIMINATOR",
          "[protection]") {
    json p = good_prot_fuse();
    p["varistor"] = json::object();
    CHECK(has(V.validate(p), "GEN_MULTI_DISCRIMINATOR", Severity::Impossible));
}

// fuse
TEST_CASE("PRT_FUSE_BREAK_VS_RATED: a breaking capacity below the rated current fires",
          "[protection]") {
    json p = good_prot_fuse();
    prt_el(p)["breakingCapacities"][0]["current"] = 0.5;   // rated 1 A
    CHECK(has(V.validate(p), "PRT_FUSE_BREAK_VS_RATED", Severity::Impossible));
}
TEST_CASE("PRT_FUSE_BREAK_VS_RATED: 50 A breaking on a 1 A link stays quiet", "[protection]") {
    CHECK_FALSE(has_code(V.validate(good_prot_fuse()), "PRT_FUSE_BREAK_VS_RATED"));
}

TEST_CASE("PRT_FUSE_BREAK_VOLTAGE: a DC breaking test above the DC rating is suspicious",
          "[protection]") {
    json p = good_prot_fuse();
    prt_el(p)["breakingCapacities"][1]["voltage"] = 250;   // dc, rated 125 V DC
    const Verdict v = V.validate(p);
    CHECK(has(v, "PRT_FUSE_BREAK_VOLTAGE", Severity::Suspicious));
    CHECK_FALSE(has(v, "PRT_FUSE_BREAK_VOLTAGE", Severity::Impossible));
}
TEST_CASE("PRT_FUSE_BREAK_VOLTAGE: Bel Fuse RST 500's printed UL 277 V AC line is suspicious, "
          "and the part stays valid", "[protection]") {
    // The candidate row, verbatim: ratedVoltageAc 250 V; the approvals table prints
    // "80mA-6.3A/250V AC @ 35A" and "80mA-6.3A/277V AC @ 100A" (Rev. RST Dec2023).
    const json p = json::parse(R"json({"protection": {"manufacturerInfo": {"name": "Bel Fuse", "reference": "RST 500", "status": "obsolete", "datasheetUrl": "https://www.belfuse.com/media/datasheets/products/circuit-protection/ds-cp-rst-series.pdf", "datasheetInfo": {"part": {"family": "fuse", "formFactor": "throughHoleRadial", "partNumber": "RST 500", "series": "RST"}, "electrical": {"ratedCurrent": 0.5, "ratedVoltageAc": 250.0, "breakingCapacities": [{"current": 35.0, "voltage": 250.0, "voltageType": "ac"}, {"current": 100.0, "voltage": 277.0, "voltageType": "ac"}], "speed": "timeLag", "coldResistance": 0.18, "voltageDrop": {"maximum": 0.114}, "powerDissipation": {"maximum": 0.29}, "openingTimes": [{"currentMultiple": 1.5, "minimumTime": 3600.0}, {"currentMultiple": 2.1, "maximumTime": 120.0}, {"currentMultiple": 2.75, "minimumTime": 0.4, "maximumTime": 10.0}, {"currentMultiple": 4.0, "minimumTime": 0.15, "maximumTime": 3.0}, {"currentMultiple": 10.0, "minimumTime": 0.02, "maximumTime": 0.15}]}, "thermal": {"operatingTemperature": {"minimum": -55.0, "maximum": 125.0}}, "provenance": [{"source": "manufacturerDatasheet", "sourceName": "Bel Fuse Type RST time lag radial lead micro fuse datasheet, Rev. RST Dec2023", "sourceUrl": "https://www.belfuse.com/media/datasheets/products/circuit-protection/ds-cp-rst-series.pdf", "retrievedDate": "2026-12-09", "fields": ["manufacturerInfo.status", "part.partNumber", "part.family", "part.formFactor", "part.series", "electrical.ratedCurrent", "electrical.ratedVoltageAc", "electrical.breakingCapacities", "electrical.speed", "electrical.coldResistance", "electrical.voltageDrop", "electrical.powerDissipation", "electrical.openingTimes", "thermal.operatingTemperature"], "verification": "partNamed", "verificationDate": "2026-12-09", "verificationMethod": "Row \"RST 500\" of the electrical-specifications table: 500 mA, typical cold resistance 0.18 ohm, volt-drop at 100 % In 0.114 V max, maximum power dissipation 0.29 W. Breaking capacities from the safety-approvals table (80 mA to 6.3 A: 35 A at 250 V AC or 10 In whichever is greater; 10 In is 5 A here). Opening times from the IEC 60127-3 sheet 4 table (1.5 In 1 hour min, 2.1 In 2 min max, 2.75 In 400 ms min and 10 s max, 4 In 150 ms min and 3 s max, 10 In 20 ms min and 150 ms max). The sheet is marked EOL, last buy 2024-08-31. Melting I2t columns are not stored (no bound is printed)."}]}}}})json");
    const Verdict v = V.validate(p);
    CHECK(v.valid);
    CHECK(has(v, "PRT_FUSE_BREAK_VOLTAGE", Severity::Suspicious));
    CHECK_FALSE(has(v, "PRT_FUSE_BREAK_VOLTAGE", Severity::Impossible));
}
TEST_CASE("PRT_FUSE_BREAK_VOLTAGE: an AC test is judged against the AC rating only",
          "[protection]") {
    json p = good_prot_fuse();
    prt_el(p)["ratedVoltageDc"] = 32;                       // 32 V DC, 125 V AC
    prt_el(p)["breakingCapacities"] = json::parse(
        R"json([{"current":100,"voltage":125,"voltageType":"ac"},
                {"current":300,"voltage":32,"voltageType":"dc"}])json");
    CHECK_FALSE(has_code(V.validate(p), "PRT_FUSE_BREAK_VOLTAGE"));
}
TEST_CASE("PRT_FUSE_BREAK_VOLTAGE: the datasheet's three breaking lines stay quiet",
          "[protection]") {
    CHECK_FALSE(has_code(V.validate(good_prot_fuse()), "PRT_FUSE_BREAK_VOLTAGE"));
}

TEST_CASE("PRT_FUSE_OPENING_ORDER: minimumTime above maximumTime on one line fires",
          "[protection]") {
    json p = good_prot_fuse();
    prt_el(p)["openingTimes"][1]["minimumTime"] = 10;       // max 5 s at 2 x
    CHECK(has(V.validate(p), "PRT_FUSE_OPENING_ORDER", Severity::Impossible));
}
TEST_CASE("PRT_FUSE_OPENING_ORDER: opening at 10 x no sooner than the slowest 2 x fires",
          "[protection]") {
    json p = good_prot_fuse();
    prt_el(p)["openingTimes"].push_back(json::parse(R"json({"currentMultiple":10,"minimumTime":6})json"));
    CHECK(has(V.validate(p), "PRT_FUSE_OPENING_ORDER", Severity::Impossible));
}
TEST_CASE("PRT_FUSE_OPENING_ORDER: the overlapping IEC 60127-2 time-lag table stays quiet",
          "[protection]") {
    // IEC 60127-2 standard sheet 3 (time-lag T, 5 x 20 mm): 1.5 x >= 60 min,
    // 2.1 x <= 30 min, 2.75 x 0.4-10 s, 4 x 0.15-3 s, 10 x 20-150 ms. 4 x may
    // take up to 3 s while 2.75 x must take at least 0.4 s -- overlapping bands,
    // which the proposal's first rule ("a higher max above a lower min")
    // condemned.
    json p = good_prot_fuse();
    prt_el(p)["openingTimes"] = json::parse(R"json([
        {"currentMultiple":1.5,"minimumTime":3600},
        {"currentMultiple":2.1,"maximumTime":1800},
        {"currentMultiple":2.75,"minimumTime":0.4,"maximumTime":10},
        {"currentMultiple":4,"minimumTime":0.15,"maximumTime":3},
        {"currentMultiple":10,"minimumTime":0.02,"maximumTime":0.15}])json");
    CHECK_FALSE(has_code(V.validate(p), "PRT_FUSE_OPENING_ORDER"));
}

TEST_CASE("PRT_FUSE_I2T_ORDER: clearing below a short-time melting I2t fires", "[protection]") {
    json p = good_prot_fuse();
    prt_el(p)["clearingI2t"] = 0.3;                         // melting 0.6029 at 8 ms
    CHECK(has(V.validate(p), "PRT_FUSE_I2T_ORDER", Severity::Impossible));
}
TEST_CASE("PRT_FUSE_I2T_ORDER: clearing above melting stays quiet", "[protection]") {
    json p = good_prot_fuse();
    prt_el(p)["clearingI2t"] = 1.2;
    CHECK_FALSE(has_code(V.validate(p), "PRT_FUSE_I2T_ORDER"));
}
TEST_CASE("PRT_FUSE_I2T_ORDER: a melting I2t stated at 100 ms is not compared", "[protection]") {
    // Beyond the adiabatic limit the I2t to melt grows with the time; a 100 ms
    // melting I2t above a few-ms clearing I2t is honest.
    json p = good_prot_fuse();
    prt_el(p)["meltingI2tTime"] = 0.1;
    prt_el(p)["clearingI2t"] = 0.3;
    CHECK_FALSE(has_code(V.validate(p), "PRT_FUSE_I2T_ORDER"));
}

TEST_CASE("PRT_FUSE_I2T_ORDER: a max-only melting I2t has no floor and is not compared", "[protection]") {
    // EMAS 2026-12-05: meltingI2t holds what the sheet prints. Littelfuse 392
    // prints "Melting Integral 10xIN max."; a ceiling above the clearing I2t
    // proves nothing, so it must not raise the ordering finding.
    json p = good_prot_fuse();
    prt_el(p)["meltingI2t"] = json{{"maximum", 0.6029}};
    prt_el(p)["clearingI2t"] = 0.3;
    CHECK_FALSE(has_code(V.validate(p), "PRT_FUSE_I2T_ORDER"));
}
TEST_CASE("PRT_FUSE_I2T_ORDER: a min-only melting I2t above the clearing I2t fires", "[protection]") {
    // Littelfuse 372 prints "Melting Integral 10xIN min.": that floor is a
    // guaranteed melting I2t, so a clearing I2t below it is impossible.
    json p = good_prot_fuse();
    prt_el(p)["meltingI2t"] = json{{"minimum", 0.6029}};
    prt_el(p)["clearingI2t"] = 0.3;
    CHECK(has(V.validate(p), "PRT_FUSE_I2T_ORDER", Severity::Impossible));
}
TEST_CASE("PRT_FUSE_I2T_ORDER: a melting band compares its floor, not its ceiling", "[protection]") {
    json p = good_prot_fuse();
    prt_el(p)["meltingI2t"] = json{{"minimum", 0.25}, {"maximum", 0.9}};
    prt_el(p)["clearingI2t"] = 0.3;                         // above the 0.25 floor
    CHECK_FALSE(has_code(V.validate(p), "PRT_FUSE_I2T_ORDER"));
    prt_el(p)["clearingI2t"] = 0.2;                         // below the floor
    CHECK(has(V.validate(p), "PRT_FUSE_I2T_ORDER", Severity::Impossible));
}

// PPTC
TEST_CASE("PRT_PPTC_TRIP_HOLD: a trip current equal to the hold current fires", "[protection]") {
    json p = good_prot_pptc();
    prt_el(p)["tripCurrent"] = 0.5;                          // hold 0.5 A
    CHECK(has(V.validate(p), "PRT_PPTC_TRIP_HOLD", Severity::Impossible));
}
TEST_CASE("PRT_PPTC_TRIP_HOLD: 1.0 A trip over 0.5 A hold stays quiet", "[protection]") {
    CHECK_FALSE(has_code(V.validate(good_prot_pptc()), "PRT_PPTC_TRIP_HOLD"));
}

TEST_CASE("PRT_PPTC_RES_ORDER: a post-trip resistance below the minimum fires",
          "[protection]") {
    json p = good_prot_pptc();
    prt_el(p)["maximumResistanceAfterTrip"] = 0.1;           // R_min 0.15 Ohm
    CHECK(has(V.validate(p), "PRT_PPTC_RES_ORDER", Severity::Impossible));
}
TEST_CASE("PRT_PPTC_RES_ORDER: an inverted initial band fires", "[protection]") {
    json p = good_prot_pptc();
    prt_el(p)["maximumResistance"] = 0.1;                    // R_min 0.15 Ohm
    CHECK(has(V.validate(p), "PRT_PPTC_RES_ORDER", Severity::Impossible));
}
TEST_CASE("PRT_PPTC_RES_ORDER: 0.15 Ohm initial, 1.0 Ohm after trip stays quiet",
          "[protection]") {
    CHECK_FALSE(has_code(V.validate(good_prot_pptc()), "PRT_PPTC_RES_ORDER"));
}

TEST_CASE("PRT_PPTC_FAULT_VS_HOLD: a fault rating below the trip current fires",
          "[protection]") {
    json p = good_prot_pptc();
    prt_el(p)["maximumFaultCurrent"] = 0.8;                  // trip 1.0 A
    CHECK(has(V.validate(p), "PRT_PPTC_FAULT_VS_HOLD", Severity::Impossible));
}
TEST_CASE("PRT_PPTC_FAULT_VS_HOLD: 100 A fault over a 1 A trip stays quiet", "[protection]") {
    CHECK_FALSE(has_code(V.validate(good_prot_pptc()), "PRT_PPTC_FAULT_VS_HOLD"));
}

TEST_CASE("PRT_PPTC_TTT_CURRENT: a time-to-trip stated below the trip current fires",
          "[protection]") {
    json p = good_prot_pptc();
    prt_el(p)["timeToTrip"]["current"] = 0.9;                // trip 1.0 A
    CHECK(has(V.validate(p), "PRT_PPTC_TTT_CURRENT", Severity::Impossible));
}
TEST_CASE("PRT_PPTC_TTT_CURRENT: time-to-trip exactly at the trip current stays quiet",
          "[protection]") {
    json p = good_prot_pptc();
    prt_el(p)["timeToTrip"]["current"] = 1.0;                // strict: equal is allowed
    CHECK_FALSE(has_code(V.validate(p), "PRT_PPTC_TTT_CURRENT"));
}

// GDT / spark gap
TEST_CASE("PRT_GDT_SPARKOVER_BAND: a nominal above the maximum fires", "[protection]") {
    json p = good_prot_gdt();
    prt_el(p)["dcSparkoverVoltage"]["nominal"] = 200;        // max 187.5 V
    CHECK(has(V.validate(p), "PRT_GDT_SPARKOVER_BAND", Severity::Impossible));
}
TEST_CASE("PRT_GDT_SPARKOVER_BAND: 150 V +/-25 % stays quiet", "[protection]") {
    CHECK_FALSE(has_code(V.validate(good_prot_gdt()), "PRT_GDT_SPARKOVER_BAND"));
}

TEST_CASE("PRT_GDT_IMPULSE_VS_DC: an impulse sparkover below the DC minimum fires",
          "[protection]") {
    json p = good_prot_gdt();
    prt_el(p)["impulseSparkoverVoltages"][0]["voltage"] = 100;  // DC min 112.5 V
    CHECK(has(V.validate(p), "PRT_GDT_IMPULSE_VS_DC", Severity::Impossible));
}
TEST_CASE("PRT_GDT_IMPULSE_VS_DC: without a printed DC minimum it is not judged",
          "[protection]") {
    json p = good_prot_gdt();
    prt_el(p)["dcSparkoverVoltage"] = json::parse(R"json({"nominal":150})json");
    prt_el(p)["impulseSparkoverVoltages"][0]["voltage"] = 140;  // below nominal: not a bound
    CHECK_FALSE(has_code(V.validate(p), "PRT_GDT_IMPULSE_VS_DC"));
}
TEST_CASE("PRT_GDT_IMPULSE_VS_DC: 350 V at 100 V/us stays quiet", "[protection]") {
    CHECK_FALSE(has_code(V.validate(good_prot_gdt()), "PRT_GDT_IMPULSE_VS_DC"));
}

TEST_CASE("PRT_GDT_ARC_GLOW: an arc voltage above the glow voltage fires", "[protection]") {
    json p = good_prot_gdt();
    prt_el(p)["arcVoltage"] = 80;                            // glow 70 V
    CHECK(has(V.validate(p), "PRT_GDT_ARC_GLOW", Severity::Impossible));
}
// Alf ruling 2026-12-30: the glow voltage is compared with the NOMINAL DC sparkover,
// not with the minimum. This case used to assert that 120 V (above the 112.5 V
// minimum, below the 150 V nominal) fires; under the ruling it is a legal part, and
// the firing case moves to the nominal.
TEST_CASE("PRT_GDT_ARC_GLOW: a glow voltage between the DC sparkover minimum and nominal "
          "stays quiet", "[protection]") {
    json p = good_prot_gdt();
    prt_el(p)["glowVoltage"] = 120;                          // DC min 112.5 V, nominal 150 V
    CHECK_FALSE(has_code(V.validate(p), "PRT_GDT_ARC_GLOW"));
}
TEST_CASE("PRT_GDT_ARC_GLOW: a glow voltage at or above the DC sparkover nominal fires",
          "[protection]") {
    for (double glow : {150.0, 160.0}) {                     // nominal 150 V
        json p = good_prot_gdt();
        prt_el(p)["glowVoltage"] = glow;
        CHECK(has(V.validate(p), "PRT_GDT_ARC_GLOW", Severity::Impossible));
    }
}
TEST_CASE("PRT_GDT_ARC_GLOW: without a nominal the sparkover maximum is the bound",
          "[protection]") {
    json p = good_prot_gdt();
    prt_el(p)["dcSparkoverVoltage"] = json::parse(R"json({"minimum":112.5,"maximum":187.5})json");
    prt_el(p)["glowVoltage"] = 120;                          // above the minimum: legal
    CHECK_FALSE(has_code(V.validate(p), "PRT_GDT_ARC_GLOW"));
    prt_el(p)["glowVoltage"] = 190;                          // above the maximum
    CHECK(has(V.validate(p), "PRT_GDT_ARC_GLOW", Severity::Impossible));
}
// TDK B88069X9550B502 (T33-A230XF1): glow "~200 V", DC sparkover 230 V +-20 %.
TEST_CASE("PRT_GDT_ARC_GLOW: 200 V glow under a 230 V +-20 % sparkover stays quiet",
          "[protection]") {
    json p = good_prot_gdt();
    prt_el(p)["dcSparkoverVoltage"] =
        json::parse(R"json({"nominal":230,"minimum":184,"maximum":276})json");
    prt_el(p)["glowVoltage"] = 200;
    CHECK_FALSE(has_code(V.validate(p), "PRT_GDT_ARC_GLOW"));
}
TEST_CASE("PRT_GDT_ARC_GLOW: 10 V arc, 70 V glow, 112.5 V minimum stays quiet",
          "[protection]") {
    CHECK_FALSE(has_code(V.validate(good_prot_gdt()), "PRT_GDT_ARC_GLOW"));
}

TEST_CASE("PRT_GDT_PULSE_ORDER: more operations at a higher current of one waveform fires",
          "[protection]") {
    json p = good_prot_gdt();
    prt_el(p)["impulseDischargeCurrents"][0]["operations"] = 20;  // 10 kA x20 vs 5 kA x10
    CHECK(has(V.validate(p), "PRT_GDT_PULSE_ORDER", Severity::Impossible));
}
TEST_CASE("PRT_GDT_PULSE_ORDER: waveforms are never compared with each other",
          "[protection]") {
    // 200 A 10/700 x500 against 200 A 10/1000 x300 and 10 A 10/1000 x1500: the
    // datasheet's own lines, different labels kept apart (PEAS surgeWaveform).
    CHECK_FALSE(has_code(V.validate(good_prot_gdt()), "PRT_GDT_PULSE_ORDER"));
}
TEST_CASE("PRT_GDT_PULSE_ORDER: a spark gap is judged by the same sparkover block",
          "[protection]") {
    json p = good_prot_gdt();
    prt_ds(p)["part"]["family"] = "sparkGap";
    prt_el(p)["impulseDischargeCurrents"][0]["operations"] = 20;
    CHECK(has(V.validate(p), "PRT_GDT_PULSE_ORDER", Severity::Impossible));
}

// SPD module
json good_prot_spd() {
    json p = good_prot_fuse();
    prt_ds(p)["part"] = json::parse(
        R"json({"partNumber":"SPD-TEST","family":"surgeProtectiveDevice","formFactor":"dinRailModule"})json");
    prt_ds(p)["electrical"] = json::parse(R"json({"iecTestClass":"II",
        "maximumContinuousOperatingVoltage":275,"maximumContinuousOperatingVoltageType":"ac",
        "nominalDischargeCurrent":{"current":20000,"waveform":"8/20"},
        "maximumDischargeCurrent":{"current":40000,"waveform":"8/20"},
        "voltageProtectionLevel":1500})json");
    return p;
}
TEST_CASE("PRT_SPD_IMAX_IN: I_max below I_n at the same waveform fires", "[protection]") {
    json p = good_prot_spd();
    prt_el(p)["maximumDischargeCurrent"]["current"] = 10000;
    CHECK(has(V.validate(p), "PRT_SPD_IMAX_IN", Severity::Impossible));
}
TEST_CASE("PRT_SPD_IMAX_IN: different waveforms are not compared", "[protection]") {
    json p = good_prot_spd();
    prt_el(p)["maximumDischargeCurrent"] = json::parse(R"json({"current":12500,"waveform":"10/350"})json");
    CHECK_FALSE(has_code(V.validate(p), "PRT_SPD_IMAX_IN"));
}
TEST_CASE("PRT_SPD_IMAX_IN: 40 kA over 20 kA 8/20 stays quiet", "[protection]") {
    CHECK_FALSE(has_code(V.validate(good_prot_spd()), "PRT_SPD_IMAX_IN"));
}
TEST_CASE("PRT_SPD_UP_UC: a protection level not above U_c fires", "[protection]") {
    json p = good_prot_spd();
    prt_el(p)["voltageProtectionLevel"] = 275;
    CHECK(has(V.validate(p), "PRT_SPD_UP_UC", Severity::Impossible));
}
TEST_CASE("PRT_SPD_UP_UC: 1.5 kV over 275 V stays quiet", "[protection]") {
    CHECK_FALSE(has_code(V.validate(good_prot_spd()), "PRT_SPD_UP_UC"));
}

// thermal cut-off
TEST_CASE("PRT_TCO_HOLD_VS_TF: a holding temperature at T_f fires", "[protection]") {
    json p = good_prot_tco();
    prt_el(p)["holdingTemperature"] = 73;                    // T_f 73 degC
    CHECK(has(V.validate(p), "PRT_TCO_HOLD_VS_TF", Severity::Impossible));
}
TEST_CASE("PRT_TCO_HOLD_VS_TF: T_h 50 degC under T_f 73 degC stays quiet", "[protection]") {
    CHECK_FALSE(has_code(V.validate(good_prot_tco()), "PRT_TCO_HOLD_VS_TF"));
}
TEST_CASE("PRT_TCO_TM_VS_TF: a maximum temperature limit below T_f fires", "[protection]") {
    json p = good_prot_tco();
    prt_el(p)["maximumTemperatureLimit"] = 60;
    CHECK(has(V.validate(p), "PRT_TCO_TM_VS_TF", Severity::Impossible));
}
TEST_CASE("PRT_TCO_TM_VS_TF: T_m 150 degC over T_f 73 degC stays quiet", "[protection]") {
    CHECK_FALSE(has_code(V.validate(good_prot_tco()), "PRT_TCO_TM_VS_TF"));
}

// ESD suppressor (EMAS f7db0a6). The good record is EMAS example 10
// (NIC NXED0402S15X501TRF), verbatim.
json good_prot_esd() {
    return json::parse(R"json({"protection":{"manufacturerInfo":{"name":"NIC Components","reference":"NXED0402S15X501TRF","family":"NXED","description":"Surface-mount polymer ESD suppressor, 0402, 0.05 pF, 15 V rated","datasheetUrl":"https://www.niccomp.com/wp-content/uploads/catalog/nxed.pdf","datasheetInfo":{"part":{"partNumber":"NXED0402S15X501TRF","series":"NXED","case":"0402","family":"esdSuppressor","formFactor":"surfaceMount","application":"dataLine","description":"Surface Mount ESD Suppressor, NXED Series"},"electrical":{"ratedVoltage":15,"capacitance":{"nominal":5e-14,"minimum":0,"maximum":1e-13},"capacitanceTestFrequency":1000000.0,"capacitanceTestVoltage":1,"triggerVoltage":{"nominal":350,"maximum":500},"triggerVoltageTest":{"standard":"IEC 61000-4-2","dischargeMode":"contact","testVoltage":8000},"clampingVoltage":{"maximum":100},"clampingVoltageTime":2e-08,"clampingVoltageTest":{"standard":"IEC 61000-4-2","dischargeMode":"contact","testVoltage":8000},"leakageCurrent":{"maximum":1e-06},"leakageCurrentVoltage":15,"esdLevel":4},"thermal":{"operatingTemperature":{"minimum":-55,"maximum":125}},"mechanical":{"length":{"nominal":0.001,"minimum":0.00095,"maximum":0.00105},"width":{"nominal":0.0005,"minimum":0.00045,"maximum":0.00055},"height":{"nominal":0.00038,"minimum":0.00033,"maximum":0.00043}},"provenance":[{"source":"manufacturerDatasheet","verification":"valuesReadFromSource","verificationDate":"2026-12-28","sourceName":"NIC Components NXED Series datasheet (catalogue pages 68-69)","sourceUrl":"https://www.niccomp.com/wp-content/uploads/catalog/nxed.pdf","retrievedDate":"2026-12-28"}]}}}})json");
}
TEST_CASE("protection: the NXED0402 ESD suppressor example has no finding at all",
          "[protection][esd]") {
    const Verdict v = V.validate(good_prot_esd());
    CHECK(v.valid);
    for (const auto& f : v.findings) INFO(f.code << ": " << f.message);
    CHECK(v.findings.empty());
}

TEST_CASE("PRT_ESD_CLAMP_VS_TRIGGER: a clamp floor above the peak ceiling fires",
          "[protection][esd]") {
    json p = good_prot_esd();
    prt_el(p)["clampingVoltage"] = json::parse(R"json({"minimum":600,"maximum":700})json");
    CHECK(has(V.validate(p), "PRT_ESD_CLAMP_VS_TRIGGER", Severity::Impossible));
}
TEST_CASE("PRT_ESD_CLAMP_VS_TRIGGER: a max-only clamp above the peak maximum is suspicious",
          "[protection][esd]") {
    json p = good_prot_esd();
    prt_el(p)["clampingVoltage"] = json::parse(R"json({"maximum":600})json");  // peak 500 V max
    const Verdict v = V.validate(p);
    CHECK(has(v, "PRT_ESD_CLAMP_VS_TRIGGER", Severity::Suspicious));
    CHECK_FALSE(has(v, "PRT_ESD_CLAMP_VS_TRIGGER", Severity::Impossible));
}
TEST_CASE("PRT_ESD_CLAMP_VS_TRIGGER: different discharges are not compared",
          "[protection][esd]") {
    json p = good_prot_esd();
    prt_el(p)["clampingVoltage"] = json::parse(R"json({"minimum":600,"maximum":700})json");
    prt_el(p)["clampingVoltageTest"]["testVoltage"] = 15000;
    prt_el(p)["clampingVoltageTest"]["dischargeMode"] = "air";
    CHECK_FALSE(has_code(V.validate(p), "PRT_ESD_CLAMP_VS_TRIGGER"));
}

TEST_CASE("PRT_ESD_RATED_VS_CLAMP: a rated voltage at the clamp ceiling fires",
          "[protection][esd]") {
    json p = good_prot_esd();
    prt_el(p)["ratedVoltage"] = 100;                       // clamp 100 V max
    prt_el(p)["leakageCurrentVoltage"] = 100;
    CHECK(has(V.validate(p), "PRT_ESD_RATED_VS_CLAMP", Severity::Impossible));
}

TEST_CASE("PRT_ESD_LEAKAGE_VOLTAGE: leakage tested above the rated voltage is suspicious",
          "[protection][esd]") {
    json p = good_prot_esd();
    prt_el(p)["leakageCurrentVoltage"] = 24;               // rated 15 V
    const Verdict v = V.validate(p);
    CHECK(has(v, "PRT_ESD_LEAKAGE_VOLTAGE", Severity::Suspicious));
    CHECK_FALSE(has(v, "PRT_ESD_LEAKAGE_VOLTAGE", Severity::Impossible));
}

TEST_CASE("PRT_ESD_CAPACITANCE_SIGN: a zero capacitance maximum fires", "[protection][esd]") {
    json p = good_prot_esd();
    prt_el(p)["capacitance"] = json::parse(R"json({"maximum":0})json");
    CHECK(has(V.validate(p), "PRT_ESD_CAPACITANCE_SIGN", Severity::Impossible));
}
TEST_CASE("PRT_ESD_CAPACITANCE_SIGN: a negative minimum fires", "[protection][esd]") {
    json p = good_prot_esd();
    prt_el(p)["capacitance"]["minimum"] = -1e-14;
    CHECK(has(V.validate(p), "PRT_ESD_CAPACITANCE_SIGN", Severity::Impossible));
}
TEST_CASE("PRT_ESD_CAPACITANCE_SIGN: NXED's printed minimum of 0 stays quiet",
          "[protection][esd]") {
    CHECK_FALSE(has_code(V.validate(good_prot_esd()), "PRT_ESD_CAPACITANCE_SIGN"));
}

TEST_CASE("PRT_ESD_LEVEL_CONTACT: level 4 with a 6 kV contact rating and no air rating is "
          "suspicious", "[protection][esd]") {
    json p = good_prot_esd();
    prt_el(p)["esdVoltageContact"] = 6000;                 // level 4 = 8 kV contact
    const Verdict v = V.validate(p);
    CHECK(has(v, "PRT_ESD_LEVEL_CONTACT", Severity::Suspicious));
    CHECK_FALSE(has(v, "PRT_ESD_LEVEL_CONTACT", Severity::Impossible));
}
TEST_CASE("PRT_ESD_LEVEL_CONTACT: contact and air both below level 4 fires",
          "[protection][esd]") {
    json p = good_prot_esd();
    prt_el(p)["esdVoltageContact"] = 6000;
    prt_el(p)["esdVoltageAir"] = 8000;                     // level 4 = 15 kV air
    CHECK(has(V.validate(p), "PRT_ESD_LEVEL_CONTACT", Severity::Impossible));
}
TEST_CASE("PRT_ESD_LEVEL_CONTACT: an air rating that meets the level keeps it quiet",
          "[protection][esd]") {
    json p = good_prot_esd();
    prt_el(p)["esdVoltageContact"] = 6000;
    prt_el(p)["esdVoltageAir"] = 15000;
    CHECK_FALSE(has_code(V.validate(p), "PRT_ESD_LEVEL_CONTACT"));
}
TEST_CASE("PRT_ESD_LEVEL_CONTACT: 8 kV contact at level 4 stays quiet", "[protection][esd]") {
    json p = good_prot_esd();
    prt_el(p)["esdVoltageContact"] = 8000;
    CHECK_FALSE(has_code(V.validate(p), "PRT_ESD_LEVEL_CONTACT"));
}

// Electronic current limiter (EMAS 487068b). The good records are the four EMAS worked
// examples (Bourns TBU-CA050-300-WH, TBU-DT085-300-WH, TBU-PL085-200-WH,
// TBU-RS085-300-WH), read from the sibling EMAS checkout, as the SAS and CTAS examples
// are. A missing file FAILS the test -- it never skips.
json ecl_example(const std::string& file) {
    const std::string path = std::string(TAS_VALIDATOR_ROOT_DIR) + "/../../EMAS/examples/" + file;
    std::ifstream in(path);
    INFO("EMAS example fixture: " << path);
    REQUIRE(in.good());
    json doc = json::parse(in);
    REQUIRE(prt_ds(doc)["part"]["family"] == "electronicCurrentLimiter");
    return doc;
}
json ecl_ca() { return ecl_example("11_protection_electronic_current_limiter_bourns_tbu_ca050_300_wh.json"); }
json ecl_dt() { return ecl_example("12_protection_electronic_current_limiter_bourns_tbu_dt085_300_wh.json"); }
json ecl_pl() { return ecl_example("13_protection_electronic_current_limiter_bourns_tbu_pl085_200_wh.json"); }
json ecl_rs() { return ecl_example("14_protection_electronic_current_limiter_bourns_tbu_rs085_300_wh.json"); }
// The CA050 example with one electrical field replaced.
json ecl_with(const char* key, const char* value) {
    json p = ecl_ca();
    prt_el(p)[key] = json::parse(value);
    return p;
}

TEST_CASE("protection: the four EMAS electronicCurrentLimiter examples have no finding at all",
          "[protection][electronic_current_limiter]") {
    for (const json& p : {ecl_ca(), ecl_dt(), ecl_pl(), ecl_rs()}) {
        const Verdict v = V.validate(p);
        CHECK(v.valid);
        for (const auto& f : v.findings) UNSCOPED_INFO(f.code << ": " << f.message);
        CHECK(v.findings.empty());
    }
    // the clamp check really ran on the RS part, and says so where there is no clamp
    const auto skipped = [](const Verdict& v, const std::string& c) {
        return std::find(v.skipped.begin(), v.skipped.end(), c) != v.skipped.end();
    };
    CHECK_FALSE(skipped(V.validate(ecl_rs()), "PRT_ECL_CLAMP_BREAKDOWN"));
    CHECK(skipped(V.validate(ecl_ca()), "PRT_ECL_CLAMP_BREAKDOWN"));
}
TEST_CASE("protection: a family that EMAS does not have still throws, whatever its block",
          "[protection][electronic_current_limiter]") {
    json p = ecl_ca();
    prt_ds(p)["part"]["family"] = "transientBlockingUnit";
    CHECK_THROWS_AS(V.validate(p), MalformedField);
}
TEST_CASE("protection: an electronicCurrentLimiter without a required rating is malformed",
          "[protection][electronic_current_limiter]") {
    for (const char* k : {"triggerCurrent", "impulseWithstandVoltage"}) {
        json p = ecl_ca();
        prt_el(p).erase(k);
        CHECK_THROWS_AS(V.validate(p), MalformedField);
    }
}
TEST_CASE("PRT_ECL_POSITIVITY: zero ratings and negative magnitudes fire",
          "[protection][electronic_current_limiter]") {
    const char* c = "PRT_ECL_POSITIVITY";
    CHECK(has(V.validate(ecl_with("triggerCurrent", R"({"minimum":0,"nominal":0.45})")), c, Severity::Impossible));
    CHECK(has(V.validate(ecl_with("impulseWithstandVoltage", "0")), c, Severity::Impossible));
    for (const char* k : {"seriesResistance", "resistanceMismatch", "responseTime",
                          "quiescentCurrent", "resetVoltage", "resetVoltageReverse"}) {
        INFO(k);
        CHECK(has(V.validate(ecl_with(k, R"({"minimum":-0.5})")), c, Severity::Impossible));
        CHECK_FALSE(has_code(V.validate(ecl_with(k, R"({"minimum":0})")), c));
    }
}
TEST_CASE("PRT_ECL_BAND_ORDER: an inverted band fires on every banded field",
          "[protection][electronic_current_limiter]") {
    const char* c = "PRT_ECL_BAND_ORDER";
    const auto fires = [&](json p, const char* pointer) {
        INFO(pointer);
        prt_el(p)[json::json_pointer(pointer)] = json{{"minimum", 0.2}, {"maximum", 0.1}};
        CHECK(has(V.validate(p), c, Severity::Impossible));
    };
    for (const char* k : {"/triggerCurrent", "/seriesResistance", "/resistanceMismatch",
                          "/responseTime", "/quiescentCurrent", "/resetVoltage",
                          "/resetVoltageReverse", "/lineVoltageMonitor/supplyVoltage",
                          "/lineVoltageMonitor/thresholdOffsetVoltage",
                          "/lineVoltageMonitor/supplyCurrent"})
        fires(ecl_pl(), k);
    for (const char* k : {"/integratedClamp/capacitance", "/integratedClamp/positive/breakdownVoltage",
                          "/integratedClamp/negative/breakdownVoltage",
                          "/integratedClamp/positive/leakageCurrent",
                          "/integratedClamp/negative/leakageCurrent",
                          "/integratedClamp/positive/clampingVoltages/0/voltage",
                          "/integratedClamp/negative/clampingVoltages/2/voltage"})
        fires(ecl_rs(), k);
    // the typical value is compared with both ends
    CHECK(has(V.validate(ecl_with("resetVoltage", R"({"minimum":17,"nominal":16,"maximum":20})")), c, Severity::Impossible));
    CHECK(has(V.validate(ecl_with("resetVoltage", R"({"minimum":12,"nominal":21,"maximum":20})")), c, Severity::Impossible));
}
TEST_CASE("PRT_ECL_TRIGGER_RANGE: a trigger current outside 5 mA..15 A is suspicious",
          "[protection][electronic_current_limiter]") {
    const char* c = "PRT_ECL_TRIGGER_RANGE";
    // 300/450/600 mA written as amperes, and as microampere-scale values
    CHECK(has(V.validate(ecl_with("triggerCurrent", R"({"minimum":300,"nominal":450,"maximum":600})")), c, Severity::Suspicious));
    CHECK(has(V.validate(ecl_with("triggerCurrent", R"({"nominal":16})")), c, Severity::Suspicious));
    CHECK(has(V.validate(ecl_with("triggerCurrent", R"({"nominal":0.0049})")), c, Severity::Suspicious));
    // the printed extremes: 50 mA (TBU-CAxxx-050) and 1.5 A (TCS-DL004-750)
    CHECK_FALSE(has_code(V.validate(ecl_with("triggerCurrent", R"({"minimum":0.05,"nominal":0.075,"maximum":0.1})")), c));
    CHECK_FALSE(has_code(V.validate(ecl_with("triggerCurrent", R"({"minimum":0.75,"nominal":1.1,"maximum":1.5})")), c));
}
TEST_CASE("PRT_ECL_WITHSTAND_VS_AC: an impulse rating below the peak of the AC rating fires",
          "[protection][electronic_current_limiter]") {
    const char* c = "PRT_ECL_WITHSTAND_VS_AC";
    json p = ecl_with("impulseWithstandVoltage", "300");  // 250 V RMS peaks at 353.6 V
    CHECK(has(V.validate(p), c, Severity::Impossible));
    // P40-G prints 40 V impulse over 28 V RMS (39.6 V peak)
    p = ecl_with("impulseWithstandVoltage", "40");
    prt_el(p)["ratedVoltageAc"] = 28;
    CHECK_FALSE(has_code(V.validate(p), c));
    // 600 V over 425 V RMS (601 V peak) is rounding of the RMS figure; 580 V is not
    p = ecl_with("impulseWithstandVoltage", "600");
    prt_el(p)["ratedVoltageAc"] = 425;
    CHECK_FALSE(has_code(V.validate(p), c));
    prt_el(p)["impulseWithstandVoltage"] = 580;
    CHECK(has(V.validate(p), c, Severity::Impossible));
}
TEST_CASE("PRT_ECL_RESET_VS_WITHSTAND: a reset voltage at the withstand voltage fires in both modes",
          "[protection][electronic_current_limiter]") {
    const char* c = "PRT_ECL_RESET_VS_WITHSTAND";
    for (const char* k : {"resetVoltage", "resetVoltageReverse"}) {
        INFO(k);
        CHECK(has(V.validate(ecl_with(k, R"({"minimum":500,"maximum":600})")), c, Severity::Impossible));
        const Verdict loose = V.validate(ecl_with(k, R"({"minimum":12,"maximum":500})"));
        CHECK(has(loose, c, Severity::Suspicious));
        CHECK_FALSE(has(loose, c, Severity::Impossible));
        CHECK_FALSE(has_code(V.validate(ecl_with(k, R"({"minimum":12,"maximum":499})")), c));
    }
}
TEST_CASE("PRT_ECL_RESPONSE_RANGE: a response time outside 5 ns..10 us is suspicious",
          "[protection][electronic_current_limiter]") {
    const char* c = "PRT_ECL_RESPONSE_RANGE";
    CHECK(has(V.validate(ecl_with("responseTime", R"({"maximum":1e-3})")), c, Severity::Suspicious));
    CHECK(has(V.validate(ecl_with("responseTime", R"({"maximum":1.1e-5})")), c, Severity::Suspicious));
    CHECK(has(V.validate(ecl_with("responseTime", R"({"maximum":1e-9})")), c, Severity::Suspicious));
    CHECK(has(V.validate(ecl_with("responseTime", R"({"maximum":4.9e-9})")), c, Severity::Suspicious));
    CHECK_FALSE(has_code(V.validate(ecl_with("responseTime", R"({"nominal":5e-8})")), c));  // TCS-DL
}
TEST_CASE("PRT_ECL_CHANNELS: a channel count is whole, at least 1 and at most a few",
          "[protection][electronic_current_limiter]") {
    const char* c = "PRT_ECL_CHANNELS";
    CHECK(has(V.validate(ecl_with("numberOfChannels", "0")), c, Severity::Impossible));
    CHECK(has(V.validate(ecl_with("numberOfChannels", "1.5")), c, Severity::Impossible));
    CHECK(has(V.validate(ecl_with("numberOfChannels", "9")), c, Severity::Suspicious));
    CHECK_FALSE(has_code(V.validate(ecl_with("numberOfChannels", "8")), c));
}
TEST_CASE("PRT_ECL_QUIESCENT_VS_TRIGGER: the tripped current stays far below the trigger current",
          "[protection][electronic_current_limiter]") {
    const char* c = "PRT_ECL_QUIESCENT_VS_TRIGGER";
    // 0.25/0.50/1.00 mA written as amperes against a 0.3/0.45/0.6 A trigger
    CHECK(has(V.validate(ecl_with("quiescentCurrent", R"({"minimum":0.6,"maximum":1.0})")), c, Severity::Impossible));
    const Verdict near = V.validate(ecl_with("quiescentCurrent", R"({"maximum":0.031})"));
    CHECK(has(near, c, Severity::Suspicious));
    CHECK_FALSE(has(near, c, Severity::Impossible));
    CHECK_FALSE(has_code(V.validate(ecl_with("quiescentCurrent", R"({"maximum":0.029})")), c));
    // the largest printed ratio: 1 mA maximum over a 50 mA minimum trigger (TBU-CAxxx-050)
    CHECK_FALSE(has_code(V.validate(ecl_with("triggerCurrent", R"({"minimum":0.05,"nominal":0.075,"maximum":0.1})")), c));
}
TEST_CASE("PRT_ECL_CLAMP_BREAKDOWN: a clamp that breaks down below its working voltage fires",
          "[protection][electronic_current_limiter]") {
    const char* c = "PRT_ECL_CLAMP_BREAKDOWN";
    const auto with_vbr = [](const char* side, double v) {
        json p = ecl_rs();
        prt_el(p)["integratedClamp"][side]["breakdownVoltage"] = json{{"minimum", v}};
        return p;
    };
    // the two sides swapped: 7.5 V breakdown on the 12 V side
    CHECK(has(V.validate(with_vbr("positive", 7.5)), c, Severity::Impossible));
    CHECK(has(V.validate(with_vbr("negative", 5.0)), c, Severity::Impossible));
    const Verdict guard = V.validate(with_vbr("positive", 11.0));
    CHECK(has(guard, c, Severity::Suspicious));
    CHECK_FALSE(has(guard, c, Severity::Impossible));
}

// --- SAS thyristor / jfet / optocoupler (SAS 9c20cec) ----------------------
// The good records are SAS examples 08-12, verbatim, wrapped in the PEAS
// semiconductor discriminator the way TAS/data stores them.
json good_scr() {  // SAS examples/08_thyristor_scr_bt151_500r.json, verbatim, PEAS-wrapped
    return json::parse(R"json({"semiconductor":{"thyristor":{"manufacturerInfo":{"name":"WeEn Semiconductors","reference":"BT151-500R","status":"production","description":"SCR, 500 V, 12 A RMS, TO-220AB","datasheetUrl":"https://www.ween-semi.com/datasheet/BT151-500R.pdf","datasheetInfo":{"part":{"partNumber":"BT151-500R","technology":"Si","subType":"scr","case":"TO-220AB","package":"SOT78"},"electrical":{"conductionDirection":"unidirectional","repetitivePeakOffStateVoltage":500,"repetitivePeakReverseVoltage":500,"averageOnStateCurrent":7.5,"rmsOnStateCurrent":12,"onStateCurrentTemperature":109,"onStateCurrentTemperatureReference":"case","surgeOnStateCurrent":[{"current":120,"duration":0.01,"shape":"halfSine"},{"current":132,"duration":0.0083,"shape":"halfSine"}],"currentSquaredTime":72,"currentSquaredTimeDuration":0.01,"criticalRateOfRiseOnStateCurrent":50000000.0,"criticalRateOfRiseOffStateVoltage":{"minimum":50000000.0,"nominal":130000000.0},"criticalRateOfRiseOffStateVoltageTemperature":125,"gateTriggerCurrent":{"nominal":0.002,"maximum":0.015},"latchingCurrent":{"nominal":0.01,"maximum":0.04},"holdingCurrent":{"nominal":0.007,"maximum":0.02},"gateTriggerVoltage":{"nominal":0.6,"maximum":1.5},"peakGateCurrent":2,"peakGateReverseVoltage":5,"peakGatePower":5,"averageGatePower":0.5,"onStateVoltage":{"nominal":1.4,"maximum":1.75},"onStateVoltageCurrent":23,"offStateCurrent":[{"current":{"nominal":0.0001,"maximum":0.0005},"voltage":500,"temperature":125}],"gateControlledTurnOnTime":{"nominal":2e-06},"circuitCommutatedTurnOffTime":{"nominal":7e-05}},"thermal":{"thermalResistanceJunctionCase":1.3,"thermalResistanceJunctionAmbient":60,"junctionTemperatureMax":125},"mechanical":{"case":"TO-220AB","pinout":[{"pin":"1","name":"K","function":"cathode"},{"pin":"2","name":"A","function":"anode"},{"pin":"3","name":"G","function":"gate"},{"pin":"mb","name":"A","function":"anode"}]},"provenance":[{"source":"manufacturerDatasheet","sourceName":"WeEn BT151-500R product data sheet (22 February 2018)","sourceUrl":"https://www.ween-semi.com/datasheet/BT151-500R.pdf","retrievedDate":"2026-10-18","verification":"valuesReadFromSource","verificationDate":"2026-10-18","verificationMethod":"Rth(j-mb) recorded as junction-case; dVD/dt gate open, Tj 125 C"}]}}}}})json");
}
json good_triac() {  // SAS examples/09_thyristor_triac_bta16_600b.json, verbatim, PEAS-wrapped
    return json::parse(R"json({"semiconductor":{"thyristor":{"manufacturerInfo":{"name":"WeEn Semiconductors","reference":"BTA16-600B","status":"production","description":"4Q triac, 600 V, 16 A RMS, isolated TO-220","datasheetUrl":"https://www.ween-semi.com/datasheet/BTA16-600B.pdf","datasheetInfo":{"part":{"partNumber":"BTA16-600B","technology":"Si","subType":"triac","case":"TO-220","package":"IITO220"},"electrical":{"conductionDirection":"bidirectional","repetitivePeakOffStateVoltage":600,"rmsOnStateCurrent":16,"onStateCurrentTemperature":112,"onStateCurrentTemperatureReference":"case","surgeOnStateCurrent":[{"current":160,"duration":0.02,"shape":"fullSine"},{"current":176,"duration":0.0167,"shape":"fullSine"}],"currentSquaredTime":128,"currentSquaredTimeDuration":0.01,"criticalRateOfRiseOnStateCurrent":50000000.0,"criticalRateOfRiseOffStateVoltage":{"minimum":500000000.0},"criticalRateOfRiseOffStateVoltageTemperature":125,"criticalRateOfChangeCommutatingCurrent":2000,"quadrantRatings":[{"quadrant":"Q1","gateTriggerCurrent":{"minimum":0.01,"maximum":0.05},"latchingCurrent":{"maximum":0.06}},{"quadrant":"Q2","gateTriggerCurrent":{"minimum":0.01,"maximum":0.05},"latchingCurrent":{"maximum":0.09}},{"quadrant":"Q3","gateTriggerCurrent":{"minimum":0.01,"maximum":0.05},"latchingCurrent":{"maximum":0.06}},{"quadrant":"Q4","gateTriggerCurrent":{"minimum":0.01,"maximum":0.07},"latchingCurrent":{"maximum":0.09}}],"holdingCurrent":{"maximum":0.06},"gateTriggerVoltage":{"nominal":0.7,"maximum":1.0},"peakGateCurrent":2,"peakGatePower":5,"averageGatePower":0.5,"onStateVoltage":{"nominal":1.22,"maximum":1.5},"onStateVoltageCurrent":20,"offStateCurrent":[{"current":{"maximum":5e-06},"voltage":600,"temperature":25},{"current":{"nominal":0.0004,"maximum":0.002},"voltage":600,"temperature":150}],"isolationVoltage":2500,"isolationCapacitance":1e-11},"thermal":{"thermalResistanceJunctionAmbient":60,"junctionTemperatureMax":150},"mechanical":{"case":"TO-220","pinout":[{"pin":"1","name":"T1","function":"mainTerminal1"},{"pin":"2","name":"T2","function":"mainTerminal2"},{"pin":"3","name":"G","function":"gate"},{"pin":"mb","name":"n.c.","function":"mechanical"}]},"provenance":[{"source":"manufacturerDatasheet","sourceName":"WeEn BTA16-600B product data sheet Rev.02 (30 May 2023)","sourceUrl":"https://www.ween-semi.com/datasheet/BTA16-600B.pdf","retrievedDate":"2026-10-18","verification":"valuesReadFromSource","verificationDate":"2026-10-18","verificationMethod":"IGT/IL per quadrant at VD 12 V, Tj 25 C; dVD/dt gate open; Rth(j-h) 1.9 K/W not recorded (heatsink, not case)"}]},"orderCode":"BTA16-600BQ"}}}})json");
}
json good_tspd() {  // SAS examples/10_thyristor_protector_tisp4350h3bj.json, verbatim, PEAS-wrapped
    return json::parse(R"json({"semiconductor":{"thyristor":{"manufacturerInfo":{"name":"Bourns","reference":"TISP4350H3BJ","status":"production","description":"Bidirectional thyristor overvoltage protector, VDRM 275 V, V(BO) 350 V, SMB","datasheetUrl":"https://www.bourns.com/docs/Product-Datasheets/tisp4xxxh3bj.pdf","datasheetInfo":{"part":{"partNumber":"TISP4350H3BJ","series":"TISP4xxxH3BJ","technology":"Si","subType":"surgeProtector","case":"SMB","package":"SMBJ"},"electrical":{"conductionDirection":"bidirectional","repetitivePeakOffStateVoltage":275,"breakoverVoltage":{"maximum":350},"breakoverVoltageRampRate":750000.0,"impulseBreakoverVoltage":{"maximum":362},"impulseBreakoverVoltageRampRate":1000000000.0,"impulseBreakoverCurrentRampRate":20000000.0,"breakoverCurrent":{"minimum":0.15,"maximum":0.6},"holdingCurrent":{"minimum":0.15,"maximum":0.6},"onStateVoltage":{"maximum":3},"onStateVoltageCurrent":5,"offStateCurrent":[{"current":{"maximum":5e-06},"voltage":275,"temperature":25},{"current":{"maximum":1e-05},"voltage":275,"temperature":85}],"criticalRateOfRiseOffStateVoltage":{"minimum":5000000000.0},"criticalRateOfRiseOnStateCurrent":400000000.0,"peakPulseCurrents":[{"current":500,"waveform":"2/10"},{"current":300,"waveform":"8/20"},{"current":250,"waveform":"10/160"},{"current":220,"waveform":"5/200"},{"current":200,"waveform":"0.2/310"},{"current":200,"waveform":"5/310"},{"current":160,"waveform":"10/560"},{"current":100,"waveform":"10/1000"}],"surgeOnStateCurrent":[{"current":55,"duration":0.02,"shape":"fullSine"},{"current":60,"duration":0.0167,"shape":"fullSine"},{"current":2.1,"duration":1000,"shape":"fullSine"}],"offStateCapacitance":[{"capacitance":{"nominal":5.5e-11,"maximum":6.2e-11},"biasVoltage":-2,"frequency":100000.0},{"capacitance":{"nominal":2.4e-11,"maximum":2.8e-11},"biasVoltage":-50,"frequency":100000.0}]},"thermal":{"thermalResistanceJunctionAmbient":113,"junctionTemperatureMin":-40,"junctionTemperatureMax":150},"mechanical":{"case":"SMB","pinout":[{"pin":"1","name":"R (B)","function":"mainTerminal1"},{"pin":"2","name":"T (A)","function":"mainTerminal2"}]},"provenance":[{"source":"manufacturerDatasheet","sourceName":"Bourns TISP4xxxH3BJ Overvoltage Protector Series data sheet (Nov 1997, rev. Mar 2021)","sourceUrl":"https://www.bourns.com/docs/Product-Datasheets/tisp4xxxh3bj.pdf","retrievedDate":"2026-10-18","verification":"valuesReadFromSource","verificationDate":"2026-10-18","verificationMethod":"V(BO) at dv/dt 750 V/ms, Rsource 300 ohm; impulse V(BO) at dv/dt <= 1000 V/us, di/dt 20 A/us; Coff at f 100 kHz, Vd 1 V rms"}]}}}}})json");
}
json good_opto() {  // SAS examples/11_optocoupler_vo617a_3.json, verbatim, PEAS-wrapped
    return json::parse(R"json({"semiconductor":{"optocoupler":{"manufacturerInfo":{"name":"Vishay","reference":"VO617A-3","status":"production","description":"Optocoupler, phototransistor output, 5300 VRMS, CTR 100-200 %, DIP-4","datasheetUrl":"https://www.vishay.com/docs/83430/vo617a.pdf","datasheetInfo":{"part":{"partNumber":"VO617A-3","series":"VO617A","technology":"Si","subType":"phototransistor","case":"DIP-4"},"electrical":{"numberOfChannels":1,"inputForwardCurrentMax":0.06,"inputReverseVoltageMax":6,"inputSurgeCurrent":1.5,"inputSurgeCurrentDuration":1e-05,"inputPowerDissipation":0.07,"inputForwardVoltage":{"minimum":1.0,"nominal":1.35,"maximum":1.65},"inputForwardVoltageCurrent":0.06,"collectorEmitterVoltage":80,"emitterCollectorVoltage":7,"collectorCurrent":0.05,"collectorPeakCurrent":0.1,"collectorDarkCurrent":{"nominal":5e-09,"maximum":1e-07},"collectorDarkCurrentVce":10,"saturationVoltage":{"nominal":0.25,"maximum":0.4},"saturationVoltageForwardCurrent":0.005,"saturationVoltageCollectorCurrent":0.001,"currentTransferRatio":{"minimum":1.0,"maximum":2.0},"currentTransferRatioForwardCurrent":0.005,"currentTransferRatioVce":5,"outputPowerDissipation":0.15,"totalPowerDissipation":0.2,"riseTime":{"nominal":2e-06},"fallTime":{"nominal":2e-06},"turnOnTime":{"nominal":3e-06},"turnOffTime":{"nominal":2.3e-06},"switchingLoadResistance":75,"switchingSaturated":false,"cutoffFrequency":190000.0,"isolation":{"withstandVoltageRms":5300,"withstandVoltageDuration":60,"workingVoltage":890,"transientVoltage":8000,"barrierCapacitance":4e-13,"creepage":0.007,"clearance":0.007,"distanceThroughInsulation":0.0004,"comparativeTrackingIndex":175,"materialGroup":"IIIa","pollutionDegree":"PD2"}},"mechanical":{"case":"DIP-4","pinout":[{"pin":"1","name":"A","function":"anode"},{"pin":"2","name":"C","function":"cathode"},{"pin":"3","name":"E","function":"emitter"},{"pin":"4","name":"C","function":"collector"}]},"provenance":[{"source":"manufacturerDatasheet","sourceName":"Vishay VO617A data sheet, document 83430 Rev. 2.8 (22-Jan-2025)","sourceUrl":"https://www.vishay.com/docs/83430/vo617a.pdf","retrievedDate":"2026-10-18","verification":"valuesReadFromSource","verificationDate":"2026-10-18","verificationMethod":"CTR at IF 5 mA, VCE 5 V; non-saturated switching at IF 5 mA, VCC 5 V, RL 75 ohm; RIO given only at 115 C and 175 C"}]}}}}})json");
}
json good_jfet() {  // SAS examples/12_jfet_jfe150.json, verbatim, PEAS-wrapped
    return json::parse(R"json({"semiconductor":{"jfet":{"manufacturerInfo":{"name":"Texas Instruments","reference":"JFE150","status":"production","description":"Ultra-low-noise n-channel JFET with integrated gate clamp diodes, SOT-23-5","datasheetUrl":"https://www.ti.com/lit/ds/symlink/jfe150.pdf","datasheetInfo":{"part":{"partNumber":"JFE150","technology":"Si","subType":"nChannel","case":"SOT-23-5","package":"DBV"},"electrical":{"drainSourceVoltage":40,"gateSourceVoltageMax":40,"gateDrainVoltageMax":40,"gateForwardCurrentMax":0.02,"continuousDrainCurrent":0.05,"saturationDrainCurrent":{"minimum":0.024,"nominal":0.035,"maximum":0.046},"saturationDrainCurrentVds":10,"gateSourceCutoffVoltage":{"minimum":-1.5,"nominal":-1.2,"maximum":-0.9},"cutoffDrainCurrent":1e-07,"cutoffDrainSourceVoltage":10,"transconductance":[{"transconductance":{"minimum":0.055,"nominal":0.068,"maximum":0.08},"gateSourceVoltage":0,"drainSourceVoltage":10},{"transconductance":{"nominal":0.018},"drainCurrent":0.002,"drainSourceVoltage":10}],"gateLeakageCurrent":{"nominal":2e-13,"maximum":1e-11},"gateLeakageVoltage":-0.7,"inputCapacitance":2.4e-11,"reverseTransferCapacitance":7e-12,"outputCapacitance":8e-12,"voltageNoiseDensity":9e-10,"voltageNoiseDensityFrequency":1000,"voltageNoiseDensityDrainCurrent":0.002,"currentNoiseDensity":1.8e-15,"currentNoiseDensityFrequency":1000},"thermal":{"thermalResistanceJunctionAmbient":183.8,"junctionTemperatureMin":-55,"junctionTemperatureMax":150},"mechanical":{"case":"SOT-23-5","pinout":[{"pin":"1","name":"VCH","function":"other"},{"pin":"2","name":"VCL","function":"other"},{"pin":"3","name":"G","function":"gate"},{"pin":"4","name":"S","function":"source"},{"pin":"5","name":"D","function":"drain"}]},"provenance":[{"source":"manufacturerDatasheet","sourceName":"Texas Instruments JFE150 data sheet SLPS732B (June 2021, rev. April 2023)","sourceUrl":"https://www.ti.com/lit/ds/symlink/jfe150.pdf","retrievedDate":"2026-10-18","verification":"valuesReadFromSource","verificationDate":"2026-10-18","verificationMethod":"IDSS and GFS at VDS 10 V, VGS 0; IG at VDS 2 V, VGS -0.7 V; capacitances at VDS 5 V (Crss at VDS 0); en at IDS 2 mA, VDS 5 V"}]},"orderCode":"JFE150DBVR"}}}})json");
}

json& sas_ds(json& p, const char* kind) {
    return p["semiconductor"][kind]["manufacturerInfo"]["datasheetInfo"];
}
json& thy_el(json& p) { return sas_ds(p, "thyristor")["electrical"]; }
json& jf_el(json& p) { return sas_ds(p, "jfet")["electrical"]; }
json& op_el(json& p) { return sas_ds(p, "optocoupler")["electrical"]; }

TEST_CASE("SAS thyristor/jfet/optocoupler: the five datasheet examples carry no IMPOSSIBLE finding",
          "[thyristor][jfet][optocoupler]") {
    for (const json& p : {good_scr(), good_triac(), good_tspd(), good_opto(), good_jfet()}) {
        const Verdict v = V.validate(p);
        CHECK(v.valid);
        for (const auto& f : v.findings) {
            INFO(f.code << ": " << f.message);
            CHECK(f.severity != Severity::Impossible);
        }
    }
}

TEST_CASE("SAS: a semiconductor record with no known kind is unjudgeable, not skipped",
          "[thyristor][jfet][optocoupler]") {
    json p = json::parse(R"json({"semiconductor":{"photodiode":{}}})json");
    CHECK_THROWS_AS(V.validate(p), std::invalid_argument);
}

TEST_CASE("thyristor: a subType outside the SAS enum is malformed, not skipped", "[thyristor]") {
    json p = good_scr();
    sas_ds(p, "thyristor")["part"]["subType"] = "gto";
    CHECK_THROWS_AS(V.validate(p), MalformedField);
}

TEST_CASE("thyristor: a die subType outside the SAS enum is malformed", "[thyristor]") {
    json p = good_tspd();
    json& ds = sas_ds(p, "thyristor");
    json die = {{"name", "A"}, {"subType", "trisil"}, {"electrical", ds["electrical"]}};
    ds["dies"] = json::array({die});
    ds.erase("electrical");
    CHECK_THROWS_AS(V.validate(p), MalformedField);
}

// THY_DIRECTION_SUBTYPE
TEST_CASE("THY_DIRECTION_SUBTYPE: a bidirectional SCR fires", "[thyristor]") {
    json p = good_scr();
    thy_el(p)["conductionDirection"] = "bidirectional";
    CHECK(has(V.validate(p), "THY_DIRECTION_SUBTYPE", Severity::Impossible));
}
TEST_CASE("THY_DIRECTION_SUBTYPE: a unidirectional triac fires", "[thyristor]") {
    json p = good_triac();
    thy_el(p)["conductionDirection"] = "unidirectional";
    CHECK(has(V.validate(p), "THY_DIRECTION_SUBTYPE", Severity::Impossible));
}
TEST_CASE("THY_DIRECTION_SUBTYPE: a unidirectional surge protector stays quiet", "[thyristor]") {
    json p = good_tspd();
    thy_el(p)["conductionDirection"] = "unidirectional";  // TISP4xxxL unidirectional parts exist
    CHECK_FALSE(has_code(V.validate(p), "THY_DIRECTION_SUBTYPE"));
    CHECK_FALSE(has_code(V.validate(good_scr()), "THY_DIRECTION_SUBTYPE"));
}

// THY_BLOCKING_POSITIVE
TEST_CASE("THY_BLOCKING_POSITIVE: a zero V_RRM fires", "[thyristor]") {
    json p = good_scr();
    thy_el(p)["repetitivePeakReverseVoltage"] = 0;
    CHECK(has(V.validate(p), "THY_BLOCKING_POSITIVE", Severity::Impossible));
}
TEST_CASE("THY_BLOCKING_POSITIVE: a negative V_DRM fires", "[thyristor]") {
    json p = good_triac();
    thy_el(p)["repetitivePeakOffStateVoltage"] = -600;
    CHECK(has(V.validate(p), "THY_BLOCKING_POSITIVE", Severity::Impossible));
}
TEST_CASE("THY_BLOCKING_POSITIVE: 500 V V_DRM / V_RRM stays quiet", "[thyristor]") {
    CHECK_FALSE(has_code(V.validate(good_scr()), "THY_BLOCKING_POSITIVE"));
}

// THY_AV_VS_RMS
TEST_CASE("THY_AV_VS_RMS: an average on-state current above the RMS fires", "[thyristor]") {
    json p = good_scr();
    thy_el(p)["averageOnStateCurrent"] = 13;  // I_T(RMS) 12 A
    CHECK(has(V.validate(p), "THY_AV_VS_RMS", Severity::Impossible));
}
TEST_CASE("THY_AV_VS_RMS: 7.5 A average under 12 A RMS stays quiet", "[thyristor]") {
    CHECK_FALSE(has_code(V.validate(good_scr()), "THY_AV_VS_RMS"));
}

// THY_SURGE_VS_CONTINUOUS
TEST_CASE("THY_SURGE_VS_CONTINUOUS: a 10 ms surge below I_T(RMS) fires", "[thyristor]") {
    json p = good_scr();
    thy_el(p)["surgeOnStateCurrent"][0]["current"] = 10;  // I_T(RMS) 12 A
    CHECK(has(V.validate(p), "THY_SURGE_VS_CONTINUOUS", Severity::Impossible));
}
TEST_CASE("THY_SURGE_VS_CONTINUOUS: a 20 ms surge below I_T(AV) on an AV-only SCR fires",
          "[thyristor]") {
    json p = good_scr();
    thy_el(p).erase("rmsOnStateCurrent");
    thy_el(p)["surgeOnStateCurrent"] =
        json::array({{{"current", 7}, {"duration", 0.02}, {"shape", "fullSine"}}});  // I_T(AV) 7.5
    CHECK(has(V.validate(p), "THY_SURGE_VS_CONTINUOUS", Severity::Impossible));
}
TEST_CASE("THY_SURGE_VS_CONTINUOUS: 120 A / 132 A surges over 12 A stay quiet", "[thyristor]") {
    CHECK_FALSE(has_code(V.validate(good_scr()), "THY_SURGE_VS_CONTINUOUS"));
}
TEST_CASE("THY_SURGE_VS_CONTINUOUS: a 1000 s line below the RMS rating is not compared",
          "[thyristor]") {
    json p = good_tspd();
    thy_el(p)["rmsOnStateCurrent"] = 5;  // the TISP's 2.1 A line is 1000 s of 50 Hz
    CHECK_FALSE(has_code(V.validate(p), "THY_SURGE_VS_CONTINUOUS"));
}

// THY_GATE_TRIGGER_SIGN
TEST_CASE("THY_GATE_TRIGGER_SIGN: a zero typical I_GT fires", "[thyristor]") {
    json p = good_scr();
    thy_el(p)["gateTriggerCurrent"]["nominal"] = 0;
    CHECK(has(V.validate(p), "THY_GATE_TRIGGER_SIGN", Severity::Impossible));
}
TEST_CASE("THY_GATE_TRIGGER_SIGN: a negative I_GT in the G+ quadrant Q1 fires", "[thyristor]") {
    json p = good_triac();
    thy_el(p)["quadrantRatings"][0]["gateTriggerCurrent"]["minimum"] = -0.01;
    CHECK(has(V.validate(p), "THY_GATE_TRIGGER_SIGN", Severity::Impossible));
}
TEST_CASE("THY_GATE_TRIGGER_SIGN: a zero V_GT in Q3 fires", "[thyristor]") {
    json p = good_triac();
    thy_el(p)["quadrantRatings"][2]["gateTriggerVoltage"] = {{"maximum", 0}};
    CHECK(has(V.validate(p), "THY_GATE_TRIGGER_SIGN", Severity::Impossible));
}
TEST_CASE("THY_GATE_TRIGGER_SIGN: a signed Q3 figure (gate driven negative) stays quiet",
          "[thyristor]") {
    json p = good_triac();
    thy_el(p)["quadrantRatings"][2]["gateTriggerCurrent"] = {{"minimum", -0.05},
                                                             {"maximum", -0.01}};
    CHECK_FALSE(has_code(V.validate(p), "THY_GATE_TRIGGER_SIGN"));
    CHECK_FALSE(has_code(V.validate(good_scr()), "THY_GATE_TRIGGER_SIGN"));
}

// THY_HOLD_VS_LATCH
TEST_CASE("THY_HOLD_VS_LATCH: a typical I_H above the maximum I_L fires", "[thyristor]") {
    json p = good_scr();
    thy_el(p)["holdingCurrent"]["nominal"] = 0.05;  // I_L max 40 mA
    CHECK(has(V.validate(p), "THY_HOLD_VS_LATCH", Severity::Impossible));
}
TEST_CASE("THY_HOLD_VS_LATCH: a triac's minimum I_H above every quadrant's maximum I_L fires",
          "[thyristor]") {
    json p = good_triac();
    thy_el(p)["holdingCurrent"] = {{"minimum", 0.1}};  // largest quadrant I_L max 90 mA
    CHECK(has(V.validate(p), "THY_HOLD_VS_LATCH", Severity::Impossible));
}
TEST_CASE("THY_HOLD_VS_LATCH: 7 mA typical I_H under 40 mA maximum I_L stays quiet",
          "[thyristor]") {
    CHECK_FALSE(has_code(V.validate(good_scr()), "THY_HOLD_VS_LATCH"));
}
TEST_CASE("THY_HOLD_VS_LATCH: two loose maxima are not compared", "[thyristor]") {
    json p = good_scr();
    thy_el(p)["holdingCurrent"] = {{"maximum", 0.08}};  // I_L max 40 mA
    CHECK_FALSE(has_code(V.validate(p), "THY_HOLD_VS_LATCH"));
}

// THY_BREAKOVER_VS_STANDOFF
TEST_CASE("THY_BREAKOVER_VS_STANDOFF: a maximum breakover below the stand-off fires",
          "[thyristor]") {
    json p = good_tspd();
    thy_el(p)["breakoverVoltage"]["maximum"] = 250;  // V_DRM 275 V
    CHECK(has(V.validate(p), "THY_BREAKOVER_VS_STANDOFF", Severity::Impossible));
}
TEST_CASE("THY_BREAKOVER_VS_STANDOFF: a violating die of a dual protector fires", "[thyristor]") {
    json p = good_tspd();
    json& ds = sas_ds(p, "thyristor");
    json bad = ds["electrical"];
    bad["breakoverVoltage"] = {{"maximum", 200}};
    ds["part"]["dieConfiguration"] = "dual";
    ds["dies"] = json::array({{{"name", "A"}, {"electrical", ds["electrical"]}},
                              {{"name", "B"}, {"electrical", bad}}});
    ds.erase("electrical");
    const Verdict v = V.validate(p);
    REQUIRE(has(v, "THY_BREAKOVER_VS_STANDOFF", Severity::Impossible));
    for (const auto& f : v.findings)
        if (f.code == "THY_BREAKOVER_VS_STANDOFF")
            CHECK(f.message.find("dies[1]") != std::string::npos);
}
TEST_CASE("THY_BREAKOVER_VS_STANDOFF: 350 V breakover over 275 V stand-off stays quiet",
          "[thyristor]") {
    CHECK_FALSE(has_code(V.validate(good_tspd()), "THY_BREAKOVER_VS_STANDOFF"));
}

// jfet
TEST_CASE("jfet: a subType outside the SAS enum is malformed, not skipped", "[jfet]") {
    json p = good_jfet();
    sas_ds(p, "jfet")["part"]["subType"] = "depletion";
    CHECK_THROWS_AS(V.validate(p), MalformedField);
}

TEST_CASE("JFET_IDSS_POSITIVE: a zero minimum I_DSS fires", "[jfet]") {
    json p = good_jfet();
    jf_el(p)["saturationDrainCurrent"]["minimum"] = 0;
    CHECK(has(V.validate(p), "JFET_IDSS_POSITIVE", Severity::Impossible));
}
TEST_CASE("JFET_IDSS_POSITIVE: 24..46 mA stays quiet", "[jfet]") {
    CHECK_FALSE(has_code(V.validate(good_jfet()), "JFET_IDSS_POSITIVE"));
}

TEST_CASE("JFET_VGSOFF_SIGN: an n-channel cut-off stored as a magnitude fires", "[jfet]") {
    json p = good_jfet();
    jf_el(p)["gateSourceCutoffVoltage"] = {{"minimum", 0.9}, {"maximum", 1.5}};
    CHECK(has(V.validate(p), "JFET_VGSOFF_SIGN", Severity::Impossible));
}
TEST_CASE("JFET_VGSOFF_SIGN: a p-channel part with a negative cut-off fires", "[jfet]") {
    json p = good_jfet();
    sas_ds(p, "jfet")["part"]["subType"] = "pChannel";
    CHECK(has(V.validate(p), "JFET_VGSOFF_SIGN", Severity::Impossible));
}
TEST_CASE("JFET_VGSOFF_SIGN: n-channel -1.5..-0.9 V and p-channel +0.9..+1.5 V stay quiet",
          "[jfet]") {
    CHECK_FALSE(has_code(V.validate(good_jfet()), "JFET_VGSOFF_SIGN"));
    json p = good_jfet();
    sas_ds(p, "jfet")["part"]["subType"] = "pChannel";
    jf_el(p)["gateSourceCutoffVoltage"] = {{"minimum", 0.9}, {"nominal", 1.2}, {"maximum", 1.5}};
    CHECK_FALSE(has_code(V.validate(p), "JFET_VGSOFF_SIGN"));
}

TEST_CASE("JFET_VGSOFF_VS_VGSS: a cut-off beyond the gate-source rating fires", "[jfet]") {
    json p = good_jfet();
    jf_el(p)["gateSourceVoltageMax"] = 1.0;  // |V_GS(off)| up to 1.5 V
    CHECK(has(V.validate(p), "JFET_VGSOFF_VS_VGSS", Severity::Impossible));
}
TEST_CASE("JFET_VGSOFF_VS_VGSS: 1.5 V cut-off under a 40 V rating stays quiet", "[jfet]") {
    CHECK_FALSE(has_code(V.validate(good_jfet()), "JFET_VGSOFF_VS_VGSS"));
}

// optocoupler
TEST_CASE("optocoupler: a subType outside the SAS enum is malformed, not skipped",
          "[optocoupler]") {
    json p = good_opto();
    sas_ds(p, "optocoupler")["part"]["subType"] = "photoTriac";
    CHECK_THROWS_AS(V.validate(p), MalformedField);
}

TEST_CASE("OPT_CTR_ORDER: an inverted CTR bin fires", "[optocoupler]") {
    json p = good_opto();
    op_el(p)["currentTransferRatio"] = {{"minimum", 2.0}, {"maximum", 1.0}};
    CHECK(has(V.validate(p), "OPT_CTR_ORDER", Severity::Impossible));
}
TEST_CASE("OPT_CTR_ORDER: a typical above the maximum fires", "[optocoupler]") {
    json p = good_opto();
    op_el(p)["currentTransferRatio"]["nominal"] = 2.5;  // bin 1.0..2.0
    CHECK(has(V.validate(p), "OPT_CTR_ORDER", Severity::Impossible));
}
TEST_CASE("OPT_CTR_ORDER: the 100..200 % bin stays quiet", "[optocoupler]") {
    CHECK_FALSE(has_code(V.validate(good_opto()), "OPT_CTR_ORDER"));
}

TEST_CASE("OPT_ISOLATION_POSITIVE: a zero isolation voltage fires", "[optocoupler]") {
    json p = good_opto();
    op_el(p)["isolation"]["withstandVoltageRms"] = 0;
    CHECK(has(V.validate(p), "OPT_ISOLATION_POSITIVE", Severity::Impossible));
}
TEST_CASE("OPT_ISOLATION_POSITIVE: 5300 V RMS stays quiet", "[optocoupler]") {
    CHECK_FALSE(has_code(V.validate(good_opto()), "OPT_ISOLATION_POSITIVE"));
}

TEST_CASE("OPT_LED_CURRENT_POSITIVE: a zero LED forward-current rating fires", "[optocoupler]") {
    json p = good_opto();
    op_el(p)["inputForwardCurrentMax"] = 0;
    CHECK(has(V.validate(p), "OPT_LED_CURRENT_POSITIVE", Severity::Impossible));
}
TEST_CASE("OPT_LED_CURRENT_POSITIVE: 60 mA stays quiet", "[optocoupler]") {
    CHECK_FALSE(has_code(V.validate(good_opto()), "OPT_LED_CURRENT_POSITIVE"));
}

// The new kinds are semiconductors for the family-noun screen: a phototransistor
// coupler says "transistor", which is its own family's noun.
TEST_CASE("GEN_FAMILY_MISMATCH: a phototransistor optocoupler stays quiet",
          "[optocoupler][general]") {
    json p = good_opto();
    sas_ds(p, "optocoupler")["part"]["description"] = "Optocoupler, Phototransistor Output";
    CHECK_FALSE(has_code(V.validate(p), "GEN_FAMILY_MISMATCH"));
}
TEST_CASE("GEN_FAMILY_MISMATCH: an optocoupler described as a CAPACITOR still fires",
          "[optocoupler][general]") {
    json p = good_opto();
    sas_ds(p, "optocoupler")["part"]["description"] = "Multilayer Ceramic Capacitor, 100 nF";
    CHECK(has(V.validate(p), "GEN_FAMILY_MISMATCH", Severity::Suspicious));
}

// --- potentiometers --------------------------------------------------------

TEST_CASE("POT_VOLTAGE_POWER: 200 V across a 10 k track rated 0.5 W fires",
          "[potentiometer]") {
    // The classic import error: copying the family's headline 200 VDC onto every
    // resistance code. 200^2/10000 = 4 W into a 0.5 W track. The datasheet's own
    // rule is "200 VDC or sqrt(P*R), whichever is less" = 70.7 V here.
    json p = good_pot();
    pot_elec(p)["maximumWorkingVoltage"] = 200.0;
    CHECK(has(V.validate(p), "POT_VOLTAGE_POWER", Severity::Impossible));
}

TEST_CASE("POT_VOLTAGE_POWER: the sqrt(P*R) value the datasheet states stays quiet",
          "[potentiometer]") {
    CHECK_FALSE(has_code(V.validate(good_pot()), "POT_VOLTAGE_POWER"));
}

TEST_CASE("POT_WIPER_CURRENT: a wiper rated above the track's own thermal limit fires",
          "[potentiometer]") {
    json p = good_pot();
    pot_elec(p)["wiper"]["maximumCurrent"] = 0.1;   // sqrt(0.5/10000) = 7.07 mA
    CHECK(has(V.validate(p), "POT_WIPER_CURRENT", Severity::Suspicious));
}

TEST_CASE("POT_WIPER_CURRENT: a 50 mA wiper on a 100 ohm track stays quiet",
          "[potentiometer]") {
    json p = good_pot();
    pot_elec(p)["totalResistance"]["nominal"] = 100.0;   // sqrt(0.5/100) = 70.7 mA
    pot_elec(p)["maximumWorkingVoltage"] = 7.0;
    pot_elec(p)["wiper"]["maximumCurrent"] = 0.05;
    CHECK_FALSE(has_code(V.validate(p), "POT_WIPER_CURRENT"));
}

TEST_CASE("POT_TOLERANCE: a percent written into the fraction field fires",
          "[potentiometer]") {
    json p = good_pot();
    pot_elec(p)["resistanceTolerance"] = 10.0;   // 10% stored as 10
    CHECK(has(V.validate(p), "POT_TOLERANCE", Severity::Impossible));
}

TEST_CASE("POT_TOLERANCE: the widest real carbon grade (0.3) stays quiet",
          "[potentiometer]") {
    json p = good_pot();
    pot_elec(p)["resistanceTolerance"] = 0.3;
    CHECK_FALSE(has_code(V.validate(p), "POT_TOLERANCE"));
}

TEST_CASE("POT_END_RESISTANCE: an end resistance equal to the whole track fires",
          "[potentiometer]") {
    json p = good_pot();
    pot_elec(p)["endResistance"] = 10000.0;
    CHECK(has(V.validate(p), "POT_END_RESISTANCE", Severity::Impossible));
}

TEST_CASE("POT_END_RESISTANCE: a 2 ohm residue on a 10 k track stays quiet",
          "[potentiometer]") {
    CHECK_FALSE(has_code(V.validate(good_pot()), "POT_END_RESISTANCE"));
}

TEST_CASE("POT_TRAVEL_ORDER: electrical travel beyond mechanical travel fires",
          "[potentiometer]") {
    json p = good_pot();
    p["potentiometer"]["manufacturerInfo"]["datasheetInfo"]["mechanical"]["actuation"]
     ["electricalTravel"] = 10000.0;   // mechanical is 9000 degrees
    CHECK(has(V.validate(p), "POT_TRAVEL_ORDER", Severity::Impossible));
}

TEST_CASE("POT_TRAVEL_ORDER: 8640 of 9000 degrees on the track stays quiet",
          "[potentiometer]") {
    CHECK_FALSE(has_code(V.validate(good_pot()), "POT_TRAVEL_ORDER"));
}

TEST_CASE("POT_FRACTION_RANGE: linearity given as a percent fires", "[potentiometer]") {
    json p = good_pot();
    pot_elec(p)["independentLinearity"] = 0.5e2;   // 0.5% written as 50
    CHECK(has(V.validate(p), "POT_FRACTION_RANGE", Severity::Impossible));
}

TEST_CASE("POT_FRACTION_RANGE: 0.005 as a fraction stays quiet", "[potentiometer]") {
    CHECK_FALSE(has_code(V.validate(good_pot()), "POT_FRACTION_RANGE"));
}

TEST_CASE("POT_R_RANGE: a 0.1 ohm 'track' fires", "[potentiometer]") {
    json p = good_pot();
    pot_elec(p)["totalResistance"]["nominal"] = 0.1;
    pot_elec(p)["maximumWorkingVoltage"] = 0.2;
    pot_elec(p)["endResistance"] = 0.01;
    pot_elec(p)["wiper"]["maximumCurrent"] = 2.0;
    CHECK(has(V.validate(p), "POT_R_RANGE", Severity::Suspicious));
}

TEST_CASE("POT_R_RANGE: 10 kohm stays quiet", "[potentiometer]") {
    CHECK_FALSE(has_code(V.validate(good_pot()), "POT_R_RANGE"));
}

TEST_CASE("POT_POSITIVITY: zero gangs fires", "[potentiometer]") {
    json p = good_pot();
    pot_elec(p)["gangs"] = 0;
    CHECK(has(V.validate(p), "POT_POSITIVITY", Severity::Impossible));
}

TEST_CASE("POT_POSITIVITY: a single-gang 0.5 W trimmer stays quiet", "[potentiometer]") {
    CHECK_FALSE(has_code(V.validate(good_pot()), "POT_POSITIVITY"));
}

TEST_CASE("POT_TAPER: a 'linear' law with a non-unity exponent fires", "[potentiometer]") {
    json p = good_pot();
    pot_elec(p)["taper"]["exponent"] = 2.5;
    CHECK(has(V.validate(p), "POT_TAPER", Severity::Suspicious));
}

TEST_CASE("POT_TAPER: linear with exponent 1 stays quiet", "[potentiometer]") {
    CHECK_FALSE(has_code(V.validate(good_pot()), "POT_TAPER"));
}

// --- connector accessories -------------------------------------------------

TEST_CASE("ACC_AWG_AREA: an AWG range two gauge steps from its own area range fires",
          "[accessory]") {
    // TE 1-794217-0 ships this: "30 - 26 AWG, .05 - 1.5 mm^2 Wire". AWG 26 is
    // 0.128 mm^2; 1.5 mm^2 is AWG 16, eleven gauges away.
    json p = good_accessory();
    acc_ds(p)["accessoryDetails"]["wireGaugeRange"] =
        json::parse(R"json({"minimumAwg":26,"maximumAwg":30,"minimumArea":5e-8,
                            "maximumArea":1.5e-6})json");
    acc_ds(p)["electrical"]["ratedCurrentPerContact"] = 1.0;
    CHECK(has(V.validate(p), "ACC_AWG_AREA", Severity::Suspicious));
}

TEST_CASE("ACC_AWG_AREA: an 18-24 AWG contact whose areas match the gauge table stays quiet",
          "[accessory]") {
    CHECK_FALSE(has_code(V.validate(good_accessory()), "ACC_AWG_AREA"));
}

TEST_CASE("ACC_AWG_AREA: one whole gauge step of vendor rounding stays quiet", "[accessory]") {
    // Vendors routinely publish an area range rounded to the neighbouring gauge
    // (18-24 AWG stated as 0.3 - 0.8 mm^2, TE 770147-1). One step is rounding;
    // the check only fires past two.
    json p = good_accessory();
    acc_ds(p)["accessoryDetails"]["wireGaugeRange"]["minimumArea"] = 3.0e-7;
    acc_ds(p)["accessoryDetails"]["wireGaugeRange"]["maximumArea"] = 8.4e-7;
    CHECK_FALSE(has_code(V.validate(p), "ACC_AWG_AREA"));
}

TEST_CASE("ACC_CONTACT_FUSING: a rating above the fusing current of every accepted wire fires",
          "[accessory]") {
    // TE 66461-1: "Size 16, 32 AWG wire wrap" rated 13 A. AWG 32 is 0.032 mm^2
    // (0.203 mm), which fuses at 80 * 0.203^1.5 = 7.3 A in free air.
    json p = good_accessory();
    acc_ds(p)["accessoryDetails"]["wireGaugeRange"] =
        json::parse(R"json({"minimumAwg":32,"maximumAwg":32,"minimumArea":3.2e-8,
                            "maximumArea":3.2e-8})json");
    acc_ds(p)["electrical"]["ratedCurrentPerContact"] = 13.0;
    CHECK(has(V.validate(p), "ACC_CONTACT_FUSING", Severity::Impossible));
}

TEST_CASE("ACC_CONTACT_FUSING: 5 A on an 18 AWG contact stays quiet", "[accessory]") {
    CHECK_FALSE(has_code(V.validate(good_accessory()), "ACC_CONTACT_FUSING"));
}

TEST_CASE("ACC_CONTACT_FUSING: the check uses the LARGEST accepted conductor, not the smallest",
          "[accessory]") {
    // 5 A is far above 30 AWG's fusing current but far below 18 AWG's; a
    // contact accepting both must be judged on the wire that can carry it.
    json p = good_accessory();
    acc_ds(p)["accessoryDetails"]["wireGaugeRange"]["maximumAwg"] = 30;
    acc_ds(p)["accessoryDetails"]["wireGaugeRange"]["minimumArea"] = 5.06e-8;
    CHECK_FALSE(has_code(V.validate(p), "ACC_CONTACT_FUSING"));
}

TEST_CASE("ACC_CABLE_RANGE: an inverted cable-diameter range fires", "[accessory]") {
    json p = good_accessory();
    acc_ds(p)["accessoryDetails"]["cableDiameterRange"] =
        json::parse(R"json({"minimum":0.0159,"maximum":0.0002})json");
    CHECK(has(V.validate(p), "ACC_CABLE_RANGE", Severity::Impossible));
}

TEST_CASE("ACC_CABLE_RANGE: the live 0.2 mm - 15.9 mm backshell range stays quiet",
          "[accessory]") {
    // 0.0002 m is 0.008 inch — the vendor's own published lower bound on 2,063
    // live backshells, not a parse error.
    json p = good_accessory();
    acc_ds(p)["accessoryDetails"]["cableDiameterRange"] =
        json::parse(R"json({"minimum":0.0002,"maximum":0.0159})json");
    CHECK_FALSE(has_code(V.validate(p), "ACC_CABLE_RANGE"));
}

TEST_CASE("ACC_WIRE_GAUGE_RANGE: an inverted area range fires", "[accessory]") {
    json p = good_accessory();
    acc_ds(p)["accessoryDetails"]["wireGaugeRange"]["minimumArea"] = 8.231e-7;
    acc_ds(p)["accessoryDetails"]["wireGaugeRange"]["maximumArea"] = 2.047e-7;
    CHECK(has(V.validate(p), "ACC_WIRE_GAUGE_RANGE", Severity::Impossible));
}

TEST_CASE("ACC_WIRE_GAUGE_RANGE: an ordered 18-24 AWG range stays quiet", "[accessory]") {
    CHECK_FALSE(has_code(V.validate(good_accessory()), "ACC_WIRE_GAUGE_RANGE"));
}

TEST_CASE("ACC_RF_IMPEDANCE: a contact resistance in the impedance field fires",
          "[accessory]") {
    json p = good_accessory();
    acc_ds(p)["electrical"]["characteristicImpedance"] = 0.01;
    CHECK(has(V.validate(p), "ACC_RF_IMPEDANCE", Severity::Suspicious));
}

TEST_CASE("ACC_RF_IMPEDANCE: 50 and 75 ohm stay quiet", "[accessory]") {
    for (double z : {50.0, 75.0}) {
        json p = good_accessory();
        acc_ds(p)["electrical"]["characteristicImpedance"] = z;
        CHECK_FALSE(has_code(V.validate(p), "ACC_RF_IMPEDANCE"));
    }
}

TEST_CASE("ACC_POSITIVITY: zero positions fires", "[accessory]") {
    json p = good_accessory();
    acc_ds(p)["mechanical"] = {{"positions", 0}};
    CHECK(has(V.validate(p), "ACC_POSITIVITY", Severity::Impossible));
}

TEST_CASE("ACC_POSITIVITY: a real 7529-position LGA socket stays quiet", "[accessory]") {
    json p = good_accessory();
    acc_ds(p)["mechanical"] = {{"positions", 7529}};
    CHECK_FALSE(has_code(V.validate(p), "ACC_POSITIVITY"));
}

// --- the AWG identity the two accessory checks rest on ---------------------

TEST_CASE("the AWG area table the accessory checks use is the printed one", "[accessory]") {
    // If this drifts, ACC_AWG_AREA and ACC_CONTACT_FUSING both move with it.
    json p = good_accessory();
    // AWG 18 = 0.823 mm^2 and AWG 24 = 0.205 mm^2 are the handbook values; the
    // good fixture stores exactly them and must not fire.
    CHECK_FALSE(has_code(V.validate(p), "ACC_AWG_AREA"));
    // One gauge either way from 18 (0.653 / 1.038 mm^2) is inside one step and
    // still must not fire; three gauges (0.326 mm^2, AWG 22) must.
    acc_ds(p)["accessoryDetails"]["wireGaugeRange"]["maximumArea"] = 1.038e-6;
    CHECK_FALSE(has_code(V.validate(p), "ACC_AWG_AREA"));
    acc_ds(p)["accessoryDetails"]["wireGaugeRange"]["maximumArea"] = 3.26e-7;
    CHECK(has(V.validate(p), "ACC_AWG_AREA", Severity::Suspicious));
}

// --- completeness manifests ------------------------------------------------

// An AC-only safety capacitor (CAS 96278ad, user-approved) carries
// voltageRatedAcMax and NO ratedVoltage. 261 migrated TDK rows dropped from 1.00
// to 0.50 completeness and fired GEN_SPARSE because the manifest knew only the
// DC spelling — the data was never sparse.
TEST_CASE("GEN_SPARSE: an AC-only capacitor scores 1.0 and stays quiet", "[capacitor]") {
    json p = json::parse(R"json({"capacitor": {"manufacturerInfo": {
      "reference": "CD11ZU2GA332MYGKA", "datasheetInfo": {
        "part": {"technology": "ceramic-class-2"},
        "electrical": {"capacitance": {"nominal": 3.3e-9}, "voltageRatedAcMax": 440.0,
                       "insulationResistance": 1e10},
        "provenance": [{"source": "manufacturerDatasheet"}]}}}})json");
    Verdict v = V.validate(p);
    CHECK(v.completeness == 1.0);
    CHECK_FALSE(has_code(v, "GEN_SPARSE"));
}

// The counter-check the manifest entry must survive: widening it must not blunt
// the detector. A near-empty fabricated row has NEITHER spelling and must still
// score 0.5 and still fire.
TEST_CASE("GEN_SPARSE: a capacitor with neither voltage spelling still scores 0.5 and fires",
          "[capacitor]") {
    json p = json::parse(R"json({"capacitor": {"manufacturerInfo": {
      "reference": "MLCC000001", "datasheetInfo": {
        "part": {"technology": "ceramic-class-2"},
        "electrical": {"capacitance": {"nominal": 1e-7}},
        "provenance": [{"source": "manufacturerDatasheet"}]}}}})json");
    Verdict v = V.validate(p);
    CHECK(v.completeness == 0.5);
    CHECK(has(v, "GEN_SPARSE", Severity::Suspicious));
}

TEST_CASE("GEN_SPARSE: a DC-rated capacitor is unaffected by the AC spelling", "[capacitor]") {
    Verdict v = V.validate(good_cap());
    CHECK(v.completeness == 1.0);
    CHECK_FALSE(has_code(v, "GEN_SPARSE"));
}

TEST_CASE("completeness: the new families score what their manifests say",
          "[relay][switch][potentiometer][accessory]") {
    CHECK(V.validate(good_relay()).completeness == 1.0);
    CHECK(V.validate(good_switch()).completeness == 1.0);
    CHECK(V.validate(good_pot()).completeness == 1.0);
    // connectorAccessory used to be unscored because four fifths of live rows are
    // non-electrical kinds (labels, keys, gaskets, tools) with no electrical block
    // at all. It is now scored off accessoryDetails/hostSystem instead: this
    // fixture carries a class descriptor but names no host system, so it is half
    // described.
    CHECK(V.validate(good_accessory()).completeness == 0.5);
}

TEST_CASE("completeness: an accessory is scored outside the electrical object",
          "[accessory]") {
    json p = good_accessory();
    acc_ds(p)["hostSystem"] = json{{"series", "Universal MATE-N-LOK"}};
    CHECK(V.validate(p).completeness == 1.0);

    // Strip everything but the kind: a real TE tooling row looks like this, so it
    // scores 0.0 and — the family having no sparse floor — still says nothing.
    json stub = good_accessory();
    acc_ds(stub).erase("electrical");
    acc_ds(stub)["accessoryDetails"] = json{{"kind", "tooling"}};
    Verdict v = V.validate(stub);
    CHECK(v.completeness == 0.0);
    CHECK_FALSE(has_code(v, "GEN_SPARSE"));
}

TEST_CASE("completeness: a diode is scored against its own subType's manifest",
          "[diode]") {
    json zener = json::parse(R"json({"semiconductor": {"diode": {"manufacturerInfo": {
      "name": "Fixture", "reference": "FIX-Z", "datasheetInfo": {
        "part": {"partNumber": "FIX-Z", "subType": "zener"},
        "electrical": {"breakdownVoltage": 12.0, "powerDissipation": 0.5,
                       "zenerTestCurrent": 0.005},
        "provenance": [{"source": "manufacturerDatasheet"}]}}}}})json");
    CHECK(V.validate(zener).completeness == 1.0);

    // The SAME electrical block declared as a rectifier answers none of
    // {reverseVoltage, forwardVoltage, forwardCurrent, surgeCurrent|leakage}. One
    // shared diode manifest could not tell these two apart, which is why the
    // family was unscored.
    json mislabelled = zener;
    mislabelled["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"]["part"]
               ["subType"] = "rectifier";
    CHECK(V.validate(mislabelled).completeness == 0.0);
}

TEST_CASE("completeness: an rf connector is scored on its characteristic impedance",
          "[connector]") {
    auto conn = [](const char* family, const char* extra) {
        return json::parse(std::string(R"json({"connector": {"manufacturerInfo": {
          "name": "Fixture", "reference": "FIX-K", "datasheetInfo": {
            "part": {"partNumber": "FIX-K"},
            "familyDetails": {"family": ")json") + family + R"json(")json" + extra +
                           R"json(},
            "electrical": {"ratedVoltage": 500.0},
            "provenance": [{"source": "manufacturerDatasheet"}]}}}})json");
    };
    // CONAS exempts rf from ratedCurrentPerContact and requires an impedance
    // instead; a 50 ohm coax carrying a working voltage is fully described.
    Verdict rf = V.validate(conn("rf", R"json(, "characteristicImpedance": 50.0)json"));
    CHECK(rf.completeness == 1.0);
    CHECK_FALSE(has_code(rf, "GEN_SPARSE"));

    // The same record without the impedance has nothing in its only slot: rf is
    // scored on impedance alone (2026-10-18), so a working voltage does not
    // stand in for it.
    CHECK(V.validate(conn("rf", "")).completeness == 0.0);

    // And a contacted family cannot fill the slot with an impedance: the
    // manifest follows the declared family, not whatever the record carries.
    CHECK(V.validate(conn("pinHeaderSocket",
                          R"json(, "characteristicImpedance": 50.0)json"))
              .completeness == 0.5);
}

TEST_CASE("completeness: -1.0 still means NOT SCORED for a family with no manifest",
          "[analog]") {
    json integrator = json::parse(R"json({"analog": {"integrator": {"manufacturerInfo": {
      "name": "Fixture", "reference": "FIX-I", "datasheetInfo": {
        "part": {"partNumber": "FIX-I"},
        "behavioral": {"integratorType": "inverting"},
        "provenance": [{"source": "manufacturerDatasheet"}]}}}}})json");
    CHECK(V.validate(integrator).completeness == -1.0);
}

TEST_CASE("GEN_SPARSE: a relay stub with no electrical block at all fires", "[relay]") {
    json p = good_relay();
    p["relay"]["manufacturerInfo"]["datasheetInfo"].erase("electrical");
    Verdict v = V.validate(p);
    CHECK(v.completeness == 0.0);
    CHECK(has(v, "GEN_SPARSE", Severity::Suspicious));
}

// --- family-coherence vocabulary for the new families ----------------------

TEST_CASE("GEN_FAMILY_MISMATCH: an accessory named after its host connector stays quiet",
          "[accessory][general]") {
    // 3,796 of the 18,227 live accessory rows say "connector" in their
    // description — a backshell, cap or marker strip IS named for the connector
    // it fits. Before connectorAccessory was grouped with connector, adding the
    // family to the dispatcher accused every one of them.
    json p = good_accessory();
    acc_ds(p)["part"]["description"] = "Backshell, Straight, for Circular Connector, Size 17";
    CHECK_FALSE(has_code(V.validate(p), "GEN_FAMILY_MISMATCH"));
}

TEST_CASE("GEN_FAMILY_MISMATCH: an accessory whose description names an INDUCTOR still fires",
          "[accessory][general]") {
    json p = good_accessory();
    acc_ds(p)["part"]["description"] = "Shielded Power Inductor, 10 uH";
    CHECK(has(V.validate(p), "GEN_FAMILY_MISMATCH", Severity::Suspicious));
}

TEST_CASE("GEN_FAMILY_MISMATCH: a potentiometer described as a trimmer resistor stays quiet",
          "[potentiometer][general]") {
    json p = good_pot();
    p["potentiometer"]["manufacturerInfo"]["datasheetInfo"]["part"]["description"] =
        "Trimmer Resistor, 10 kOhm, 25 turn";
    CHECK_FALSE(has_code(V.validate(p), "GEN_FAMILY_MISMATCH"));
}

TEST_CASE("GEN_FAMILY_MISMATCH: a potentiometer described as a CAPACITOR still fires",
          "[potentiometer][general]") {
    json p = good_pot();
    p["potentiometer"]["manufacturerInfo"]["datasheetInfo"]["part"]["description"] =
        "Multilayer Ceramic Capacitor, 100 nF";
    CHECK(has(V.validate(p), "GEN_FAMILY_MISMATCH", Severity::Suspicious));
}

// --- isolated-package classification for MOS_IDC_VS_THERMAL ----------------
//
// The isolated-package matcher used to be a fixed list of spellings
// (fullpak / fullpack / to220f / to3pf). TO-220CFM — "case fully molded", the
// same isolated class, with the datasheet's own "high isolation voltage
// capability ... between the tab and the external heat-sink" — was not on it,
// so 99 live YAGEO XSemi rows were held to the 2.0x bare-package bar and 31 of
// them fired IMPOSSIBLE. TO-220FP (43 rows), TO-247ISO (6) and ISOPLUS247 (2)
// were missing for the same reason.
//
// The pair below is the proof that the CLASSIFICATION was fixed and the BAR was
// not widened: the two records differ in nothing but the case string.

// YAGEO XSemi XP60CM060IT, verbatim: TO-220CFM-T, 50 A, 60 mohm, Rth(j-c) 3 K/W,
// Tjmax 150 C, Ptot 41.6 W = (150-25)/3 to rounding. 50^2*0.06 = 150 W against
// a 41.67 W path — 3.6x, the top of the 31 flagged rows and inside the isolated
// band.
json yageo_cfm() {
    return json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
      "name": "YAGEO XSemi", "reference": "XP60CM060IT", "datasheetInfo": {
        "part": {"technology": "Si", "case": "TO-220CFM-T", "partNumber": "XP60CM060IT"},
        "electrical": {"drainSourceVoltage": 600, "onResistance": 0.06,
                       "continuousDrainCurrent": 50.0, "gateThresholdVoltage": {"maximum": 5.0},
                       "powerDissipation": 41.6},
        "thermal": {"thermalResistanceJunctionCase": 3.0, "junctionTemperatureMax": 150},
        "provenance": [{"source": "manufacturerDatasheet"}]}}}}})json");
}

TEST_CASE("MOS_IDC_VS_THERMAL: a real TO-220CFM is judged at the duty cycle it is rated at",
          "[semiconductors]") {
    // XP60CM060IT's note 6 on I_D: "Limited by max. junction temperature.
    // Maximum duty cycle D=0.5". 50^2*0.06*0.5 = 75 W against 41.67 W is 1.8x,
    // the WORST of the 33 rows this check used to report, and still under the 2x
    // bar. The vendor is not contradicting itself and the check must not say so.
    Verdict v = V.validate(yageo_cfm());
    CHECK(v.valid);
    CHECK_FALSE(has_code(v, "MOS_IDC_VS_THERMAL"));
}

TEST_CASE("MOS_IDC_VS_THERMAL: the duty cycle is applied to the isolated package only",
          "[semiconductors]") {
    // Exactly one character of difference decides it, and the numbers on both
    // sides are the vendor's. Without the package gate the check would halve the
    // loss for every bare part too, and the IPW80R280P7 exhibit below — 2.008x,
    // the tightest real violation in the catalogue — would drop to 1.004x and
    // vanish. The gate is what keeps the check alive.
    json iso = yageo_cfm();
    json bare = yageo_cfm();
    bare["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["part"]["case"] =
        "TO-220";
    CHECK_FALSE(has_code(V.validate(iso), "MOS_IDC_VS_THERMAL"));
    REQUIRE(has(V.validate(bare), "MOS_IDC_VS_THERMAL", Severity::Impossible));
    // The bare verdict is judged on the UNHALVED loss: 50^2*0.06 = 150 W.
    for (const Finding& f : V.validate(bare).findings)
        if (f.code == "MOS_IDC_VS_THERMAL") CHECK(std::fabs(f.value - 150.0) < 1e-6);
    // And the isolated one, were it reported, would be the halved 75 W. Assert it
    // through the bar instead: raising Rth(j-c) until 75 W exceeds 2x the ceiling
    // brings it back, which proves the isolated path is still armed rather than
    // switched off.
    json iso_bad = yageo_cfm();
    iso_bad["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["thermal"]
           ["thermalResistanceJunctionCase"] = 8.0;   // ceiling 15.6 W, 75 W is 4.8x
    REQUIRE(has(V.validate(iso_bad), "MOS_IDC_VS_THERMAL", Severity::Impossible));
    for (const Finding& f : V.validate(iso_bad).findings)
        if (f.code == "MOS_IDC_VS_THERMAL") CHECK(std::fabs(f.value - 75.0) < 1e-6);
}

TEST_CASE("MOS_IDC_VS_THERMAL: the SAME numbers on a bare TO-220 still fire IMPOSSIBLE",
          "[semiconductors]") {
    // Nothing differs but the case string. If this goes quiet too, the bar was
    // widened rather than the classification fixed — which would be worse than
    // the false positive being fixed.
    json p = yageo_cfm();
    p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["part"]["case"] = "TO-220";
    Verdict v = V.validate(p);
    CHECK(has(v, "MOS_IDC_VS_THERMAL", Severity::Impossible));
    CHECK_FALSE(v.valid);
}

TEST_CASE("MOS_IDC_VS_THERMAL: the ABT #500 TO-247 exhibit is untouched by the widening",
          "[semiconductors]") {
    // A TO-247 wearing its FullPak sibling's whole thermal row — Ptot and Rth
    // agree with each other, which is why MOS_POWER_THERMAL cannot see it, and
    // which is why isolation must NOT be inferred from the record's own thermal
    // numbers: that rule would hand this record the 4x bar and let it pass.
    json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
      "reference": "IPW80R280P7", "datasheetInfo": {"part": {"technology": "Si", "case": "TO-247"},
      "electrical": {"drainSourceVoltage": 800, "onResistance": 0.28,
                     "continuousDrainCurrent": 16, "powerDissipation": 36},
      "thermal": {"thermalResistanceJunctionCase": 3.5,
                  "junctionTemperatureMax": 150}}}}}})json");
    CHECK(has(V.validate(p), "MOS_IDC_VS_THERMAL", Severity::Impossible));
}

TEST_CASE("MOS_IDC_VS_THERMAL: every isolated naming convention is recognised",
          "[semiconductors]") {
    // The four conventions, on identical 3.6x numbers: none may fire IMPOSSIBLE.
    for (const char* kase : {"TO-220CFM", "TO-220CFM-NL", "TO-220FP", "TO-220F",
                             "TO-220-3 FullPak", "TO220 FullPAK", "TO-247ISO", "ISOPLUS247",
                             "TO-3PF-3L"}) {
        json p = yageo_cfm();
        p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["part"]["case"] = kase;
        INFO("case: " << kase);
        CHECK_FALSE(has(V.validate(p), "MOS_IDC_VS_THERMAL", Severity::Impossible));
    }
    // And the packages that are NOT isolated must keep the bare 2.0x bar. LFPAK
    // is the trap: a copper-clip SMD package with an EXPOSED drain pad, 300+
    // live rows, whose name ends in "PAK".
    for (const char* kase : {"TO-220", "TO-220AB", "TO-247", "TO-247AC", "TO-263",
                             "LFPAK56; Power-SO8", "LFPAK33", "D2PAK", "TO-264"}) {
        json p = yageo_cfm();
        p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["part"]["case"] = kase;
        INFO("case: " << kase);
        CHECK(has(V.validate(p), "MOS_IDC_VS_THERMAL", Severity::Impossible));
    }
}

// --- 2026-09-23: three blind spots that let bad data sit with zero findings ---

// A dielectric withstanding voltage is a proof test. 326 connector DWVs of 2-37 V
// (clause numbers and wrong columns) were written on rows that mostly had no
// ratedVoltage, so CONN_DWV_VS_RATED could see only 31 of them.
TEST_CASE("CONN: a DWV below every published proof-test level is flagged without a rated voltage",
          "[connector][dwv_floor]") {
    json p = good_connector();
    auto& e = p["connector"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
    e.erase("ratedVoltage");
    e["dielectricWithstandingVoltage"] = 37.0;  // TE 108-25034's clause number
    Verdict v = V.validate(p);
    CHECK(has(v, "CONN_DWV_FLOOR", Severity::Suspicious));
    CHECK(!has_code(v, "CONN_DWV_VS_RATED"));  // nothing to compare against
    e["dielectricWithstandingVoltage"] = 2.0;
    CHECK(has(V.validate(p), "CONN_DWV_FLOOR", Severity::Suspicious));
}

TEST_CASE("CONN: the lowest real DWVs, 100 V fine-pitch signal parts, stay clean",
          "[connector][dwv_floor]") {
    json p = good_connector();
    auto& e = p["connector"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
    e["ratedVoltage"] = 50.0;
    for (double d : {100.0, 150.0, 250.0, 1000.0}) {
        e["dielectricWithstandingVoltage"] = d;
        CHECK(!has_code(V.validate(p), "CONN_DWV_FLOOR"));
    }
}

// SAS gives the clamp, breakdown and standoff voltages their own fields;
// forwardVoltage is V_F on every subtype. 140 TI TVS/ESD rows stored a 5.5-75 V
// clamp there and DIO_VF_RANGE skipped every one of them as "a TVS".
namespace {
json protection_diode(const char* sub, double vf) {
    json d = json::parse(R"json({"semiconductor":{"diode":{"manufacturerInfo":{
      "name":"Texas Instruments","reference":"TVS5800","datasheetInfo":{
      "provenance":[{"source":"manufacturerDatasheet"}],
      "part":{"partNumber":"TVS5800","technology":"Si"},
      "electrical":{"standoffVoltage":58.0,"clampingVoltage":70.9,
                    "peakPulseCurrent":25.0}}}}}})json");
    auto& ds = d["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"];
    ds["part"]["subType"] = sub;
    ds["electrical"]["forwardVoltage"] = vf;
    return d;
}
}  // namespace

TEST_CASE("DIO: a clamp voltage stored as a protection diode's V_F is impossible",
          "[diode][vf_protection]") {
    CHECK(has(V.validate(protection_diode("tvs", 75.0)), "DIO_VF_PROTECTION", Severity::Impossible));
    CHECK(has(V.validate(protection_diode("esd", 5.5)), "DIO_VF_PROTECTION", Severity::Impossible));
    CHECK(has(V.validate(protection_diode("zener", 20.0)), "DIO_VF_PROTECTION", Severity::Impossible));
    CHECK(!V.validate(protection_diode("tvs", 7.4)).valid);
}

TEST_CASE("DIO: a real surge-current V_F on a TVS stays clean", "[diode][vf_protection]") {
    // Vishay SMAJ: 3.5 V at 25 A; 1.5KE stacked-die parts 5.0 V at 100 A; the
    // ordinary 0.7-1.2 V of an ESD or zener junction at mA.
    for (double vf : {0.7, 0.9, 1.2, 3.5, 5.0}) {
        for (const char* sub : {"tvs", "esd", "zener"}) {
            Verdict v = V.validate(protection_diode(sub, vf));
            CHECK(!has_code(v, "DIO_VF_PROTECTION"));
            CHECK(!has_code(v, "DIO_VF_RANGE"));  // no Si-PN band on a surge V_F
        }
    }
}

// 448 controllers were real Maxim / ADI / onsemi base parts with one of eight
// generated suffixes appended; their values were copied from the base, so every
// physics bound passed them.
namespace {
json ic(const char* mfr, const char* ref) {
    json c = json::parse(R"json({"controller":{"manufacturerInfo":{"datasheetInfo":{
      "function":{"category":"pwmController"},"part":{"deviceType":"controller"},
      "provenance":[{"source":"manufacturerDatasheet"}]}}}})json");
    auto& mi = c["controller"]["manufacturerInfo"];
    mi["name"] = mfr;
    mi["reference"] = ref;
    mi["datasheetInfo"]["part"]["partNumber"] = ref;
    return c;
}
}  // namespace

TEST_CASE("GEN: a generated order suffix on a Maxim/ADI/onsemi part is suspicious",
          "[antisynthesis][foreign_suffix]") {
    for (const char* r : {"MAX17501DR", "MAX17501DT", "MAX17501LS", "MAX17501ASLE",
                          "MAX17501FB", "MAX17501DFN", "MAX17501BGA", "MAX17501MSO"})
        CHECK(has(V.validate(ic("Maxim Integrated", r)), "GEN_FOREIGN_ORDER_SUFFIX",
                  Severity::Suspicious));
    CHECK(has(V.validate(ic("Analog Devices", "LT8640DFN")), "GEN_FOREIGN_ORDER_SUFFIX",
              Severity::Suspicious));
    CHECK(has(V.validate(ic("onsemi", "NCP1342ASLE")), "GEN_FOREIGN_ORDER_SUFFIX",
              Severity::Suspicious));
    // Never a verdict on its own.
    CHECK(!has(V.validate(ic("onsemi", "NCP1342ASLE")), "GEN_FOREIGN_ORDER_SUFFIX",
               Severity::Impossible));
}

TEST_CASE("GEN: the same suffixes in other vendors' grammars, and real onsemi IGBTs, stay clean",
          "[antisynthesis][foreign_suffix]") {
    CHECK(!has_code(V.validate(ic("Maxim Integrated", "MAX17501")), "GEN_FOREIGN_ORDER_SUFFIX"));
    CHECK(!has_code(V.validate(ic("Maxim Integrated", "MAX17501ATB+")), "GEN_FOREIGN_ORDER_SUFFIX"));
    CHECK(!has_code(V.validate(ic("Analog Devices", "ADP2386ACPZN-R7")), "GEN_FOREIGN_ORDER_SUFFIX"));
    // onsemi field-stop IGBT: DT after letters, not after the numeric core.
    CHECK(!has_code(V.validate(ic("onsemi", "FGHL50T65MQDT")), "GEN_FOREIGN_ORDER_SUFFIX"));
    // Real grammar at other vendors (all live in the catalogue).
    CHECK(!has_code(V.validate(ic("Infineon", "BSC010N04LS")), "GEN_FOREIGN_ORDER_SUFFIX"));
    CHECK(!has_code(V.validate(ic("Vishay", "SiZ240DT")), "GEN_FOREIGN_ORDER_SUFFIX"));
    CHECK(!has_code(V.validate(ic("ROHM", "SCT4013DR")), "GEN_FOREIGN_ORDER_SUFFIX"));
    CHECK(!has_code(V.validate(ic("STMicroelectronics", "STGW30H65FB")), "GEN_FOREIGN_ORDER_SUFFIX"));
}

// --- thermal management (TMAS thermalManagement.json) ------------------------
// The good records are four TMAS examples, verbatim (TMAS/examples 01, 02, 03, 05:
// Boyd/Aavid 577202B00000G heatsink, Henkel BERGQUIST SP900S pad, Same Sky
// CFM-4010-13-22 fan, TE 1367646-1 clip). The family is the pinned const on the
// thermalManagement object, not inside datasheetInfo.
namespace {
json good_thm_hs() {
    return json::parse(R"json({"thermalManagement":{"family":"heatsink","manufacturerInfo":{"name":"Boyd","reference":"577202B00000G","family":"Aavid","series":"5772","description":"Slim, low cost channel style heat sink with no solderable tabs","datasheetUrl":"https://info.boydcorp.com/hubfs/Thermal/Air-Cooling/Boyd-Board-Level-Heatsinks-Catalog.pdf","datasheetInfo":{"part":{"partNumber":"577202B00000G","series":"5772","description":"Slim, low cost channel style heat sink with no solderable tabs","mountingLevel":"boardLevel","packageFit":["TO-220"],"devicesPerHeatsink":1},"thermal":{"naturalConvection":{"thermalResistance":24.4,"temperatureRise":75},"temperatureRiseVsPower":{"xLabel":"Heat dissipated [W]","xData":[0.525,1.025,2.025,3.025,4.025],"yLabel":"Mounting surface temperature rise above ambient [K]","yData":[15.5,28.0,51.2,72.1,90.3],"conditions":{"cooling":"natural convection"}},"thermalResistanceVsAirVelocity":{"xLabel":"Air velocity [m/s]","xData":[0.5334,1.016,2.032,3.048,4.064,5.08],"yLabel":"Thermal resistance, mounting surface to ambient [K/W]","yData":[13.0,9.6,6.8,6.4,6.1,6.0],"conditions":{"cooling":"forced convection"}}},"mechanical":{"length":{"nominal":0.01905},"width":{"nominal":0.01321},"height":{"nominal":0.0127},"material":"aluminium","materialThickness":0.00127,"finish":"blackAnodized","attachment":["screwOrBolt"],"solderTabCount":0,"mountingHoleDiameter":0.00381},"provenance":[{"source":"manufacturerDatasheet","sourceName":"Boyd Board Level Heat Sinks catalog, p.34-35","sourceUrl":"https://info.boydcorp.com/hubfs/Thermal/Air-Cooling/Boyd-Board-Level-Heatsinks-Catalog.pdf","retrievedDate":"2026-10-18","verification":"valuesReadFromSource","verificationDate":"2026-10-18","verificationMethod":"Natural-convection thermal resistance stated at a 75 C mounting-surface rise; dimensions from the 5770/5771/5772 outline drawing, 'A' dim = 12.70 mm, mounting hole 3.81 mm thru, 1.27 mm thick aluminum, black anodize","fields":["part","thermal.naturalConvection","mechanical"]},{"source":"manufacturerDatasheet","sourceName":"Aavid 577202B00000G product sheet","sourceUrl":"https://store.comet.bg/download-file.php?id=17103","retrievedDate":"2026-10-18","verification":"valuesReadFromSource","verificationDate":"2026-10-18","verificationMethod":"Both curves read from the datasheet figure, not tabulated: thermal resistance within +-0.2 K/W at 105-1000 ft/min (converted x 0.00508 m/s), temperature rise within +-1 K","fields":["thermal.temperatureRiseVsPower","thermal.thermalResistanceVsAirVelocity"]}]}}}})json");
}
json good_thm_tim() {
    return json::parse(R"json({"thermalManagement":{"family":"thermalInterfaceMaterial","manufacturerInfo":{"name":"Henkel","reference":"SP900S-0.009-00-43","family":"BERGQUIST SIL PAD","series":"SIL PAD TSP 1600S","description":"Thermal pad, TO-220 cut, 0.229 mm, pink (also sold as SIL-PAD 900S)","datasheetUrl":"https://datasheets.tdx.henkel.com/BERGQUIST-SIL-PAD-TSP-1600S-en_GL.pdf","datasheetInfo":{"part":{"partNumber":"SP900S-0.009-00-43","series":"SIL PAD TSP 1600S","form":"insulatorPad","technology":"silicone","carrier":"fiberglass","configuration":"dieCut","packageFit":["TO-220"],"electricallyInsulating":true},"thermal":{"operatingTemperature":{"minimum":-60,"maximum":180},"thermalConductivity":1.6,"thermalConductivityTestMethod":"astmD5470","thermalImpedanceVsPressure":{"xLabel":"Mounting pressure [Pa]","xData":[68947.6,172369.0,344738.0,689476.0,1378950.0],"yLabel":"Thermal impedance [K m^2/W]","yData":[0.000612902,0.00048387,0.000393548,0.000303225,0.000264516]},"packageThermalResistance":[{"package":"TO-220","thermalResistanceVsPressure":{"xLabel":"Mounting pressure [Pa]","xData":[68947.6,172369.0,344738.0,689476.0,1378950.0],"yLabel":"Thermal resistance, case to sink [K/W]","yData":[3.96,3.41,2.9,2.53,2.32]}}]},"electrical":{"breakdownVoltage":5500,"breakdownVoltageType":"ac","dielectricConstant":6.0,"dielectricConstantFrequency":1000,"volumeResistivity":10000000000.0},"mechanical":{"length":{"nominal":0.01905},"width":{"nominal":0.0127},"thickness":{"nominal":0.000229},"hardness":{"value":92,"scale":"shoreA"},"tensileStrength":9000000.0,"flammabilityRating":"V-0","colour":"Pink"},"provenance":[{"source":"manufacturerDatasheet","sourceName":"Henkel TDS BERGQUIST SIL PAD TSP 1600S, November 2018","sourceUrl":"https://datasheets.tdx.henkel.com/BERGQUIST-SIL-PAD-TSP-1600S-en_GL.pdf","retrievedDate":"2026-10-18","verification":"valuesReadFromSource","verificationDate":"2026-10-18","verificationMethod":"Typical values. Thermal impedance per ASTM D5470 including interfacial resistance, tabulated at 10/25/50/100/200 psi in C-in2/W (converted x 6.4516e-4 K m2/W, x 6894.757 Pa); breakdown ASTM D149 Vac; dielectric constant ASTM D150 at 1000 Hz; volume resistivity ASTM D257; hardness ASTM D2240; tensile ASTM D412","fields":["part.form","part.technology","part.carrier","part.electricallyInsulating","thermal","electrical","mechanical.thickness","mechanical.hardness","mechanical.tensileStrength","mechanical.flammabilityRating","mechanical.colour"]},{"source":"distributor","sourceName":"DigiKey","sourceUrl":"https://www.digikey.com/en/products/detail/bergquist/SP900S-0-009-00-43/307796","retrievedDate":"2026-10-18","verification":"valuesReadFromSource","verificationDate":"2026-10-18","fields":["part.partNumber","part.configuration","part.packageFit","mechanical.length","mechanical.width"]}]}},"distributorsInfo":[{"name":"DigiKey","reference":"BER174-ND","link":"https://www.digikey.com/en/products/detail/bergquist/SP900S-0-009-00-43/307796"}]}})json");
}
json good_thm_fan() {
    return json::parse(R"json({"thermalManagement":{"family":"fan","manufacturerInfo":{"name":"Same Sky","reference":"CFM-4010-13-22","series":"CFM-40","description":"DC axial fan, 40 x 40 x 10.6 mm, 12 Vdc, tachometer and PWM control","datasheetUrl":"https://www.cuidevices.com/product/resource/cfm-40.pdf","datasheetInfo":{"part":{"partNumber":"CFM-4010-13-22","series":"CFM-40","fanType":"axial","bearing":"ball","motor":"brushlessDc","motorPoles":4,"rotation":"counterClockwise"},"electrical":{"supplyType":"dc","voltage":{"minimum":6,"nominal":12,"maximum":13.8},"startingVoltage":6,"current":{"nominal":0.1,"maximum":0.13},"power":{"nominal":1.2,"maximum":1.56},"insulationResistance":10000000.0,"dielectricWithstandVoltage":500},"performance":{"speed":{"minimum":7470,"nominal":8300,"maximum":9130},"maximumAirflow":0.00471947,"maximumStaticPressure":72.2358,"pressureVsAirflow":{"xLabel":"Airflow [m^3/s]","xData":[0.0,0.000471947,0.00141584,0.00235974,0.00330363,0.00424753,0.00471947],"yLabel":"Static pressure [Pa]","yData":[70.6079,63.1548,49.7197,28.6354,20.692,8.04145,0.0],"conditions":{"voltage":12}},"acousticNoise":{"nominal":35.5,"maximum":37.0},"acousticNoiseDistance":1.0},"signals":{"tachometer":true,"pwmControl":true,"lockedRotorProtection":"autoRestart"},"reliability":{"lifeExpectancy":70000,"lifeTemperature":45,"lifeCriterion":"notStated"},"thermal":{"operatingTemperature":{"minimum":-10,"maximum":70},"storageTemperature":{"minimum":-40,"maximum":70}},"mechanical":{"length":{"nominal":0.04},"width":{"nominal":0.04},"height":{"nominal":0.0106},"weight":0.0142,"frameMaterial":"PBT","flammabilityRating":"V-0","connection":"leadWires","leadWireGauge":28},"provenance":[{"source":"manufacturerDatasheet","sourceName":"Same Sky CFM-40 series datasheet, rev 1.05, 2024-09-12","sourceUrl":"https://www.cuidevices.com/product/resource/cfm-40.pdf","retrievedDate":"2026-10-18","verification":"valuesReadFromSource","verificationDate":"2026-10-18","verificationMethod":"12 Vdc model. Speed at 25 C after 10 minutes; airflow at 0 inH2O; static pressure at 0 CFM (0.29 inH2O x 249.0889 Pa); noise at 1 m; insulation resistance min at 500 Vdc frame to positive terminal; dielectric strength 500 Vac 60 Hz 1 minute, 5 mA max; life at 45 C, 15-65% RH, survival criterion not stated. Bearing: specification table says ball bearing, feature list says dual ball bearing","fields":["part","electrical","performance.speed","performance.maximumAirflow","performance.maximumStaticPressure","performance.acousticNoise","performance.acousticNoiseDistance","signals","reliability","thermal","mechanical"]},{"source":"manufacturerDatasheet","sourceName":"Same Sky CFM-40 series datasheet, rev 1.05, 2024-09-12","sourceUrl":"https://www.cuidevices.com/product/resource/cfm-40.pdf","retrievedDate":"2026-10-18","verification":"valuesReadFromSource","verificationDate":"2026-10-18","verificationMethod":"P-Q curve read from the performance-curve figure, not tabulated: within +-0.15 mmH2O at 0/1/3/5/7/9/10 CFM (converted x 4.719474e-4 m3/s, x 9.80665 Pa); the figure shows about 7.2 mmH2O at 0 CFM against the table's 0.29 inH2O (7.37 mmH2O)","fields":["performance.pressureVsAirflow"]}]}}}})json");
}
json good_thm_acc() {
    return json::parse(R"json({"thermalManagement":{"family":"heatsinkAccessory","manufacturerInfo":{"name":"TE Connectivity","reference":"1367646-1","description":"HEATSINK CLIP STAMPED AND FORMED","datasheetInfo":{"part":{"partNumber":"1367646-1","description":"HEATSINK CLIP STAMPED AND FORMED","kind":"clip","construction":"stampedAndFormed"},"provenance":[{"source":"scrape","sourceName":"datasheetarchive.com part listing","sourceUrl":"https://www.datasheetarchive.com/datasheet/1367646-1/TE-Connectivity?version=1","retrievedDate":"2026-09-24","fields":["part.kind","part.construction"],"verification":"notAttempted"}]}}}})json");
}
json& thm_ds(json& p) { return p["thermalManagement"]["manufacturerInfo"]["datasheetInfo"]; }
}  // namespace

TEST_CASE("thermalManagement: the four TMAS examples carry no IMPOSSIBLE finding",
          "[thermal]") {
    for (const json& p : {good_thm_hs(), good_thm_tim(), good_thm_fan(), good_thm_acc()}) {
        const Verdict v = V.validate(p);
        CHECK(v.valid);
        for (const auto& f : v.findings) {
            INFO(f.code << ": " << f.message);
            CHECK(f.severity != Severity::Impossible);
        }
    }
}

TEST_CASE("thermalManagement: a family outside the TMAS enum is malformed, not skipped",
          "[thermal]") {
    json p = good_thm_hs();
    p["thermalManagement"]["family"] = "coldPlate";
    CHECK_THROWS_AS(V.validate(p), MalformedField);
}

TEST_CASE("thermalManagement: a record without family is skipped, never judged valid by a check",
          "[thermal]") {
    json p = good_thm_hs();
    p["thermalManagement"].erase("family");
    const Verdict v = V.validate(p);
    CHECK(std::find(v.skipped.begin(), v.skipped.end(), "THM_*") != v.skipped.end());
}

TEST_CASE("thermalManagement: heatsink mounting hardware has no physics check and says so",
          "[thermal]") {
    const Verdict v = V.validate(good_thm_acc());
    CHECK(std::find(v.skipped.begin(), v.skipped.end(), "THM_ACC_*") != v.skipped.end());
}

TEST_CASE("thermalManagement: a record with two discriminators fires GEN_MULTI_DISCRIMINATOR",
          "[thermal]") {
    json p = good_thm_fan();
    p["varistor"] = json::object();
    CHECK(has(V.validate(p), "GEN_MULTI_DISCRIMINATOR", Severity::Impossible));
}

// heatsink
TEST_CASE("THM_HS_RTH_NONPOSITIVE: a zero natural-convection resistance fires", "[thermal]") {
    json p = good_thm_hs();
    thm_ds(p)["thermal"]["naturalConvection"]["thermalResistance"] = 0.0;
    CHECK(has(V.validate(p), "THM_HS_RTH_NONPOSITIVE", Severity::Impossible));
}
TEST_CASE("THM_HS_RTH_NONPOSITIVE: a negative point on the Rth-vs-air-velocity curve fires",
          "[thermal]") {
    json p = good_thm_hs();
    thm_ds(p)["thermal"]["thermalResistanceVsAirVelocity"]["yData"][3] = -6.4;
    CHECK(has(V.validate(p), "THM_HS_RTH_NONPOSITIVE", Severity::Impossible));
}
TEST_CASE("THM_HS_RTH_NONPOSITIVE: 24.4 K/W and a 13-6 K/W curve stay quiet", "[thermal]") {
    CHECK_FALSE(has_code(V.validate(good_thm_hs()), "THM_HS_RTH_NONPOSITIVE"));
}

// thermal interface material
TEST_CASE("THM_TIM_K_NONPOSITIVE: a zero thermal conductivity fires", "[thermal]") {
    json p = good_thm_tim();
    thm_ds(p)["thermal"]["thermalConductivity"] = 0.0;
    CHECK(has(V.validate(p), "THM_TIM_K_NONPOSITIVE", Severity::Impossible));
}
TEST_CASE("THM_TIM_K_NONPOSITIVE: 1.6 W/(m K) stays quiet", "[thermal]") {
    CHECK_FALSE(has_code(V.validate(good_thm_tim()), "THM_TIM_K_NONPOSITIVE"));
}
TEST_CASE("THM_TIM_IMPEDANCE_NONPOSITIVE: a negative impedance point fires", "[thermal]") {
    json p = good_thm_tim();
    thm_ds(p)["thermal"]["thermalImpedanceVsPressure"]["yData"][0] = -1e-4;
    CHECK(has(V.validate(p), "THM_TIM_IMPEDANCE_NONPOSITIVE", Severity::Impossible));
}
TEST_CASE("THM_TIM_IMPEDANCE_NONPOSITIVE: the SP900S impedance curve stays quiet", "[thermal]") {
    CHECK_FALSE(has_code(V.validate(good_thm_tim()), "THM_TIM_IMPEDANCE_NONPOSITIVE"));
}
TEST_CASE("THM_TIM_THICKNESS_NONPOSITIVE: a zero minimum thickness fires", "[thermal]") {
    json p = good_thm_tim();
    thm_ds(p)["mechanical"]["thickness"]["minimum"] = 0.0;
    CHECK(has(V.validate(p), "THM_TIM_THICKNESS_NONPOSITIVE", Severity::Impossible));
}
TEST_CASE("THM_TIM_THICKNESS_NONPOSITIVE: 0.229 mm stays quiet", "[thermal]") {
    CHECK_FALSE(has_code(V.validate(good_thm_tim()), "THM_TIM_THICKNESS_NONPOSITIVE"));
}

// fan
TEST_CASE("THM_FAN_AIRFLOW_NONPOSITIVE: a zero free-delivery airflow fires", "[thermal]") {
    json p = good_thm_fan();
    thm_ds(p)["performance"]["maximumAirflow"] = 0.0;
    CHECK(has(V.validate(p), "THM_FAN_AIRFLOW_NONPOSITIVE", Severity::Impossible));
}
TEST_CASE("THM_FAN_AIRFLOW_NONPOSITIVE: 10 CFM stays quiet", "[thermal]") {
    CHECK_FALSE(has_code(V.validate(good_thm_fan()), "THM_FAN_AIRFLOW_NONPOSITIVE"));
}
TEST_CASE("THM_FAN_PRESSURE_NONPOSITIVE: a negative shut-off pressure fires", "[thermal]") {
    json p = good_thm_fan();
    thm_ds(p)["performance"]["maximumStaticPressure"] = -72.2;
    CHECK(has(V.validate(p), "THM_FAN_PRESSURE_NONPOSITIVE", Severity::Impossible));
}
TEST_CASE("THM_FAN_PRESSURE_NONPOSITIVE: 0.29 inH2O stays quiet", "[thermal]") {
    CHECK_FALSE(has_code(V.validate(good_thm_fan()), "THM_FAN_PRESSURE_NONPOSITIVE"));
}
TEST_CASE("THM_FAN_SPEED_NONPOSITIVE: a zero minimum speed fires", "[thermal]") {
    json p = good_thm_fan();
    thm_ds(p)["performance"]["speed"]["minimum"] = 0.0;
    CHECK(has(V.validate(p), "THM_FAN_SPEED_NONPOSITIVE", Severity::Impossible));
}
TEST_CASE("THM_FAN_SPEED_NONPOSITIVE: 7470/8300/9130 rpm stays quiet", "[thermal]") {
    CHECK_FALSE(has_code(V.validate(good_thm_fan()), "THM_FAN_SPEED_NONPOSITIVE"));
}

// --- electrical.ambientRatings[] (SAS e2586d7) ---------------------------------
// Fixtures are the three SAS worked examples, read from the sibling SAS checkout
// (the same PSMA layout every TAS schema test already requires). A missing file
// FAILS the test -- it never skips.
namespace {

json sas_example(const std::string& file) {
    const std::string path = std::string(TAS_VALIDATOR_ROOT_DIR) + "/../../SAS/examples/" + file;
    std::ifstream in(path);
    INFO("SAS example fixture: " << path);
    REQUIRE(in.good());
    json doc = json::parse(in);
    REQUIRE(doc.contains("mosfet"));
    return json{{"semiconductor", doc}};
}
json si4896dy() { return sas_example("13_mosfet_ambient_only_si4896dy.json"); }
json si3440dv() { return sas_example("14_mosfet_ambient_single_column_si3440dv.json"); }
json si7450dp() { return sas_example("15_mosfet_case_and_ambient_si7450dp.json"); }
json csd13302w() { return sas_example("16_mosfet_junction_held_csd13302w.json"); }
json& mos_ds(json& p) { return p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]; }
json& mos_el(json& p) { return mos_ds(p)["electrical"]; }
json& amb(json& p, size_t i) { return mos_el(p)["ambientRatings"][i]; }

const Finding* find_code(const Verdict& v, const std::string& code) {
    for (const auto& f : v.findings)
        if (f.code == code) return &f;
    return nullptr;
}

}  // namespace

TEST_CASE("ambientRatings fixtures: the three SAS examples raise no ambient finding",
          "[mosfet][ambient]") {
    for (json p : {si4896dy(), si3440dv(), si7450dp()}) {
        Verdict v = V.validate(p);
        for (const char* c : {"MOS_AMB_STEADY_VS_TRANSIENT", "MOS_AMB_MONOTONE_TA",
                              "MOS_AMB_PD_THERMAL", "MOS_AMB_DERATING_SHAPE",
                              "MOS_AMB_ABOVE_CASE", "MOS_TA_IN_TC_FIELD"})
            CHECK_FALSE(has_code(v, c));
        CHECK(v.valid);
    }
}

// Core-field scoring: an ambient-only part's drain-current rating is an ambient point.
TEST_CASE("GEN completeness: an ambient-only MOSFET's I_D counts from ambientRatings",
          "[mosfet][ambient][completeness]") {
    json p = si4896dy();
    REQUIRE_FALSE(mos_el(p).contains("continuousDrainCurrent"));
    CHECK(V.validate(p).completeness == 1.0);
    CHECK(V.validate(si7450dp()).completeness == 1.0);
}
TEST_CASE("GEN completeness: ambient points with only P_D do not stand in for I_D",
          "[mosfet][ambient][completeness]") {
    json p = si4896dy();
    for (auto& e : mos_el(p)["ambientRatings"])
        for (auto& pt : e["points"]) pt.erase("continuousDrainCurrent");
    CHECK(V.validate(p).completeness == 0.75);
}

// CHECK 1
TEST_CASE("MOS_AMB_STEADY_VS_TRANSIENT: steady-state I_D above the 10 s I_D is impossible",
          "[mosfet][ambient]") {
    json p = si4896dy();
    amb(p, 1)["points"][0]["continuousDrainCurrent"] = 10.0;  // 10 s column says 9.5
    CHECK(has(V.validate(p), "MOS_AMB_STEADY_VS_TRANSIENT", Severity::Impossible));
}
TEST_CASE("MOS_AMB_STEADY_VS_TRANSIENT: steady-state R_th(j-a) below the transient one",
          "[mosfet][ambient]") {
    json p = si4896dy();
    amb(p, 1)["thermalResistanceJunctionAmbient"] = {{"nominal", 30}, {"maximum", 35}};
    CHECK(has(V.validate(p), "MOS_AMB_STEADY_VS_TRANSIENT", Severity::Impossible));
}
TEST_CASE("MOS_AMB_STEADY_VS_TRANSIENT: a different mounting is not compared",
          "[mosfet][ambient]") {
    json p = si4896dy();
    amb(p, 1)["points"][0]["continuousDrainCurrent"] = 10.0;
    amb(p, 1)["mounting"] = "Device mounted on 1 in^2 2 oz copper";
    CHECK_FALSE(has_code(V.validate(p), "MOS_AMB_STEADY_VS_TRANSIENT"));
}

// CHECK 2
TEST_CASE("MOS_AMB_MONOTONE_TA: I_D rising with T_A is impossible", "[mosfet][ambient]") {
    json p = si4896dy();
    amb(p, 0)["points"][1]["continuousDrainCurrent"] = 9.8;  // 70 C above the 25 C 9.5
    CHECK(has(V.validate(p), "MOS_AMB_MONOTONE_TA", Severity::Impossible));
}
TEST_CASE("MOS_AMB_MONOTONE_TA: P_D rising with T_A is impossible", "[mosfet][ambient]") {
    json p = si4896dy();
    amb(p, 0)["points"][1]["powerDissipation"] = 3.5;
    CHECK(has(V.validate(p), "MOS_AMB_MONOTONE_TA", Severity::Impossible));
}
TEST_CASE("MOS_AMB_MONOTONE_TA: P-channel (signed) currents compare by magnitude",
          "[mosfet][ambient]") {
    json p = si4896dy();
    for (auto& e : mos_el(p)["ambientRatings"])
        for (auto& pt : e["points"])
            for (const char* k : {"continuousDrainCurrent", "bodyDiodeContinuousCurrent"})
                if (pt.contains(k)) pt[k] = -pt[k].get<double>();
    Verdict v = V.validate(p);
    CHECK_FALSE(has_code(v, "MOS_AMB_MONOTONE_TA"));
    CHECK_FALSE(has_code(v, "MOS_AMB_STEADY_VS_TRANSIENT"));
    CHECK_FALSE(has_code(v, "MOS_AMB_DERATING_SHAPE"));
}

// CHECK 3
TEST_CASE("MOS_AMB_PD_THERMAL: a timed P_D off (Tjmax-T_A)/R_th(j-a),max is suspicious",
          "[mosfet][ambient]") {
    json p = si4896dy();
    // 20% above the closest candidate, 125/33 (typical R_th) = 3.79, and far from
    // 125/40 = 3.125 and every 1-2 significant-figure rounding of either. (Was 3.6,
    // which is now within 5% of the typical-R_th candidate and correctly passes.)
    amb(p, 0)["points"][0]["powerDissipation"] = 4.55;
    Verdict v = V.validate(p);
    const Finding* f = find_code(v, "MOS_AMB_PD_THERMAL");
    REQUIRE(f != nullptr);
    CHECK(f->severity == Severity::Suspicious);
    CHECK(std::fabs(f->threshold - 125.0 / 33) < 1e-9);  // the closest candidate is reported
    CHECK(f->message.find("R_th(j-a),typ") != std::string::npos);
    CHECK(v.valid);
}
TEST_CASE("MOS_AMB_PD_THERMAL: a P_D 20% below every candidate still fires",
          "[mosfet][ambient]") {
    json p = si4896dy();
    amb(p, 0)["points"][0]["powerDissipation"] = 2.5;  // 125/40 = 3.125 -> -20%
    CHECK(has(V.validate(p), "MOS_AMB_PD_THERMAL", Severity::Suspicious));
}
TEST_CASE("MOS_AMB_PD_THERMAL: P_D computed from the typical R_th(j-a) passes",
          "[mosfet][ambient]") {
    json p = si4896dy();
    amb(p, 0)["points"][0]["powerDissipation"] = 3.79;  // 125/33; 125/40 = 3.125 is 21% off
    CHECK_FALSE(has_code(V.validate(p), "MOS_AMB_PD_THERMAL"));
}
TEST_CASE("MOS_AMB_PD_THERMAL: a 175 C part's P_D computed at Tj = 150 C passes",
          "[mosfet][ambient]") {
    json p = si4896dy();
    mos_ds(p)["thermal"]["junctionTemperatureMax"] = 175.0;
    // Printed 3.1 / 2.0 / 1.56 / 1.0 are (150 - T_A)/R_th,max; at 175 C the 25 C
    // transient row would be 150/40 = 3.75 (17% off).
    CHECK_FALSE(has_code(V.validate(p), "MOS_AMB_PD_THERMAL"));
}
TEST_CASE("MOS_AMB_PD_THERMAL: a point with its own junctionTemperature is not re-based "
          "to 150 C",
          "[mosfet][ambient][junction]") {
    json p = si4896dy();
    mos_ds(p)["thermal"]["junctionTemperatureMax"] = 175.0;
    amb(p, 0)["points"][0]["junctionTemperature"] = 175.0;  // states 175: 3.1 vs 3.75
    Verdict v = V.validate(p);
    const Finding* f = find_code(v, "MOS_AMB_PD_THERMAL");
    REQUIRE(f != nullptr);
    CHECK(f->message.find("T_A=25") != std::string::npos);
}
TEST_CASE("MOS_AMB_PD_THERMAL: vendor rounding to 1 or 2 significant figures passes",
          "[mosfet][ambient]") {
    json p = si4896dy();
    // Steady column with only R_th,max = 90: 125/90 = 1.39 printed "1" (1 s.f., 28%
    // off) and 80/90 = 0.889 printed "0.89" (2 s.f.). Two-figure rounding is never
    // more than 5% off, so only the 1 s.f. rule is decisive here.
    amb(p, 1)["thermalResistanceJunctionAmbient"] = {{"maximum", 90}};
    amb(p, 1)["points"][0]["powerDissipation"] = 1.0;
    amb(p, 1)["points"][1]["powerDissipation"] = 0.89;
    CHECK_FALSE(has_code(V.validate(p), "MOS_AMB_PD_THERMAL"));
}
TEST_CASE("MOS_AMB_PD_THERMAL: Si4896DY's four printed P_D match their R_th(j-a)",
          "[mosfet][ambient]") {
    json p = si4896dy();
    Verdict v = V.validate(p);
    CHECK_FALSE(has_code(v, "MOS_AMB_PD_THERMAL"));
    CHECK_FALSE(has_code(v, "MOS_AMB_PD_UNTIMED"));
}
TEST_CASE("MOS_AMB_PD_UNTIMED: no timeBase gives an INFO note naming the matching R_th",
          "[mosfet][ambient]") {
    Verdict v = V.validate(si3440dv());
    const Finding* f = find_code(v, "MOS_AMB_PD_UNTIMED");
    REQUIRE(f != nullptr);
    CHECK(f->severity == Severity::Ok);
    CHECK(f->message.find("ambientRatings[2](steadyState)") != std::string::npos);
    CHECK_FALSE(has_code(v, "MOS_AMB_PD_THERMAL"));
}
TEST_CASE("MOS_AMB_PD_UNTIMED: an untimed P_D that matches nothing is still only INFO",
          "[mosfet][ambient]") {
    json p = si3440dv();
    amb(p, 0)["points"][0]["powerDissipation"] = 1.6;
    Verdict v = V.validate(p);
    const Finding* f = find_code(v, "MOS_AMB_PD_UNTIMED");
    REQUIRE(f != nullptr);
    CHECK(f->severity == Severity::Ok);
    CHECK(f->message.find("no condition") != std::string::npos);
    CHECK_FALSE(has_code(v, "MOS_AMB_PD_THERMAL"));
    CHECK(v.valid);
}

// CHECK 4
TEST_CASE("MOS_AMB_DERATING_SHAPE: I_D derating off the sqrt law is suspicious",
          "[mosfet][ambient]") {
    json p = si4896dy();
    amb(p, 0)["points"][1]["continuousDrainCurrent"] = 5.0;  // 0.53 vs sqrt(80/125)=0.80
    Verdict v = V.validate(p);
    CHECK(has(v, "MOS_AMB_DERATING_SHAPE", Severity::Suspicious));
    CHECK_FALSE(has_code(v, "MOS_AMB_MONOTONE_TA"));
}
TEST_CASE("MOS_AMB_DERATING_SHAPE: Si4896DY and Si3440DV derate on the sqrt law",
          "[mosfet][ambient]") {
    CHECK_FALSE(has_code(V.validate(si4896dy()), "MOS_AMB_DERATING_SHAPE"));
    CHECK_FALSE(has_code(V.validate(si3440dv()), "MOS_AMB_DERATING_SHAPE"));
}
TEST_CASE("MOS_AMB_DERATING_SHAPE: a ratio ABOVE sqrt (capped cool I_D) is not flagged",
          "[mosfet][ambient]") {
    json p = si4896dy();
    // 9.0/9.5 = 0.947 vs sqrt(80/125) = 0.80, +18%: the 25 C figure is a package cap,
    // the hot one thermal -- legitimate (PMXB56EN 0.875 vs 0.632).
    amb(p, 0)["points"][1]["continuousDrainCurrent"] = 9.0;
    Verdict v = V.validate(p);
    CHECK_FALSE(has_code(v, "MOS_AMB_DERATING_SHAPE"));
    CHECK_FALSE(has_code(v, "MOS_AMB_MONOTONE_TA"));
}
TEST_CASE("MOS_AMB_DERATING_SHAPE: the message names the low side", "[mosfet][ambient]") {
    json p = si4896dy();
    amb(p, 0)["points"][1]["continuousDrainCurrent"] = 5.0;
    const Finding* f = find_code(V.validate(p), "MOS_AMB_DERATING_SHAPE");
    REQUIRE(f != nullptr);
    CHECK(f->message.find("BELOW sqrt") != std::string::npos);
}

// CHECK 5
TEST_CASE("MOS_AMB_ABOVE_CASE: an ambient I_D above the T_C rating is impossible",
          "[mosfet][ambient]") {
    json p = si7450dp();
    mos_el(p)["continuousDrainCurrent"] = 5.0;  // the 10 s T_A=25 C row is 5.3
    CHECK(has(V.validate(p), "MOS_AMB_ABOVE_CASE", Severity::Impossible));
}
TEST_CASE("MOS_AMB_ABOVE_CASE: signed P-channel currents compare by magnitude",
          "[mosfet][ambient]") {
    json p = si7450dp();
    mos_el(p)["continuousDrainCurrent"] = -19.8;
    for (auto& e : mos_el(p)["ambientRatings"])
        for (auto& pt : e["points"])
            if (pt.contains("continuousDrainCurrent"))
                pt["continuousDrainCurrent"] = -pt["continuousDrainCurrent"].get<double>();
    CHECK_FALSE(has_code(V.validate(p), "MOS_AMB_ABOVE_CASE"));
    mos_el(p)["continuousDrainCurrent"] = -5.0;
    CHECK(has(V.validate(p), "MOS_AMB_ABOVE_CASE", Severity::Impossible));
}

// --- ambientRatingPoint.junctionTemperature (SAS b00d8fe) ----------------------
// A point that states its own junction temperature is checked against THAT Tj, not
// T_j(max). Fixture: TI CSD13302W (SAS example 16), whose I_D is printed "at a
// device temperature of 105 C" under T_A = 25 C. Revert check per rule:
//     TAS_VALIDATOR_SUPPRESS=<CODE> ./build/tas_validator_tests_revert "[junction]"
// for the new codes; the effective-Tj changes to checks 1-4 were reverted by hand.
namespace {
const char* const AMB_CODES[] = {"MOS_AMB_STEADY_VS_TRANSIENT", "MOS_AMB_MONOTONE_TA",
                                 "MOS_AMB_PD_THERMAL",          "MOS_AMB_DERATING_SHAPE",
                                 "MOS_AMB_ABOVE_CASE",          "MOS_TA_IN_TC_FIELD",
                                 "MOS_AMB_TJ_NOT_ABOVE_TA",     "MOS_AMB_TJ_ABOVE_TJMAX",
                                 "MOS_AMB_TJ_AT_TJMAX",         "MOS_AMB_PD_UNTIMED"};
json& jpoint(json& p) { return amb(p, 0)["points"][0]; }  // T_A 25, Tj 105, I_D 1.6
bool skipped_has(const Verdict& v, const std::string& code) {
    return std::find(v.skipped.begin(), v.skipped.end(), code) != v.skipped.end();
}
}  // namespace

TEST_CASE("junctionTemperature fixture: CSD13302W raises no ambient finding",
          "[mosfet][ambient][junction]") {
    json p = csd13302w();
    REQUIRE(jpoint(p)["junctionTemperature"] == 105);
    REQUIRE(mos_ds(p)["thermal"]["junctionTemperatureMax"] == 150);
    Verdict v = V.validate(p);
    for (const char* c : AMB_CODES) {
        if (std::string(c) == "MOS_AMB_PD_UNTIMED") continue;  // INFO, checked below
        INFO(c);
        CHECK_FALSE(has_code(v, c));
    }
    // The untimed P_D 1.8 W is (150-25)/70 on the TYPICAL R_th(j-a) -- the only R_th
    // TI prints -- so the INFO note names that condition.
    const Finding* f = find_code(v, "MOS_AMB_PD_UNTIMED");
    REQUIRE(f != nullptr);
    CHECK(f->severity == Severity::Ok);
    CHECK(f->message.find("matches (Tj-T_A)/R_th(j-a) of ambientRatings[1]") != std::string::npos);
    CHECK(v.valid);
}

// The case the field exists for: an I_D held at 105 C beside T_j(max) rows at the
// same T_A. Without matching on the effective Tj each of checks 1, 2 and 4 fires.
TEST_CASE("junctionTemperature: a 105 C I_D beside a Tj(max) I_D at the same T_A is no finding",
          "[mosfet][ambient][junction]") {
    json p = csd13302w();
    mos_el(p)["ambientRatings"] = json::parse(R"json([
        {"timeBase": "transient", "duration": 10,
         "points": [{"ambientTemperature": 25, "junctionTemperature": 105, "continuousDrainCurrent": 1.6},
                    {"ambientTemperature": 25, "continuousDrainCurrent": 2.6},
                    {"ambientTemperature": 70, "continuousDrainCurrent": 2.0}]},
        {"timeBase": "steadyState",
         "points": [{"ambientTemperature": 25, "continuousDrainCurrent": 2.0}]}])json");
    Verdict v = V.validate(p);
    CHECK_FALSE(has_code(v, "MOS_AMB_STEADY_VS_TRANSIENT"));  // steady 2.0 vs the 105 C 1.6
    CHECK_FALSE(has_code(v, "MOS_AMB_MONOTONE_TA"));          // 2.0 at 70 C vs the 105 C 1.6
    CHECK_FALSE(has_code(v, "MOS_AMB_DERATING_SHAPE"));       // 2.0/1.6 vs sqrt(80/125)
    CHECK(v.valid);
    // ... while the same rows with one junction condition still fire.
    mos_el(p)["ambientRatings"][0]["points"][0].erase("junctionTemperature");
    mos_el(p)["ambientRatings"][0]["points"][1]["continuousDrainCurrent"] = 1.7;
    Verdict w = V.validate(p);
    CHECK(has(w, "MOS_AMB_STEADY_VS_TRANSIENT", Severity::Impossible));
    CHECK(has(w, "MOS_AMB_MONOTONE_TA", Severity::Impossible));
}
TEST_CASE("junctionTemperature: rows at the same stated Tj are still compared",
          "[mosfet][ambient][junction]") {
    json p = csd13302w();
    amb(p, 0)["points"].push_back(
        {{"ambientTemperature", 70}, {"junctionTemperature", 105}, {"continuousDrainCurrent", 1.7}});
    CHECK(has(V.validate(p), "MOS_AMB_MONOTONE_TA", Severity::Impossible));
    amb(p, 0)["points"][1]["continuousDrainCurrent"] = 0.6;  // sqrt(35/80)*1.6 = 1.06
    Verdict v = V.validate(p);
    CHECK_FALSE(has_code(v, "MOS_AMB_MONOTONE_TA"));
    CHECK(has(v, "MOS_AMB_DERATING_SHAPE", Severity::Suspicious));
    amb(p, 0)["points"][1]["continuousDrainCurrent"] = 1.06;
    CHECK_FALSE(has_code(V.validate(p), "MOS_AMB_DERATING_SHAPE"));
}

// CHECK 3 with the point's own Tj: P_D = (Tj - T_A) / R_th(j-a),max.
namespace {
json csd_pd(double pd) {
    json p = csd13302w();
    mos_el(p)["ambientRatings"] = json::array();
    mos_el(p)["ambientRatings"].push_back(
        {{"timeBase", "steadyState"},
         {"thermalResistanceJunctionAmbient", {{"maximum", 70}}},
         {"points", {{{"ambientTemperature", 25}, {"junctionTemperature", 105},
                      {"continuousDrainCurrent", 1.6}, {"powerDissipation", pd}}}}});
    return p;
}
}  // namespace
TEST_CASE("MOS_AMB_PD_THERMAL: a point with its own Tj uses (Tj-T_A)/R_th",
          "[mosfet][ambient][junction]") {
    CHECK_FALSE(has_code(V.validate(csd_pd(80.0 / 70)), "MOS_AMB_PD_THERMAL"));  // 1.14 W
    CHECK(has(V.validate(csd_pd(1.8)), "MOS_AMB_PD_THERMAL", Severity::Suspicious));
}
TEST_CASE("MOS_AMB_PD_THERMAL: a point with its own Tj is checkable without Tj(max)",
          "[mosfet][ambient][junction]") {
    json p = csd_pd(1.8);
    mos_ds(p)["thermal"].erase("junctionTemperatureMax");
    Verdict v = V.validate(p);
    CHECK(has(v, "MOS_AMB_PD_THERMAL", Severity::Suspicious));
    CHECK_FALSE(skipped_has(v, "MOS_AMB_PD_THERMAL"));
    CHECK(skipped_has(v, "MOS_AMB_TJ_ABOVE_TJMAX"));
    // a point that needs Tj(max) still skips
    json q = si4896dy();
    mos_ds(q)["thermal"].erase("junctionTemperatureMax");
    CHECK(skipped_has(V.validate(q), "MOS_AMB_PD_THERMAL"));
}
TEST_CASE("MOS_AMB_PD_UNTIMED: an untimed P_D with its own Tj is matched on (Tj-T_A)/R_th",
          "[mosfet][ambient][junction]") {
    json p = csd13302w();
    jpoint(p)["powerDissipation"] = 80.0 / 70;  // (105-25)/70; T_j(max) gives 1.79
    amb(p, 1)["thermalResistanceJunctionAmbient"] = {{"maximum", 70}};
    Verdict v = V.validate(p);
    const Finding* f = nullptr;
    for (const auto& x : v.findings)
        if (x.code == "MOS_AMB_PD_UNTIMED" && x.message.rfind("ambientRatings[0]", 0) == 0) f = &x;
    REQUIRE(f != nullptr);
    CHECK(f->severity == Severity::Ok);
    CHECK(f->message.find("ambientRatings[1]") != std::string::npos);
}

// CHECK 8
TEST_CASE("MOS_AMB_TJ_NOT_ABOVE_TA: a junction at or below the ambient is impossible",
          "[mosfet][ambient][junction]") {
    for (double tj : {20.0, 25.0}) {
        json p = csd13302w();
        jpoint(p)["junctionTemperature"] = tj;
        INFO(tj);
        Verdict v = V.validate(p);
        CHECK(has(v, "MOS_AMB_TJ_NOT_ABOVE_TA", Severity::Impossible));
        CHECK_FALSE(v.valid);
    }
    json q = csd13302w();
    jpoint(q)["junctionTemperature"] = 25.5;
    CHECK_FALSE(has_code(V.validate(q), "MOS_AMB_TJ_NOT_ABOVE_TA"));
}
TEST_CASE("MOS_AMB_TJ_ABOVE_TJMAX: a junction above the part's own limit is impossible",
          "[mosfet][ambient][junction]") {
    json p = csd13302w();
    jpoint(p)["junctionTemperature"] = 175;
    Verdict v = V.validate(p);
    CHECK(has(v, "MOS_AMB_TJ_ABOVE_TJMAX", Severity::Impossible));
    CHECK_FALSE(v.valid);
    mos_ds(p)["thermal"].erase("junctionTemperatureMax");
    Verdict w = V.validate(p);
    CHECK_FALSE(has_code(w, "MOS_AMB_TJ_ABOVE_TJMAX"));
    CHECK(skipped_has(w, "MOS_AMB_TJ_ABOVE_TJMAX"));
}
TEST_CASE("MOS_AMB_TJ_AT_TJMAX: Tj equal to Tj(max) is only an INFO note",
          "[mosfet][ambient][junction]") {
    json p = csd13302w();
    jpoint(p)["junctionTemperature"] = 150;
    Verdict v = V.validate(p);
    const Finding* f = find_code(v, "MOS_AMB_TJ_AT_TJMAX");
    REQUIRE(f != nullptr);
    CHECK(f->severity == Severity::Ok);
    CHECK_FALSE(has_code(v, "MOS_AMB_TJ_ABOVE_TJMAX"));
    CHECK(v.valid);
    // stated T_j(max) is the same condition as an absent junctionTemperature
    amb(p, 0)["points"].push_back({{"ambientTemperature", 70}, {"continuousDrainCurrent", 1.7}});
    CHECK(has(V.validate(p), "MOS_AMB_MONOTONE_TA", Severity::Impossible));
}

// CHECK 7
namespace {
// Si4896DY as the live catalogue stores it today: the T_A = 25 C, 10 s figures in
// the case-referred fields, no ambientRatings.
json si4896dy_flattened() {
    json p = si4896dy();
    mos_el(p).erase("ambientRatings");
    mos_el(p)["continuousDrainCurrent"] = 9.5;
    mos_el(p)["powerDissipation"] = 3.1;
    mos_ds(p)["thermal"]["thermalResistanceJunctionAmbient"] = 40;
    return p;
}
}  // namespace
TEST_CASE("MOS_TA_IN_TC_FIELD: an SO-8 whose P_D is the R_th(j-a) figure is suspicious",
          "[mosfet][ambient]") {
    json p = si4896dy_flattened();
    Verdict v = V.validate(p);
    CHECK(has(v, "MOS_TA_IN_TC_FIELD", Severity::Suspicious));
    CHECK(v.valid);  // never blocking
}
TEST_CASE("MOS_TA_IN_TC_FIELD: with no case, the Vishay DY suffix names the SO-8",
          "[mosfet][ambient]") {
    json p = si4896dy_flattened();
    mos_ds(p)["part"].erase("case");
    p["semiconductor"]["mosfet"]["manufacturerInfo"]["name"] = "Vishay Siliconix";
    mos_ds(p)["part"]["partNumber"] = "Si4896DY";
    CHECK(has(V.validate(p), "MOS_TA_IN_TC_FIELD", Severity::Suspicious));
}
TEST_CASE("MOS_TA_IN_TC_FIELD: quiet on case-rated, exposed-pad, migrated and mismatched rows",
          "[mosfet][ambient]") {
    for (const char* pkg : {"TO-220AB", "PowerPAK SO-8", "DPAK"}) {
        json p = si4896dy_flattened();
        mos_ds(p)["part"]["case"] = pkg;
        INFO(pkg);
        CHECK_FALSE(has_code(V.validate(p), "MOS_TA_IN_TC_FIELD"));
    }
    json mismatch = si4896dy_flattened();
    mos_el(mismatch)["powerDissipation"] = 5.0;  // not 125/40
    CHECK_FALSE(has_code(V.validate(mismatch), "MOS_TA_IN_TC_FIELD"));
    json migrated = si4896dy_flattened();
    json pristine = si4896dy();
    mos_el(migrated)["ambientRatings"] = mos_el(pristine)["ambientRatings"];
    CHECK_FALSE(has_code(V.validate(migrated), "MOS_TA_IN_TC_FIELD"));
}

// D5
namespace {
json power_module(bool with_ambient) {
    json sw = {{"drainSourceVoltage", 1200}, {"continuousDrainCurrent", 300},
               {"onResistance", 0.0042}, {"gateThresholdVoltage", {{"nominal", 3.0}}}};
    if (with_ambient)
        sw["ambientRatings"] = json::parse(R"json([{"timeBase":"steadyState",
            "points":[{"ambientTemperature":25,"continuousDrainCurrent":12}]}])json");
    return {{"semiconductor",
             {{"module",
               {{"manufacturerInfo",
                 {{"name", "Example"}, {"reference", "MOD-TEST-1"},
                  {"datasheetInfo",
                   {{"part", {{"partNumber", "MOD-TEST-1"}, {"technology", "SiC"}}},
                    {"electrical", {{"topology", "halfBridge"},
                                    {"switchTechnology", "sicMosfet"},
                                    {"switch", sw}}}}}}}}}}}};
}
}  // namespace
TEST_CASE("MOD_SWITCH_AMBIENT_RATINGS: a power-module switch with ambientRatings is suspicious",
          "[module][ambient]") {
    Verdict v = V.validate(power_module(true));
    CHECK(has(v, "MOD_SWITCH_AMBIENT_RATINGS", Severity::Suspicious));
    CHECK(v.valid);
}
TEST_CASE("MOD_SWITCH_AMBIENT_RATINGS: a power-module switch without them is quiet",
          "[module][ambient]") {
    CHECK_FALSE(has_code(V.validate(power_module(false)), "MOD_SWITCH_AMBIENT_RATINGS"));
}

// ---------------------------------------------------------------------------
// Connector rule changes approved by Alf 2026-10-18 after
// staging/cleanup/connector_findings/REPORT.md. Each rule has a quiet case and a
// still-fires case; the quiet case is the one that fails when the rule is reverted.
// ---------------------------------------------------------------------------

// GEN_SPARSE: the connector voltage slot counts ANY published voltage rating.
// Sullins drawing C10909 prints a 1800 VAC DWV and no working voltage at all.
TEST_CASE("GEN_SPARSE: a connector with only a DWV has its voltage slot filled",
          "[connector][completeness]") {
    json p = good_connector();
    auto& e = p["connector"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
    e.erase("ratedVoltage");
    e["dielectricWithstandingVoltage"] = 1800.0;
    Verdict v = V.validate(p);
    CHECK(v.completeness == 1.0);
    CHECK_FALSE(has_code(v, "GEN_SPARSE"));
}

TEST_CASE("GEN_SPARSE: a connector with only an insulation path working voltage is filled",
          "[connector][completeness]") {
    json p = good_connector();
    auto& e = p["connector"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
    e.erase("ratedVoltage");
    e["insulationPaths"] = json::parse(
        R"json([{"from": "a", "to": "b", "ratedImpulseVoltage": 4000.0},
                {"from": "a", "to": "shell", "workingVoltage": 250.0}])json");
    Verdict v = V.validate(p);
    CHECK(v.completeness == 1.0);
    CHECK_FALSE(has_code(v, "GEN_SPARSE"));
}

TEST_CASE("GEN_SPARSE: a connector with no voltage rating of any kind still fires",
          "[connector][completeness]") {
    json p = good_connector();
    auto& e = p["connector"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
    e.erase("ratedVoltage");
    // An insulation path without a working voltage does not fill the slot.
    e["insulationPaths"] = json::parse(
        R"json([{"from": "a", "to": "b", "ratedImpulseVoltage": 4000.0}])json");
    Verdict v = V.validate(p);
    CHECK(v.completeness == 0.5);
    CHECK(has(v, "GEN_SPARSE", Severity::Suspicious));
}

// rf: impedance alone defines a coax interface (U.FL/X.FL publish no voltage).
TEST_CASE("GEN_SPARSE: an rf connector with impedance and no voltage is not sparse",
          "[connector][completeness]") {
    json p = good_connector();
    auto& d = p["connector"]["manufacturerInfo"]["datasheetInfo"];
    d["familyDetails"] = json::parse(R"json({"family": "rf", "characteristicImpedance": 50.0})json");
    d["electrical"].erase("ratedVoltage");
    d["electrical"].erase("ratedCurrentPerContact");
    Verdict v = V.validate(p);
    CHECK(v.completeness == 1.0);
    CHECK_FALSE(has_code(v, "GEN_SPARSE"));
}

TEST_CASE("GEN_SPARSE: an rf connector with a voltage but no impedance fires",
          "[connector][completeness]") {
    json p = good_connector();
    auto& d = p["connector"]["manufacturerInfo"]["datasheetInfo"];
    d["familyDetails"] = json::parse(R"json({"family": "rf"})json");
    d["electrical"].erase("ratedCurrentPerContact");
    Verdict v = V.validate(p);
    CHECK(v.completeness == 0.0);
    CHECK(has(v, "GEN_SPARSE", Severity::Suspicious));
}

// CONN_CONTACT_VOLTAGE: a {maximum}-only resistance is a guaranteed limit, so
// only the melting tier applies. Sullins: 3 A x 30 mOhm MAX on gold = 0.09 V,
// past gold's 0.08 V softening and far below its 0.43 V melting voltage.
TEST_CASE("CONN: a max-only contact resistance is not tested against softening",
          "[connector]") {
    json p = good_connector();
    auto& e = p["connector"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
    e["ratedCurrentPerContact"] = 3.0;
    e["contactResistance"] = json::parse(R"json({"maximum": 0.03})json");
    CHECK_FALSE(has_code(V.validate(p), "CONN_CONTACT_VOLTAGE"));
    // The same 30 mOhm stated as the contact's nominal resistance still softens.
    e["contactResistance"] = json::parse(R"json({"nominal": 0.03})json");
    Verdict v = V.validate(p);
    CHECK(has(v, "CONN_CONTACT_VOLTAGE", Severity::Suspicious));
}

TEST_CASE("CONN: a max-only contact resistance past the melting voltage still fires",
          "[connector]") {
    json p = good_connector();
    auto& e = p["connector"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
    e["ratedCurrentPerContact"] = 3.0;
    e["contactResistance"] = json::parse(R"json({"maximum": 0.15})json");  // 0.45 V >= gold 0.43
    Verdict v = V.validate(p);
    REQUIRE(has(v, "CONN_CONTACT_VOLTAGE", Severity::Suspicious));
    for (const auto& f : v.findings)
        if (f.code == "CONN_CONTACT_VOLTAGE") CHECK(f.threshold == Catch::Approx(0.43));
}

// CONN_CURRENT_DENSITY: the post side scales with pitch below 2.54 mm.
TEST_CASE("CONN: fine-pitch vendor ratings sit inside the pitch-scaled density limit",
          "[connector]") {
    json p = good_connector();
    auto& d = p["connector"]["manufacturerInfo"]["datasheetInfo"];
    // Hirose BM28: 0.35 mm pitch, 5 A on its power contacts.
    d["mechanical"]["pitch"] = 0.00035;
    d["electrical"]["ratedCurrentPerContact"] = 5.0;
    CHECK_FALSE(has_code(V.validate(p), "CONN_CURRENT_DENSITY"));
    // Samtec QSH: 0.5 mm pitch, 2 A per pin (older sheet).
    d["mechanical"]["pitch"] = 0.0005;
    d["electrical"]["ratedCurrentPerContact"] = 2.0;
    CHECK_FALSE(has_code(V.validate(p), "CONN_CURRENT_DENSITY"));
}

TEST_CASE("CONN: an absurd fine-pitch current density still fires", "[connector]") {
    json p = good_connector();
    auto& d = p["connector"]["manufacturerInfo"]["datasheetInfo"];
    d["mechanical"]["pitch"] = 0.00035;
    d["electrical"]["ratedCurrentPerContact"] = 9.0;  // limit at 0.35 mm is ~5.6 A
    Verdict v = V.validate(p);
    CHECK(has(v, "CONN_CURRENT_DENSITY", Severity::Suspicious));
    // pitch/4 is unchanged at and above 2.54 mm.
    CHECK(thr::conn_pin_side(0.00254) == Catch::Approx(0.25 * 0.00254));
    CHECK(thr::conn_pin_side(0.005) == Catch::Approx(0.25 * 0.005));
}

// CONN_CURRENT_RANGE: WAGO 285-1185 POWER CAGE CLAMP is a real 353 A terminal.
TEST_CASE("CONN: a 353 A power terminal is within the per-contact current range",
          "[connector]") {
    json p = good_connector();
    auto& d = p["connector"]["manufacturerInfo"]["datasheetInfo"];
    d["familyDetails"] = json::parse(R"json({"family": "terminalBlock"})json");
    d["mechanical"].erase("pitch");
    d["electrical"].erase("contactResistance");
    d["electrical"]["ratedCurrentPerContact"] = 353.0;
    d["electrical"]["ratedVoltage"] = 1000.0;
    CHECK_FALSE(has_code(V.validate(p), "CONN_CURRENT_RANGE"));
    d["electrical"]["ratedCurrentPerContact"] = 1600.0;
    CHECK(has(V.validate(p), "CONN_CURRENT_RANGE", Severity::Suspicious));
    d["electrical"]["ratedCurrentPerContact"] = 5000.0;
    CHECK(has(V.validate(p), "CONN_CURRENT_RANGE", Severity::Impossible));
}

// ---------------------------------------------------------------------------
// MAG_E_SERIES (Alf 2026-10-18): inductors only; an off-grid value is accepted
// when the part number spells it exactly or an evidence-1.0 provenance entry
// names the inductance.
namespace {
json mag_rec(const char* subtype, const char* ref, double L, json prov = json::array()) {
    json p;
    json& mi = p["magnetic"]["manufacturerInfo"];
    mi["name"] = "Example Magnetics";
    mi["reference"] = ref;
    json& ds = mi["datasheetInfo"];
    ds["electrical"] = json::array({{{"subtype", subtype}, {"inductance", {{"nominal", L}}}}});
    ds["provenance"] = std::move(prov);
    return p;
}
json prov_entry(const char* verification, const char* source, json fields) {
    json e = {{"source", source}, {"verification", verification}};
    if (!fields.is_null()) e["fields"] = std::move(fields);
    return json::array({e});
}
}  // namespace

TEST_CASE("MagESeries: transformers, chokes and coupled inductors are exempt",
          "[magnetics][mag_eseries]") {
    for (const char* sub : {"transformer", "commonModeChoke", "coupledInductor"})
        CHECK(!has_code(V.validate(mag_rec(sub, "XFMR-1", 4.37e-3)), "MAG_E_SERIES"));
    // The same off-grid, non-decoding, unsourced value on a plain inductor fires.
    CHECK(has(V.validate(mag_rec("inductor", "XFMR-1", 4.37e-3)), "MAG_E_SERIES",
              Severity::Suspicious));
}

TEST_CASE("MagESeries: the part number's own value code accepts its exact value",
          "[magnetics][mag_eseries]") {
    // R as decimal point in uH, and Coilcraft's three-digit nH code.
    CHECK(!has_code(V.validate(mag_rec("inductor", "CDRH5D28NP-5R3NC", 5.3e-6)), "MAG_E_SERIES"));
    CHECK(!has_code(V.validate(mag_rec("inductor", "XAL1580-452ME", 4.5e-6)), "MAG_E_SERIES"));
    CHECK(!has_code(V.validate(mag_rec("inductor", "4513TC-495XGLD", 4.9e-3)), "MAG_E_SERIES"));
    // EIA three-digit code in uH: -451 = 450 uH.
    CHECK(!has_code(V.validate(mag_rec("inductor", "PFC3125ER-451K", 450e-6)), "MAG_E_SERIES"));
}

TEST_CASE("MagESeries: near-but-not-exact codes and non-codes still fire",
          "[magnetics][mag_eseries]") {
    // Coded nominal 2.9 mH, stored 2.89 mH (a measured value beside it): not exact.
    CHECK(has(V.validate(mag_rec("inductor", "4308RV-295XGLD", 2.89e-3)), "MAG_E_SERIES",
              Severity::Suspicious));
    // 5R3 = 5.3 uH; 5.4 uH is not it.
    CHECK(has(V.validate(mag_rec("inductor", "CDRH5D28NP-5R3NC", 5.4e-6)), "MAG_E_SERIES",
              Severity::Suspicious));
    // A three-digit run glued to a letter, or at the start of the part number, is a
    // series number, not a value code: "453" would spell 45 uH (off-grid).
    CHECK(has(V.validate(mag_rec("inductor", "CDEP453NP", 45e-6)), "MAG_E_SERIES",
              Severity::Suspicious));
    CHECK(has(V.validate(mag_rec("inductor", "453-XY", 45e-6)), "MAG_E_SERIES",
              Severity::Suspicious));
    // ...while the same run behind a separator is one.
    CHECK(!has_code(V.validate(mag_rec("inductor", "CDEP-453NP", 45e-6)), "MAG_E_SERIES"));
}

TEST_CASE("MagESeries: evidence-1.0 provenance naming the inductance skips the check",
          "[magnetics][mag_eseries]") {
    const double L = 4.37e-3;
    for (const char* f : {"electrical.inductance", "electrical[].inductance", "electrical.0.inductance",
                          "datasheetInfo.electrical.0.inductance",
                          "manufacturerInfo.datasheetInfo.electrical.inductance",
                          "electrical.inductance.nominal", "electrical"}) {
        INFO(f);
        CHECK(!has_code(V.validate(mag_rec("inductor", "X-1", L,
                                           prov_entry("valuesReadFromSource", "manufacturerDatasheet",
                                                      json::array({f})))),
                        "MAG_E_SERIES"));
    }
    CHECK(!has_code(V.validate(mag_rec("inductor", "X-1", L,
                                       prov_entry("partNamed", "manufacturerDatabase",
                                                  json::array({"electrical.0.inductance"})))),
                    "MAG_E_SERIES"));
    // Not evidence 1.0, not the inductance, another op's index, or no field list: fires.
    const json nope[] = {
        prov_entry("seriesConfirmed", "manufacturerDatasheet", json::array({"electrical.inductance"})),
        prov_entry("sourceUnreachable", "manufacturerDatasheet", json::array({"electrical.inductance"})),
        prov_entry("valuesReadFromSource", "distributor", json::array({"electrical.inductance"})),
        prov_entry("valuesReadFromSource", "manufacturerDatasheet",
                   json::array({"electrical.inductance.tolerance", "electrical.leakageInductance"})),
        prov_entry("valuesReadFromSource", "manufacturerDatasheet", json::array({"electrical.1.inductance"})),
        prov_entry("valuesReadFromSource", "manufacturerDatasheet", nullptr),
    };
    for (const auto& pr : nope) {
        INFO(pr.dump());
        CHECK(has(V.validate(mag_rec("inductor", "X-1", L, pr)), "MAG_E_SERIES", Severity::Suspicious));
    }
}

// ---- 2026-12-05: MOS_VTH_WINDOW / MAG_DCR_GEOM / MAG_DCR_PER_H recalibration ----
// Real rows from the 2026-12-05 cleanup (staging/cleanup/q1205_semis/vth_check.json
// and q1205_magnetics/dcr_rows.jsonl), stored values verbatim. The vendor sheet
// line each MOSFET was checked against is quoted beside it.
namespace {
json mosfet_vth(const char* ref, const char* tech, const char* vth) {
    return json::parse(std::string(R"({"semiconductor":{"mosfet":{"manufacturerInfo":{"reference":")") +
                       ref + R"(","datasheetInfo":{"part":{"technology":")" + tech +
                       R"("},"electrical":{"gateThresholdVoltage":)" + vth + "}}}}}}");
}
json inductor(const char* ref, const char* el, const char* mech) {
    std::string s = std::string(R"({"magnetic":{"manufacturerInfo":{"reference":")") + ref +
                    R"(","datasheetInfo":{"electrical":[)" + el + "]";
    if (mech != nullptr) s += std::string(R"(,"mechanical":)") + mech;
    return json::parse(s + "}}}}");
}
}  // namespace

TEST_CASE("MOS_VTH_WINDOW: logic-level Si thresholds are inside the Si band",
          "[semiconductors][vth-band]") {
    // TI CSD13380F3: "VGS(th) ... IDS = 250 uA 0.55 0.85 1.30 V".
    CHECK_FALSE(has_code(V.validate(mosfet_vth("CSD13380F3", "Si",
        R"({"minimum":0.55,"nominal":0.85,"maximum":1.3})")), "MOS_VTH_WINDOW"));
    // AOS AON7423 (P-channel): "VGS(th) ... -0.2 -0.5 -0.9 V".
    CHECK_FALSE(has_code(V.validate(mosfet_vth("AON7423", "Si",
        R"({"minimum":-0.9,"nominal":-0.5,"maximum":-0.2})")), "MOS_VTH_WINDOW"));
    // YAGEO XP5N2K2EN1: "VGS(th) ... ID=1mA 0.25 - 0.9 V" (typical = mid-range 0.575 V).
    CHECK_FALSE(has_code(V.validate(mosfet_vth("XP5N2K2EN1", "Si",
        R"({"minimum":0.25,"maximum":0.9})")), "MOS_VTH_WINDOW"));
}

TEST_CASE("MOS_VTH_WINDOW: a high-threshold Si part is inside the Si band",
          "[semiconductors][vth-band]") {
    // ROHM R6004JNXC7G: "VGS(th) ... ID = 450uA 5.0 6.0 7.0 V".
    CHECK_FALSE(has_code(V.validate(mosfet_vth("R6004JNXC7G", "Si",
        R"({"minimum":5.0,"nominal":6.0,"maximum":7.0})")), "MOS_VTH_WINDOW"));
}

TEST_CASE("MOS_VTH_WINDOW: a lone maximum is compared with the LOW edge, never read as typical",
          "[semiconductors][vth-band]") {
    // Littelfuse IXFB30N120P stores only its 6.5 V maximum: the typical is below
    // 6.5 V, which says nothing against the band.
    CHECK_FALSE(has_code(V.validate(mosfet_vth("IXFB30N120P", "Si", R"({"maximum":6.5})")),
                         "MOS_VTH_WINDOW"));
    // A maximum under the band's low edge does prove the typical too low.
    CHECK(has(V.validate(mosfet_vth("X", "Si", R"({"maximum":0.1})")), "MOS_VTH_WINDOW",
              Severity::Suspicious));
}

TEST_CASE("MOS_VTH_WINDOW: a lone minimum is compared with the HIGH edge",
          "[semiconductors][vth-band]") {
    CHECK_FALSE(has_code(V.validate(mosfet_vth("X", "Si", R"({"minimum":0.3})")),
                         "MOS_VTH_WINDOW"));
    CHECK(has(V.validate(mosfet_vth("X", "Si", R"({"minimum":12})")), "MOS_VTH_WINDOW",
              Severity::Suspicious));
}

TEST_CASE("MOS_VTH_WINDOW: a lone negative bound is skipped and the skip recorded",
          "[semiconductors][vth-band]") {
    // P-channel min/max labels follow magnitude in some rows and signed value in
    // others, so a lone -0.05 V could bound either edge.
    Verdict v = V.validate(mosfet_vth("X", "Si", R"({"maximum":-0.05})"));
    CHECK_FALSE(has_code(v, "MOS_VTH_WINDOW"));
    CHECK(skipped_has(v, "MOS_VTH_WINDOW"));
}

TEST_CASE("MOS_VTH_WINDOW: a Si typical outside the physical band is still flagged",
          "[semiconductors][vth-band]") {
    // A 15 V drive level stored as the threshold.
    CHECK(has(V.validate(mosfet_vth("X", "Si", R"({"nominal":15})")), "MOS_VTH_WINDOW",
              Severity::Suspicious));
    // Below the 0.14 V subthreshold floor.
    CHECK(has(V.validate(mosfet_vth("X", "Si", R"({"nominal":0.05})")), "MOS_VTH_WINDOW",
              Severity::Suspicious));
}

TEST_CASE("MAG_DCR_GEOM: sub-uH RF chip inductors are judged at the 1000 edge",
          "[magnetics][dcr-geom]") {
    // Bel Fuse FCBA1-0402F-1N2K, 1.2 nH, 0.135 ohm max in a 0402: ratio 159.
    json p = inductor("FCBA1-0402F-1N2K",
        R"({"subtype":"inductor","inductance":{"nominal":1.2e-09,"minimum":1.08e-09,"maximum":1.32e-09},"dcResistance":{"maximum":0.135},"ratedCurrents":[0.64]})",
        R"({"length":{"nominal":0.00119},"width":{"nominal":0.0007},"height":{"nominal":0.00066}})");
    CHECK_FALSE(has_code(V.validate(p), "MAG_DCR_GEOM"));
}

TEST_CASE("MAG_DCR_GEOM: a sub-uH row 1000x off still fires", "[magnetics][dcr-geom]") {
    // Eaton MCL2012V1-R047-R: the part number spells 0.047 uH and the row stores
    // 4.7e-11 H; ratio 12,766.
    json p = inductor("MCL2012V1-R047-R",
        R"({"subtype":"inductor","inductance":{"nominal":4.7e-11},"dcResistance":{"nominal":0.15},"ratedCurrents":[0.35]})",
        R"({"length":{"nominal":0.002},"width":{"nominal":0.0012},"height":{"nominal":0.0009}})");
    CHECK(has(V.validate(p), "MAG_DCR_GEOM", Severity::Suspicious));
}

TEST_CASE("MAG_DCR_PER_H: a small ceramic-core chip whose size explains its DCR/L is clean",
          "[magnetics][dcr-per-h]") {
    // Coilcraft 0603HL-152XJRC: 1.5 uH, 4.1 ohm max (as printed), 1.8 x 1.19 x 0.94 mm.
    // DCR/L = 2.7e6 ohm/H; DCR s^2 / L = 8.9, well inside the power bound.
    json p = inductor("0603HL-152XJRC",
        R"({"subtype":"inductor","inductance":{"nominal":1.5e-06},"ratedCurrents":[0.15],"dcResistance":{"maximum":4.1}})",
        R"({"length":{"nominal":0.0018},"width":{"nominal":0.00119},"height":{"nominal":0.00094}})");
    Verdict v = V.validate(p);
    CHECK_FALSE(has_code(v, "MAG_DCR_PER_H"));
    CHECK_FALSE(has_code(v, "MAG_DCR_GEOM"));
}

TEST_CASE("MAG_DCR_PER_H: without a size the DCR/L tier still reports",
          "[magnetics][dcr-per-h]") {
    // Vishay IHLP5050EZER150MH1: 15 uH stored with 26 ohm (the series prints mohm),
    // no mechanical block.
    json p = inductor("IHLP5050EZER150MH1",
        R"({"subtype":"inductor","inductance":{"nominal":1.5e-05},"dcResistance":{"nominal":26.0}})",
        nullptr);
    CHECK(has(V.validate(p), "MAG_DCR_PER_H", Severity::Suspicious));
}

TEST_CASE("MAG_DCR_PER_H/GEOM: Abracon AIAP-0001 (60 ohm at 10 uH, width 0) stays flagged",
          "[magnetics][dcr-per-h]") {
    json p = inductor("AIAP-0001",
        R"({"subtype":"inductor","inductance":{"nominal":1e-05},"dcResistance":{"maximum":60.0},"ratedCurrents":[0.059],"saturationCurrentPeak":1.5,"selfResonantFrequency":360000.0})",
        R"({"length":{"nominal":0.0033},"width":{"nominal":0.0},"height":{"nominal":0.00914}})");
    Verdict v = V.validate(p);
    CHECK(has(v, "MAG_DCR_GEOM", Severity::Suspicious));
    CHECK(has(v, "MAG_DCR_PER_H", Severity::Suspicious));
    CHECK(has(v, "MAG_DIM_NONPOSITIVE", Severity::Suspicious));
}

// ---- 2026-12-07: body-diode V_SD, number or dimensionWithTolerance (SAS, Alf approved 2026-12-07) ----
// V_SD = V_S - V_D: positive on n-channel, negative on p-channel, object bounds in
// numeric order. Every printed end is checked (band, sign, order).
namespace {
json mosfet_vsd(const char* ref, const char* subtype, const char* vsd) {
    std::string part = subtype ? std::string(R"("part":{"technology":"Si","subType":")") + subtype + "\"}"
                               : std::string(R"("part":{"technology":"Si"})");
    return json::parse(std::string(R"({"semiconductor":{"mosfet":{"manufacturerInfo":{"reference":")") +
                       ref + R"(","datasheetInfo":{)" + part +
                       R"(,"electrical":{"bodyDiodeForwardVoltage":)" + vsd + "}}}}}}");
}
json mosfet_vsd_dies(const char* ref, const char* die0, const char* die1) {
    return json::parse(std::string(R"({"semiconductor":{"mosfet":{"manufacturerInfo":{"reference":")") +
                       ref + R"(","datasheetInfo":{"part":{"technology":"Si"},"dies":[)" + die0 + "," + die1 +
                       "]}}}}}");
}
bool any_vsd_code(const Verdict& v) {
    return has_code(v, "MOS_BODY_DIODE_VF") || has_code(v, "MOS_BODY_DIODE_VF_SIGN") ||
           has_code(v, "MOS_BODY_DIODE_VF_ORDER");
}
}  // namespace

TEST_CASE("MOS_BODY_DIODE_VF: sane n- and p-channel values in both forms are quiet",
          "[mosfet][body-diode]") {
    // Plain number (the typical), n-channel.
    CHECK_FALSE(any_vsd_code(V.validate(mosfet_vsd("N1", "nChannel", "0.85"))));
    // Infineon IRF8736 (SAS example 19): "VSD ... 1.0 V TJ = 25 C, IS = 14.4A, VGS = 0V", max only.
    CHECK_FALSE(any_vsd_code(V.validate(mosfet_vsd("IRF8736", "nChannel", R"({"maximum":1.0})"))));
    // AOS AO4407A (p-channel): "VSD ... IS = -1A, VGS = 0V  -0.7  -1  V" -> numeric order.
    CHECK_FALSE(any_vsd_code(V.validate(
        mosfet_vsd("AO4407A", "pChannel", R"({"nominal":-0.7,"minimum":-1.0})"))));
    // p-channel max-only, stored negated in numeric order.
    CHECK_FALSE(any_vsd_code(V.validate(mosfet_vsd("P1", "pChannel", R"({"minimum":-1.2})"))));
}

TEST_CASE("MOS_BODY_DIODE_VF: every printed end is band-checked, on both channels",
          "[mosfet][body-diode]") {
    // The old check read the nominal only: a 9 V maximum beside it went unseen.
    Verdict a = V.validate(mosfet_vsd("X1", "nChannel", R"({"nominal":0.85,"maximum":9.0})"));
    CHECK(has(a, "MOS_BODY_DIODE_VF", Severity::Impossible));
    CHECK_FALSE(a.valid);
    // The old check fired only on vf > 0: a p-channel -9 V was never checked.
    CHECK(has(V.validate(mosfet_vsd("X2", "pChannel", "-9.0")), "MOS_BODY_DIODE_VF",
              Severity::Impossible));
    // The band ends at 8 V (Alf approved 2026-12-07): Vishay IRF9620 prints a V_SD
    // maximum of -7.0 V and IRF9630 -6.5 V; real sheets are not impossible.
    CHECK_FALSE(any_vsd_code(V.validate(mosfet_vsd("IRF9620", "pChannel", R"({"minimum":-7.0})"))));
    CHECK_FALSE(any_vsd_code(V.validate(mosfet_vsd("IRF9630", "pChannel", R"({"minimum":-6.5})"))));
    // 0.05 V: no body diode conducts there.
    CHECK(has(V.validate(mosfet_vsd("X3", "nChannel", R"({"maximum":0.05})")), "MOS_BODY_DIODE_VF",
              Severity::Impossible));
}

TEST_CASE("MOS_BODY_DIODE_VF_SIGN: a value against its channel's sign is suspicious",
          "[mosfet][body-diode]") {
    // onsemi FQP27P06 (p-channel) is stored live as +0.85 (sheet not yet re-read).
    Verdict p = V.validate(mosfet_vsd("FQP27P06", "pChannel", "0.85"));
    CHECK(has(p, "MOS_BODY_DIODE_VF_SIGN", Severity::Suspicious));
    CHECK_FALSE(has(p, "MOS_BODY_DIODE_VF", Severity::Impossible));
    // Only the offending end: {nominal -0.8, maximum 1.0} on p-channel flags the maximum.
    Verdict pm = V.validate(mosfet_vsd("X4", "pChannel", R"({"nominal":-0.8,"maximum":1.0})"));
    CHECK(has(pm, "MOS_BODY_DIODE_VF_SIGN", Severity::Suspicious));
    CHECK(std::count_if(pm.findings.begin(), pm.findings.end(), [](const Finding& f) {
              return f.code == "MOS_BODY_DIODE_VF_SIGN";
          }) == 1);
    CHECK(has(V.validate(mosfet_vsd("X5", "nChannel", "-0.8")), "MOS_BODY_DIODE_VF_SIGN",
              Severity::Suspicious));
    // No subType: the sign cannot be judged, so it is skipped, not guessed.
    Verdict u = V.validate(mosfet_vsd("X6", nullptr, "-0.8"));
    CHECK_FALSE(has_code(u, "MOS_BODY_DIODE_VF_SIGN"));
    CHECK(skipped_has(u, "MOS_BODY_DIODE_VF_SIGN"));
    Verdict pb = V.validate(mosfet_vsd("X7", "powerBlock", "-0.8"));
    CHECK_FALSE(has_code(pb, "MOS_BODY_DIODE_VF_SIGN"));
    CHECK(skipped_has(pb, "MOS_BODY_DIODE_VF_SIGN"));
}

TEST_CASE("MOS_BODY_DIODE_VF_ORDER: bounds out of numeric order are impossible",
          "[mosfet][body-diode]") {
    CHECK(has(V.validate(mosfet_vsd("X8", "nChannel", R"({"nominal":1.2,"maximum":0.9})")),
              "MOS_BODY_DIODE_VF_ORDER", Severity::Impossible));
    CHECK(has(V.validate(mosfet_vsd("X9", "nChannel", R"({"minimum":1.0,"maximum":0.7})")),
              "MOS_BODY_DIODE_VF_ORDER", Severity::Impossible));
    // A p-channel row stored column-faithful ("typ -0.85, max -1.2" as maximum -1.2)
    // breaks numeric order.
    Verdict p = V.validate(mosfet_vsd("X10", "pChannel", R"({"nominal":-0.85,"maximum":-1.2})"));
    CHECK(has(p, "MOS_BODY_DIODE_VF_ORDER", Severity::Impossible));
    CHECK_FALSE(has_code(p, "MOS_BODY_DIODE_VF_SIGN"));
}

TEST_CASE("MOS_BODY_DIODE_VF: each die is checked against its own channel",
          "[mosfet][body-diode]") {
    // A complementary pair: the n-channel die positive, the p-channel die negative.
    CHECK_FALSE(any_vsd_code(V.validate(mosfet_vsd_dies("C1",
        R"({"subType":"nChannel","electrical":{"bodyDiodeForwardVoltage":0.8}})",
        R"({"subType":"pChannel","electrical":{"bodyDiodeForwardVoltage":{"nominal":-0.8,"minimum":-1.2}}})"))));
    // AOS AO4612 is stored live with +1.0 on its p-channel die.
    Verdict v = V.validate(mosfet_vsd_dies("AO4612",
        R"({"subType":"nChannel","electrical":{"bodyDiodeForwardVoltage":1.0}})",
        R"({"subType":"pChannel","electrical":{"bodyDiodeForwardVoltage":1.0}})"));
    CHECK(has(v, "MOS_BODY_DIODE_VF_SIGN", Severity::Suspicious));
    CHECK(std::count_if(v.findings.begin(), v.findings.end(), [](const Finding& f) {
              return f.code == "MOS_BODY_DIODE_VF_SIGN";
          }) == 1);
    // A die out of band is impossible too.
    CHECK(has(V.validate(mosfet_vsd_dies("C2",
        R"({"subType":"nChannel","electrical":{"bodyDiodeForwardVoltage":0.8}})",
        R"({"subType":"pChannel","electrical":{"bodyDiodeForwardVoltage":-9.0}})")),
              "MOS_BODY_DIODE_VF", Severity::Impossible));
}

// ---- BJT_VCESAT_RANGE scope (Alf, 2026-12-07) --------------------------------
// The 2 V SUSPICIOUS bound applies only when the VCE(sat) test current is below
// 4 A AND dcCurrentGain.minimum is below 400. A missing field leaves it applied.
namespace {
json bjt_vcesat(double vcesat, std::optional<double> ic_sat, std::optional<double> hfe_min) {
    json e = {{"collectorEmitterVoltage", 100.0}, {"collectorCurrent", 8.0},
              {"saturationVoltage", vcesat}};
    if (ic_sat) e["saturationVoltageIc"] = *ic_sat;
    if (hfe_min) e["dcCurrentGain"] = {{"minimum", *hfe_min}};
    return {{"semiconductor",
             {{"bjt", {{"manufacturerInfo",
                        {{"reference", "X"},
                         {"datasheetInfo", {{"part", {{"subType", "npn"}}},
                                            {"electrical", e}}}}}}}}}};
}
}  // namespace

TEST_CASE("BJT_VCESAT_RANGE: a Darlington at 2.5 V is quiet", "[bjt][vcesat-scope]") {
    // onsemi BD681G: hFE min 750, VCE(sat) 2.5 V at 1.5 A; here hFE min 1000.
    CHECK_FALSE(has_code(V.validate(bjt_vcesat(2.5, 1.5, 1000.0)), "BJT_VCESAT_RANGE"));
}

TEST_CASE("BJT_VCESAT_RANGE: 3 V at a 5 A test current is quiet", "[bjt][vcesat-scope]") {
    CHECK_FALSE(has_code(V.validate(bjt_vcesat(3.0, 5.0, 50.0)), "BJT_VCESAT_RANGE"));
    // PNP magnitudes: a -5 A test point is a 5 A test point.
    CHECK_FALSE(has_code(V.validate(bjt_vcesat(-3.0, -5.0, 50.0)), "BJT_VCESAT_RANGE"));
}

TEST_CASE("BJT_VCESAT_RANGE: 3 V at 1 A with hFE 50 is flagged", "[bjt][vcesat-scope]") {
    CHECK(has(V.validate(bjt_vcesat(3.0, 1.0, 50.0)), "BJT_VCESAT_RANGE", Severity::Suspicious));
    // Just under both limits still flags.
    CHECK(has(V.validate(bjt_vcesat(3.0, 3.99, 399.0)), "BJT_VCESAT_RANGE", Severity::Suspicious));
}

TEST_CASE("BJT_VCESAT_RANGE: a missing field keeps the bound applied", "[bjt][vcesat-scope]") {
    // Missing test current: flagged even for a Darlington hFE.
    CHECK(has(V.validate(bjt_vcesat(3.0, std::nullopt, 1000.0)), "BJT_VCESAT_RANGE",
              Severity::Suspicious));
    CHECK(has(V.validate(bjt_vcesat(3.0, std::nullopt, 50.0)), "BJT_VCESAT_RANGE",
              Severity::Suspicious));
    // Missing hFE minimum: flagged even at a 5 A test point (Central BU208 shape).
    CHECK(has(V.validate(bjt_vcesat(5.0, 4.5, std::nullopt)), "BJT_VCESAT_RANGE",
              Severity::Suspicious));
    // At or below 2 V nothing fires, whatever is missing.
    CHECK_FALSE(has_code(V.validate(bjt_vcesat(1.5, std::nullopt, std::nullopt)),
                         "BJT_VCESAT_RANGE"));
}


// --- FAS EMI line filters (filters.cpp) --------------------------------------
// The good records are two of the first 141 Murata rows, verbatim from
// staging/vendor_pull/w11_murata_r2/candidates.filters.ndjson (hand-checked
// against the rendered productdetail pages): NFE61HT102F2A9K carries a per-line
// capacitance, NFA18SL487V1A45L (a 4-line array) a cut-off frequency instead.
namespace {
json good_flt_nfe() {
    return json::parse(R"FLTJ({"filter": {"signalLineFilter": {"manufacturerInfo": {"name": "Murata", "reference": "NFE61HT102F2A9K", "status": "nrnd", "datasheetUrl": "https://www.murata.com/en-us/products/productdetail?partno=NFE61HT102F2A9K", "datasheetInfo": {"part": {"partNumber": "NFE61HT102F2A9K", "case": "6816/2706"}, "electrical": {"topology": "lc", "numberOfLines": 1, "ratedCurrent": 2.0, "ratedVoltageDC": 100.0, "insulationResistance": 1000000000.0, "capacitance": {"nominal": 1e-09, "minimum": 8e-10, "maximum": 1.8e-09}}, "mechanical": {"length": {"nominal": 0.0068, "minimum": 0.0063, "maximum": 0.0071}, "width": {"nominal": 0.0016, "minimum": 0.0013, "maximum": 0.0019}, "height": {"nominal": 0.0016, "minimum": 0.0013, "maximum": 0.0019}, "shapeType": "SMD", "weight": 6.2e-05}, "thermal": {"operatingTemperature": {"minimum": -55.0, "maximum": 125.0}}, "provenance": [{"source": "manufacturerParametric", "sourceName": "Murata product detail page (rendered)", "sourceUrl": "https://www.murata.com/en-us/products/productdetail?partno=NFE61HT102F2A9K", "retrievedDate": "2026-12-07", "fields": ["part.partNumber", "part.case", "electrical.topology", "electrical.numberOfLines", "electrical.ratedCurrent", "electrical.ratedVoltageDC", "electrical.insulationResistance", "electrical.capacitance", "mechanical", "thermal.operatingTemperature", "manufacturerInfo.status"], "verification": "valuesReadFromSource", "verificationDate": "2026-12-07", "verificationMethod": "Rendered (browser) productdetail page read; the page prints this exact orderable code in its packaging table; every value is the one the page prints for this part; topology lc is the page's category 'LC combined filters'."}]}}}}})FLTJ");
}
json good_flt_nfa() {
    return json::parse(R"FLTJ({"filter": {"signalLineFilter": {"manufacturerInfo": {"name": "Murata", "reference": "NFA18SL487V1A45L", "status": "nrnd", "datasheetUrl": "https://www.murata.com/en-us/products/productdetail?partno=NFA18SL487V1A45L", "datasheetInfo": {"part": {"partNumber": "NFA18SL487V1A45L", "case": "1608/0603"}, "electrical": {"topology": "lc", "numberOfLines": 4, "ratedCurrent": 0.1, "ratedVoltageDC": 10.0, "insulationResistance": 1000000000.0, "cutOffFrequency": 480000000.0}, "mechanical": {"length": {"nominal": 0.0016, "minimum": 0.0015, "maximum": 0.0017}, "width": {"nominal": 0.0008, "minimum": 0.0007, "maximum": 0.0009}, "height": {"nominal": 0.0005, "minimum": 0.0004, "maximum": 0.0006}, "shapeType": "SMD", "weight": 4e-06}, "thermal": {"operatingTemperature": {"minimum": -55.0, "maximum": 125.0}}, "provenance": [{"source": "manufacturerParametric", "sourceName": "Murata product detail page (rendered)", "sourceUrl": "https://www.murata.com/en-us/products/productdetail?partno=NFA18SL487V1A45L", "retrievedDate": "2026-12-07", "fields": ["part.partNumber", "part.case", "electrical.topology", "electrical.numberOfLines", "electrical.ratedCurrent", "electrical.ratedVoltageDC", "electrical.insulationResistance", "electrical.cutOffFrequency", "mechanical", "thermal.operatingTemperature", "manufacturerInfo.status"], "verification": "valuesReadFromSource", "verificationDate": "2026-12-07", "verificationMethod": "Rendered (browser) productdetail page read; the page prints this exact orderable code in its packaging table; every value is the one the page prints for this part; topology lc is the page's category 'LC combined filters'."}]}}}}})FLTJ");
}
json& flt_elec(json& p) {
    return p["filter"]["signalLineFilter"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
}
// A powerLineFilter built to the provisional FAS field set (no live row yet).
json good_flt_power() {
    return json::parse(R"FLTJ({"filter": {"powerLineFilter": {"manufacturerInfo": {
        "name": "Example", "reference": "PLF-TEST-10A",
        "datasheetInfo": {"part": {"partNumber": "PLF-TEST-10A"},
          "electrical": {"ratedVoltageAC": 250.0, "ratedVoltageDC": 300.0,
            "lineFrequency": {"minimum": 50.0, "maximum": 60.0},
            "ratedCurrents": [{"current": 10.0, "ambientTemperature": 40.0},
                              {"current": 8.5, "ambientTemperature": 50.0}]},
          "thermal": {"operatingTemperature": {"minimum": -25.0, "maximum": 85.0}}}}}}})FLTJ");
}
json& pwr_elec(json& p) {
    return p["filter"]["powerLineFilter"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
}
}  // namespace

TEST_CASE("filter: the Murata NFE / NFA rows and a power-line row carry no FLT finding",
          "[filter]") {
    for (const json& p : {good_flt_nfe(), good_flt_nfa(), good_flt_power()}) {
        const Verdict v = V.validate(p);
        CHECK(v.valid);
        for (const auto& f : v.findings) {
            INFO(f.code << ": " << f.message);
            CHECK(f.severity != Severity::Impossible);
            CHECK(f.code.rfind("FLT_", 0) != 0);
        }
        CHECK(v.completeness == Catch::Approx(1.0));
    }
}

TEST_CASE("filter: the dispatcher reaches the family checks, not a skip", "[filter]") {
    const Verdict v = V.validate(good_flt_nfe());
    CHECK(std::find(v.skipped.begin(), v.skipped.end(), "FLT_*") == v.skipped.end());
    json p = good_flt_nfe();
    flt_elec(p)["ratedCurrent"] = -2.0;
    const Verdict bad = V.validate(p);
    REQUIRE(has(bad, "FLT_POSITIVITY", Severity::Impossible));
    for (const auto& f : bad.findings)
        if (f.code == "FLT_POSITIVITY") {
            CHECK(f.component == "signalLineFilter");
            CHECK(f.reference == "NFE61HT102F2A9K");
        }
}

TEST_CASE("filter: family keys parse to the FilterFamily enum", "[filter]") {
    CHECK(filter_family(json::parse(R"({"signalLineFilter": {}})")) == FilterFamily::SignalLine);
    CHECK(filter_family(json::parse(R"({"powerLineFilter": {}})")) == FilterFamily::PowerLine);
    CHECK_FALSE(filter_family(json::object()).has_value());
    CHECK(std::string(to_string(FilterFamily::SignalLine)) == "signalLineFilter");
    CHECK(std::string(to_string(FilterFamily::PowerLine)) == "powerLineFilter");
}

TEST_CASE("filter: an unknown family key is malformed, not skipped", "[filter]") {
    json p = good_flt_nfe();
    p["filter"]["rfFilter"] = p["filter"]["signalLineFilter"];
    p["filter"].erase("signalLineFilter");
    CHECK_THROWS_AS(V.validate(p), MalformedField);
}

TEST_CASE("filter: two family keys in one filter object are malformed", "[filter]") {
    json p = good_flt_nfe();
    p["filter"]["powerLineFilter"] = good_flt_power()["filter"]["powerLineFilter"];
    CHECK_THROWS_AS(V.validate(p), MalformedField);
}

TEST_CASE("filter: an unknown topology value is malformed", "[filter]") {
    json p = good_flt_nfe();
    flt_elec(p)["topology"] = "butterworth";
    CHECK_THROWS_AS(V.validate(p), MalformedField);
}

TEST_CASE("filter: the empty pre-sourcing seed is skipped, never judged", "[filter]") {
    const Verdict v = V.validate(json::parse(R"({"filter": {}})"));
    CHECK(v.findings.empty());
    CHECK(std::find(v.skipped.begin(), v.skipped.end(), "filter:no-datasheetInfo") !=
          v.skipped.end());
}

TEST_CASE("filter: a record with a second discriminator fires GEN_MULTI_DISCRIMINATOR",
          "[filter]") {
    json p = good_flt_nfa();
    p["capacitor"] = json::object();
    CHECK(has(V.validate(p), "GEN_MULTI_DISCRIMINATOR", Severity::Impossible));
}

TEST_CASE("FLT_POSITIVITY: zero rated current, zero rated voltage, negative capacitance fire",
          "[filter]") {
    for (const char* key : {"ratedCurrent", "ratedVoltageDC"}) {
        json p = good_flt_nfe();
        flt_elec(p)[key] = 0.0;
        INFO(key);
        CHECK(has(V.validate(p), "FLT_POSITIVITY", Severity::Impossible));
    }
    json p = good_flt_nfe();
    flt_elec(p)["capacitance"]["minimum"] = -1e-10;
    CHECK(has(V.validate(p), "FLT_POSITIVITY", Severity::Impossible));
    json q = good_flt_nfa();
    flt_elec(q)["cutOffFrequency"] = 0.0;
    CHECK(has(V.validate(q), "FLT_POSITIVITY", Severity::Impossible));
    json w = good_flt_power();
    pwr_elec(w)["ratedCurrents"][1]["current"] = 0.0;
    CHECK(has(V.validate(w), "FLT_POSITIVITY", Severity::Impossible));
}
TEST_CASE("FLT_POSITIVITY: the real rows stay quiet", "[filter]") {
    for (const json& p : {good_flt_nfe(), good_flt_nfa(), good_flt_power()})
        CHECK_FALSE(has_code(V.validate(p), "FLT_POSITIVITY"));
}

TEST_CASE("FLT_CAPACITANCE_RANGE: 1 nF written as 1000 F is impossible, 47 uF quiet, "
          "0.5 pF suspicious", "[filter]") {
    json p = good_flt_nfe();
    flt_elec(p)["capacitance"] = {{"nominal", 1000.0}};
    CHECK(has(V.validate(p), "FLT_CAPACITANCE_RANGE", Severity::Impossible));
    json q = good_flt_nfe();
    flt_elec(q)["capacitance"] = {{"nominal", 4.7e-5}};
    CHECK_FALSE(has_code(V.validate(q), "FLT_CAPACITANCE_RANGE"));
    json r = good_flt_nfe();
    flt_elec(r)["capacitance"] = {{"nominal", 5e-13}};
    CHECK(has(V.validate(r), "FLT_CAPACITANCE_RANGE", Severity::Suspicious));
    CHECK_FALSE(has(V.validate(r), "FLT_CAPACITANCE_RANGE", Severity::Impossible));
    CHECK_FALSE(has_code(V.validate(good_flt_nfe()), "FLT_CAPACITANCE_RANGE"));
}

TEST_CASE("FLT_TOLERANCE_ORDER: capacitance minimum above maximum, or nominal outside, fires",
          "[filter]") {
    json p = good_flt_nfe();
    flt_elec(p)["capacitance"] = {{"nominal", 1e-9}, {"minimum", 1.8e-9}, {"maximum", 8e-10}};
    CHECK(has(V.validate(p), "FLT_TOLERANCE_ORDER", Severity::Impossible));
    json q = good_flt_nfe();
    flt_elec(q)["capacitance"] = {{"nominal", 2e-9}, {"minimum", 8e-10}, {"maximum", 1.8e-9}};
    CHECK(has(V.validate(q), "FLT_TOLERANCE_ORDER", Severity::Impossible));
    // Murata's +80 % / -20 % asymmetric band is ordered and stays quiet.
    CHECK_FALSE(has_code(V.validate(good_flt_nfe()), "FLT_TOLERANCE_ORDER"));
}

TEST_CASE("FLT_RATED_CURRENT: 2 kA on a signal-line part is impossible, 60 A suspicious",
          "[filter]") {
    json p = good_flt_nfe();
    flt_elec(p)["ratedCurrent"] = 2000.0;
    CHECK(has(V.validate(p), "FLT_RATED_CURRENT", Severity::Impossible));
    json q = good_flt_nfe();
    flt_elec(q)["ratedCurrent"] = 60.0;
    CHECK(has(V.validate(q), "FLT_RATED_CURRENT", Severity::Suspicious));
    json w = good_flt_power();
    pwr_elec(w)["ratedCurrents"][0]["current"] = 2e4;
    CHECK(has(V.validate(w), "FLT_RATED_CURRENT", Severity::Impossible));
    for (const json& g : {good_flt_nfe(), good_flt_nfa(), good_flt_power()})
        CHECK_FALSE(has_code(V.validate(g), "FLT_RATED_CURRENT"));
}

TEST_CASE("FLT_RATED_VOLTAGE: 100 V written in mV is impossible, 5 kV DC suspicious",
          "[filter]") {
    json p = good_flt_nfe();
    flt_elec(p)["ratedVoltageDC"] = 1e5 + 1.0;
    CHECK(has(V.validate(p), "FLT_RATED_VOLTAGE", Severity::Impossible));
    json q = good_flt_nfe();
    flt_elec(q)["ratedVoltageDC"] = 5000.0;
    CHECK(has(V.validate(q), "FLT_RATED_VOLTAGE", Severity::Suspicious));
    json w = good_flt_power();
    pwr_elec(w)["ratedVoltageAC"] = 250000.0;
    CHECK(has(V.validate(w), "FLT_RATED_VOLTAGE", Severity::Impossible));
    for (const json& g : {good_flt_nfe(), good_flt_nfa(), good_flt_power()})
        CHECK_FALSE(has_code(V.validate(g), "FLT_RATED_VOLTAGE"));
}

TEST_CASE("FLT_CUTOFF_RANGE: 480 MHz quiet, 4.8e14 Hz impossible, 5 kHz suspicious",
          "[filter]") {
    CHECK_FALSE(has_code(V.validate(good_flt_nfa()), "FLT_CUTOFF_RANGE"));
    json p = good_flt_nfa();
    flt_elec(p)["cutOffFrequency"] = 4.8e14;
    CHECK(has(V.validate(p), "FLT_CUTOFF_RANGE", Severity::Impossible));
    json q = good_flt_nfa();
    flt_elec(q)["cutOffFrequency"] = 5e3;
    CHECK(has(V.validate(q), "FLT_CUTOFF_RANGE", Severity::Suspicious));
}

TEST_CASE("FLT_INSULATION_RESISTANCE: 1 GOhm quiet, 10 kOhm suspicious, 1e18 impossible",
          "[filter]") {
    CHECK_FALSE(has_code(V.validate(good_flt_nfe()), "FLT_INSULATION_RESISTANCE"));
    json p = good_flt_nfe();
    flt_elec(p)["insulationResistance"] = 1e4;
    CHECK(has(V.validate(p), "FLT_INSULATION_RESISTANCE", Severity::Suspicious));
    json q = good_flt_nfe();
    flt_elec(q)["insulationResistance"] = 1e18;
    CHECK(has(V.validate(q), "FLT_INSULATION_RESISTANCE", Severity::Impossible));
}

TEST_CASE("FLT_DC_RESISTANCE: 50 mOhm quiet, 5 kOhm suspicious", "[filter]") {
    json p = good_flt_nfe();
    flt_elec(p)["dcResistance"] = {{"maximum", 0.05}};
    CHECK_FALSE(has_code(V.validate(p), "FLT_DC_RESISTANCE"));
    flt_elec(p)["dcResistance"] = {{"maximum", 5000.0}};
    CHECK(has(V.validate(p), "FLT_DC_RESISTANCE", Severity::Suspicious));
}

TEST_CASE("FLT_LINES: zero lines impossible, a one-line 'array' suspicious", "[filter]") {
    json p = good_flt_nfa();
    flt_elec(p)["numberOfLines"] = 0;
    CHECK(has(V.validate(p), "FLT_LINES", Severity::Impossible));
    json q = good_flt_nfe();
    flt_elec(q)["topology"] = "array";
    CHECK(has(V.validate(q), "FLT_LINES", Severity::Suspicious));
    json r = good_flt_nfa();
    flt_elec(r)["topology"] = "array";  // 4 lines: a real array
    CHECK_FALSE(has_code(V.validate(r), "FLT_LINES"));
    CHECK_FALSE(has_code(V.validate(good_flt_nfe()), "FLT_LINES"));
}

TEST_CASE("filter: operating temperature minimum above maximum fires GEN_TEMP_ORDER",
          "[filter]") {
    json p = good_flt_nfe();
    p["filter"]["signalLineFilter"]["manufacturerInfo"]["datasheetInfo"]["thermal"]
     ["operatingTemperature"] = {{"minimum", 125.0}, {"maximum", -55.0}};
    CHECK(has(V.validate(p), "GEN_TEMP_ORDER", Severity::Impossible));
    CHECK_FALSE(has_code(V.validate(good_flt_nfe()), "GEN_TEMP_ORDER"));
}

TEST_CASE("FLT_TOLERANCE_ORDER: a power-line line-frequency band minimum above maximum fires",
          "[filter]") {
    json w = good_flt_power();
    pwr_elec(w)["lineFrequency"] = {{"minimum", 60.0}, {"maximum", 50.0}};
    CHECK(has(V.validate(w), "FLT_TOLERANCE_ORDER", Severity::Impossible));
    CHECK_FALSE(has_code(V.validate(good_flt_power()), "FLT_TOLERANCE_ORDER"));
}

TEST_CASE("filter: a signal-line row carrying only its current rating is sparse", "[filter]") {
    json p = good_flt_nfa();
    flt_elec(p) = {{"topology", "lc"}, {"numberOfLines", 4}, {"ratedCurrent", 0.1}};
    const Verdict v = V.validate(p);
    CHECK(v.completeness == Catch::Approx(1.0 / 3.0));
    CHECK(has(v, "GEN_SPARSE", Severity::Suspicious));
}


// ============================================================================
// SAS LEDs (leds.cpp): {"semiconductor": {"led": ...}}, checks per emitter.
// ============================================================================
namespace {
json good_led_ir() {  // SAS examples/17_led_ir_vsmb10941x01.json, verbatim, PEAS-wrapped
    return json::parse(R"json({"semiconductor":{"led":{"manufacturerInfo":{"name":"Vishay","reference":"VSMB10941X01","datasheetUrl":"https://www.vishay.com/docs/84415/vsmb10941x01.pdf","datasheetInfo":{"part":{"partNumber":"VSMB10941X01","emission":"infrared","dieMaterial":"AlGaAs","lens":"waterClear","qualification":"AEC-Q101","description":"High Speed Infrared Emitting Diode, 940 nm, GaAlAs, MQW, side view"},"emitters":[{"electrical":{"forwardVoltage":{"minimum":1.0,"nominal":1.2,"maximum":1.5},"forwardVoltageCurrent":0.02,"forwardCurrentMax":0.1,"peakForwardCurrent":0.2,"peakForwardCurrentDuty":0.5,"peakForwardCurrentPulseWidth":0.0001,"surgeForwardCurrent":1.0,"surgeForwardCurrentDuration":0.0001,"reverseVoltageMax":5,"reverseCurrent":5e-06,"reverseCurrentVoltage":5,"powerDissipationMax":0.16,"junctionCapacitance":6e-11,"riseTime":1.5e-08,"fallTime":1.5e-08},"optical":{"testCurrent":0.02,"radiantIntensity":{"minimum":0.0005,"nominal":0.001,"maximum":0.0015},"peakWavelength":{"minimum":9.2e-07,"nominal":9.4e-07,"maximum":9.6e-07},"spectralBandwidth":2.5e-08,"halfIntensityAngleHorizontal":77.5,"halfIntensityAngleVertical":72.5}}],"thermal":{"junctionTemperatureMax":105,"operatingTemperature":{"minimum":-55,"maximum":100},"thermalResistanceJunctionAmbient":450}}}}}})json");
}
json good_led_red() {  // OSRAM LH CP7P-2T3T-1 (OSLON SSL 80 hyper red), the first leds.ndjson candidate, verbatim
    return json::parse(R"json({"semiconductor": {"led": {"manufacturerInfo": {"name": "OSRAM", "reference": "LH CP7P-2T3T-1", "status": "obsolete", "orderCode": "Q65111A2061", "datasheetUrl": "https://look.ams-osram.com/m/34c58253fd3d6d19/original/LH-CP7P.pdf", "family": "OSLON SSL 80", "datasheetInfo": {"part": {"partNumber": "LH CP7P-2T3T-1", "series": "OSLON SSL 80", "emission": "visible", "description": "Hyper red 660 nm 1 W class LED, SMT ceramic package with silicone lens, radiant power group 2T/3T, wavelength group 1", "photobiologicalRiskGroup": "riskGroup2", "esdWithstandVoltage": 8000}, "emitters": [{"electrical": {"forwardVoltage": {"minimum": 1.8, "nominal": 2.1, "maximum": 2.6}, "forwardVoltageCurrent": 0.35, "forwardCurrentMax": 1.0}, "optical": {"testCurrent": 0.35, "peakWavelength": {"nominal": 6.6e-07}, "dominantWavelength": {"minimum": 6.46e-07, "maximum": 6.660000000000001e-07}, "centroidWavelength": {"minimum": 6.46e-07, "nominal": 6.57e-07, "maximum": 6.660000000000001e-07}, "spectralBandwidth": 2.5000000000000002e-08, "radiantFlux": {"minimum": 0.315, "nominal": 0.365, "maximum": 0.4}, "halfIntensityAngle": 40, "wallPlugEfficiency": 0.5, "bins": [{"quantity": "radiantFlux", "code": "2T", "minimum": 0.315, "maximum": 0.355}, {"quantity": "radiantFlux", "code": "3T", "minimum": 0.355, "maximum": 0.4}, {"quantity": "dominantWavelength", "code": "1", "minimum": 6.46e-07, "maximum": 6.660000000000001e-07}]}}], "thermal": {"thermalResistanceJunctionSolderPoint": 10.8, "junctionTemperatureMax": 135, "operatingTemperature": {"minimum": -40, "maximum": 120}, "storageTemperature": {"minimum": -40, "maximum": 120}}, "mechanical": {"weight": 2.5e-05}, "provenance": [{"source": "manufacturerDatasheet", "sourceName": "ams-OSRAM datasheet LH CP7P (OSLON SSL 80) Version 1.4, 2015-12-18", "sourceUrl": "https://look.ams-osram.com/m/34c58253fd3d6d19/original/LH-CP7P.pdf", "retrievedDate": "2026-12-09", "verification": "partNamed", "verificationDate": "2026-12-09", "fields": ["part.partNumber", "part.series", "part.emission", "part.photobiologicalRiskGroup", "part.esdWithstandVoltage", "emitters", "thermal", "mechanical.weight"]}, {"source": "manufacturerParametric", "sourceName": "ams-OSRAM product page OSLON SSL 80, LH CP7P", "sourceUrl": "https://ams-osram.com/products/leds/color-leds/osram-oslon-ssl-80-lh-cp7p", "retrievedDate": "2026-12-09", "verification": "partNamed", "verificationDate": "2026-12-09", "fields": ["manufacturerInfo.status", "manufacturerInfo.orderCode"]}]}}}}})json");
}
json& led_ds(json& p) { return sas_ds(p, "led"); }
json& led_el(json& p) { return led_ds(p)["emitters"][0]["electrical"]; }
json& led_op(json& p) { return led_ds(p)["emitters"][0]["optical"]; }
}  // namespace

TEST_CASE("led: the two datasheet rows carry no IMPOSSIBLE finding", "[led]") {
    for (const json& p : {good_led_ir(), good_led_red()}) {
        const Verdict v = V.validate(p);
        CHECK(v.valid);
        for (const auto& f : v.findings) {
            INFO(f.code << ": " << f.message);
            CHECK(f.severity != Severity::Impossible);
            CHECK(f.code.rfind("LED_", 0) != 0);  // and no LED finding of any severity
        }
    }
}

TEST_CASE("led: the empty pre-sourcing seed is skipped, not judged", "[led]") {
    const Verdict v = V.validate(json::parse(R"json({"semiconductor":{"led":{}}})json"));
    CHECK(v.valid);
    CHECK(std::find(v.skipped.begin(), v.skipped.end(), "led:no-datasheetInfo") != v.skipped.end());
}

TEST_CASE("led: a datasheetInfo without emitters[] is malformed, not skipped", "[led]") {
    json p = good_led_red();
    led_ds(p).erase("emitters");
    CHECK_THROWS_AS(V.validate(p), MalformedField);
}
TEST_CASE("led: an empty emitters[] is malformed", "[led]") {
    json p = good_led_red();
    led_ds(p)["emitters"] = json::array();
    CHECK_THROWS_AS(V.validate(p), MalformedField);
}
TEST_CASE("led: an emitters entry that is not an object is malformed", "[led]") {
    json p = good_led_red();
    led_ds(p)["emitters"] = json::array({2.1});
    CHECK_THROWS_AS(V.validate(p), MalformedField);
}
TEST_CASE("led: an emission class outside the SAS enum is malformed", "[led]") {
    json p = good_led_red();
    led_ds(p)["part"]["emission"] = "red";
    CHECK_THROWS_AS(V.validate(p), MalformedField);
}

TEST_CASE("LED_BAND_ORDER: a forward-voltage minimum above its maximum fires", "[led]") {
    json p = good_led_red();
    led_el(p)["forwardVoltage"] = {{"minimum", 2.6}, {"maximum", 1.8}};
    CHECK(has(V.validate(p), "LED_BAND_ORDER", Severity::Impossible));
}
TEST_CASE("LED_BAND_ORDER: a typical radiant flux above its maximum fires", "[led]") {
    json p = good_led_red();
    led_op(p)["radiantFlux"]["nominal"] = 0.45;  // band 0.315 .. 0.4 W
    CHECK(has(V.validate(p), "LED_BAND_ORDER", Severity::Impossible));
}

TEST_CASE("LED_BIN_ORDER: a bin whose lower limit exceeds its upper limit fires", "[led]") {
    json p = good_led_red();
    led_op(p)["bins"][0]["minimum"] = 0.36;  // 2T bin 0.315 .. 0.355 W
    CHECK(has(V.validate(p), "LED_BIN_ORDER", Severity::Impossible));
}

TEST_CASE("LED_POSITIVITY: a zero continuous current rating fires", "[led]") {
    json p = good_led_ir();
    led_el(p)["forwardCurrentMax"] = 0;
    CHECK(has(V.validate(p), "LED_POSITIVITY", Severity::Impossible));
}
TEST_CASE("LED_POSITIVITY: a negative forward voltage fires", "[led]") {
    json p = good_led_ir();
    led_el(p)["forwardVoltage"] = {{"nominal", -1.2}};
    CHECK(has(V.validate(p), "LED_POSITIVITY", Severity::Impossible));
}

TEST_CASE("LED_WAVELENGTH_RANGE: a peak wavelength stored in nm fires", "[led]") {
    json p = good_led_ir();
    led_op(p)["peakWavelength"] = {{"minimum", 920}, {"nominal", 940}, {"maximum", 960}};
    CHECK(has(V.validate(p), "LED_WAVELENGTH_RANGE", Severity::Impossible));
}

TEST_CASE("LED_EMISSION_CLASS: an infrared emitter peaking at 660 nm fires", "[led]") {
    json p = good_led_ir();
    led_op(p)["peakWavelength"] = {{"nominal", 6.6e-7}};
    CHECK(has(V.validate(p), "LED_EMISSION_CLASS", Severity::Impossible));
}
TEST_CASE("LED_EMISSION_CLASS: a visible emitter peaking at 940 nm fires", "[led]") {
    json p = good_led_red();
    led_op(p)["peakWavelength"] = {{"nominal", 9.4e-7}};
    CHECK(has(V.validate(p), "LED_EMISSION_CLASS", Severity::Impossible));
}
TEST_CASE("LED_EMISSION_CLASS: an ultraviolet emitter peaking at 465 nm fires", "[led]") {
    json p = good_led_red();
    led_ds(p)["part"]["emission"] = "ultraviolet";
    led_op(p) = {{"peakWavelength", {{"nominal", 4.65e-7}}}};
    CHECK(has(V.validate(p), "LED_EMISSION_CLASS", Severity::Impossible));
}
TEST_CASE("LED_EMISSION_CLASS: a 405 nm violet die sold as ultraviolet stays quiet", "[led]") {
    json p = good_led_red();
    led_ds(p)["part"]["emission"] = "ultraviolet";
    led_op(p) = {{"peakWavelength", {{"nominal", 4.05e-7}}}};
    led_el(p)["forwardVoltage"] = {{"nominal", 3.3}};
    CHECK_FALSE(has_code(V.validate(p), "LED_EMISSION_CLASS"));
}

TEST_CASE("LED_VF_PHOTON_ENERGY: a 1.2 V forward voltage on a 660 nm red die fires", "[led]") {
    json p = good_led_red();  // longest printed wavelength 666 nm: hc/(q lambda) = 1.86 V
    led_el(p)["forwardVoltage"] = {{"minimum", 1.0}, {"nominal", 1.1}, {"maximum", 1.2}};
    CHECK(has(V.validate(p), "LED_VF_PHOTON_ENERGY", Severity::Impossible));
}
TEST_CASE("LED_VF_PHOTON_ENERGY: a forward voltage stored in kV fires", "[led]") {
    json p = good_led_ir();
    led_el(p)["forwardVoltage"] = {{"nominal", 1.2e-3}};
    CHECK(has(V.validate(p), "LED_VF_PHOTON_ENERGY", Severity::Impossible));
}
TEST_CASE("LED_VF_PHOTON_ENERGY: GaAs 940 nm at 1.0 .. 1.5 V stays quiet", "[led]") {
    CHECK_FALSE(has_code(V.validate(good_led_ir()), "LED_VF_PHOTON_ENERGY"));
}

TEST_CASE("LED_TEST_CURRENT: an optical test current above the surge rating fires", "[led]") {
    json p = good_led_ir();  // I_F 0.1 A, I_FM 0.2 A, I_FSM 1 A
    led_op(p)["testCurrent"] = 20;  // 20 mA stored as 20 A
    CHECK(has(V.validate(p), "LED_TEST_CURRENT", Severity::Impossible));
}
TEST_CASE("LED_TEST_CURRENT: a pulsed V_F point above I_F but within I_FSM stays quiet", "[led]") {
    json p = good_led_ir();
    led_el(p)["forwardVoltageCurrent"] = 1.0;  // Vishay's 'IF = 1 A, tp = 100 us' row
    CHECK_FALSE(has_code(V.validate(p), "LED_TEST_CURRENT"));
}

TEST_CASE("LED_CURRENT_RATING_ORDER: a surge rating below the continuous rating fires", "[led]") {
    json p = good_led_ir();
    led_el(p)["surgeForwardCurrent"] = 0.05;  // I_F 0.1 A
    CHECK(has(V.validate(p), "LED_CURRENT_RATING_ORDER", Severity::Impossible));
}
TEST_CASE("LED_CURRENT_RATING_ORDER: a pulsed rating below the continuous rating is suspicious",
          "[led]") {
    json p = good_led_ir();
    led_el(p)["peakForwardCurrent"] = 0.05;
    const Verdict v = V.validate(p);
    CHECK(has(v, "LED_CURRENT_RATING_ORDER", Severity::Suspicious));
    CHECK_FALSE(has(v, "LED_CURRENT_RATING_ORDER", Severity::Impossible));
}

TEST_CASE("LED_OPTICAL_POWER_EXCEEDS_INPUT: radiant flux above V_F * I fires", "[led]") {
    json p = good_led_red();  // input at most 2.6 V * 0.35 A = 0.91 W
    led_op(p)["radiantFlux"] = {{"minimum", 1.0}, {"maximum", 1.2}};
    led_op(p).erase("bins");
    CHECK(has(V.validate(p), "LED_OPTICAL_POWER_EXCEEDS_INPUT", Severity::Impossible));
}
TEST_CASE("LED_OPTICAL_POWER_EXCEEDS_INPUT: a wall-plug efficiency above 1 fires", "[led]") {
    json p = good_led_red();
    led_op(p)["wallPlugEfficiency"] = 50;  // 50 % stored as a percentage
    CHECK(has(V.validate(p), "LED_OPTICAL_POWER_EXCEEDS_INPUT", Severity::Impossible));
}
TEST_CASE("LED_OPTICAL_POWER_EXCEEDS_INPUT: skipped when V_F was stated below the test current",
          "[led]") {
    json p = good_led_red();
    led_el(p)["forwardVoltageCurrent"] = 0.1;  // V_F at 0.1 A cannot bound the input at 0.35 A
    led_op(p)["radiantFlux"] = {{"minimum", 1.0}, {"maximum", 1.2}};
    led_op(p).erase("bins");
    const Verdict v = V.validate(p);
    CHECK_FALSE(has_code(v, "LED_OPTICAL_POWER_EXCEEDS_INPUT"));
    CHECK(std::find(v.skipped.begin(), v.skipped.end(), "LED_OPTICAL_POWER_EXCEEDS_INPUT") !=
          v.skipped.end());
}

TEST_CASE("LED_EFFICACY_LIMIT: luminous flux above 683 lm per electrical watt fires", "[led]") {
    json p = good_led_red();  // 683 lm/W * 0.91 W = 622 lm
    led_op(p)["luminousFlux"] = {{"minimum", 700.0}, {"nominal", 750.0}};
    CHECK(has(V.validate(p), "LED_EFFICACY_LIMIT", Severity::Impossible));
}
TEST_CASE("LED_EFFICACY_LIMIT: 100 lm at 0.91 W stays quiet", "[led]") {
    json p = good_led_red();
    led_op(p)["luminousFlux"] = {{"nominal", 100.0}};
    CHECK_FALSE(has_code(V.validate(p), "LED_EFFICACY_LIMIT"));
}

// ---- Leakage inductance: MAG_LLK_NONPOSITIVE / MAG_LLK_GE_L / MAG_LLK_RATIO ----------
// Approved by Alf 2026-12-21. One electrical entry of the given subtype with an
// inductance L and a leakage inductance Llk (each a dimensionWithTolerance, or omitted
// when the argument is null).
namespace {
json llk_part(const char* subtype, const json& L, const json& llk) {
    json e = {{"subtype", subtype}};
    if (!L.is_null()) e["inductance"] = L;
    if (!llk.is_null()) e["leakageInductance"] = llk;
    json p = {{"magnetic", {{"manufacturerInfo", {{"name", "Test"}, {"reference", "LLK-TEST"},
              {"datasheetInfo", {{"electrical", json::array({e})}}}}}}}};
    return p;
}
json nom(double v) { return {{"nominal", v}}; }
}  // namespace

TEST_CASE("MAG_LLK_NONPOSITIVE: zero or negative leakage is impossible, any subtype",
          "[magnetics][llk]") {
    for (const char* st : {"transformer", "commonModeChoke", "coupledInductor", "inductor"}) {
        CAPTURE(st);
        CHECK(has(V.validate(llk_part(st, nom(1e-3), nom(0.0))), "MAG_LLK_NONPOSITIVE",
                  Severity::Impossible));
        CHECK(has(V.validate(llk_part(st, nom(1e-3), nom(-1e-6))), "MAG_LLK_NONPOSITIVE",
                  Severity::Impossible));
        // Needs no inductance: still fires when L is absent.
        CHECK(has(V.validate(llk_part(st, json(), nom(0.0))), "MAG_LLK_NONPOSITIVE",
                  Severity::Impossible));
        // The smallest positive leakage is fine.
        CHECK_FALSE(has_code(V.validate(llk_part(st, nom(1e-3), nom(1e-12))),
                             "MAG_LLK_NONPOSITIVE"));
    }
    // Resolved like every dimensionWithTolerance: a min/max-only leakage straddling
    // zero has the mid-point (0) as its value.
    CHECK(has(V.validate(llk_part("transformer", nom(1e-3),
                                  {{"minimum", -1e-6}, {"maximum", 1e-6}})),
              "MAG_LLK_NONPOSITIVE", Severity::Impossible));
    // A non-positive leakage is not also compared with L.
    auto v = V.validate(llk_part("transformer", nom(1e-3), nom(0.0)));
    CHECK_FALSE(has_code(v, "MAG_LLK_GE_L"));
    CHECK_FALSE(has_code(v, "MAG_LLK_RATIO"));
}

TEST_CASE("MAG_LLK_GE_L: leakage reaching the inductance of the same entry is impossible",
          "[magnetics][llk]") {
    // Live shape of Wuerth 750342706: 450 uH leakage against 47 uH magnetizing.
    CHECK(has(V.validate(llk_part("transformer", nom(47e-6), nom(450e-6))), "MAG_LLK_GE_L",
              Severity::Impossible));
    // Live shape of Murata PLT10HN401100P0: DM leakage equal to the CM inductance (6 uH).
    CHECK(has(V.validate(llk_part("commonModeChoke", nom(6e-6), nom(6e-6))), "MAG_LLK_GE_L",
              Severity::Impossible));
    // Boundary: just below L is not impossible (it is MAG_LLK_RATIO's territory).
    auto below = V.validate(llk_part("transformer", nom(1e-3), nom(0.999e-3)));
    CHECK_FALSE(has_code(below, "MAG_LLK_GE_L"));
    CHECK(has(below, "MAG_LLK_RATIO", Severity::Suspicious));
    // An impossible entry is reported once, as impossible, not also as a ratio.
    CHECK_FALSE(has_code(V.validate(llk_part("transformer", nom(47e-6), nom(450e-6))),
                         "MAG_LLK_RATIO"));
    // Resolution: a min/max-only inductance resolves to its mid-point, (40+60)/2 = 50 uH,
    // so a 50 uH leakage reaches it and a 45 uH one does not.
    json Lmm = {{"minimum", 40e-6}, {"maximum", 60e-6}};
    CHECK(has(V.validate(llk_part("transformer", Lmm, nom(50e-6))), "MAG_LLK_GE_L",
              Severity::Impossible));
    CHECK_FALSE(has_code(V.validate(llk_part("transformer", Lmm, nom(45e-6))), "MAG_LLK_GE_L"));
}

TEST_CASE("MAG_LLK_RATIO: leakage above 20 % of the inductance is suspicious",
          "[magnetics][llk]") {
    // Live shape of Bel Fuse SLLC-ETD44-12: 100 uH leakage on 476 uH (0.21).
    CHECK(has(V.validate(llk_part("transformer", nom(476e-6), nom(100e-6))), "MAG_LLK_RATIO",
              Severity::Suspicious));
    CHECK(has(V.validate(llk_part("commonModeChoke", nom(1e-3), nom(0.5e-3))), "MAG_LLK_RATIO",
              Severity::Suspicious));
    // Boundary: exactly 20 % does not fire, nor does a typical few-percent leakage.
    CHECK_FALSE(has_code(V.validate(llk_part("transformer", nom(1.0e-3), nom(0.2e-3))),
                         "MAG_LLK_RATIO"));
    CHECK_FALSE(has_code(V.validate(llk_part("commonModeChoke", nom(1.0e-3), nom(0.2e-3))),
                         "MAG_LLK_RATIO"));
    CHECK_FALSE(has_code(V.validate(llk_part("transformer", nom(1e-3), nom(10e-6))),
                         "MAG_LLK_RATIO"));
    CHECK(has(V.validate(llk_part("transformer", nom(1.0e-3), nom(0.201e-3))), "MAG_LLK_RATIO",
              Severity::Suspicious));
}

TEST_CASE("MAG_LLK_GE_L / MAG_LLK_RATIO: coupled inductors and other subtypes are exempt",
          "[magnetics][llk]") {
    for (const char* st : {"coupledInductor", "inductor", "chipBead"}) {
        CAPTURE(st);
        auto ge = V.validate(llk_part(st, nom(10e-6), nom(20e-6)));
        CHECK_FALSE(has_code(ge, "MAG_LLK_GE_L"));
        CHECK_FALSE(has_code(ge, "MAG_LLK_RATIO"));
        CHECK_FALSE(has_code(V.validate(llk_part(st, nom(10e-6), nom(5e-6))), "MAG_LLK_RATIO"));
    }
}

TEST_CASE("MAG_LLK_*: absent values do not fire and are never defaulted", "[magnetics][llk]") {
    for (const char* st : {"transformer", "commonModeChoke"}) {
        CAPTURE(st);
        // No leakage: nothing to check.
        auto a = V.validate(llk_part(st, nom(1e-3), json()));
        CHECK_FALSE(has_code(a, "MAG_LLK_NONPOSITIVE"));
        CHECK_FALSE(has_code(a, "MAG_LLK_GE_L"));
        CHECK_FALSE(has_code(a, "MAG_LLK_RATIO"));
        // Leakage but no inductance: no comparison is possible.
        auto b = V.validate(llk_part(st, json(), nom(1e-3)));
        CHECK_FALSE(has_code(b, "MAG_LLK_GE_L"));
        CHECK_FALSE(has_code(b, "MAG_LLK_RATIO"));
        // Non-positive inductance is MAG_L_TOLERANCE's finding, not a leakage comparison.
        auto c = V.validate(llk_part(st, nom(0.0), nom(1e-3)));
        CHECK(has(c, "MAG_L_TOLERANCE", Severity::Impossible));
        CHECK_FALSE(has_code(c, "MAG_LLK_GE_L"));
        CHECK_FALSE(has_code(c, "MAG_LLK_RATIO"));
    }
    // Values are compared only within one entry: entry 0's inductance is not paired with
    // entry 1's leakage.
    json p = llk_part("transformer", nom(1e-3), json());
    p["magnetic"]["manufacturerInfo"]["datasheetInfo"]["electrical"].push_back(
        {{"subtype", "transformer"}, {"leakageInductance", nom(5e-3)}});
    auto d = V.validate(p);
    CHECK_FALSE(has_code(d, "MAG_LLK_GE_L"));
    CHECK_FALSE(has_code(d, "MAG_LLK_RATIO"));
    // A leakage object with no usable member is malformed, not absent.
    CHECK_THROWS_AS(V.validate(llk_part("transformer", nom(1e-3), json::object())),
                    MalformedField);
}

// ---- MAG_NO_INDUCTANCE: an inductive entry that stores no inductance -------------------
// Approved by Alf 2026-12-27. Reported per electrical entry, "[op N]"-tagged like the
// other per-entry MAG_* findings.
namespace {
json noL_part(const json& electrical, const char* desc = "Test magnetic") {
    return {{"magnetic", {{"manufacturerInfo", {{"name", "Test"}, {"reference", "NOL-TEST"},
             {"datasheetInfo", {{"part", {{"description", desc}}},
                                {"electrical", electrical}}}}}}}};
}
// What a feedthrough capacitor mis-stored as an inductor looks like: a DC resistance
// and a rated current, nothing inductive.
json feedthrough_entry(const char* subtype) {
    return {{"subtype", subtype}, {"dcResistance", {{"maximum", 0.01}}},
            {"ratedCurrents", json::array({6.0})}};
}
std::size_t n_findings(const Verdict& v, const std::string& code) {
    return static_cast<std::size_t>(std::count_if(
        v.findings.begin(), v.findings.end(), [&](const Finding& f) { return f.code == code; }));
}
}  // namespace

TEST_CASE("MAG_NO_INDUCTANCE: inductor, CMC or coupled inductor with no inductance is suspicious",
          "[magnetics][no-inductance]") {
    for (const char* st : {"inductor", "commonModeChoke", "coupledInductor"}) {
        CAPTURE(st);
        const Verdict v = V.validate(
            noL_part(json::array({feedthrough_entry(st)}), "Feedthrough capacitor 3-terminal"));
        CHECK(has(v, "MAG_NO_INDUCTANCE", Severity::Suspicious));
        CHECK(n_findings(v, "MAG_NO_INDUCTANCE") == 1);
        CHECK(v.valid);  // SUSPICIOUS only
        // An explicit null is no inductance too.
        json e = feedthrough_entry(st);
        e["inductance"] = nullptr;
        CHECK(has(V.validate(noL_part(json::array({e}))), "MAG_NO_INDUCTANCE",
                  Severity::Suspicious));
    }
}

TEST_CASE("MAG_NO_INDUCTANCE: reported per electrical entry, multi-connection parts included",
          "[magnetics][no-inductance]") {
    // Two connections (series / parallel), only the second missing its inductance: one
    // finding, on op 1.
    json good = feedthrough_entry("inductor");
    good["inductance"] = nom(10e-6);
    const Verdict v =
        V.validate(noL_part(json::array({good, feedthrough_entry("inductor")})));
    REQUIRE(n_findings(v, "MAG_NO_INDUCTANCE") == 1);
    for (const auto& f : v.findings)
        if (f.code == "MAG_NO_INDUCTANCE") CHECK(f.message.rfind("[op 1] ", 0) == 0);
    // Both missing: one finding each.
    CHECK(n_findings(V.validate(noL_part(json::array(
                         {feedthrough_entry("inductor"), feedthrough_entry("inductor")}))),
                     "MAG_NO_INDUCTANCE") == 2);
}

TEST_CASE("MAG_NO_INDUCTANCE: a CMC specified by impedance or insertion loss is exempt",
          "[magnetics][no-inductance]") {
    // Alf ruling 2026-12-27: chokes sold by ohm-at-100-MHz or insertion loss alone.
    const json zpts = json::array({{{"impedance", {{"magnitude", 90.0}}}, {"frequency", 1e8}}});
    const json ilpts = json::array({{{"insertionLoss", 30.0}, {"frequency", 1e6}}});
    for (const char* k : {"impedancePoints", "differentialModeImpedancePoints",
                          "commonModeInsertionLossPoints", "differentialModeInsertionLossPoints"}) {
        CAPTURE(k);
        json e = feedthrough_entry("commonModeChoke");
        e[k] = std::string(k).find("Impedance") != std::string::npos ? zpts : ilpts;
        CHECK_FALSE(has_code(V.validate(noL_part(json::array({e}))), "MAG_NO_INDUCTANCE"));
    }
    json f = feedthrough_entry("commonModeChoke");
    f["commonModeFilter"] = {{"attenuation", 35.0}, {"attenuationTestCondition", "100 MHz"}};
    CHECK_FALSE(has_code(V.validate(noL_part(json::array({f}))), "MAG_NO_INDUCTANCE"));
    // A CMC with neither L nor impedance data is still flagged, also with an empty list.
    CHECK(has(V.validate(noL_part(json::array({feedthrough_entry("commonModeChoke")}))),
              "MAG_NO_INDUCTANCE", Severity::Suspicious));
    json empty = feedthrough_entry("commonModeChoke");
    empty["impedancePoints"] = json::array();
    CHECK(has(V.validate(noL_part(json::array({empty}))), "MAG_NO_INDUCTANCE",
              Severity::Suspicious));
    // The exemption is for chokes only: an inductor with impedance data and no L still fires.
    for (const char* st : {"inductor", "coupledInductor"}) {
        CAPTURE(st);
        json e = feedthrough_entry(st);
        e["impedancePoints"] = zpts;
        CHECK(has(V.validate(noL_part(json::array({e}))), "MAG_NO_INDUCTANCE",
                  Severity::Suspicious));
    }
}

TEST_CASE("MAG_NO_INDUCTANCE: quiet on parts that carry L, and on non-inductive subtypes",
          "[magnetics][no-inductance]") {
    // A normal inductor, each dimensionWithTolerance shape and a bare number.
    for (const json& L : {nom(4.7e-6), json{{"minimum", 3.76e-6}, {"maximum", 5.64e-6}},
                          json{{"maximum", 5.64e-6}}, json(4.7e-6)}) {
        CAPTURE(L.dump());
        json e = feedthrough_entry("inductor");
        e["inductance"] = L;
        CHECK_FALSE(has_code(V.validate(noL_part(json::array({e}))), "MAG_NO_INDUCTANCE"));
    }
    // A measured L(I) curve is an inductance.
    json pts = feedthrough_entry("inductor");
    pts["inductancePoints"] = json::array({{{"inductance", 1e-6}, {"current", 0}}});
    CHECK_FALSE(has_code(V.validate(noL_part(json::array({pts}))), "MAG_NO_INDUCTANCE"));
    // Transformers, beads, cable cores and baluns are not sold by L.
    for (const char* st : {"transformer", "chipBead", "cableCore", "balun"}) {
        CAPTURE(st);
        CHECK_FALSE(has_code(V.validate(noL_part(json::array({feedthrough_entry(st)}))),
                             "MAG_NO_INDUCTANCE"));
    }
    // An entry with no subtype is not claimed to be inductive.
    json bare = feedthrough_entry("inductor");
    bare.erase("subtype");
    CHECK_FALSE(has_code(V.validate(noL_part(json::array({bare}))), "MAG_NO_INDUCTANCE"));
    // An inductance object with no usable member is schema-invalid: malformed, not absent.
    json bad = feedthrough_entry("inductor");
    bad["inductance"] = json::object();
    CHECK_THROWS_AS(V.validate(noL_part(json::array({bad}))), MalformedField);
}


// ---------------------------------------------------------------------------
// SAS RF power transistors (rf_transistors.cpp, SAS-RFC 0004, Alf 2026-12-21):
// {"semiconductor": {"rfTransistor": ...}}. Every check has a must-stay-quiet case on
// the MRF101AN record and a must-fire case on a mutation of it.
namespace {
json good_rf() {  // SAS examples/21_rftransistor_mrf101an.json, verbatim, PEAS-wrapped
    return json::parse(R"json({"semiconductor":{"rfTransistor":{"manufacturerInfo":{"name":"NXP Semiconductors","reference":"MRF101AN","orderCode":"MRF101AN","datasheetUrl":"https://www.nxp.com/docs/en/data-sheet/MRF101AN.pdf","datasheetInfo":{"part":{"partNumber":"MRF101AN","description":"Wideband RF Power LDMOS Transistor, 100 W CW over 1.8-250 MHz, 50 V","technology":"Si","subType":"ldmos","case":"TO-220-3L","package":"SIL3"},"electrical":{"drainSourceVoltageRating":{"minimum":-0.5,"maximum":133},"gateSourceVoltageRating":{"minimum":-6.0,"maximum":10},"operatingVoltageMax":50,"powerDissipation":182,"drainSourceBreakdownVoltage":{"minimum":133},"drainSourceBreakdownVoltageId":0.05,"gateLeakageCurrent":{"maximum":1e-06},"gateLeakageCurrentVgs":5,"drainLeakageCurrent":{"maximum":1e-05},"drainLeakageCurrentVds":100,"gateThresholdVoltage":{"minimum":1.7,"nominal":2.2,"maximum":2.7},"gateThresholdVoltageVds":10,"gateThresholdVoltageId":0.00029,"gateQuiescentVoltage":{"nominal":2.5},"gateQuiescentVoltageVds":50,"gateQuiescentVoltageId":0.1,"drainSourceOnVoltage":{"nominal":0.45},"drainSourceOnVoltageVgs":10,"drainSourceOnVoltageId":1,"forwardTransconductance":{"nominal":7.1},"forwardTransconductanceVds":10,"forwardTransconductanceId":8.8,"inputCapacitance":1.49e-10,"outputCapacitance":4.34e-11,"reverseTransferCapacitance":9.6e-13,"capacitanceMeasurementVds":50,"capacitanceMeasurementFrequency":1000000.0},"rfCharacteristics":{"frequencyRange":{"minimum":1800000.0,"maximum":250000000.0},"supplyVoltage":{"minimum":30,"nominal":50,"maximum":50},"ratedOutputPower":[{"power":100,"kind":"continuousWave"}]},"rfPerformance":[{"testCircuit":"NXP 230 MHz Fixture, 50 ohm system","frequency":{"nominal":230000000.0},"signal":"pulsed","pulseWidth":0.0001,"dutyCycle":0.2,"supplyVoltage":50,"quiescentDrainCurrent":0.1,"inputPower":0.9,"outputPower":{"nominal":115},"outputPowerKind":"peak","outputPowerDefinition":"atInputPower","powerGain":{"nominal":21.1},"drainEfficiency":{"nominal":0.767},"sourceImpedance":{"resistance":2.1,"reactance":5.9},"loadImpedance":{"resistance":5.5,"reactance":3.2}},{"testCircuit":"NXP 230 MHz Fixture","frequency":{"nominal":230000000.0},"signal":"pulsed","pulseWidth":0.0001,"dutyCycle":0.2,"supplyVoltage":50,"quiescentDrainCurrent":0.1,"outputPower":{"nominal":110},"outputPowerKind":"peak","outputPowerDefinition":"compression1dB"},{"testCircuit":"NXP 230 MHz Fixture","frequency":{"nominal":230000000.0},"signal":"pulsed","pulseWidth":0.0001,"dutyCycle":0.2,"supplyVoltage":50,"quiescentDrainCurrent":0.1,"outputPower":{"nominal":128},"outputPowerKind":"peak","outputPowerDefinition":"compression3dB"},{"testCircuit":"13.56 MHz compact reference circuit, 50 ohm system","frequency":{"nominal":13560000.0},"signal":"continuousWave","supplyVoltage":50,"quiescentDrainCurrent":0.1,"inputPower":0.25,"inputPowerKind":"continuousWave","outputPower":{"nominal":130},"outputPowerKind":"continuousWave","outputPowerDefinition":"atInputPower","powerGain":{"nominal":27.1},"drainEfficiency":{"nominal":0.796}}],"loadMismatch":[{"frequency":{"nominal":230000000.0},"signal":"pulsed","pulseWidth":0.0001,"dutyCycle":0.2,"vswr":{"minimum":65,"excludeMinimum":true},"allPhaseAngles":true,"inputPower":1.8,"inputPowerKind":"peak","overdrive":3,"supplyVoltage":50,"quiescentDrainCurrent":0.1,"noDeviceDegradation":true}],"esdRatings":[{"model":"humanBodyModel","standard":"JS-001-2017","class":"1B","voltage":1000},{"model":"chargedDeviceModel","standard":"JS-002-2014","class":"C3","voltage":1200}],"thermal":{"thermalResistanceJunctionCase":1.1,"junctionTemperatureMin":-40,"junctionTemperatureMax":175,"storageTemperature":{"minimum":-65,"maximum":150}},"rfThermal":{"junctionCaseConditions":{"caseTemperature":77,"outputPower":150,"outputPowerKind":"continuousWave","supplyVoltage":50,"quiescentDrainCurrent":0.1,"frequency":40680000.0},"pulsedThermalImpedance":[{"value":0.37,"caseTemperature":73,"outputPower":113,"outputPowerKind":"peak","pulseWidth":0.0001,"dutyCycle":0.2,"supplyVoltage":50,"quiescentDrainCurrent":0.1,"frequency":230000000.0}],"caseOperatingTemperature":{"minimum":-40,"maximum":150}},"mechanical":{"case":"TO-220-3L","pinout":[{"pin":"1","name":"Gate","function":"gate"},{"pin":"2","name":"Source","function":"source"},{"pin":"3","name":"Drain","function":"drain"}]},"provenance":[{"source":"manufacturerDatasheet","sourceName":"NXP MRF101AN MRF101BN Technical Data, Rev. 1, 05/2019","sourceUrl":"https://www.nxp.com/docs/en/data-sheet/MRF101AN.pdf","retrievedDate":"2026-12-21","verification":"valuesReadFromSource","verificationDate":"2026-12-21"},{"source":"manufacturerParametric","sourceName":"NXP product page MRF101AN","sourceUrl":"https://www.nxp.com/part/MRF101AN","retrievedDate":"2026-12-21","fields":["datasheetInfo.part.package","datasheetInfo.part.description"]}]}}}}})json");
}
json& rf_ds(json& p) { return sas_ds(p, "rfTransistor"); }
json& rf_el(json& p) { return rf_ds(p)["electrical"]; }
json& rf_row(json& p, int i) { return rf_ds(p)["rfPerformance"][i]; }
// The MRF101AN DC block stated twice, as the carrier and peaking die of a Doherty
// package (a STRUCTURE fixture, not a catalogue part).
json rf_dual() {
    json p = good_rf();
    json& ds = rf_ds(p);
    ds["part"]["dieConfiguration"] = "dual";
    json el = ds["electrical"];
    ds.erase("electrical");
    ds["dies"] = json::array({{{"name", "Carrier"}, {"electrical", el}},
                              {{"name", "Peaking"}, {"electrical", el}}});
    return p;
}
}  // namespace

TEST_CASE("rfTransistor: the MRF101AN datasheet record is dispatched and carries no finding",
          "[rf]") {
    const Verdict v = V.validate(good_rf());
    CHECK(v.valid);
    for (const auto& f : v.findings) {
        INFO(f.code << ": " << f.message);
        CHECK(f.code.rfind("RF_", 0) != 0);
        CHECK(f.severity != Severity::Impossible);
    }
    for (const char* c : {"RF_CAP_HIERARCHY", "RF_VTH_WINDOW", "RF_VGSQ_VS_VTH",
                          "RF_SUPPLY_VS_BREAKDOWN", "RF_EFFICIENCY_FRACTION", "RF_GAIN_BALANCE",
                          "RF_COMPRESSION_ORDER", "RF_POINT_IN_BAND", "RF_CW_DISSIPATION",
                          "RF_VSWR_RANGE"}) {
        INFO(c << " was skipped on the full record");
        CHECK(std::find(v.skipped.begin(), v.skipped.end(), c) == v.skipped.end());
    }
}

TEST_CASE("rfTransistor: a subType outside the SAS enum is malformed, not skipped", "[rf]") {
    json p = good_rf();
    rf_ds(p)["part"]["subType"] = "nChannel";
    CHECK_THROWS_AS(V.validate(p), MalformedField);
}

TEST_CASE("rfTransistor: a dimension with no printed end is malformed, not skipped", "[rf]") {
    json p = good_rf();
    rf_el(p)["gateQuiescentVoltage"] = json::object();
    CHECK_THROWS_AS(V.validate(p), MalformedField);
}

TEST_CASE("rfTransistor: the per-die dual record carries no RF finding", "[rf]") {
    const Verdict v = V.validate(rf_dual());
    for (const auto& f : v.findings) {
        INFO(f.code << ": " << f.message);
        CHECK(f.code.rfind("RF_", 0) != 0);
    }
}

// RF_CAP_HIERARCHY
TEST_CASE("RF_CAP_HIERARCHY: Crss above Coss fires", "[rf]") {
    json p = good_rf();
    rf_el(p)["reverseTransferCapacitance"] = 5e-11;
    CHECK(has(V.validate(p), "RF_CAP_HIERARCHY", Severity::Impossible));
}
TEST_CASE("RF_CAP_HIERARCHY: 149 > 43.4 > 0.96 pF stays quiet", "[rf]") {
    CHECK_FALSE(has_code(V.validate(good_rf()), "RF_CAP_HIERARCHY"));
}
TEST_CASE("RF_CAP_HIERARCHY: a bad die fires and names that die", "[rf]") {
    json p = rf_dual();
    rf_ds(p)["dies"][1]["electrical"]["outputCapacitance"] = 2e-10;
    const Verdict v = V.validate(p);
    REQUIRE(has(v, "RF_CAP_HIERARCHY", Severity::Impossible));
    for (const auto& f : v.findings)
        if (f.code == "RF_CAP_HIERARCHY") CHECK(f.message.find("dies[1]") != std::string::npos);
}

// RF_VTH_WINDOW
TEST_CASE("RF_VTH_WINDOW: typical above maximum fires", "[rf]") {
    json p = good_rf();
    rf_el(p)["gateThresholdVoltage"]["nominal"] = 3.0;
    CHECK(has(V.validate(p), "RF_VTH_WINDOW", Severity::Impossible));
}
TEST_CASE("RF_VTH_WINDOW: a negative threshold on an LDMOS fires", "[rf]") {
    json p = good_rf();
    rf_el(p)["gateThresholdVoltage"] = {{"minimum", -2.7}, {"nominal", -2.2}, {"maximum", -1.7}};
    rf_el(p)["gateQuiescentVoltage"] = {{"nominal", -1.5}};
    CHECK(has(V.validate(p), "RF_VTH_WINDOW", Severity::Impossible));
}
TEST_CASE("RF_VTH_WINDOW: a positive threshold on a GaN HEMT is suspicious only", "[rf]") {
    json p = good_rf();
    rf_ds(p)["part"]["technology"] = "GaN";
    rf_ds(p)["part"].erase("subType");
    const Verdict v = V.validate(p);
    CHECK(has(v, "RF_VTH_WINDOW", Severity::Suspicious));
    CHECK_FALSE(has(v, "RF_VTH_WINDOW", Severity::Impossible));
}
TEST_CASE("RF_VTH_WINDOW: a depletion GaN HEMT threshold stays quiet", "[rf]") {
    json p = good_rf();
    rf_ds(p)["part"]["technology"] = "GaN";
    rf_ds(p)["part"]["subType"] = "hemt";
    rf_el(p)["gateThresholdVoltage"] = {{"minimum", -3.8}, {"nominal", -3.0}, {"maximum", -2.3}};
    rf_el(p)["gateQuiescentVoltage"] = {{"nominal", -2.7}};
    const Verdict v = V.validate(p);
    CHECK_FALSE(has_code(v, "RF_VTH_WINDOW"));
    CHECK_FALSE(has_code(v, "RF_VGSQ_VS_VTH"));
}
TEST_CASE("RF_VTH_WINDOW: 1.7 / 2.2 / 2.7 V on an LDMOS stays quiet", "[rf]") {
    CHECK_FALSE(has_code(V.validate(good_rf()), "RF_VTH_WINDOW"));
}

// RF_VGSQ_VS_VTH
TEST_CASE("RF_VGSQ_VS_VTH: a quiescent bias below the threshold fires", "[rf]") {
    json p = good_rf();
    rf_el(p)["gateQuiescentVoltage"] = {{"nominal", 1.2}};
    CHECK(has(V.validate(p), "RF_VGSQ_VS_VTH", Severity::Suspicious));
}
TEST_CASE("RF_VGSQ_VS_VTH: 2.5 V over a 1.7 V minimum threshold stays quiet", "[rf]") {
    CHECK_FALSE(has_code(V.validate(good_rf()), "RF_VGSQ_VS_VTH"));
}

// RF_SUPPLY_VS_BREAKDOWN
TEST_CASE("RF_SUPPLY_VS_BREAKDOWN: a supply above the maximum operating V_DD fires", "[rf]") {
    json p = good_rf();
    rf_ds(p)["rfCharacteristics"]["supplyVoltage"]["nominal"] = 65;
    CHECK(has(V.validate(p), "RF_SUPPLY_VS_BREAKDOWN", Severity::Impossible));
}
TEST_CASE("RF_SUPPLY_VS_BREAKDOWN: an operating V_DD at the breakdown voltage fires", "[rf]") {
    json p = good_rf();
    rf_el(p)["operatingVoltageMax"] = 140;
    rf_ds(p)["rfCharacteristics"].erase("supplyVoltage");
    CHECK(has(V.validate(p), "RF_SUPPLY_VS_BREAKDOWN", Severity::Impossible));
}
TEST_CASE("RF_SUPPLY_VS_BREAKDOWN: 50 V <= 50 V < 133 V stays quiet", "[rf]") {
    CHECK_FALSE(has_code(V.validate(good_rf()), "RF_SUPPLY_VS_BREAKDOWN"));
}

// RF_EFFICIENCY_FRACTION
TEST_CASE("RF_EFFICIENCY_FRACTION: a percent stored unconverted fires", "[rf]") {
    json p = good_rf();
    rf_row(p, 0)["drainEfficiency"] = {{"nominal", 76.7}};
    CHECK(has(V.validate(p), "RF_EFFICIENCY_FRACTION", Severity::Impossible));
}
TEST_CASE("RF_EFFICIENCY_FRACTION: 0.767 and 0.796 stay quiet", "[rf]") {
    CHECK_FALSE(has_code(V.validate(good_rf()), "RF_EFFICIENCY_FRACTION"));
}

// RF_GAIN_BALANCE
TEST_CASE("RF_GAIN_BALANCE: an input power in dBm stored as W fires", "[rf]") {
    json p = good_rf();
    rf_row(p, 0)["inputPower"] = 29.5;  // 0.9 W is 29.5 dBm
    CHECK(has(V.validate(p), "RF_GAIN_BALANCE", Severity::Suspicious));
}
TEST_CASE("RF_GAIN_BALANCE: 0.9 W -> 115 W at 21.1 dB stays quiet", "[rf]") {
    CHECK_FALSE(has_code(V.validate(good_rf()), "RF_GAIN_BALANCE"));
}
TEST_CASE("RF_GAIN_BALANCE: powers of different kinds are not compared", "[rf]") {
    json p = good_rf();
    rf_row(p, 3)["inputPower"] = 2.5;
    rf_row(p, 3)["inputPowerKind"] = "peak";  // output stays continuousWave
    CHECK_FALSE(has_code(V.validate(p), "RF_GAIN_BALANCE"));
}

// RF_COMPRESSION_ORDER
TEST_CASE("RF_COMPRESSION_ORDER: P1dB above P3dB at one bias fires", "[rf]") {
    json p = good_rf();
    rf_row(p, 1)["outputPower"]["nominal"] = 140;
    CHECK(has(V.validate(p), "RF_COMPRESSION_ORDER", Severity::Impossible));
}
TEST_CASE("RF_COMPRESSION_ORDER: 110 W <= 128 W stays quiet", "[rf]") {
    CHECK_FALSE(has_code(V.validate(good_rf()), "RF_COMPRESSION_ORDER"));
}
TEST_CASE("RF_COMPRESSION_ORDER: rows at different supply voltages are not compared", "[rf]") {
    json p = good_rf();
    rf_row(p, 1)["outputPower"]["nominal"] = 140;
    rf_row(p, 1)["supplyVoltage"] = 40;
    CHECK_FALSE(has_code(V.validate(p), "RF_COMPRESSION_ORDER"));
}

// RF_POINT_IN_BAND
TEST_CASE("RF_POINT_IN_BAND: a row above the band fires", "[rf]") {
    json p = good_rf();
    rf_row(p, 0)["frequency"]["nominal"] = 4.5e8;
    CHECK(has(V.validate(p), "RF_POINT_IN_BAND", Severity::Suspicious));
}
TEST_CASE("RF_POINT_IN_BAND: 13.56 and 230 MHz in 1.8-250 MHz stay quiet", "[rf]") {
    CHECK_FALSE(has_code(V.validate(good_rf()), "RF_POINT_IN_BAND"));
}
TEST_CASE("RF_POINT_IN_BAND: a row at the band edge stays quiet", "[rf]") {
    json p = good_rf();
    rf_row(p, 0)["frequency"]["nominal"] = 2.5e8;
    CHECK_FALSE(has_code(V.validate(p), "RF_POINT_IN_BAND"));
}

// RF_CW_DISSIPATION
TEST_CASE("RF_CW_DISSIPATION: a CW loss above P_D fires", "[rf]") {
    json p = good_rf();
    rf_el(p)["powerDissipation"] = 20;  // 130 W at 79.6 % dissipates 33.3 W
    CHECK(has(V.validate(p), "RF_CW_DISSIPATION", Severity::Suspicious));
}
TEST_CASE("RF_CW_DISSIPATION: 33.3 W against 182 W stays quiet", "[rf]") {
    CHECK_FALSE(has_code(V.validate(good_rf()), "RF_CW_DISSIPATION"));
}
TEST_CASE("RF_CW_DISSIPATION: a dual record sums its die ratings", "[rf]") {
    json p = rf_dual();
    for (auto& d : rf_ds(p)["dies"]) d["electrical"]["powerDissipation"] = 20;  // 40 W total
    CHECK_FALSE(has_code(V.validate(p), "RF_CW_DISSIPATION"));
    rf_ds(p)["dies"][0]["electrical"]["powerDissipation"] = 10;                // 30 W total
    CHECK(has(V.validate(p), "RF_CW_DISSIPATION", Severity::Suspicious));
}

// RF_VSWR_RANGE
TEST_CASE("RF_VSWR_RANGE: a VSWR below 1 fires", "[rf]") {
    json p = good_rf();
    rf_ds(p)["loadMismatch"][0]["vswr"] = {{"minimum", 0.65}};
    CHECK(has(V.validate(p), "RF_VSWR_RANGE", Severity::Impossible));
}
TEST_CASE("RF_VSWR_RANGE: > 65:1 stays quiet", "[rf]") {
    CHECK_FALSE(has_code(V.validate(good_rf()), "RF_VSWR_RANGE"));
}


// --- RFAS RF filters (rf_filters.cpp) ----------------------------------------
// The good records are two of the nine Wurth rows in
// staging/vendor_pull/w25_rf_filters/READY1.rf_filters.ndjson: manufacturerInfo,
// electrical and thermal verbatim (748111009 WE-LPF low-pass with the derived
// 2f0 / 3f0 rejection rows, 748323024 WE-BPF band-pass); mechanical and the
// provenance list trimmed to one entry.
namespace {
json good_rff_lpf() {
    return json::parse(R"RFFJ({"rf": {"rfFilter": {"manufacturerInfo": {"name": "Würth Elektronik", "reference": "748111009", "datasheetUrl": "https://www.we-online.com/components/products/datasheet/748111009.pdf", "series": "WE-LPF", "status": "production", "datasheetInfo": {"part": {"partNumber": "748111009", "series": "WE-LPF", "case": "0805", "description": "WE-LPF Multilayer Chip Low-Pass Filter"}, "electrical": {"response": "lowPass", "characteristicImpedance": 50.0, "passbands": [{"frequency": {"minimum": 902000000.0, "maximum": 928000000.0}, "insertionLoss": {"maximum": 0.5}, "vswr": {"maximum": 1.5}}], "attenuationPoints": [{"frequency": {"minimum": 1804000000.0, "maximum": 1856000000.0}, "attenuation": {"minimum": 30.0}}, {"frequency": {"minimum": 2706000000.0, "maximum": 2784000000.0}, "attenuation": {"minimum": 30.0}}]}, "thermal": {"operatingTemperature": {"minimum": -55.0, "maximum": 125.0}}, "provenance": [{"source": "manufacturerDatasheet", "sourceName": "Würth Elektronik datasheet", "sourceUrl": "https://www.we-online.com/components/products/datasheet/748111009.pdf", "retrievedDate": "2026-12-21", "fields": ["electrical.response"], "verification": "valuesReadFromSource", "verificationDate": "2026-12-22"}]}}}}})RFFJ");
}
json good_rff_bpf() {
    return json::parse(R"RFFJ({"rf": {"rfFilter": {"manufacturerInfo": {"name": "Würth Elektronik", "reference": "748323024", "datasheetUrl": "https://www.we-online.com/components/products/datasheet/748323024.pdf", "series": "WE-BPF", "status": "production", "datasheetInfo": {"part": {"partNumber": "748323024", "series": "WE-BPF", "case": "0805", "description": "WE-BPF Multilayer Chip Band-Pass Filter"}, "electrical": {"response": "bandPass", "characteristicImpedance": 50.0, "passbands": [{"frequency": {"minimum": 2400000000.0, "maximum": 2500000000.0}, "insertionLoss": {"maximum": 2.2}, "vswr": {"maximum": 2.0}}], "attenuationPoints": [{"frequency": {"minimum": 500000000.0, "maximum": 1000000000.0}, "attenuation": {"minimum": 25.0}}, {"frequency": {"minimum": 1000000000.0, "maximum": 1700000000.0}, "attenuation": {"minimum": 20.0}}, {"frequency": {"nominal": 2100000000.0}, "attenuation": {"minimum": 10.0}}, {"frequency": {"minimum": 3500000000.0, "maximum": 4000000000.0}, "attenuation": {"minimum": 25.0}}, {"frequency": {"nominal": 4100000000.0}, "attenuation": {"minimum": 30.0}}]}, "thermal": {"operatingTemperature": {"minimum": -55.0, "maximum": 125.0}}, "provenance": [{"source": "manufacturerDatasheet", "sourceName": "Würth Elektronik datasheet", "sourceUrl": "https://www.we-online.com/components/products/datasheet/748323024.pdf", "retrievedDate": "2026-12-21", "fields": ["electrical.response"], "verification": "valuesReadFromSource", "verificationDate": "2026-12-22"}]}}}}})RFFJ");
}
json& rff_ds(json& p) { return p["rf"]["rfFilter"]["manufacturerInfo"]["datasheetInfo"]; }
json& rff_elec(json& p) { return rff_ds(p)["electrical"]; }
json& rff_pb(json& p) { return rff_elec(p)["passbands"][0]; }
// A high-pass variant of the band-pass row: pass band 2.4..2.5 GHz, one row below it.
json good_rff_hpf() {
    json p = good_rff_bpf();
    rff_elec(p)["response"] = "highPass";
    rff_elec(p)["attenuationPoints"] = json::parse(
        R"([{"frequency": {"minimum": 1.0e9, "maximum": 1.7e9}, "attenuation": {"minimum": 20.0}}])");
    return p;
}
bool rff_quiet(const Verdict& v) {
    for (const auto& f : v.findings)
        if (f.code.rfind("RFF_", 0) == 0) return false;
    return true;
}
}  // namespace

TEST_CASE("rf-filter: the Wurth WE-LPF / WE-BPF rows and a high-pass variant carry no RFF finding",
          "[rf-filter]") {
    for (const json& p : {good_rff_lpf(), good_rff_bpf(), good_rff_hpf()}) {
        const Verdict v = V.validate(p);
        CHECK(v.valid);
        for (const auto& f : v.findings) {
            INFO(f.code << ": " << f.message);
            CHECK(f.severity != Severity::Impossible);
            CHECK(f.code.rfind("RFF_", 0) != 0);
        }
        CHECK(v.completeness == Catch::Approx(1.0));
    }
}

TEST_CASE("rf-filter: the dispatcher reaches the rfFilter checks, not a skip", "[rf-filter]") {
    const Verdict v = V.validate(good_rff_lpf());
    CHECK(std::find(v.skipped.begin(), v.skipped.end(), "RFF_*") == v.skipped.end());
    json p = good_rff_lpf();
    rff_elec(p)["characteristicImpedance"] = -50.0;
    const Verdict bad = V.validate(p);
    REQUIRE(has(bad, "RFF_IMPEDANCE", Severity::Impossible));
    CHECK_FALSE(bad.valid);
    for (const auto& f : bad.findings)
        if (f.code == "RFF_IMPEDANCE") {
            CHECK(f.component == "rfFilter");
            CHECK(f.reference == "748111009");
        }
}

TEST_CASE("rf-filter: family keys parse to the RfFamily enum", "[rf-filter]") {
    CHECK(rf_family(json::parse(R"({"rfFilter": {}})")) == RfFamily::Filter);
    CHECK(rf_family(json::parse(R"({"antenna": {}})")) == RfFamily::Antenna);
    CHECK_FALSE(rf_family(json::object()).has_value());
    CHECK(std::string(to_string(RfFamily::Filter)) == "rfFilter");
    CHECK(std::string(to_string(RfFamily::Antenna)) == "antenna");
}

TEST_CASE("rf-filter: an unknown rf family or two family keys are malformed", "[rf-filter]") {
    json p = good_rff_lpf();
    p["rf"]["isolator"] = p["rf"]["rfFilter"];
    CHECK_THROWS_AS(V.validate(p), MalformedField);  // two keys
    p["rf"].erase("rfFilter");
    CHECK_THROWS_AS(V.validate(p), MalformedField);  // unknown key
}

TEST_CASE("rf-filter: an antenna record is refused, never passed unchecked", "[rf-filter]") {
    CHECK_THROWS_AS(
        V.validate(json::parse(R"({"rf": {"antenna": {"manufacturerInfo": {"name": "X",
            "datasheetInfo": {"part": {"partNumber": "A1"}}}}}})")),
        std::invalid_argument);
}

TEST_CASE("rf-filter: an unknown response value is malformed", "[rf-filter]") {
    json p = good_rff_lpf();
    rff_elec(p)["response"] = "butterworth";
    CHECK_THROWS_AS(V.validate(p), MalformedField);
}

TEST_CASE("rf-filter: the empty seed is skipped; no electrical skips RFF_*", "[rf-filter]") {
    const Verdict seed = V.validate(json::parse(R"({"rf": {}})"));
    CHECK(seed.findings.empty());
    CHECK(std::find(seed.skipped.begin(), seed.skipped.end(), "rf:no-datasheetInfo") !=
          seed.skipped.end());
    json p = good_rff_lpf();
    rff_ds(p).erase("electrical");
    const Verdict v = V.validate(p);
    CHECK(rff_quiet(v));
    CHECK(std::find(v.skipped.begin(), v.skipped.end(), "RFF_*") != v.skipped.end());
}

TEST_CASE("RFF_FREQUENCY_POSITIVE: zero / negative frequencies fire, real ones stay quiet",
          "[rf-filter]") {
    CHECK_FALSE(has_code(V.validate(good_rff_bpf()), "RFF_FREQUENCY_POSITIVE"));
    json p = good_rff_bpf();
    rff_pb(p)["frequency"]["minimum"] = 0.0;
    CHECK(has(V.validate(p), "RFF_FREQUENCY_POSITIVE", Severity::Impossible));
    p = good_rff_bpf();
    rff_elec(p)["attenuationPoints"][2]["frequency"]["nominal"] = -2.1e9;
    CHECK(has(V.validate(p), "RFF_FREQUENCY_POSITIVE", Severity::Impossible));
    p = good_rff_bpf();
    rff_elec(p)["cutOffFrequency"] = 0.0;
    CHECK(has(V.validate(p), "RFF_FREQUENCY_POSITIVE", Severity::Impossible));
    p = good_rff_bpf();
    rff_elec(p)["cutOffFrequency"] = 2.6e9;
    CHECK_FALSE(has_code(V.validate(p), "RFF_FREQUENCY_POSITIVE"));
}

TEST_CASE("RFF_BAND_ORDER: a pass band or rejection range with minimum > maximum fires",
          "[rf-filter]") {
    CHECK_FALSE(has_code(V.validate(good_rff_bpf()), "RFF_BAND_ORDER"));
    json p = good_rff_bpf();
    rff_pb(p)["frequency"] = {{"minimum", 2.5e9}, {"maximum", 2.4e9}};
    CHECK(has(V.validate(p), "RFF_BAND_ORDER", Severity::Impossible));
    p = good_rff_bpf();
    rff_pb(p)["frequency"]["nominal"] = 2.6e9;  // centre outside its own edges
    CHECK(has(V.validate(p), "RFF_BAND_ORDER", Severity::Impossible));
    p = good_rff_bpf();
    rff_elec(p)["attenuationPoints"][3]["frequency"] = {{"minimum", 4.0e9}, {"maximum", 3.5e9}};
    CHECK(has(V.validate(p), "RFF_BAND_ORDER", Severity::Impossible));
}

TEST_CASE("RFF_TOLERANCE_ORDER: a figure whose minimum exceeds its maximum fires",
          "[rf-filter]") {
    CHECK_FALSE(has_code(V.validate(good_rff_bpf()), "RFF_TOLERANCE_ORDER"));
    json p = good_rff_bpf();
    rff_pb(p)["insertionLoss"] = {{"minimum", 2.5}, {"maximum", 2.2}};
    CHECK(has(V.validate(p), "RFF_TOLERANCE_ORDER", Severity::Impossible));
    p = good_rff_bpf();
    rff_pb(p)["insertionLoss"] = {{"minimum", 1.0}, {"nominal", 1.5}, {"maximum", 2.2}};
    CHECK_FALSE(has_code(V.validate(p), "RFF_TOLERANCE_ORDER"));
}

TEST_CASE("RFF_INSERTION_LOSS: negative beyond rounding or absurd fires; > 10 dB is suspicious",
          "[rf-filter]") {
    CHECK_FALSE(has_code(V.validate(good_rff_bpf()), "RFF_INSERTION_LOSS"));
    json p = good_rff_bpf();
    rff_pb(p)["insertionLoss"] = {{"maximum", -0.5}};
    CHECK(has(V.validate(p), "RFF_INSERTION_LOSS", Severity::Impossible));
    p = good_rff_bpf();
    rff_pb(p)["insertionLoss"] = {{"nominal", -0.05}};  // within rounding of a typical
    CHECK_FALSE(has_code(V.validate(p), "RFF_INSERTION_LOSS"));
    p = good_rff_bpf();
    rff_pb(p)["insertionLoss"] = {{"maximum", 80.0}};
    CHECK(has(V.validate(p), "RFF_INSERTION_LOSS", Severity::Impossible));
    p = good_rff_bpf();
    rff_pb(p)["insertionLoss"] = {{"maximum", 12.0}};
    const Verdict v = V.validate(p);
    CHECK(has(v, "RFF_INSERTION_LOSS", Severity::Suspicious));
    CHECK_FALSE(has(v, "RFF_INSERTION_LOSS", Severity::Impossible));
    CHECK(v.valid);
}

TEST_CASE("RFF_RETURN_LOSS: a negative return loss fires, a positive one stays quiet",
          "[rf-filter]") {
    json p = good_rff_bpf();
    rff_pb(p)["returnLoss"] = {{"minimum", 10.0}};
    CHECK_FALSE(has_code(V.validate(p), "RFF_RETURN_LOSS"));
    rff_pb(p)["returnLoss"] = {{"minimum", -10.0}};
    CHECK(has(V.validate(p), "RFF_RETURN_LOSS", Severity::Impossible));
}

TEST_CASE("RFF_VSWR: below 1 is impossible, above 5 suspicious", "[rf-filter]") {
    CHECK_FALSE(has_code(V.validate(good_rff_bpf()), "RFF_VSWR"));
    json p = good_rff_bpf();
    rff_pb(p)["vswr"] = {{"maximum", 0.9}};
    CHECK(has(V.validate(p), "RFF_VSWR", Severity::Impossible));
    p = good_rff_bpf();
    rff_pb(p)["vswr"] = {{"nominal", 1.0}};  // a perfect match is the limit, not a violation
    CHECK_FALSE(has_code(V.validate(p), "RFF_VSWR"));
    p = good_rff_bpf();
    rff_pb(p)["vswr"] = {{"maximum", 6.0}};
    const Verdict v = V.validate(p);
    CHECK(has(v, "RFF_VSWR", Severity::Suspicious));
    CHECK_FALSE(has(v, "RFF_VSWR", Severity::Impossible));
}

TEST_CASE("RFF_ATTENUATION: a negative rejection fires", "[rf-filter]") {
    CHECK_FALSE(has_code(V.validate(good_rff_bpf()), "RFF_ATTENUATION"));
    json p = good_rff_bpf();
    rff_elec(p)["attenuationPoints"][0]["attenuation"] = {{"minimum", -25.0}};
    CHECK(has(V.validate(p), "RFF_ATTENUATION", Severity::Impossible));
}

TEST_CASE("RFF_IMPEDANCE: zero port impedance fires, 50 ohm stays quiet", "[rf-filter]") {
    CHECK_FALSE(has_code(V.validate(good_rff_bpf()), "RFF_IMPEDANCE"));
    json p = good_rff_bpf();
    rff_elec(p)["characteristicImpedance"] = 0.0;
    CHECK(has(V.validate(p), "RFF_IMPEDANCE", Severity::Impossible));
}

TEST_CASE("RFF_POWER: a negative power rating fires, a positive one stays quiet",
          "[rf-filter]") {
    json p = good_rff_bpf();
    rff_elec(p)["powerRatings"] = json::parse(R"([{"power": 0.5, "temperature": 25.0}])");
    CHECK_FALSE(has_code(V.validate(p), "RFF_POWER"));
    rff_elec(p)["powerRatings"][0]["power"] = -0.5;
    CHECK(has(V.validate(p), "RFF_POWER", Severity::Impossible));
}

TEST_CASE("RFF_STOPBAND_SIDE: low-pass rejection below its pass band fires", "[rf-filter]") {
    CHECK_FALSE(has_code(V.validate(good_rff_lpf()), "RFF_STOPBAND_SIDE"));
    json p = good_rff_lpf();
    rff_elec(p)["attenuationPoints"][0]["frequency"] = {{"minimum", 4.0e8}, {"maximum", 5.0e8}};
    CHECK(has(V.validate(p), "RFF_STOPBAND_SIDE", Severity::Impossible));
    // A row starting exactly AT the upper edge is above the pass band, not in it.
    p = good_rff_lpf();
    rff_elec(p)["attenuationPoints"][0]["frequency"] = {{"minimum", 9.28e8}, {"maximum", 1.5e9}};
    CHECK(rff_quiet(V.validate(p)));
}

TEST_CASE("RFF_STOPBAND_SIDE: high-pass rejection above its pass band fires", "[rf-filter]") {
    CHECK_FALSE(has_code(V.validate(good_rff_hpf()), "RFF_STOPBAND_SIDE"));
    json p = good_rff_hpf();
    rff_elec(p)["attenuationPoints"][0]["frequency"] = {{"minimum", 3.5e9}, {"maximum", 4.0e9}};
    CHECK(has(V.validate(p), "RFF_STOPBAND_SIDE", Severity::Impossible));
}

TEST_CASE("RFF_STOPBAND_SIDE: without a response the side test is skipped, not guessed",
          "[rf-filter]") {
    json p = good_rff_lpf();
    rff_elec(p).erase("response");
    rff_elec(p)["attenuationPoints"][0]["frequency"] = {{"minimum", 4.0e8}, {"maximum", 5.0e8}};
    const Verdict v = V.validate(p);
    CHECK_FALSE(has_code(v, "RFF_STOPBAND_SIDE"));
    CHECK(std::find(v.skipped.begin(), v.skipped.end(), "RFF_STOPBAND_SIDE") != v.skipped.end());
}

TEST_CASE("RFF_STOPBAND_IN_PASSBAND: a band-pass rejection row inside its own pass band fires",
          "[rf-filter]") {
    CHECK_FALSE(has_code(V.validate(good_rff_bpf()), "RFF_STOPBAND_IN_PASSBAND"));
    json p = good_rff_bpf();
    rff_elec(p)["attenuationPoints"][2]["frequency"] = {{"nominal", 2.45e9}};
    CHECK(has(V.validate(p), "RFF_STOPBAND_IN_PASSBAND", Severity::Impossible));
    p = good_rff_bpf();  // a range overlapping the lower edge
    rff_elec(p)["attenuationPoints"][1]["frequency"] = {{"minimum", 1.0e9}, {"maximum", 2.45e9}};
    CHECK(has(V.validate(p), "RFF_STOPBAND_IN_PASSBAND", Severity::Impossible));
    p = good_rff_bpf();  // a point AT the upper edge is not inside
    rff_elec(p)["attenuationPoints"][2]["frequency"] = {{"nominal", 2.5e9}};
    CHECK_FALSE(has_code(V.validate(p), "RFF_STOPBAND_IN_PASSBAND"));
    // A diplexer's rejection row may sit in another channel's band.
    p = good_rff_bpf();
    rff_elec(p)["response"] = "diplexer";
    rff_elec(p)["attenuationPoints"][2]["frequency"] = {{"nominal", 2.45e9}};
    CHECK(rff_quiet(V.validate(p)));
}

TEST_CASE("rf-filter: an inverted operating-temperature range fires GEN_TEMP_ORDER",
          "[rf-filter]") {
    CHECK_FALSE(has_code(V.validate(good_rff_lpf()), "GEN_TEMP_ORDER"));
    json p = good_rff_lpf();
    rff_ds(p)["thermal"]["operatingTemperature"] = {{"minimum", 125.0}, {"maximum", -55.0}};
    CHECK(has(V.validate(p), "GEN_TEMP_ORDER", Severity::Impossible));
}

// ---- ruling 216 (2026-12-22, ABT #3049): SAS mosfet part.gateInterface ----------
// An integrated-driver GaN power stage (TI LMG3624, SLUSFB7C) has no gate pin; its
// sheet prints no V_GS(th) and SAS does not require one. The record below is SAS
// example 22's printed values plus the abs-max ID(cnts) TI prints (p5).
namespace {
json lmg3624(const json& part_extra, const json& elec_extra) {
    json p = json::parse(R"json({"semiconductor": {"mosfet": {"manufacturerInfo": {
      "name": "Texas Instruments", "reference": "LMG3624", "datasheetInfo": {
      "part": {"partNumber": "LMG3624", "technology": "GaN", "subType": "nChannel"},
      "electrical": {"drainSourceVoltage": 700, "onResistance": 0.155, "onResistanceId": 3,
                     "continuousDrainCurrent": 12, "outputCapacitance": 2.9e-11,
                     "capacitanceMeasurementVds": 400}}}}}})json");
    json& ds = p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"];
    ds["part"].update(part_extra);
    ds["electrical"].update(elec_extra);
    return p;
}
const json kIntegrated = {{"gateInterface", "integratedDriver"}};
// The fabricated LMG rows the audit deleted carried exactly this threshold beside
// invented C_iss / Q_gs / Q_gd (mosfets lines 4, 5; 8115 had Q_gs/Q_gd only).
const json kFabVth = json::parse(R"({"minimum": 1.0, "nominal": 1.5, "maximum": 2.5})");
}  // namespace

TEST_CASE("completeness: an integratedDriver MOSFET is not scored on V_GS(th)",
          "[semiconductors][gateInterface][ruling216]") {
    // Honest record, no threshold: every core field it can have is present.
    const Verdict honest = V.validate(lmg3624(kIntegrated, json::object()));
    CHECK(honest.completeness == 1.0);
    CHECK(!has_code(honest, "GEN_SPARSE"));
    // Control: the same record as an external-gate part still lacks its V_GS(th).
    CHECK(V.validate(lmg3624(json::object(), json::object())).completeness == 0.75);
    CHECK(V.validate(lmg3624({{"gateInterface", "externalGate"}}, json::object())).completeness == 0.75);
    // A value SAS does not define is malformed, never read as either interface.
    CHECK_THROWS_AS(V.validate(lmg3624({{"gateInterface", "cascode"}}, json::object())), MalformedField);
}

TEST_CASE("MOS_INTEGRATED_DRIVER_GATE: a generic GaN threshold beside gate figures on an integrated-driver part",
          "[semiconductors][gateInterface][ruling216]") {
    const char* code = "MOS_INTEGRATED_DRIVER_GATE";
    // The fabricated pattern, with each gate figure alone.
    for (const char* k : {"inputCapacitance", "gateSourceCharge", "gateDrainCharge"}) {
        const Verdict v = V.validate(lmg3624(kIntegrated, {{"gateThresholdVoltage", kFabVth}, {k, 1e-9}}));
        CHECK(has(v, code, Severity::Suspicious));
        CHECK(v.valid);   // SUSPICIOUS only
    }
    // A bare nominal and a [min, max] middle are typicals too.
    CHECK(has(V.validate(lmg3624(kIntegrated, {{"gateThresholdVoltage", json{{"nominal", 1.7}}},
                                               {"gateSourceCharge", 5.8e-9}})),
              code, Severity::Suspicious));
    CHECK(has(V.validate(lmg3624(kIntegrated, {{"gateThresholdVoltage", json{{"minimum", 1.0}, {"maximum", 2.2}}},
                                               {"inputCapacitance", 6e-10}})),
              code, Severity::Suspicious));
    // Not flagged: the honest record; Q_g alone without a threshold (LMG3100 prints Q_g);
    // a threshold with no C_iss / Q_gs / Q_gd; a threshold outside the GaN band.
    CHECK(!has_code(V.validate(lmg3624(kIntegrated, json::object())), code));
    CHECK(!has_code(V.validate(lmg3624(kIntegrated, {{"totalGateCharge", 6e-9}})), code));
    CHECK(!has_code(V.validate(lmg3624(kIntegrated, {{"gateThresholdVoltage", kFabVth}, {"totalGateCharge", 6e-9}})),
                    code));
    CHECK(!has_code(V.validate(lmg3624(kIntegrated, {{"gateThresholdVoltage", json{{"nominal", 3.5}}},
                                                     {"inputCapacitance", 1e-10}})),
                    code));
    // Control: an external-gate e-mode GaN FET prints exactly these figures.
    CHECK(!has_code(V.validate(lmg3624(json::object(), {{"gateThresholdVoltage", kFabVth},
                                                        {"inputCapacitance", 1.65e-10},
                                                        {"gateSourceCharge", 2.5e-9}})),
                    code));
    // A multi-die integrated-driver part is checked per die.
    json two = lmg3624(kIntegrated, json::object());
    json& ds = two["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"];
    json die = {{"name", "high side"},
                {"electrical", {{"drainSourceVoltage", 650}, {"onResistance", 0.248},
                                {"gateThresholdVoltage", kFabVth}, {"gateDrainCharge", 1e-9}}}};
    ds["dies"] = json::array({die, die});
    ds["dies"][1]["name"] = "low side";
    ds.erase("electrical");
    CHECK(has(V.validate(two), code, Severity::Suspicious));
}



// --- SAS switching / recovery times as dimensionWithTolerance (Alf ruling 218, ABT #3049) ---
// The fixtures are the records above with ONLY the timing fields set per case. Values:
// TI LMG3422R030 (SNOSDA7G p9, 400 V, 10 A, SAS examples/24): td(on) 32 typ / 52 max,
// tr 2.5 / 4, td(off) 44 / 65 ns, tf 21 ns in the MAX column only.
namespace {
std::size_t count_code(const Verdict& v, const std::string& code) {
    return static_cast<std::size_t>(std::count_if(v.findings.begin(), v.findings.end(),
                                                  [&](const Finding& f) { return f.code == code; }));
}
json lmg3422_times() {
    return json::parse(R"({"turnOnDelay": {"nominal": 3.2e-8, "maximum": 5.2e-8},
                           "riseTime": {"nominal": 2.5e-9, "maximum": 4e-9},
                           "turnOffDelay": {"nominal": 4.4e-8, "maximum": 6.5e-8},
                           "fallTime": {"maximum": 2.1e-8}})");
}
json trr_diode(const json& trr) {
    json p = json::parse(R"json({"semiconductor": {"diode": {"manufacturerInfo": {
      "name": "Vendor", "reference": "TRR-TEST-1", "datasheetInfo": {
      "part": {"technology": "Si", "subType": "ultrafast"},
      "electrical": {"reverseVoltage": 600, "forwardCurrent": 1}}}}}})json");
    p["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["reverseRecoveryTime"] = trr;
    return p;
}
}  // namespace

TEST_CASE("THY_TIME_POSITIVE: every printed t_gt / t_q figure must be > 0", "[thyristor][ruling218]") {
    // SAS example 08 (BT151-500R, t_gt {nominal 2 us}, t_q {nominal 70 us}) is quiet.
    const Verdict good = V.validate(good_scr());
    CHECK(!has_code(good, "THY_TIME_POSITIVE"));
    CHECK(!skipped_has(good, "THY_TIME_POSITIVE"));
    for (const char* k : {"gateControlledTurnOnTime", "circuitCommutatedTurnOffTime"}) {
        INFO(k);
        for (const json& bad : {json{{"nominal", 0.0}}, json{{"maximum", -7e-5}},
                                json{{"minimum", -1e-6}, {"nominal", 7e-5}}, json(0.0)}) {
            INFO(bad.dump());
            json p = good_scr();
            thy_el(p)[k] = bad;
            const Verdict v = V.validate(p);
            CHECK(has(v, "THY_TIME_POSITIVE", Severity::Impossible));
            CHECK_FALSE(v.valid);
        }
        // A max-only figure is a legal positive band.
        json ok = good_scr();
        thy_el(ok)[k] = json{{"maximum", 1e-4}};
        CHECK(!has_code(V.validate(ok), "THY_TIME_POSITIVE"));
    }
    // A die's own block is checked too.
    json p = good_scr();
    json& ds = sas_ds(p, "thyristor");
    json die = {{"name", "A"}, {"electrical", ds["electrical"]}};
    die["electrical"]["circuitCommutatedTurnOffTime"] = json{{"nominal", 0.0}};
    ds["dies"] = json::array({die});
    ds.erase("electrical");
    CHECK(has(V.validate(p), "THY_TIME_POSITIVE", Severity::Impossible));
    // Neither field printed: the check is skipped, never passed.
    json none = good_scr();
    thy_el(none).erase("gateControlledTurnOnTime");
    thy_el(none).erase("circuitCommutatedTurnOffTime");
    CHECK(skipped_has(V.validate(none), "THY_TIME_POSITIVE"));
}

TEST_CASE("THY_TIME_BAND_ORDER: a t_gt / t_q band must read minimum <= nominal <= maximum",
          "[thyristor][ruling218]") {
    CHECK(!has_code(V.validate(good_scr()), "THY_TIME_BAND_ORDER"));
    for (const char* k : {"gateControlledTurnOnTime", "circuitCommutatedTurnOffTime"}) {
        INFO(k);
        auto with = [&](const json& t) { json p = good_scr(); thy_el(p)[k] = t; return V.validate(p); };
        CHECK(has(with({{"nominal", 7e-5}, {"maximum", 5e-5}}), "THY_TIME_BAND_ORDER", Severity::Impossible));
        CHECK(has(with({{"minimum", 8e-5}, {"nominal", 7e-5}}), "THY_TIME_BAND_ORDER", Severity::Impossible));
        // min > max with no nominal: one finding.
        CHECK(count_code(with({{"minimum", 1e-4}, {"maximum", 5e-5}}), "THY_TIME_BAND_ORDER") == 1);
        CHECK(!has_code(with({{"minimum", 5e-5}, {"nominal", 7e-5}, {"maximum", 1e-4}}), "THY_TIME_BAND_ORDER"));
        CHECK(!has_code(with({{"maximum", 1e-4}}), "THY_TIME_BAND_ORDER"));
    }
}

TEST_CASE("MOS_TIME_BAND_ORDER: each switching / body-diode recovery band must be ordered",
          "[semiconductors][mosfet][ruling218]") {
    const char* code = "MOS_TIME_BAND_ORDER";
    // LMG3422R030's printed bands, tf as {maximum} only: quiet.
    const Verdict good = V.validate(lmg3624(json::object(), lmg3422_times()));
    CHECK(!has_code(good, code));
    CHECK(!skipped_has(good, code));
    for (const char* k : {"turnOnDelay", "riseTime", "turnOffDelay", "fallTime", "reverseRecoveryTime"}) {
        INFO(k);
        json t = lmg3422_times();
        t[k] = {{"nominal", 5.2e-8}, {"maximum", 3.2e-8}};   // typ and max transposed
        const Verdict v = V.validate(lmg3624(json::object(), t));
        CHECK(has(v, code, Severity::Impossible));
        CHECK(count_code(v, code) == 1);
        CHECK_FALSE(v.valid);
        // A bare number has no printed ends to order.
        t[k] = 3.2e-8;
        CHECK(!has_code(V.validate(lmg3624(json::object(), t)), code));
    }
    // Per die (a dies[] entry reuses the package electrical shape).
    json two = lmg3624(json::object(), json::object());
    json& ds = two["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"];
    json die = {{"name", "high side"}, {"electrical", {{"drainSourceVoltage", 650}, {"onResistance", 0.248},
                                                      {"riseTime", {{"minimum", 4e-9}, {"maximum", 2.5e-9}}}}}};
    ds["dies"] = json::array({die});
    ds.erase("electrical");
    CHECK(has(V.validate(two), code, Severity::Impossible));
    // No timing field anywhere: skipped.
    CHECK(skipped_has(V.validate(lmg3624(json::object(), json::object())), code));
}

TEST_CASE("DIO_TRR_BAND_ORDER: a t_rr band must read minimum <= nominal <= maximum",
          "[semiconductors][diode][ruling218]") {
    const char* code = "DIO_TRR_BAND_ORDER";
    CHECK(has(V.validate(trr_diode({{"nominal", 5e-8}, {"maximum", 3.5e-8}})), code, Severity::Impossible));
    CHECK(has(V.validate(trr_diode({{"minimum", 4e-8}, {"maximum", 3.5e-8}})), code, Severity::Impossible));
    // Nexperia 1N4148W prints t_rr 4 ns max only: quiet.
    CHECK(!has_code(V.validate(trr_diode({{"maximum", 4e-9}})), code));
    CHECK(!has_code(V.validate(trr_diode({{"minimum", 1e-8}, {"nominal", 2.5e-8}, {"maximum", 3.5e-8}})), code));
    json none = trr_diode(json{{"maximum", 4e-9}});
    none["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"]["electrical"].erase("reverseRecoveryTime");
    CHECK(skipped_has(V.validate(none), code));
}

TEST_CASE("MOD_TIME_BAND_ORDER: a module switch position / co-pack diode band must be ordered",
          "[module][ruling218]") {
    const char* code = "MOD_TIME_BAND_ORDER";
    json p = power_module(false);
    json& el = p["semiconductor"]["module"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
    CHECK(skipped_has(V.validate(p), code));
    el["switch"].update(lmg3422_times());
    CHECK(!has_code(V.validate(p), code));
    el["switch"]["turnOffDelay"] = {{"nominal", 6.5e-8}, {"maximum", 4.4e-8}};
    CHECK(has(V.validate(p), code, Severity::Impossible));
    el["switch"]["turnOffDelay"] = {{"nominal", 4.4e-8}, {"maximum", 6.5e-8}};
    el["diode"] = {{"reverseRecoveryTime", {{"nominal", 5e-8}, {"maximum", 3e-8}}}};
    CHECK(has(V.validate(p), code, Severity::Impossible));
}

// ---- Alf ruling 231 (2026-12-26): diode V_F / I_R and the semiconductor R_th as
// PEAS dimensionWithTolerance ------------------------------------------------------
namespace {
json vf_diode(const json& electrical, const json& thermal = json()) {
    json p = json::parse(R"json({"semiconductor": {"diode": {"manufacturerInfo": {
      "name": "Vendor", "reference": "VF-TEST-1", "datasheetInfo": {
      "part": {"technology": "Si", "subType": "rectifier"},
      "electrical": {"reverseVoltage": 600, "forwardCurrent": 1}}}}}})json");
    json& ds = p["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"];
    ds["electrical"].update(electrical);
    if (!thermal.is_null()) ds["thermal"] = thermal;
    return p;
}
std::multiset<std::string> codes_of(const Verdict& v) {
    std::multiset<std::string> s;
    for (const auto& f : v.findings) s.insert(f.code);
    return s;
}
}  // namespace

TEST_CASE("scalar(): a {minimum, maximum} band resolves to its midpoint, as PEAS does",
          "[helpers][ruling231]") {
    // PEAS resolve_dimensional_values (NOMINAL): nominal, else (min+max)/2, else max, else min.
    json band = {{"minimum", 4.0}, {"maximum", 6.0}};
    CHECK(*scalar(&band, "b") == 5.0);
    json with_nom = {{"minimum", 4.0}, {"nominal", 4.5}, {"maximum", 6.0}};
    CHECK(*scalar(&with_nom, "b") == 4.5);
    json max_only = {{"maximum", 6.0}};
    CHECK(*scalar(&max_only, "b") == 6.0);
    json min_only = {{"minimum", 4.0}};
    CHECK(*scalar(&min_only, "b") == 4.0);
    json bare = 3.0;
    CHECK(*scalar(&bare, "b") == 3.0);
    json empty = json::object();
    CHECK_THROWS_AS(scalar(&empty, "b"), MalformedField);
}

TEST_CASE("Ruling 231: a {nominal: x} V_F / I_R / R_th gives the bare-x verdict",
          "[semiconductors][diode][ruling231]") {
    // The one-shot migration wraps every bare value as {"nominal": x}: all-nominal
    // rows must keep their findings exactly (here a Si V_F out of band, a leakage
    // above the forward rating, and a sane R_th).
    json bare = vf_diode({{"forwardVoltage", 0.02}, {"reverseLeakageCurrent", 2.0}},
                         {{"thermalResistanceJunctionAmbient", 80.0}});
    json wrapped = vf_diode({{"forwardVoltage", {{"nominal", 0.02}}},
                             {"reverseLeakageCurrent", {{"nominal", 2.0}}}},
                            {{"thermalResistanceJunctionAmbient", {{"nominal", 80.0}}}});
    const auto a = codes_of(V.validate(bare));
    const auto b = codes_of(V.validate(wrapped));
    CHECK(a == b);
    CHECK(a.count("DIO_VF_RANGE") == 1);
}

TEST_CASE("DIO_VF_BAND_ORDER / DIO_IR_BAND_ORDER: V_F and I_R bands read minimum <= nominal <= maximum",
          "[semiconductors][diode][ruling231]") {
    CHECK(has(V.validate(vf_diode({{"forwardVoltage", {{"nominal", 1.1}, {"maximum", 0.95}}}})),
              "DIO_VF_BAND_ORDER", Severity::Impossible));
    CHECK(has(V.validate(vf_diode({{"forwardVoltage", {{"minimum", 1.0}, {"maximum", 0.9}}}})),
              "DIO_VF_BAND_ORDER", Severity::Impossible));
    CHECK(has(V.validate(vf_diode({{"reverseLeakageCurrent", {{"nominal", 5e-6}, {"maximum", 1e-6}}}})),
              "DIO_IR_BAND_ORDER", Severity::Impossible));
    // A 1N4007-shaped row: V_F 1.1 V max only, I_R 5 uA max only -- quiet.
    Verdict ok = V.validate(vf_diode({{"forwardVoltage", {{"maximum", 1.1}}},
                                      {"reverseLeakageCurrent", {{"maximum", 5e-6}}}}));
    CHECK(!has_code(ok, "DIO_VF_BAND_ORDER"));
    CHECK(!has_code(ok, "DIO_IR_BAND_ORDER"));
    CHECK(!has_code(ok, "DIO_POSITIVITY"));
    Verdict none = V.validate(vf_diode(json::object()));
    CHECK(skipped_has(none, "DIO_VF_BAND_ORDER"));
    CHECK(skipped_has(none, "DIO_IR_BAND_ORDER"));
}

TEST_CASE("DIO_POSITIVITY: the printed minimum of a V_F / I_R band",
          "[semiconductors][diode][ruling231]") {
    // The resolved nominal is in range; the minimum beside it is not.
    CHECK(has(V.validate(vf_diode({{"forwardVoltage", {{"minimum", -0.1}, {"nominal", 0.7}}}})),
              "DIO_POSITIVITY", Severity::Impossible));
    CHECK(has(V.validate(vf_diode({{"reverseLeakageCurrent",
                                    {{"minimum", -1e-9}, {"nominal", 1e-6}, {"maximum", 5e-6}}}})),
              "DIO_POSITIVITY", Severity::Impossible));
    // A minimum printed alone is the resolved scalar: one finding, from the scalar test.
    Verdict lone = V.validate(vf_diode({{"reverseLeakageCurrent", {{"minimum", -1e-9}}}}));
    CHECK(std::count_if(lone.findings.begin(), lone.findings.end(),
                        [](const Finding& f) { return f.code == "DIO_POSITIVITY"; }) == 1);
}

TEST_CASE("GEN_RTH_POSITIVE / GEN_RTH_BAND_ORDER: every semiconductor R_th is > 0 and ordered",
          "[semiconductors][thermal][ruling231]") {
    const json elec = {{"forwardVoltage", {{"nominal", 0.7}}}};
    // GeneSiC GB01SLT12-214 prints R_thJL 7.72 C/W: quiet.
    Verdict ok = V.validate(vf_diode(elec, {{"thermalResistanceJunctionLead", {{"nominal", 7.72}}},
                                            {"thermalResistanceJunctionAmbient", {{"maximum", 250.0}}}}));
    CHECK(!has_code(ok, "GEN_RTH_POSITIVE"));
    CHECK(!has_code(ok, "GEN_RTH_BAND_ORDER"));
    for (const char* k : {"thermalResistanceJunctionCase", "thermalResistanceJunctionAmbient",
                          "thermalResistanceCaseSink", "thermalResistanceJunctionSolderPoint",
                          "thermalResistanceJunctionLead"}) {
        INFO(k);
        CHECK(has(V.validate(vf_diode(elec, {{k, {{"nominal", 0.0}}}})), "GEN_RTH_POSITIVE",
                  Severity::Impossible));
        CHECK(has(V.validate(vf_diode(elec, {{k, -3.0}})), "GEN_RTH_POSITIVE", Severity::Impossible));
        CHECK(has(V.validate(vf_diode(elec, {{k, {{"nominal", 3.0}, {"maximum", -1.0}}}})),
                  "GEN_RTH_POSITIVE", Severity::Impossible));
        CHECK(has(V.validate(vf_diode(elec, {{k, {{"nominal", 3.0}, {"maximum", 2.0}}}})),
                  "GEN_RTH_BAND_ORDER", Severity::Impossible));
    }
    // Per die as well as on the package block.
    json multi = vf_diode(elec);
    multi["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"]["dies"] =
        json::array({{{"thermal", {{"thermalResistanceJunctionCase", {{"nominal", -2.0}}}}}}});
    CHECK(has(V.validate(multi), "GEN_RTH_POSITIVE", Severity::Impossible));
    // A CTAS controller $refs the same PEAS JC / JA.
    json ctl = json::parse(R"json({"controller": {"manufacturerInfo": {"name": "V", "reference": "C1",
      "datasheetInfo": {"thermal": {"thermalResistanceJunctionAmbient": {"nominal": 0}}}}}})json");
    CHECK(has(V.validate(ctl), "GEN_RTH_POSITIVE", Severity::Impossible));
}

TEST_CASE("MOD_DIODE_BAND_ORDER: a module co-pack diode V_F / I_R band must be ordered",
          "[module][ruling231]") {
    const char* code = "MOD_DIODE_BAND_ORDER";
    json p = power_module(false);
    json& el = p["semiconductor"]["module"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
    CHECK(skipped_has(V.validate(p), code));
    el["diode"] = {{"forwardVoltage", {{"nominal", 1.5}, {"maximum", 1.8}}}};
    CHECK(!has_code(V.validate(p), code));
    el["diode"]["forwardVoltage"] = {{"nominal", 1.8}, {"maximum", 1.5}};
    CHECK(has(V.validate(p), code, Severity::Impossible));
    el["diode"]["forwardVoltage"] = {{"nominal", 1.5}};
    el["diode"]["reverseLeakageCurrent"] = {{"minimum", 1e-3}, {"maximum", 1e-4}};
    CHECK(has(V.validate(p), code, Severity::Impossible));
}

// ---- Alf ruling 235 (2026-12-26): checks tuned to one END of a band ask for it ------
// scalar() reads a {minimum, maximum} band at its midpoint since ruling 231. The TVS
// breakdown checks and the BJT hFE band were calibrated on the band's printed minimum,
// so they read it through scalar_toward(..., BandEnd::Minimum). The rows below are
// the catalogue rows whose verdict moved when those checks read the midpoint
// (179d9a8 snapshot), restated inline with their printed values.
TEST_CASE("scalar_toward(): PEAS resolve_dimensional_values with a MINIMUM / MAXIMUM preference",
          "[helpers][ruling235]") {
    json band = {{"minimum", 4.0}, {"maximum", 10.0}};
    CHECK(*scalar_toward(&band, BandEnd::Minimum, "b") == 4.0);
    CHECK(*scalar_toward(&band, BandEnd::Maximum, "b") == 10.0);
    // The preferred end, else nominal, else the other end.
    json nom_max = {{"nominal", 6.0}, {"maximum", 10.0}};
    CHECK(*scalar_toward(&nom_max, BandEnd::Minimum, "b") == 6.0);
    json max_only = {{"maximum", 10.0}};
    CHECK(*scalar_toward(&max_only, BandEnd::Minimum, "b") == 10.0);
    json min_only = {{"minimum", 4.0}};
    CHECK(*scalar_toward(&min_only, BandEnd::Maximum, "b") == 4.0);
    json bare = 3.0;
    CHECK(*scalar_toward(&bare, BandEnd::Minimum, "b") == 3.0);
    CHECK(!scalar_toward(nullptr, BandEnd::Minimum, "b"));
    json null_v = nullptr;
    CHECK(!scalar_toward(&null_v, BandEnd::Minimum, "b"));
    json empty = json::object();
    CHECK_THROWS_AS(scalar_toward(&empty, BandEnd::Minimum, "b"), MalformedField);
    json text = "4 V";
    CHECK_THROWS_AS(scalar_toward(&text, BandEnd::Minimum, "b"), MalformedField);
}

namespace {
json tvs_row(const char* sub, double vso, const json& vbr, double vcl) {
    json p = json::parse(R"json({"semiconductor":{"diode":{"manufacturerInfo":{
      "reference":"X","datasheetInfo":{"part":{"technology":"Si"},"electrical":{}}}}}})json");
    json& ds = p["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"];
    ds["part"]["subType"] = sub;
    ds["electrical"] = {{"standoffVoltage", vso}, {"breakdownVoltage", vbr},
                        {"clampingVoltage", vcl}};
    return p;
}
json hfe_row(const json& hfe, bool darlington) {
    json p = json::parse(R"json({"semiconductor":{"bjt":{"manufacturerInfo":{
      "reference":"X","datasheetInfo":{"part":{"subType":"npn","technology":"Si"},
      "electrical":{}}}}}})json");
    json& ds = p["semiconductor"]["bjt"]["manufacturerInfo"]["datasheetInfo"];
    ds["part"]["darlington"] = darlington;
    ds["electrical"]["dcCurrentGain"] = hfe;
    return p;
}
}  // namespace

TEST_CASE("Ruling 235: TVS ordering reads the printed V_BR minimum, not the band midpoint",
          "[semiconductors][diode][ruling235]") {
    // A clamp inside the printed breakdown band is quiet, as it was before ruling 231:
    // WE 82402305 (5 V / 6..9 V / 6.8 V), Bourns PTVS1-086C-H and PTVS2-086C-H
    // (86 V / 96..105 V / 99 V), TSC TESDH5V0B05P1Q1 (esd, 5 V / 7..12.5 V / 8.5 V).
    // At the midpoint (7.5, 100.5, 9.75 V) each read as clamp < breakdown.
    for (const json& p : {tvs_row("tvs", 5.0, {{"minimum", 6.0}, {"maximum", 9.0}}, 6.8),
                          tvs_row("tvs", 86.0, {{"minimum", 96.0}, {"maximum", 105.0}}, 99.0),
                          tvs_row("esd", 5.0, {{"minimum", 7.0}, {"maximum", 12.5}}, 8.5)})
        CHECK(!has_code(V.validate(p), "DIO_TVS_ORDERING"));
    // A clamp below the printed MINIMUM still fires (avalanche: impossible).
    CHECK(has(V.validate(tvs_row("tvs", 86.0, {{"minimum", 96.0}, {"maximum", 105.0}}, 95.0)),
              "DIO_TVS_ORDERING", Severity::Impossible));
    // The snapback guard band compares standoff with the V_BR minimum: 21..30 V on a
    // 24 V standoff is inside the band (Suspicious) though its midpoint 25.5 V is not.
    CHECK(has(V.validate(tvs_row("esd", 24.0, {{"minimum", 21.0}, {"maximum", 30.0}}, 40.0)),
              "DIO_TVS_ORDERING", Severity::Suspicious));
    // The clamp ratio divides by the V_BR minimum: 3.3..12 V with a 28 V clamp is
    // 8.5x the minimum (fires), 3.7x the midpoint.
    CHECK(has(V.validate(tvs_row("esd", 3.0, {{"minimum", 3.3}, {"maximum", 12.0}}, 28.0)),
              "DIO_TVS_CLAMP_RATIO", Severity::Suspicious));
}

TEST_CASE("Ruling 235: the BJT hFE band reads the printed hFE minimum",
          "[semiconductors][bjt][ruling235]") {
    // ST BUL49D (4..10), BUL7216 (4..11), MD2001FX (4.5..7): the minimum is below
    // the 5 floor; their midpoints (7, 7.5, 5.75) are not.
    for (const json& hfe : {json{{"minimum", 4.0}, {"maximum", 10.0}},
                            json{{"minimum", 4.0}, {"maximum", 11.0}},
                            json{{"minimum", 4.5}, {"maximum", 7.0}}})
        CHECK(has(V.validate(hfe_row(hfe, false)), "BJT_HFE_RANGE", Severity::Suspicious));
    // Darlingtons print maxima far above the 5e4 ceiling (onsemi SMMBT6427LT1G
    // 20,000..200,000, Central CMLT6427E 15,000..100,000): quiet, as before. Their
    // midpoints (110,000 and 57,500) would fire.
    CHECK(!has_code(V.validate(hfe_row({{"minimum", 20000.0}, {"maximum", 200000.0}}, true)),
                    "BJT_HFE_RANGE"));
    CHECK(!has_code(V.validate(hfe_row({{"minimum", 15000.0}, {"maximum", 100000.0}}, true)),
                    "BJT_HFE_RANGE"));
    // A typical printed on its own is still the value checked.
    CHECK(has(V.validate(hfe_row({{"nominal", 60000.0}}, true)), "BJT_HFE_RANGE",
              Severity::Suspicious));
}

// ---- Alf ruling 236 (2026-12-26): "use MKF method for decoding dimensionWithTolerance" -
// scalar(), scalar_toward() and the cohort screen's field value CALL PEAS
// resolve_dimensional_values; sign checks test every printed end; the zener test-power
// ceiling reads V_Z toward its minimum.
TEST_CASE("Ruling 236: scalar()/scalar_toward() give PEAS resolve_dimensional_values' answer",
          "[helpers][ruling236]") {
    using PD = PEAS::DimensionalValues;
    const std::vector<json> shapes = {
        json(3.0),
        json{{"nominal", 6.0}},
        json{{"minimum", 4.0}, {"maximum", 10.0}},
        json{{"minimum", 4.0}},
        json{{"maximum", 10.0}},
        json{{"nominal", 6.0}, {"maximum", 10.0}},
        json{{"minimum", 4.0}, {"nominal", 6.0}, {"maximum", 10.0}},
        json{{"minimum", -1.0}, {"maximum", 3.0}},
    };
    for (const json& s : shapes) {
        CHECK(*scalar(&s, "s") == PEAS::resolve_dimensional_values(s, PD::NOMINAL));
        CHECK(*scalar_toward(&s, BandEnd::Minimum, "s") ==
              PEAS::resolve_dimensional_values(s, PD::MINIMUM));
        CHECK(*scalar_toward(&s, BandEnd::Maximum, "s") ==
              PEAS::resolve_dimensional_values(s, PD::MAXIMUM));
    }
    // The resolver's refusal (no numeric member) is the typed shape error, as before.
    json empty = json::object();
    CHECK_THROWS_AS(scalar(&empty, "e"), MalformedField);
    json text_members = {{"nominal", "6 V"}};
    CHECK_THROWS_AS(scalar(&text_members, "e"), MalformedField);
    CHECK_THROWS_AS(scalar_toward(&text_members, BandEnd::Maximum, "e"), MalformedField);
    json text = "6 V";
    CHECK_THROWS_AS(scalar(&text, "e"), MalformedField);
    // A non-finite member is malformed whichever member the resolver would pick.
    json inf_min = {{"nominal", 6.0}, {"minimum", std::numeric_limits<double>::infinity()}};
    CHECK_THROWS_AS(scalar(&inf_min, "e"), MalformedField);
    json null_v = nullptr;
    CHECK(!scalar(&null_v, "e"));
    CHECK(!scalar(nullptr, "e"));
}

TEST_CASE("Ruling 236: the cohort screen reads a {minimum, maximum} band at the PEAS midpoint",
          "[corpus][ruling236]") {
    // Ten bare resistances 1.0..2.4 kOhm plus one band. A band whose MINIMUM sits in the
    // cohort but whose midpoint is ~5e8 is an outlier; a band whose minimum is 1 mOhm
    // but whose midpoint (1500.0005) sits in the cohort is not. Read at the minimum
    // (the pre-ruling order) both verdicts flip.
    auto recs_with = [](const json& bad_r) {
        std::vector<json> recs;
        for (double R : {1000., 1100., 1200., 1300., 1500., 1600., 1800., 2000., 2200., 2400.}) {
            json r = json::parse(R"json({"resistor":{"manufacturerInfo":{"name":"ACME",
              "reference":"R","datasheetInfo":{"part":{"series":"S"},
              "electrical":{"powerRating":0.1}}}}})json");
            r["resistor"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["resistance"] = R;
            recs.push_back(r);
        }
        json bad = json::parse(R"json({"resistor":{"manufacturerInfo":{"name":"ACME",
          "reference":"BAD","datasheetInfo":{"part":{"series":"S"},
          "electrical":{"powerRating":0.1}}}}})json");
        bad["resistor"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["resistance"] = bad_r;
        recs.push_back(bad);
        return recs;
    };
    auto bad_flagged = [](const std::vector<json>& recs) {
        auto f = validate_corpus(recs);
        return std::any_of(f.begin(), f.end(), [](const CorpusFinding& c) {
            return c.reference == "BAD" && c.code == "GEN_COHORT_OUTLIER";
        });
    };
    CHECK(bad_flagged(recs_with({{"minimum", 1000.0}, {"maximum", 1.0e9}})));
    CHECK_FALSE(bad_flagged(recs_with({{"minimum", 1.0e-3}, {"maximum", 3000.0}})));
    // A nominal is the value, whatever band is printed beside it.
    CHECK_FALSE(bad_flagged(recs_with({{"minimum", 1.0e-3}, {"nominal", 1500.0},
                                       {"maximum", 1.0e9}})));
}

TEST_CASE("Ruling 236: switch actuation positivity tests every printed end",
          "[switch][ruling236]") {
    // {minimum <= 0, maximum > 0}: the midpoint is positive, the minimum is impossible.
    for (const char* k : {"actuationForce", "actuationTorque", "actuationTravel"}) {
        json p = good_switch();
        swt_ds(p)["mechanical"][k] = {{"minimum", -0.5}, {"maximum", 2.5}};
        CHECK(has(V.validate(p), "SWT_POSITIVITY", Severity::Impossible));
        swt_ds(p)["mechanical"][k] = {{"minimum", 0.0}, {"maximum", 2.5}};
        CHECK(has(V.validate(p), "SWT_POSITIVITY", Severity::Impossible));
        // A positive band and a positive bare value stay quiet.
        swt_ds(p)["mechanical"][k] = {{"minimum", 0.5}, {"maximum", 2.5}};
        CHECK_FALSE(has_code(V.validate(p), "SWT_POSITIVITY"));
        swt_ds(p)["mechanical"][k] = 1.5;
        CHECK_FALSE(has_code(V.validate(p), "SWT_POSITIVITY"));
        // A bare non-positive value still fires, and a malformed one is still a shape error.
        swt_ds(p)["mechanical"][k] = 0.0;
        CHECK(has(V.validate(p), "SWT_POSITIVITY", Severity::Impossible));
        swt_ds(p)["mechanical"][k] = json::object();
        CHECK_THROWS_AS(V.validate(p), MalformedField);
    }
}

TEST_CASE("Ruling 236: a magnetic dimension band with a non-positive end is non-positive",
          "[magnetics][ruling236]") {
    const char* el = R"({"subtype":"inductor","inductance":{"nominal":1e-05},"dcResistance":{"maximum":0.05}})";
    // width {-0.001, 0.005}: midpoint 2 mm, minimum below zero.
    CHECK(has(V.validate(inductor("BANDNEG", el,
              R"({"length":{"nominal":0.005},"width":{"minimum":-0.001,"maximum":0.005},"height":{"nominal":0.003}})")),
              "MAG_DIM_NONPOSITIVE", Severity::Suspicious));
    CHECK(has(V.validate(inductor("BANDZERO", el,
              R"({"length":{"nominal":0.005},"width":{"nominal":0.005},"height":{"minimum":0.0,"maximum":0.004}})")),
              "MAG_DIM_NONPOSITIVE", Severity::Suspicious));
    CHECK_FALSE(has_code(V.validate(inductor("BANDOK", el,
              R"({"length":{"nominal":0.005},"width":{"minimum":0.004,"maximum":0.005},"height":{"nominal":0.003}})")),
              "MAG_DIM_NONPOSITIVE"));
}

TEST_CASE("Ruling 236: the zener test-power ceiling reads the printed V_Z minimum",
          "[semiconductors][diode][ruling236]") {
    auto zener = [](const json& vz, double izt, double pd) {
        json p = json::parse(R"json({"semiconductor":{"diode":{"manufacturerInfo":{
          "reference":"X","datasheetInfo":{"provenance":[{"source":"manufacturerDatasheet"}],
          "part":{"subType":"zener","technology":"Si"},"electrical":{}}}}}})json");
        json& e = p["semiconductor"]["diode"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
        e["breakdownVoltage"] = vz;
        e["zenerTestCurrent"] = izt;
        e["powerDissipation"] = pd;
        return p;
    };
    // V_Z 10..50 V at 10 mA on 0.12 W: 0.83x at the minimum (quiet), 2.5x at the
    // midpoint and 4.2x at the maximum.
    CHECK_FALSE(has_code(V.validate(zener({{"minimum", 10.0}, {"maximum", 50.0}}, 0.01, 0.12)),
                         "DIO_ZENER_TEST_POWER"));
    // Over the ceiling at the minimum too: fires.
    CHECK(has(V.validate(zener({{"minimum", 30.0}, {"maximum", 50.0}}, 0.01, 0.12)),
              "DIO_ZENER_TEST_POWER", Severity::Suspicious));
    // A nominal printed with only a maximum is the value read (minimum, else nominal).
    CHECK(has(V.validate(zener({{"nominal", 30.0}, {"maximum", 50.0}}, 0.01, 0.12)),
              "DIO_ZENER_TEST_POWER", Severity::Suspicious));
}

// DRAFT SAS R_DS(on) RFC (2026-12-27): onResistance as a PEAS dimensionWithTolerance, the printed typical in
// nominal and the guaranteed maximum in maximum. ROHM R6002END3TL1 prints typ 2.8 / max 3.4 Ohm.
TEST_CASE("MOS_RDSON_BAND_ORDER / MOS_RDSON_NONPOSITIVE: an R_DS(on) band is ordered and positive",
          "[semiconductors][mosfet][rdson]") {
    const char* order = "MOS_RDSON_BAND_ORDER";
    const char* sign = "MOS_RDSON_NONPOSITIVE";
    auto with = [&](const json& r) { return V.validate(lmg3624(json::object(), {{"onResistance", r}})); };
    for (const json& good : {json{{"nominal", 2.8}, {"maximum", 3.4}}, json{{"maximum", 3.4}}, json{{"nominal", 2.8}},
                             json{{"minimum", 2.0}, {"nominal", 2.8}, {"maximum", 3.4}}, json(0.155)}) {
        INFO(good.dump());
        const Verdict v = with(good);
        CHECK(!has_code(v, order));
        CHECK(!has_code(v, sign));
        CHECK(!skipped_has(v, order));
    }
    // typ and max transposed: one Impossible finding.
    const Verdict swapped = with({{"nominal", 3.4}, {"maximum", 2.8}});
    CHECK(has(swapped, order, Severity::Impossible));
    CHECK(count_code(swapped, order) == 1);
    CHECK_FALSE(swapped.valid);
    // min > max with no nominal: one finding.
    CHECK(count_code(with({{"minimum", 3.4}, {"maximum", 2.8}}), order) == 1);
    // A zero or negative end, in either form.
    CHECK(has(with({{"maximum", 0.0}}), sign, Severity::Impossible));
    CHECK(has(with({{"nominal", -2.8}, {"maximum", 3.4}}), sign, Severity::Impossible));
    CHECK(has(with(json(0.0)), sign, Severity::Impossible));
    CHECK(count_code(with({{"nominal", 0.0}, {"maximum", 0.0}}), sign) == 2);
    // Per die (a dies[] entry reuses the package electrical shape).
    json two = lmg3624(json::object(), json::object());
    json& ds = two["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"];
    ds["dies"] = json::array({json{{"name", "high side"},
                                   {"electrical", {{"drainSourceVoltage", 650},
                                                   {"onResistance", {{"nominal", 0.3}, {"maximum", 0.248}}}}}}});
    ds.erase("electrical");
    CHECK(has(V.validate(two), order, Severity::Impossible));
    // No R_DS(on) anywhere: skipped.
    json none = lmg3624(json::object(), json::object());
    none["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["electrical"].erase("onResistance");
    CHECK(skipped_has(V.validate(none), order));
    CHECK(skipped_has(V.validate(none), sign));
}

TEST_CASE("MOD_RDSON_BAND_ORDER / MOD_RDSON_NONPOSITIVE: a MOSFET-module switch R_DS(on) band",
          "[module][rdson]") {
    json p = power_module(false);
    json& sw = p["semiconductor"]["module"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["switch"];
    CHECK(!has_code(V.validate(p), "MOD_RDSON_BAND_ORDER"));
    sw["onResistance"] = {{"nominal", 0.0042}, {"maximum", 0.0055}};
    CHECK(!has_code(V.validate(p), "MOD_RDSON_BAND_ORDER"));
    sw["onResistance"] = {{"nominal", 0.0055}, {"maximum", 0.0042}};
    CHECK(has(V.validate(p), "MOD_RDSON_BAND_ORDER", Severity::Impossible));
    sw["onResistance"] = {{"maximum", -0.0042}};
    CHECK(has(V.validate(p), "MOD_RDSON_NONPOSITIVE", Severity::Impossible));
    sw.erase("onResistance");
    CHECK(skipped_has(V.validate(p), "MOD_RDSON_BAND_ORDER"));
}

// SAS onResistancePoints[] / gateChargePoints[] (Alf 2026-12-27, folded into the R_DS(on) landing). Fixture: SAS
// example 13, Vishay Si4896DY (doc 71300): R_DS(on) typ 13.5 / max 16.5 mOhm at V_GS 10 V, I_D 10 A and typ 17.5 /
// max 22 mOhm at 6.0 V, 8.0 A (T_J 25 C); Q_g typ 34 / max 41 nC, Q_gs 7.5, Q_gd 11 nC at V_DS 40 V, V_GS 10 V,
// I_D 10 A. Headline: onResistance {"maximum": 0.0165} at 10 V / 10 A, totalGateCharge 34 nC (no V_GS stored).
namespace {
json& rpts(json& p) { return mos_el(p)["onResistancePoints"]; }
json& qpts(json& p) { return mos_el(p)["gateChargePoints"]; }
const char* const kRCodes[] = {"MOS_RDSON_POINTS_HEADLINE", "MOS_RDSON_POINTS_DUPLICATE",
                               "MOS_RDSON_POINTS_NONPOSITIVE", "MOS_RDSON_POINTS_BAND_ORDER", "MOS_RDSON_VGS_TREND"};
const char* const kQCodes[] = {"MOS_GATE_CHARGE_POINTS_HEADLINE", "MOS_GATE_CHARGE_POINTS_DUPLICATE",
                               "MOS_GATE_CHARGE_POINTS_NONPOSITIVE", "MOS_GATE_CHARGE_POINTS_BAND_ORDER"};
}  // namespace

TEST_CASE("MOS_RDSON_POINTS_*: the R_DS(on) points agree with the headline and with each other",
          "[semiconductors][mosfet][rdson][points]") {
    {
        json p = si4896dy();
        REQUIRE(rpts(p).size() == 2);
        const Verdict v = V.validate(p);
        for (const char* c : kRCodes) {
            INFO(c);
            CHECK(!has_code(v, c));
            CHECK(!skipped_has(v, c));
        }
    }
    // The headline prints both ends of the 10 V point, or the 6 V point with its own conditions: quiet.
    for (const json& hl : {json{{"onResistance", {{"nominal", 0.0135}, {"maximum", 0.0165}}}},
                           json{{"onResistance", {{"maximum", 0.022}}}, {"onResistanceVgs", 6.0}, {"onResistanceId", 8.0}}}) {
        INFO(hl.dump());
        json p = si4896dy();
        mos_el(p).update(hl);
        CHECK(!has_code(V.validate(p), "MOS_RDSON_POINTS_HEADLINE"));
    }
    // A headline that is no point: a value no point prints, an end the point does not print, the right value at
    // the wrong V_GS, or at an I_D the point contradicts.
    for (const json& hl : {json{{"onResistance", {{"maximum", 0.017}}}},
                           json{{"onResistance", {{"minimum", 0.0165}}}},
                           json{{"onResistance", {{"nominal", 0.0135}, {"maximum", 0.0166}}}},
                           json{{"onResistanceVgs", 6.0}},
                           json{{"onResistanceId", 8.0}}}) {
        INFO(hl.dump());
        json p = si4896dy();
        mos_el(p).update(hl);
        const Verdict v = V.validate(p);
        CHECK(has(v, "MOS_RDSON_POINTS_HEADLINE", Severity::Impossible));
        CHECK(count_code(v, "MOS_RDSON_POINTS_HEADLINE") == 1);
    }
    // The same row twice (same V_GS, I_D and T_J), whatever its value.
    {
        json p = si4896dy();
        json dup = rpts(p)[1];
        dup["onResistance"] = {{"maximum", 0.025}};
        rpts(p).push_back(dup);
        CHECK(has(V.validate(p), "MOS_RDSON_POINTS_DUPLICATE", Severity::Impossible));
        // A different T_J is a different row (125 C prints a higher R_DS(on)): quiet.
        rpts(p)[2]["junctionTemperature"] = 125;
        rpts(p)[2]["onResistance"] = {{"maximum", 0.035}};
        CHECK(!has_code(V.validate(p), "MOS_RDSON_POINTS_DUPLICATE"));
    }
    // Sign and band order within a point.
    {
        json p = si4896dy();
        rpts(p)[1]["onResistance"] = {{"nominal", 0.0}, {"maximum", 0.022}};
        CHECK(has(V.validate(p), "MOS_RDSON_POINTS_NONPOSITIVE", Severity::Impossible));
        rpts(p)[1]["onResistance"] = {{"nominal", 0.03}, {"maximum", 0.022}};
        const Verdict v = V.validate(p);
        CHECK(has(v, "MOS_RDSON_POINTS_BAND_ORDER", Severity::Impossible));
        CHECK(!has_code(v, "MOS_RDSON_POINTS_NONPOSITIVE"));
    }
    // Trend: at the same I_D and T_J, the 6 V row below the 10 V row is suspicious, one finding per shared end.
    {
        json p = si4896dy();
        rpts(p)[1]["drainCurrent"] = 10;
        CHECK(!has_code(V.validate(p), "MOS_RDSON_VGS_TREND"));  // 17.5/22 at 6 V above 13.5/16.5 at 10 V
        rpts(p)[0]["onResistance"] = {{"nominal", 0.019}, {"maximum", 0.024}};
        mos_el(p)["onResistance"] = {{"maximum", 0.024}};
        const Verdict v = V.validate(p);
        CHECK(has(v, "MOS_RDSON_VGS_TREND", Severity::Suspicious));
        CHECK(count_code(v, "MOS_RDSON_VGS_TREND") == 2);
        CHECK(!has_code(v, "MOS_RDSON_POINTS_HEADLINE"));
        // At different I_D (the sheet's own 10 A vs 8 A rows) the rows are not compared.
        rpts(p)[1]["drainCurrent"] = 8.0;
        CHECK(!has_code(V.validate(p), "MOS_RDSON_VGS_TREND"));
    }
    // P-channel: magnitudes of V_GS.
    {
        json p = si4896dy();
        rpts(p)[0]["gateSourceVoltage"] = -10;
        rpts(p)[1]["gateSourceVoltage"] = -4.5;
        rpts(p)[1]["drainCurrent"] = 10;
        rpts(p)[1]["onResistance"] = {{"nominal", 0.012}, {"maximum", 0.015}};
        mos_el(p)["onResistanceVgs"] = -10;
        CHECK(has(V.validate(p), "MOS_RDSON_VGS_TREND", Severity::Suspicious));
    }
    // Per die, with the die's own headline.
    {
        json p = si4896dy();
        json el = mos_el(p);
        el["onResistance"] = {{"maximum", 0.017}};
        mos_ds(p)["dies"] = json::array({json{{"name", "Q1"}, {"subType", "nChannel"}, {"electrical", el}},
                                         json{{"name", "Q2"}, {"subType", "nChannel"}, {"electrical", mos_el(p)}}});
        mos_ds(p).erase("electrical");
        const Verdict v = V.validate(p);
        CHECK(count_code(v, "MOS_RDSON_POINTS_HEADLINE") == 1);
    }
    // A point that is not an object, or has no numeric V_GS, is malformed data.
    {
        json p = si4896dy();
        rpts(p)[1].erase("gateSourceVoltage");
        CHECK_THROWS_AS(V.validate(p), MalformedField);
        json q = si4896dy();
        rpts(q)[1] = 0.022;
        CHECK_THROWS_AS(V.validate(q), MalformedField);
    }
    // No points anywhere: skipped.
    {
        const Verdict v = V.validate(lmg3624(json::object(), json::object()));
        for (const char* c : kRCodes) CHECK(skipped_has(v, c));
    }
}

TEST_CASE("MOS_GATE_CHARGE_POINTS_*: the gate-charge points agree with the headline and with each other",
          "[semiconductors][mosfet][points]") {
    {
        json p = si4896dy();
        REQUIRE(qpts(p).size() == 1);
        const Verdict v = V.validate(p);
        for (const char* c : kQCodes) {
            INFO(c);
            CHECK(!has_code(v, c));
            CHECK(!skipped_has(v, c));
        }
        // The headline Q_g is the point's maximum end (41 nC), at the point's V_GS: quiet.
        mos_el(p)["totalGateCharge"] = 4.1e-08;
        mos_el(p)["totalGateChargeVgs"] = 10;
        CHECK(!has_code(V.validate(p), "MOS_GATE_CHARGE_POINTS_HEADLINE"));
    }
    // Headline Q_g no point prints, or printed at a V_GS with no point.
    for (const json& hl : {json{{"totalGateCharge", 3.5e-08}}, json{{"totalGateChargeVgs", 4.5}}}) {
        INFO(hl.dump());
        json p = si4896dy();
        mos_el(p).update(hl);
        const Verdict v = V.validate(p);
        CHECK(has(v, "MOS_GATE_CHARGE_POINTS_HEADLINE", Severity::Impossible));
        CHECK(count_code(v, "MOS_GATE_CHARGE_POINTS_HEADLINE") == 1);
    }
    // Headline Q_gs / Q_gd: checked when a point carries the quantity, not when none does.
    {
        json p = si4896dy();
        mos_el(p)["gateSourceCharge"] = 8e-09;
        CHECK(has(V.validate(p), "MOS_GATE_CHARGE_POINTS_HEADLINE", Severity::Impossible));
        qpts(p)[0].erase("gateSourceCharge");
        CHECK(!has_code(V.validate(p), "MOS_GATE_CHARGE_POINTS_HEADLINE"));
        mos_el(p)["gateDrainCharge"] = 1.2e-08;
        CHECK(has(V.validate(p), "MOS_GATE_CHARGE_POINTS_HEADLINE", Severity::Impossible));
    }
    // A second point at 4.5 V is a different row; the same conditions twice is a duplicate.
    {
        json p = si4896dy();
        json lo = qpts(p)[0];
        lo["gateSourceVoltage"] = 4.5;
        lo["totalGateCharge"] = {{"nominal", 1.8e-08}};
        qpts(p).push_back(lo);
        CHECK(!has_code(V.validate(p), "MOS_GATE_CHARGE_POINTS_DUPLICATE"));
        qpts(p)[1]["gateSourceVoltage"] = 10;
        CHECK(has(V.validate(p), "MOS_GATE_CHARGE_POINTS_DUPLICATE", Severity::Impossible));
    }
    // Sign and band order within a point.
    {
        json p = si4896dy();
        qpts(p)[0]["gateDrainCharge"] = {{"nominal", -1.1e-08}};
        CHECK(has(V.validate(p), "MOS_GATE_CHARGE_POINTS_NONPOSITIVE", Severity::Impossible));
        json q = si4896dy();
        qpts(q)[0]["totalGateCharge"] = {{"nominal", 4.1e-08}, {"maximum", 3.4e-08}};
        mos_el(q)["totalGateCharge"] = 4.1e-08;
        const Verdict v = V.validate(q);
        CHECK(has(v, "MOS_GATE_CHARGE_POINTS_BAND_ORDER", Severity::Impossible));
        CHECK(!has_code(v, "MOS_GATE_CHARGE_POINTS_HEADLINE"));
    }
    // No points anywhere: skipped.
    {
        const Verdict v = V.validate(lmg3624(json::object(), json::object()));
        for (const char* c : kQCodes) CHECK(skipped_has(v, c));
    }
}

TEST_CASE("MOD_RDSON_POINTS_* / MOD_GATE_CHARGE_POINTS_*: a MOSFET-module switch position", "[module][points]") {
    json p = power_module(false);
    json& sw = p["semiconductor"]["module"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["switch"];
    CHECK(skipped_has(V.validate(p), "MOD_RDSON_POINTS_HEADLINE"));
    sw["onResistance"] = {{"nominal", 0.0042}, {"maximum", 0.0055}};
    sw["onResistanceVgs"] = 18;
    sw["onResistancePoints"] = json::array({json{{"gateSourceVoltage", 18}, {"onResistance", sw["onResistance"]}},
                                            json{{"gateSourceVoltage", 15}, {"onResistance", {{"nominal", 0.0051}}}}});
    sw["totalGateCharge"] = 9e-07;
    sw["gateChargePoints"] = json::array({json{{"gateSourceVoltage", 18}, {"totalGateCharge", {{"nominal", 9e-07}}}}});
    {
        const Verdict v = V.validate(p);
        for (const char* c : {"MOD_RDSON_POINTS_HEADLINE", "MOD_RDSON_VGS_TREND", "MOD_GATE_CHARGE_POINTS_HEADLINE"}) {
            INFO(c);
            CHECK(!has_code(v, c));
            CHECK(!skipped_has(v, c));
        }
    }
    sw["onResistanceVgs"] = 15;
    CHECK(has(V.validate(p), "MOD_RDSON_POINTS_HEADLINE", Severity::Impossible));
    sw["onResistanceVgs"] = 18;
    sw["onResistancePoints"][1]["onResistance"] = {{"nominal", 0.0040}};
    CHECK(has(V.validate(p), "MOD_RDSON_VGS_TREND", Severity::Suspicious));
    sw["totalGateCharge"] = 8e-07;
    CHECK(has(V.validate(p), "MOD_GATE_CHARGE_POINTS_HEADLINE", Severity::Impossible));
}

// ---------------------------------------------------------------------------
// SAS currentRatingPoint.reference (Alf 2026-12-27): a point is case-referred (T_C,
// also when `reference` is absent) or heatsink-referred (T_H, Infineon XHP "I_D 1000 A
// at T_H = 45 C"). A heatsink point is never read as a case rating.
// ---------------------------------------------------------------------------

TEST_CASE("current_rating_points: reference absent/case/heatsink, unknown refused",
          "[rating-points][heatsink]") {
    json l = json::parse(R"([{"value":195,"temperature":25},
                              {"value":138,"temperature":100,"reference":"case"},
                              {"value":1000,"temperature":45,"reference":"heatsink"}])");
    auto p = current_rating_points(&l, "id");
    REQUIRE(p.size() == 3);
    CHECK(p[0].reference == RatingReference::Case);
    CHECK(p[1].reference == RatingReference::Case);
    CHECK(p[2].reference == RatingReference::Heatsink);
    CHECK(p[2].value == 1000.0);
    CHECK(p[2].temperature == 45.0);
    // case_rated_points keeps only the case points.
    auto c = case_rated_points(&l, "id");
    REQUIRE(c.size() == 2);
    CHECK(c[1].temperature == 100.0);
    for (const char* bad : {R"([{"value":1,"temperature":45,"reference":"ambient"}])",
                            R"([{"value":1,"temperature":45,"reference":"Heatsink"}])",
                            R"([{"value":1,"temperature":45,"reference":null}])",
                            R"([{"value":1,"temperature":45,"reference":1}])"}) {
        json b = json::parse(bad);
        CHECK_THROWS_AS(current_rating_points(&b, "id"), MalformedField);
        CHECK_THROWS_AS(case_rating_at_25c(&b, "id"), MalformedField);
    }
}

TEST_CASE("case_rating_at_25c: only a case point at 25 C, never a heatsink one",
          "[rating-points][heatsink]") {
    json n = json::parse("75");
    CHECK(case_rating_at_25c(&n, "id") == std::optional<double>(75.0));
    json c25 = json::parse(R"([{"value":195,"temperature":25},{"value":138,"temperature":100}])");
    CHECK(case_rating_at_25c(&c25, "id") == std::optional<double>(195.0));
    // A heatsink point at 25 C is NOT the T_C = 25 C rating.
    json h25 = json::parse(R"([{"value":1000,"temperature":25,"reference":"heatsink"}])");
    CHECK_FALSE(case_rating_at_25c(&h25, "id").has_value());
    json h45 = json::parse(R"([{"value":1000,"temperature":45,"reference":"heatsink"}])");
    CHECK_FALSE(case_rating_at_25c(&h45, "id").has_value());
    json c100 = json::parse(R"([{"value":138,"temperature":100}])");
    CHECK_FALSE(case_rating_at_25c(&c100, "id").has_value());
    json absent = nullptr;
    CHECK_FALSE(case_rating_at_25c(&absent, "id").has_value());
    json clash = json::parse(R"([{"value":195,"temperature":25},{"value":190,"temperature":25,"reference":"case"}])");
    CHECK_THROWS_AS(case_rating_at_25c(&clash, "id"), MalformedField);
}

TEST_CASE("MOSFET: a heatsink-referred I_D never enters the case-25 C checks",
          "[mosfet][heatsink]") {
    // Si7450DP pulses 40 A. A continuous 60 A read as the case rating trips MOS_IPULSE_VS_IDC
    // (and MOS_AMB_ABOVE_CASE cannot fire: 60 A is above every ambient row).
    json p = si7450dp();
    mos_el(p)["continuousDrainCurrent"] = json::parse(R"([{"value":60,"temperature":25}])");
    CHECK(has(V.validate(p), "MOS_IPULSE_VS_IDC", Severity::Impossible));
    // The same 60 A referred to the heatsink is not a case rating: no finding, and the
    // case-25 C checks are named as skipped.
    mos_el(p)["continuousDrainCurrent"] =
        json::parse(R"([{"value":60,"temperature":25,"reference":"heatsink"}])");
    Verdict v = V.validate(p);
    CHECK_FALSE(has_code(v, "MOS_IPULSE_VS_IDC"));
    for (const char* c : {"MOS_IPULSE_VS_IDC", "MOS_IDC_VS_THERMAL", "MOS_PD_VS_IDC",
                          "MOS_AMB_ABOVE_CASE", "MOS_TA_IN_TC_FIELD"})
        CHECK(std::find(v.skipped.begin(), v.skipped.end(), c) != v.skipped.end());
    // A heatsink point BELOW an ambient row is not compared with it either (the
    // ambient 10 s row at T_A = 25 C is 5.3 A).
    mos_el(p)["continuousDrainCurrent"] =
        json::parse(R"([{"value":5,"temperature":25,"reference":"heatsink"}])");
    CHECK_FALSE(has_code(V.validate(p), "MOS_AMB_ABOVE_CASE"));
    mos_el(p)["continuousDrainCurrent"] = json::parse(R"([{"value":5,"temperature":25}])");
    CHECK(has(V.validate(p), "MOS_AMB_ABOVE_CASE", Severity::Impossible));
    // An unknown reference is a typed error, never a pass.
    mos_el(p)["continuousDrainCurrent"] =
        json::parse(R"([{"value":5,"temperature":25,"reference":"ambient"}])");
    CHECK_THROWS_AS(V.validate(p), MalformedField);
}

TEST_CASE("IGBT: a heatsink-referred I_C is labelled T_H and an unknown reference throws",
          "[igbt][heatsink]") {
    json z = json::parse(R"json({"semiconductor":{"igbt":{"manufacturerInfo":{
      "reference":"X","datasheetInfo":{"electrical":{"collectorEmitterVoltage":1200,
        "continuousCollectorCurrent":[{"value":0,"temperature":45,"reference":"heatsink"}]}}}}}})json");
    Verdict v = V.validate(z);
    const Finding* f = find_code(v, "IGBT_POSITIVITY");
    REQUIRE(f != nullptr);
    CHECK(f->message.find("at T_H=45 C") != std::string::npos);
    CHECK(f->message.find("Tc=") == std::string::npos);
    json& pt = z["semiconductor"]["igbt"]["manufacturerInfo"]["datasheetInfo"]["electrical"]
                ["continuousCollectorCurrent"][0];
    pt["reference"] = "ambient";
    CHECK_THROWS_AS(V.validate(z), MalformedField);
}

// ---------------------------------------------------------------------------
// SAS currentRatingPoint.reference "junction" (Alf 2026-12-27): TI LMG3410R070 prints
// "continuous drain current 40 A at T_J = 25 C, 30 A at T_J = 100 C". A junction point
// is never read as a case rating.
// ---------------------------------------------------------------------------

TEST_CASE("current_rating_points: junction parsed; case_rating_at_25c never returns it",
          "[rating-points][junction]") {
    json l = json::parse(R"([{"value":40,"temperature":25,"reference":"junction"},
                              {"value":30,"temperature":100,"reference":"junction"}])");
    auto p = current_rating_points(&l, "id");
    REQUIRE(p.size() == 2);
    CHECK(p[0].reference == RatingReference::Junction);
    CHECK(p[1].reference == RatingReference::Junction);
    CHECK(p[1].value == 30.0);
    CHECK(p[1].temperature == 100.0);
    CHECK(case_rated_points(&l, "id").empty());
    // A junction point at 25 C is NOT the T_C = 25 C rating.
    CHECK_FALSE(case_rating_at_25c(&l, "id").has_value());
    // Beside a case point at 25 C, the case point is the one returned, and a junction
    // point at 25 C with another value is not a clash.
    json mixed = json::parse(R"([{"value":40,"temperature":25,"reference":"junction"},
                                  {"value":35,"temperature":25}])");
    CHECK(case_rating_at_25c(&mixed, "id") == std::optional<double>(35.0));
    for (const char* bad : {R"([{"value":1,"temperature":25,"reference":"Junction"}])",
                            R"([{"value":1,"temperature":25,"reference":"tj"}])"}) {
        json b = json::parse(bad);
        CHECK_THROWS_AS(current_rating_points(&b, "id"), MalformedField);
    }
}

TEST_CASE("MOSFET: a junction-referred I_D never enters the case-25 C checks",
          "[mosfet][junction]") {
    // Si7450DP pulses 40 A: 60 A read as the case rating trips MOS_IPULSE_VS_IDC.
    json p = si7450dp();
    mos_el(p)["continuousDrainCurrent"] =
        json::parse(R"([{"value":60,"temperature":25,"reference":"junction"}])");
    Verdict v = V.validate(p);
    CHECK_FALSE(has_code(v, "MOS_IPULSE_VS_IDC"));
    for (const char* c : {"MOS_IPULSE_VS_IDC", "MOS_IDC_VS_THERMAL", "MOS_PD_VS_IDC",
                          "MOS_AMB_ABOVE_CASE", "MOS_TA_IN_TC_FIELD"})
        CHECK(std::find(v.skipped.begin(), v.skipped.end(), c) != v.skipped.end());
    // Below the 5.3 A ambient row a junction point is not compared with it either.
    mos_el(p)["continuousDrainCurrent"] =
        json::parse(R"([{"value":5,"temperature":25,"reference":"junction"}])");
    CHECK_FALSE(has_code(V.validate(p), "MOS_AMB_ABOVE_CASE"));
}

TEST_CASE("IGBT: a junction-referred I_C is labelled T_J, never Tc", "[igbt][junction]") {
    json z = json::parse(R"json({"semiconductor":{"igbt":{"manufacturerInfo":{
      "reference":"X","datasheetInfo":{"electrical":{"collectorEmitterVoltage":1200,
        "continuousCollectorCurrent":[{"value":0,"temperature":100,"reference":"junction"}]}}}}}})json");
    Verdict v = V.validate(z);
    const Finding* f = find_code(v, "IGBT_POSITIVITY");
    REQUIRE(f != nullptr);
    CHECK(f->message.find("at T_J=100 C") != std::string::npos);
    CHECK(f->message.find("Tc=") == std::string::npos);
}

// ---------------------------------------------------------------------------
// Current-rating points keep the printed sign (Alf 2026-12-27): on a P-channel part a
// point's value is negative, as the bare number is. The point helpers pass it through
// signed and every check compares magnitudes.
// ---------------------------------------------------------------------------

namespace {
json si7450dp_as_p_channel() {
    json p = si7450dp();
    mos_ds(p)["part"]["subType"] = "pChannel";
    json& e = mos_el(p);
    for (const char* k : {"drainSourceVoltage", "pulsedDrainCurrent", "bodyDiodeForwardVoltage"}) {
        if (e[k].is_number()) {
            e[k] = -e[k].get<double>();
            continue;
        }
        // V_SD is a dimensionWithTolerance (SAS 9f2ae5a, ruling 231): negate the band, so its
        // minimum and maximum swap ends.
        json neg = json::object();
        if (e[k].contains("nominal")) neg["nominal"] = -e[k]["nominal"].get<double>();
        if (e[k].contains("minimum")) neg["maximum"] = -e[k]["minimum"].get<double>();
        if (e[k].contains("maximum")) neg["minimum"] = -e[k]["maximum"].get<double>();
        e[k] = neg;
    }
    if (e.contains("ambientRatings"))
        for (auto& r : e["ambientRatings"])
            for (auto& pt : r["points"])
                for (const char* k : {"continuousDrainCurrent", "bodyDiodeContinuousCurrent"})
                    if (pt.contains(k)) pt[k] = -pt[k].get<double>();
    return p;
}
}  // namespace

TEST_CASE("P-channel I_D points: signed value passed through, compared by magnitude",
          "[mosfet][rating-points][p-channel]") {
    const json l = json::parse(R"([{"value":-60,"temperature":25},{"value":-40,"temperature":100}])");
    REQUIRE(case_rating_at_25c(&l, "continuousDrainCurrent").has_value());
    CHECK(*case_rating_at_25c(&l, "continuousDrainCurrent") == -60.0);

    json p = si7450dp_as_p_channel();
    // |I_DM| 40 A below a case-25 point of |-60| A: impossible, as for the bare -60.
    mos_el(p)["continuousDrainCurrent"] = json::parse(R"([{"value":-60,"temperature":25}])");
    CHECK(has(V.validate(p), "MOS_IPULSE_VS_IDC", Severity::Impossible));
    mos_el(p)["continuousDrainCurrent"] = -60.0;
    CHECK(has(V.validate(p), "MOS_IPULSE_VS_IDC", Severity::Impossible));
    // |-19.8| A at T_C = 25 C (the sheet's rating, negated): no pulsed or ambient finding.
    mos_el(p)["continuousDrainCurrent"] = json::parse(R"([{"value":-19.8,"temperature":25}])");
    Verdict v = V.validate(p);
    CHECK_FALSE(has_code(v, "MOS_IPULSE_VS_IDC"));
    CHECK_FALSE(has_code(v, "MOS_AMB_ABOVE_CASE"));
    // |-5| A at T_C = 25 C is below the 5.3 A ambient row: impossible by magnitude.
    mos_el(p)["continuousDrainCurrent"] = json::parse(R"([{"value":-5,"temperature":25}])");
    CHECK(has(V.validate(p), "MOS_AMB_ABOVE_CASE", Severity::Impossible));
}

// --- EMAS protection: polymerProtectedZener (EMAS polyzen-family 62a0841) ---------------
// A Zener clamp with a series polymer PTC layer in one package (Littelfuse PolyZen). The
// fixtures are the thirteen catalogue records built from the maker's product specifications
// (seven LS, three YC and three YM parts; the ratings are page 3 of each), inline and whole:
// Blade Runner reads no schema, and the sibling EMAS checkout may predate the family. Every
// passing value below is a printed one, named with its part; every failing one changes
// exactly the field its rule reads. This block is self-contained (names start with pz_).
namespace {
const char* const kPzRecords[] = {
    R"pz({"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN056V130A16YM", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen056v130a16ym-product-specification?assetguid=12d42728-b509-4578-812c-fcf566aa871c", "datasheetInfo": {"part": {"partNumber": "ZEN056V130A16YM", "series": "YC/YM", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 5.35, "maximum": 5.85}, "zenerTestCurrent": 0.01, "leakageCurrent": {"maximum": 0.01}, "leakageCurrentVoltage": 5.25, "holdCurrent": 1.3, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.11}, "maximumResistanceAfterTrip": 0.16, "interruptVoltage": 14, "interruptVoltageTestCurrent": 3, "maximumInputVoltage": {"positive": {"voltage": 20, "testCurrent": 3}, "negative": {"voltage": 14, "testCurrent": 3}}, "faultCurrent": {"positive": {"current": 3, "testVoltage": 16}, "negative": {"current": 40, "testVoltage": 12}}, "peakPulseCurrent": {"current": 150, "waveform": "8/20"}, "esdVoltageContact": 30000, "esdVoltageAir": 30000, "maximumTrippedPowerDissipation": 1.0, "maximumTrippedPowerDissipationVoltage": 20}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.003, "nominal": 0.0032, "maximum": 0.0034}, "width": {"minimum": 0.0023, "nominal": 0.0025, "maximum": 0.0027}, "height": {"minimum": 0.0011, "nominal": 0.0012, "maximum": 0.0013}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN056V130A16YM Product Specification, SCD28651 rev C, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen056v130a16ym-product-specification?assetguid=12d42728-b509-4578-812c-fcf566aa871c", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN056V130A16YM (Series: YC/YM)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/yc-ym/zen056v130a16ym", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}})pz",
    R"pz({"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN056V130A24YC", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen056v130a24yc-product-specification?assetguid=1cd6770e-b485-4c1d-9976-e25fc515b03c", "datasheetInfo": {"part": {"partNumber": "ZEN056V130A24YC", "series": "YC/YM", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 5.35, "maximum": 5.85}, "zenerTestCurrent": 0.1, "leakageCurrent": {"maximum": 0.01}, "leakageCurrentVoltage": 5.25, "holdCurrent": 1.3, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.11}, "maximumResistanceAfterTrip": 0.17, "interruptVoltage": 24, "interruptVoltageTestCurrent": 3, "maximumInputVoltage": {"positive": {"voltage": 30, "testCurrent": 3}, "negative": {"voltage": 24, "testCurrent": 3}}, "faultCurrent": {"positive": {"current": 4, "testVoltage": 24}, "negative": {"current": 40, "testVoltage": 16}}, "peakPulseCurrent": {"current": 160, "waveform": "8/20"}, "esdVoltageContact": 30000, "esdVoltageAir": 30000, "maximumTrippedPowerDissipation": 1.0, "maximumTrippedPowerDissipationVoltage": 24}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.0048, "nominal": 0.005, "maximum": 0.0052}, "width": {"minimum": 0.0038, "nominal": 0.004, "maximum": 0.0042}, "height": {"minimum": 0.0012, "nominal": 0.0013, "maximum": 0.0014}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN056V130A24YC Product Specification, SCD28889 rev A, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen056v130a24yc-product-specification?assetguid=1cd6770e-b485-4c1d-9976-e25fc515b03c", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN056V130A24YC (Series: YC/YM)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/yc-ym/zen056v130a24yc", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}})pz",
    R"pz({"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN056V175A12YM", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen056v175a12ym-product-specification?assetguid=41715262-145c-4350-bfdb-a70d0aab6b46", "datasheetInfo": {"part": {"partNumber": "ZEN056V175A12YM", "series": "YC/YM", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 5.35, "maximum": 5.85}, "zenerTestCurrent": 0.1, "leakageCurrent": {"maximum": 0.01}, "leakageCurrentVoltage": 5.25, "holdCurrent": 1.75, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.05}, "maximumResistanceAfterTrip": 0.095, "interruptVoltage": 12, "interruptVoltageTestCurrent": 4, "maximumInputVoltage": {"positive": {"voltage": 16, "testCurrent": 3}, "negative": {"voltage": 12, "testCurrent": 3}}, "faultCurrent": {"positive": {"current": 3, "testVoltage": 12}, "negative": {"current": 40, "testVoltage": 12}}, "peakPulseCurrent": {"current": 150, "waveform": "8/20"}, "esdVoltageContact": 30000, "esdVoltageAir": 30000, "maximumTrippedPowerDissipation": 1.0, "maximumTrippedPowerDissipationVoltage": 12}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.003, "nominal": 0.0032, "maximum": 0.0034}, "width": {"minimum": 0.0023, "nominal": 0.0025, "maximum": 0.0027}, "height": {"minimum": 0.0011, "nominal": 0.0012, "maximum": 0.0013}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN056V175A12YM Product Specification, SCD28847 rev A, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen056v175a12ym-product-specification?assetguid=41715262-145c-4350-bfdb-a70d0aab6b46", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN056V175A12YM (Series: YC/YM)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/yc-ym/zen056v175a12ym", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}})pz",
    R"pz({"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN056V230A16LS", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen056v230a16ls-product-specification?assetguid=1eda81b0-80cb-49a0-9554-6748e1563d16", "datasheetInfo": {"part": {"partNumber": "ZEN056V230A16LS", "series": "LS", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 5.45, "nominal": 5.6, "maximum": 5.75}, "zenerTestCurrent": 0.1, "leakageCurrent": {"maximum": 0.01}, "leakageCurrentVoltage": 5.25, "holdCurrent": 2.3, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.04}, "maximumResistanceAfterTrip": 0.06, "interruptVoltage": 16, "interruptVoltageTestCurrent": 5, "faultCurrent": {"positive": {"current": 5, "testVoltage": 16}, "negative": {"current": 40, "testVoltage": 12}}, "maximumTrippedPowerDissipation": 1.0, "maximumTrippedPowerDissipationVoltage": 16}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "width": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "height": {"minimum": 0.0014, "nominal": 0.0017, "maximum": 0.002}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN056V230A16LS Product Specification, SCD27327 rev F, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen056v230a16ls-product-specification?assetguid=1eda81b0-80cb-49a0-9554-6748e1563d16", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN056V230A16LS (Series: LS)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/ls/zen056v230a16ls", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}})pz",
    R"pz({"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN056V230A16YC", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen056v230a16yc-product-specification?assetguid=ccae6052-973b-4929-9aa2-5f35e23e9a33", "datasheetInfo": {"part": {"partNumber": "ZEN056V230A16YC", "series": "YC/YM", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 5.35, "maximum": 5.85}, "zenerTestCurrent": 0.1, "leakageCurrent": {"maximum": 0.01}, "leakageCurrentVoltage": 5.25, "holdCurrent": 2.3, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.04}, "maximumResistanceAfterTrip": 0.07, "interruptVoltage": 16, "interruptVoltageTestCurrent": 5, "maximumInputVoltage": {"positive": {"voltage": 20, "testCurrent": 3}, "negative": {"voltage": 16, "testCurrent": 3}}, "faultCurrent": {"positive": {"current": 3, "testVoltage": 16}, "negative": {"current": 40, "testVoltage": 12}}, "peakPulseCurrent": {"current": 150, "waveform": "8/20"}, "esdVoltageContact": 30000, "esdVoltageAir": 30000, "maximumTrippedPowerDissipation": 1.0, "maximumTrippedPowerDissipationVoltage": 20}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.0048, "nominal": 0.005, "maximum": 0.0052}, "width": {"minimum": 0.0038, "nominal": 0.004, "maximum": 0.0042}, "height": {"minimum": 0.0012, "nominal": 0.0013, "maximum": 0.0014}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN056V230A16YC Product Specification, SCD28843 rev A, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen056v230a16yc-product-specification?assetguid=ccae6052-973b-4929-9aa2-5f35e23e9a33", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN056V230A16YC (Series: YC/YM)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/yc-ym/zen056v230a16yc", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}})pz",
    R"pz({"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN056V260A16YC", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen056v260a16yc-product-specification?assetguid=9f97bb40-3801-4575-b3e1-91cd383c211f", "datasheetInfo": {"part": {"partNumber": "ZEN056V260A16YC", "series": "YC/YM", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 5.35, "maximum": 5.85}, "zenerTestCurrent": 0.1, "leakageCurrent": {"maximum": 0.01}, "leakageCurrentVoltage": 5.25, "holdCurrent": 2.6, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.04}, "maximumResistanceAfterTrip": 0.055, "interruptVoltage": 16, "interruptVoltageTestCurrent": 5, "maximumInputVoltage": {"positive": {"voltage": 20, "testCurrent": 3}, "negative": {"voltage": 16, "testCurrent": 3}}, "faultCurrent": {"positive": {"current": 3, "testVoltage": 16}, "negative": {"current": 40, "testVoltage": 12}}, "peakPulseCurrent": {"current": 150, "waveform": "8/20"}, "esdVoltageContact": 30000, "esdVoltageAir": 30000, "maximumTrippedPowerDissipation": 1.0, "maximumTrippedPowerDissipationVoltage": 20}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.0048, "nominal": 0.005, "maximum": 0.0052}, "width": {"minimum": 0.0038, "nominal": 0.004, "maximum": 0.0042}, "height": {"minimum": 0.0012, "nominal": 0.0013, "maximum": 0.0014}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN056V260A16YC Product Specification, SCD28844 rev A, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen056v260a16yc-product-specification?assetguid=9f97bb40-3801-4575-b3e1-91cd383c211f", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN056V260A16YC (Series: YC/YM)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/yc-ym/zen056v260a16yc", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}})pz",
    R"pz({"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN065V130A24LS", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen065v130a24ls-product-specification?assetguid=734b4946-c180-45ed-ab01-e1b4024e57fa", "datasheetInfo": {"part": {"partNumber": "ZEN065V130A24LS", "series": "LS", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 6.35, "nominal": 6.5, "maximum": 6.65}, "zenerTestCurrent": 0.1, "leakageCurrent": {"maximum": 0.01}, "leakageCurrentVoltage": 6.3, "holdCurrent": 1.3, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.12}, "maximumResistanceAfterTrip": 0.16, "interruptVoltage": 24, "interruptVoltageTestCurrent": 3, "faultCurrent": {"positive": {"current": 6, "testVoltage": 24}, "negative": {"current": 40, "testVoltage": 16}}, "maximumTrippedPowerDissipation": 1.0, "maximumTrippedPowerDissipationVoltage": 24}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "width": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "height": {"minimum": 0.0014, "nominal": 0.0017, "maximum": 0.002}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN065V130A24LS Product Specification, SCD27363 rev F, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen065v130a24ls-product-specification?assetguid=734b4946-c180-45ed-ab01-e1b4024e57fa", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN065V130A24LS (Series: LS)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/ls/zen065v130a24ls", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}})pz",
    R"pz({"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN065V230A16LS", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen065v230a16ls-product-specification?assetguid=69237bbd-d2fb-464c-8c8d-2c819e4b8956", "datasheetInfo": {"part": {"partNumber": "ZEN065V230A16LS", "series": "LS", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 6.35, "nominal": 6.5, "maximum": 6.65}, "zenerTestCurrent": 0.1, "leakageCurrent": {"maximum": 0.01}, "leakageCurrentVoltage": 6.3, "holdCurrent": 2.3, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.04}, "maximumResistanceAfterTrip": 0.06, "interruptVoltage": 16, "interruptVoltageTestCurrent": 5, "faultCurrent": {"positive": {"current": 3.5, "testVoltage": 16}, "negative": {"current": 40, "testVoltage": 12}}, "maximumTrippedPowerDissipation": 1.0, "maximumTrippedPowerDissipationVoltage": 16}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "width": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "height": {"minimum": 0.0014, "nominal": 0.0017, "maximum": 0.002}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN065V230A16LS Product Specification, SCD27315 rev E, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen065v230a16ls-product-specification?assetguid=69237bbd-d2fb-464c-8c8d-2c819e4b8956", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN065V230A16LS (Series: LS)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/ls/zen065v230a16ls", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}})pz",
    R"pz({"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN098V130A24LS", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen098v130a24ls-product-specification?assetguid=2306cd55-b127-422b-81a9-88b74fc3aaba", "datasheetInfo": {"part": {"partNumber": "ZEN098V130A24LS", "series": "LS", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 9.6, "nominal": 9.8, "maximum": 10.0}, "zenerTestCurrent": 0.1, "leakageCurrent": {"maximum": 0.005}, "leakageCurrentVoltage": 9.5, "holdCurrent": 1.3, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.12}, "maximumResistanceAfterTrip": 0.16, "interruptVoltage": 24, "interruptVoltageTestCurrent": 3, "faultCurrent": {"positive": {"current": 3.5, "testVoltage": 24}, "negative": {"current": 40, "testVoltage": 16}}, "maximumTrippedPowerDissipation": 1.0, "maximumTrippedPowerDissipationVoltage": 24}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "width": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "height": {"minimum": 0.0014, "nominal": 0.0017, "maximum": 0.002}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN098V130A24LS Product Specification, SCD27645 rev D, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen098v130a24ls-product-specification?assetguid=2306cd55-b127-422b-81a9-88b74fc3aaba", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN098V130A24LS (Series: LS)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/ls/zen098v130a24ls", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}})pz",
    R"pz({"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN132V075A48LS", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen132v075a48ls-product-specification?assetguid=f60645e0-d7e3-42fa-ac17-522c926c6c56", "datasheetInfo": {"part": {"partNumber": "ZEN132V075A48LS", "series": "LS", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 13.2, "nominal": 13.4, "maximum": 13.65}, "zenerTestCurrent": 0.1, "leakageCurrent": {"maximum": 0.005}, "leakageCurrentVoltage": 13.15, "holdCurrent": 0.75, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.28}, "maximumResistanceAfterTrip": 0.45, "interruptVoltage": 48, "interruptVoltageTestCurrent": 3, "faultCurrent": {"positive": {"current": 2, "testVoltage": 48}, "negative": {"current": 40, "testVoltage": 16}}, "maximumTrippedPowerDissipation": 0.8, "maximumTrippedPowerDissipationVoltage": 48}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "width": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "height": {"minimum": 0.0014, "nominal": 0.0017, "maximum": 0.002}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN132V075A48LS Product Specification, SCD27364 rev D, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen132v075a48ls-product-specification?assetguid=f60645e0-d7e3-42fa-ac17-522c926c6c56", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN132V075A48LS (Series: LS)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/ls/zen132v075a48ls", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}})pz",
    R"pz({"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN132V130A16YM", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen132v130a16ym-product-specification?assetguid=01f16430-620c-4896-a964-c9d2ca363cc9", "datasheetInfo": {"part": {"partNumber": "ZEN132V130A16YM", "series": "YC/YM", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 13.2, "maximum": 13.8}, "zenerTestCurrent": 0.01, "leakageCurrent": {"maximum": 0.005}, "leakageCurrentVoltage": 13.15, "holdCurrent": 1.3, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.11}, "maximumResistanceAfterTrip": 0.16, "interruptVoltage": 14, "interruptVoltageTestCurrent": 3, "maximumInputVoltage": {"positive": {"voltage": 28, "testCurrent": 1}, "negative": {"voltage": 14, "testCurrent": 3}}, "faultCurrent": {"positive": {"current": 1, "testVoltage": 20}, "negative": {"current": 40, "testVoltage": 12}}, "peakPulseCurrent": {"current": 80, "waveform": "8/20"}, "esdVoltageContact": 30000, "esdVoltageAir": 30000, "maximumTrippedPowerDissipation": 1.0, "maximumTrippedPowerDissipationVoltage": 20}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.003, "nominal": 0.0032, "maximum": 0.0034}, "width": {"minimum": 0.0023, "nominal": 0.0025, "maximum": 0.0027}, "height": {"minimum": 0.0011, "nominal": 0.0012, "maximum": 0.0013}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN132V130A16YM Product Specification, SCD28652 rev B, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen132v130a16ym-product-specification?assetguid=01f16430-620c-4896-a964-c9d2ca363cc9", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN132V130A16YM (Series: YC/YM)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/yc-ym/zen132v130a16ym", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}})pz",
    R"pz({"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN132V230A16LS", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen132v230a16ls-product-specification?assetguid=82a310fc-eacd-4e67-9a78-626a0851cbe8", "datasheetInfo": {"part": {"partNumber": "ZEN132V230A16LS", "series": "LS", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 13.2, "nominal": 13.4, "maximum": 13.6}, "zenerTestCurrent": 0.1, "leakageCurrent": {"maximum": 0.005}, "leakageCurrentVoltage": 13.15, "holdCurrent": 2.3, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.04}, "maximumResistanceAfterTrip": 0.06, "interruptVoltage": 16, "interruptVoltageTestCurrent": 5, "faultCurrent": {"positive": {"current": 2, "testVoltage": 20}, "negative": {"current": 40, "testVoltage": 12}}, "maximumTrippedPowerDissipation": 0.8, "maximumTrippedPowerDissipationVoltage": 20}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "width": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "height": {"minimum": 0.0014, "nominal": 0.0017, "maximum": 0.002}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN132V230A16LS Product Specification, SCD27362 rev D, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen132v230a16ls-product-specification?assetguid=82a310fc-eacd-4e67-9a78-626a0851cbe8", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN132V230A16LS (Series: LS)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/ls/zen132v230a16ls", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}})pz",
    R"pz({"protection": {"manufacturerInfo": {"name": "Littelfuse", "reference": "ZEN164V130A24LS", "status": "obsolete", "datasheetUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen164v130a24ls-product-specification?assetguid=5aa37ae8-684f-4ee1-af9b-89597275eee5", "datasheetInfo": {"part": {"partNumber": "ZEN164V130A24LS", "series": "LS", "family": "polymerProtectedZener", "application": "dcPower"}, "electrical": {"breakdownVoltage": {"minimum": 16.1, "nominal": 16.4, "maximum": 16.6}, "zenerTestCurrent": 0.1, "leakageCurrent": {"maximum": 0.005}, "leakageCurrentVoltage": 16, "holdCurrent": 1.3, "ratingTemperature": 20, "seriesResistance": {"nominal": 0.12}, "maximumResistanceAfterTrip": 0.16, "interruptVoltage": 24, "interruptVoltageTestCurrent": 3, "faultCurrent": {"positive": {"current": 1.25, "testVoltage": 24}, "negative": {"current": 40, "testVoltage": 16}}, "maximumTrippedPowerDissipation": 1.0, "maximumTrippedPowerDissipationVoltage": 24}, "thermal": {"operatingTemperature": {"minimum": -40, "maximum": 85}, "storageTemperature": {"minimum": -40, "maximum": 85}}, "mechanical": {"length": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "width": {"minimum": 0.00385, "nominal": 0.004, "maximum": 0.00415}, "height": {"minimum": 0.0014, "nominal": 0.0017, "maximum": 0.002}, "pinout": [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "GND", "function": "ground"}, {"pin": "3", "name": "VOUT", "function": "vout"}]}, "provenance": [{"source": "manufacturerDatasheet", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse PolyZen ZEN164V130A24LS Product Specification, SCD27330 rev D, July 26, 2016", "sourceUrl": "https://www.littelfuse.com/assetdocs/polyzen-zen164v130a24ls-product-specification?assetguid=5aa37ae8-684f-4ee1-af9b-89597275eee5", "retrievedDate": "2026-12-30"}, {"source": "manufacturerParametric", "verification": "valuesReadFromSource", "verificationDate": "2026-12-30", "sourceName": "Littelfuse product page ZEN164V130A24LS (Series: LS)", "sourceUrl": "https://www.littelfuse.com/products/fuses-overcurrent-protection/polyswitch-resettable-pptc-devices/ls/zen164v130a24ls", "retrievedDate": "2026-12-30", "fields": ["manufacturerInfo.status", "part.series"]}]}}}})pz"
};
// The record of one part, by its manufacturerInfo.reference. An unknown reference FAILS.
json pz_record(const std::string& reference) {
    for (const char* text : kPzRecords) {
        json doc = json::parse(text);
        if (doc["protection"]["manufacturerInfo"]["reference"] == reference) return doc;
    }
    FAIL("no polymerProtectedZener fixture for " << reference);
    return json();
}
// YC/YM series: prints every field of the block. Hold 1.3 A, V_Z 5.35 .. 5.85 V.
json pz_ym() { return pz_record("ZEN056V130A16YM"); }
// LS series: prints a typical V_Z, and no V_IN Max, pulse or ESD rating.
json pz_ls() { return pz_record("ZEN056V230A16LS"); }
// The tightest real part: V_INT 14 V over V_Z 13.2 .. 13.8 V, +1 A fault under a 1.3 A hold.
json pz_ym132() { return pz_record("ZEN132V130A16YM"); }
json& pz_el(json& p) { return p["protection"]["manufacturerInfo"]["datasheetInfo"]["electrical"]; }
// A record with one electrical field replaced.
json pz_with(json p, const char* key, const char* value) {
    pz_el(p)[key] = json::parse(value);
    return p;
}
// A record with one value of one polarity of maximumInputVoltage / faultCurrent replaced.
json pz_side_with(json p, const char* rating, const char* side, const char* key, double value) {
    pz_el(p)[rating][side][key] = value;
    return p;
}
json pz_without(json p, const char* key) {
    pz_el(p).erase(key);
    return p;
}
bool pz_skipped(const Verdict& v, const std::string& code) {
    return std::find(v.skipped.begin(), v.skipped.end(), code) != v.skipped.end();
}
// Fires at exactly this grade, and at no other.
bool pz_only(const Verdict& v, const std::string& code, Severity sev) {
    const Severity other = sev == Severity::Impossible ? Severity::Suspicious : Severity::Impossible;
    return has(v, code, sev) && !has(v, code, other);
}
}  // namespace

TEST_CASE("polymerProtectedZener: the thirteen product-specification records have no finding",
          "[protection][polymerProtectedZener]") {
    std::size_t n = 0;
    for (const char* text : kPzRecords) {
        const json p = json::parse(text);
        const json& mi = p["protection"]["manufacturerInfo"];
        INFO(mi["reference"].get<std::string>());
        REQUIRE(mi["datasheetInfo"]["part"]["family"] == "polymerProtectedZener");
        const Verdict v = V.validate(p);
        CHECK(v.valid);
        for (const auto& f : v.findings) {
            UNSCOPED_INFO(f.code << ": " << f.message);
            CHECK(f.severity != Severity::Impossible);
        }
        CHECK(v.findings.empty());
        ++n;
    }
    CHECK(n == 13);
    // The input-rating check really ran on the YM part, and says so on the LS part, whose
    // specification prints no V_IN Max.
    CHECK_FALSE(pz_skipped(V.validate(pz_ym()), "PRT_PZ_INPUT_VS_ZENER"));
    CHECK(pz_skipped(V.validate(pz_ls()), "PRT_PZ_INPUT_VS_ZENER"));
    CHECK_FALSE(pz_skipped(V.validate(pz_ym()), "PRT_PZ_ESD_BELOW_LEVEL_1"));
    CHECK(pz_skipped(V.validate(pz_ls()), "PRT_PZ_ESD_BELOW_LEVEL_1"));
}
TEST_CASE("polymerProtectedZener: the family is known, a misspelling of it still throws",
          "[protection][polymerProtectedZener]") {
    json p = pz_ym();
    REQUIRE_NOTHROW(V.validate(p));
    p["protection"]["manufacturerInfo"]["datasheetInfo"]["part"]["family"] = "polymerProtectedDiode";
    CHECK_THROWS_AS(V.validate(p), MalformedField);
}
TEST_CASE("polymerProtectedZener: a record without a required rating is malformed",
          "[protection][polymerProtectedZener]") {
    REQUIRE_NOTHROW(V.validate(pz_ym()));
    for (const char* k : {"breakdownVoltage", "holdCurrent"}) {
        INFO(k);
        CHECK_THROWS_AS(V.validate(pz_without(pz_ym(), k)), MalformedField);
    }
    // a Zener voltage object that prints no end is no Zener voltage
    CHECK_THROWS_AS(V.validate(pz_with(pz_ym(), "breakdownVoltage", "{}")), MalformedField);
}
TEST_CASE("polymerProtectedZener: a pulse rating needs its current and its waveform",
          "[protection][polymerProtectedZener]") {
    // printed: 150 A at 8/20 (YM); the LS part prints no pulse rating at all, which is fine
    REQUIRE_NOTHROW(V.validate(pz_ym()));
    REQUIRE_NOTHROW(V.validate(pz_ls()));
    CHECK_NOTHROW(V.validate(pz_without(pz_ym(), "peakPulseCurrent")));
    CHECK_THROWS_AS(V.validate(pz_with(pz_ym(), "peakPulseCurrent", "150")), MalformedField);
    CHECK_THROWS_AS(V.validate(pz_with(pz_ym(), "peakPulseCurrent", R"({"waveform":"8/20"})")),
                    MalformedField);
    CHECK_THROWS_AS(V.validate(pz_with(pz_ym(), "peakPulseCurrent", R"({"current":150})")),
                    MalformedField);
}
TEST_CASE("polymerProtectedZener: a per-polarity rating that is not an object is malformed",
          "[protection][polymerProtectedZener]") {
    REQUIRE_NOTHROW(V.validate(pz_ym()));
    for (const char* rating : {"maximumInputVoltage", "faultCurrent"}) {
        INFO(rating);
        CHECK_THROWS_AS(V.validate(pz_with(pz_ym(), rating, "20")), MalformedField);
        for (const char* side : {"positive", "negative"}) {
            json p = pz_ym();
            pz_el(p)[rating][side] = 20;
            CHECK_THROWS_AS(V.validate(p), MalformedField);
            // one printed side alone is a record, not a malformed one
            json q = pz_ym();
            pz_el(q)[rating].erase(side);
            CHECK_NOTHROW(V.validate(q));
        }
    }
}
TEST_CASE("PRT_PZ_POSITIVITY: zero ratings and negative magnitudes fire",
          "[protection][polymerProtectedZener]") {
    const char* c = "PRT_PZ_POSITIVITY";
    CHECK_FALSE(has_code(V.validate(pz_ym()), c));
    for (const char* k : {"holdCurrent", "zenerTestCurrent", "leakageCurrentVoltage",
                          "maximumResistanceAfterTrip", "interruptVoltage",
                          "interruptVoltageTestCurrent", "esdVoltageContact", "esdVoltageAir",
                          "maximumTrippedPowerDissipation",
                          "maximumTrippedPowerDissipationVoltage"}) {
        INFO(k);
        CHECK(has(V.validate(pz_with(pz_ym(), k, "0")), c, Severity::Impossible));
        CHECK(has(V.validate(pz_with(pz_ym(), k, "-1")), c, Severity::Impossible));
    }
    // the per-polarity ratings carry their sign in the key: "-40 A" is current 40 under negative
    for (const char* side : {"positive", "negative"}) {
        for (const char* k : {"voltage", "testCurrent"}) {
            INFO("maximumInputVoltage." << side << "." << k);
            CHECK(has(V.validate(pz_side_with(pz_ym(), "maximumInputVoltage", side, k, 0.0)), c,
                      Severity::Impossible));
            CHECK(has(V.validate(pz_side_with(pz_ym(), "maximumInputVoltage", side, k, -14.0)), c,
                      Severity::Impossible));
        }
        for (const char* k : {"current", "testVoltage"}) {
            INFO("faultCurrent." << side << "." << k);
            CHECK(has(V.validate(pz_side_with(pz_ym(), "faultCurrent", side, k, 0.0)), c,
                      Severity::Impossible));
            CHECK(has(V.validate(pz_side_with(pz_ym(), "faultCurrent", side, k, -40.0)), c,
                      Severity::Impossible));
        }
    }
    CHECK(has(V.validate(pz_with(pz_ym(), "peakPulseCurrent", R"({"current":0,"waveform":"8/20"})")),
              c, Severity::Impossible));
    CHECK(has(V.validate(pz_with(pz_ym(), "breakdownVoltage", R"({"minimum":0,"maximum":5.85})")),
              c, Severity::Impossible));
    // only the lower end of a resistance or leakage band may be zero
    for (const char* k : {"seriesResistance", "leakageCurrent"}) {
        INFO(k);
        CHECK_FALSE(has_code(V.validate(pz_with(pz_ym(), k, R"({"minimum":0,"maximum":0.01})")), c));
        CHECK(has(V.validate(pz_with(pz_ym(), k, R"({"nominal":0})")), c, Severity::Impossible));
        CHECK(has(V.validate(pz_with(pz_ym(), k, R"({"maximum":0})")), c, Severity::Impossible));
        CHECK(has(V.validate(pz_with(pz_ym(), k, R"({"minimum":-0.01,"maximum":0.01})")), c,
                  Severity::Impossible));
    }
}
TEST_CASE("PRT_PZ_BAND_ORDER: an inverted band fires on every banded field",
          "[protection][polymerProtectedZener]") {
    const char* c = "PRT_PZ_BAND_ORDER";
    // printed: 5.45 / 5.6 / 5.75 V (ZEN056V230A16LS), the only kind of band with three ends
    CHECK_FALSE(has_code(V.validate(pz_ls()), c));
    CHECK_FALSE(has_code(
        V.validate(pz_with(pz_ls(), "breakdownVoltage", R"({"minimum":5.6,"nominal":5.6,"maximum":5.6})")), c));
    CHECK(has(V.validate(pz_with(pz_ls(), "breakdownVoltage", R"({"minimum":5.75,"nominal":5.6,"maximum":5.45})")),
              c, Severity::Impossible));
    CHECK(has(V.validate(pz_with(pz_ls(), "breakdownVoltage", R"({"minimum":5.45,"nominal":5.8,"maximum":5.75})")),
              c, Severity::Impossible));
    CHECK(has(V.validate(pz_with(pz_ym(), "breakdownVoltage", R"({"minimum":5.85,"maximum":5.35})")),
              c, Severity::Impossible));
    CHECK(has(V.validate(pz_with(pz_ym(), "leakageCurrent", R"({"minimum":0.01,"maximum":0.005})")),
              c, Severity::Impossible));
    CHECK(has(V.validate(pz_with(pz_ym(), "seriesResistance", R"({"minimum":0.12,"nominal":0.11})")),
              c, Severity::Impossible));
}
TEST_CASE("PRT_PZ_ZENER_RANGE: a Zener voltage a decade outside the printed ones is suspicious",
          "[protection][polymerProtectedZener]") {
    const char* c = "PRT_PZ_ZENER_RANGE";
    // printed extremes: 5.35 V (ZEN056V130A16YM minimum), 16.6 V (ZEN164V130A24LS maximum)
    CHECK_FALSE(has_code(V.validate(pz_ym()), c));
    CHECK_FALSE(has_code(V.validate(pz_record("ZEN164V130A24LS")), c));
    // 5.35 .. 5.85 V stored in millivolts, and in kilovolts
    CHECK(pz_only(V.validate(pz_with(pz_ym(), "breakdownVoltage", R"({"minimum":5350,"maximum":5850})")),
                  c, Severity::Suspicious));
    CHECK(pz_only(V.validate(pz_with(pz_ym(), "breakdownVoltage", R"({"minimum":0.00535,"maximum":0.00585})")),
                  c, Severity::Suspicious));
    // one end outside is enough; the band limits themselves are inside
    CHECK(pz_only(V.validate(pz_with(pz_ym(), "breakdownVoltage", R"({"minimum":5.35,"maximum":171})")),
                  c, Severity::Suspicious));
    json edge = pz_ym();
    pz_el(edge)["breakdownVoltage"] = {{"minimum", thr::PRT_PZ_VZ_SUS_LO}, {"maximum", thr::PRT_PZ_VZ_SUS_HI}};
    CHECK_FALSE(has_code(V.validate(edge), c));
}
TEST_CASE("PRT_PZ_HOLD_RANGE: a hold current a decade outside the printed ones is suspicious",
          "[protection][polymerProtectedZener]") {
    const char* c = "PRT_PZ_HOLD_RANGE";
    // printed extremes: 0.75 A (ZEN132V075A48LS), 2.6 A (ZEN056V260A16YC)
    CHECK_FALSE(has_code(V.validate(pz_record("ZEN132V075A48LS")), c));
    CHECK_FALSE(has_code(V.validate(pz_record("ZEN056V260A16YC")), c));
    // 1.3 A stored in milliamperes, and in kiloamperes
    CHECK(pz_only(V.validate(pz_with(pz_ym(), "holdCurrent", "1300")), c, Severity::Suspicious));
    CHECK(pz_only(V.validate(pz_with(pz_ym(), "holdCurrent", "0.0013")), c, Severity::Suspicious));
    json edge = pz_ym();
    pz_el(edge)["holdCurrent"] = thr::PRT_PZ_HOLD_SUS_HI;
    CHECK_FALSE(has_code(V.validate(edge), c));
}
TEST_CASE("PRT_PZ_IZT_VS_HOLD: a Zener test current at or above the hold current is suspicious",
          "[protection][polymerProtectedZener]") {
    const char* c = "PRT_PZ_IZT_VS_HOLD";
    // the largest printed ratio: 0.1 A under a 0.75 A hold (ZEN132V075A48LS)
    const json tight = pz_record("ZEN132V075A48LS");
    CHECK_FALSE(has_code(V.validate(tight), c));
    CHECK_FALSE(has_code(V.validate(pz_with(tight, "zenerTestCurrent", "0.74")), c));
    CHECK(pz_only(V.validate(pz_with(tight, "zenerTestCurrent", "0.75")), c, Severity::Suspicious));
    // 10 mA stored as 10
    CHECK(pz_only(V.validate(pz_with(pz_ym(), "zenerTestCurrent", "10")), c, Severity::Suspicious));
    const Verdict none = V.validate(pz_without(pz_ym(), "zenerTestCurrent"));
    CHECK(pz_skipped(none, c));
    CHECK_FALSE(has_code(none, c));
}
TEST_CASE("PRT_PZ_LEAKAGE_VS_HOLD: leakage against the hold current, both grades",
          "[protection][polymerProtectedZener]") {
    const char* c = "PRT_PZ_LEAKAGE_VS_HOLD";
    // the largest printed ratio: 10 mA maximum under a 1.3 A hold (ZEN056V130A16YM)
    CHECK_FALSE(has_code(V.validate(pz_ym()), c));
    CHECK_FALSE(pz_skipped(V.validate(pz_ym()), c));
    // a ceiling that is a sizeable fraction of the hold current: 0.04 x 1.3 A = 52 mA
    CHECK_FALSE(has_code(V.validate(pz_with(pz_ym(), "leakageCurrent", R"({"maximum":0.05})")), c));
    CHECK(pz_only(V.validate(pz_with(pz_ym(), "leakageCurrent", R"({"maximum":0.06})")), c,
                  Severity::Suspicious));
    // 10 mA stored as 10: a maximum alone is a loose limit, never a floor, so not IMPOSSIBLE
    CHECK(pz_only(V.validate(pz_with(pz_ym(), "leakageCurrent", R"({"maximum":10})")), c,
                  Severity::Suspicious));
    // a printed floor or typical at or above the hold current
    CHECK(pz_only(V.validate(pz_with(pz_ym(), "leakageCurrent", R"({"minimum":1.3,"maximum":2})")), c,
                  Severity::Impossible));
    CHECK(pz_only(V.validate(pz_with(pz_ym(), "leakageCurrent", R"({"nominal":1.5})")), c,
                  Severity::Impossible));
    const Verdict none = V.validate(pz_without(pz_ym(), "leakageCurrent"));
    CHECK(pz_skipped(none, c));
    CHECK_FALSE(has_code(none, c));
}
TEST_CASE("PRT_PZ_LEAKAGE_VOLTAGE: a leakage test voltage above the Zener voltage is suspicious",
          "[protection][polymerProtectedZener]") {
    const char* c = "PRT_PZ_LEAKAGE_VOLTAGE";
    // printed: 5.25 V under 5.35 .. 5.85 V
    CHECK_FALSE(has_code(V.validate(pz_ym()), c));
    CHECK_FALSE(has_code(V.validate(pz_with(pz_ym(), "leakageCurrentVoltage", "5.85")), c));
    CHECK(pz_only(V.validate(pz_with(pz_ym(), "leakageCurrentVoltage", "5.9")), c, Severity::Suspicious));
    const Verdict none = V.validate(pz_without(pz_ym(), "leakageCurrentVoltage"));
    CHECK(pz_skipped(none, c));
    CHECK_FALSE(has_code(none, c));
}
TEST_CASE("PRT_PZ_RES_ORDER: the resistance after a trip against the one before, both grades",
          "[protection][polymerProtectedZener]") {
    const char* c = "PRT_PZ_RES_ORDER";
    // printed ratios: 1.33 (0.16 over 0.12, ZEN065V130A24LS) to 1.9 (0.095 over 0.05,
    // ZEN056V175A12YM)
    CHECK_FALSE(has_code(V.validate(pz_record("ZEN065V130A24LS")), c));
    CHECK_FALSE(has_code(V.validate(pz_record("ZEN056V175A12YM")), c));
    // pz_ym: R Typ 0.11 Ohm, R1Max 0.16 Ohm
    CHECK_FALSE(has_code(V.validate(pz_with(pz_ym(), "maximumResistanceAfterTrip", "0.11")), c));
    CHECK(pz_only(V.validate(pz_with(pz_ym(), "maximumResistanceAfterTrip", "0.10")), c,
                  Severity::Impossible));
    // 0.16 Ohm stored as 160 (mOhm), and R Typ 110 mOhm stored as 0.00011
    CHECK_FALSE(has_code(V.validate(pz_with(pz_ym(), "maximumResistanceAfterTrip", "2.0")), c));
    CHECK(pz_only(V.validate(pz_with(pz_ym(), "maximumResistanceAfterTrip", "160")), c,
                  Severity::Suspicious));
    CHECK(pz_only(V.validate(pz_with(pz_ym(), "seriesResistance", R"({"nominal":0.00011})")), c,
                  Severity::Suspicious));
    // a maximum alone is no floor to compare with: skipped, as when either figure is absent
    for (const json& p : {pz_with(pz_ym(), "seriesResistance", R"({"maximum":0.5})"),
                          pz_without(pz_ym(), "seriesResistance"),
                          pz_without(pz_ym(), "maximumResistanceAfterTrip")}) {
        const Verdict v = V.validate(p);
        CHECK(pz_skipped(v, c));
        CHECK_FALSE(has_code(v, c));
    }
}
TEST_CASE("PRT_PZ_RESISTANCE_RANGE: a series resistance a decade outside the printed ones",
          "[protection][polymerProtectedZener]") {
    const char* c = "PRT_PZ_RESISTANCE_RANGE";
    // printed extremes: 0.04 Ohm (ZEN056V230A16LS), 0.28 Ohm (ZEN132V075A48LS)
    CHECK_FALSE(has_code(V.validate(pz_ls()), c));
    CHECK_FALSE(has_code(V.validate(pz_record("ZEN132V075A48LS")), c));
    // 40 mOhm stored as 40, and as 0.00004
    CHECK(pz_only(V.validate(pz_with(pz_ls(), "seriesResistance", R"({"nominal":40})")), c,
                  Severity::Suspicious));
    CHECK(pz_only(V.validate(pz_with(pz_ls(), "seriesResistance", R"({"nominal":0.00004})")), c,
                  Severity::Suspicious));
    json edge = pz_ls();
    pz_el(edge)["seriesResistance"] = {{"minimum", thr::PRT_PZ_RES_SUS_LO}, {"maximum", thr::PRT_PZ_RES_SUS_HI}};
    CHECK_FALSE(has_code(V.validate(edge), c));
    const Verdict none = V.validate(pz_without(pz_ls(), "seriesResistance"));
    CHECK(pz_skipped(none, c));
    CHECK_FALSE(has_code(none, c));
}
TEST_CASE("PRT_PZ_INTERRUPT_VS_ZENER: an interrupt voltage below the Zener voltage is suspicious",
          "[protection][polymerProtectedZener]") {
    const char* c = "PRT_PZ_INTERRUPT_VS_ZENER";
    // the closest printed pair: 14 V over 13.2 .. 13.8 V (ZEN132V130A16YM)
    CHECK_FALSE(has_code(V.validate(pz_ym132()), c));
    CHECK_FALSE(has_code(V.validate(pz_with(pz_ym132(), "interruptVoltage", "13.2")), c));
    CHECK(pz_only(V.validate(pz_with(pz_ym132(), "interruptVoltage", "13.1")), c, Severity::Suspicious));
    // 14 V stored as 0.014 (kV)
    CHECK(pz_only(V.validate(pz_with(pz_ym132(), "interruptVoltage", "0.014")), c, Severity::Suspicious));
    const Verdict none = V.validate(pz_without(pz_ym132(), "interruptVoltage"));
    CHECK(pz_skipped(none, c));
    CHECK_FALSE(has_code(none, c));
}
TEST_CASE("PRT_PZ_INTERRUPT_CURRENT_VS_HOLD: the interrupt test current must exceed the hold current",
          "[protection][polymerProtectedZener]") {
    const char* c = "PRT_PZ_INTERRUPT_CURRENT_VS_HOLD";
    // the smallest printed ratio: 5 A over a 2.6 A hold (ZEN056V260A16YC)
    const json tight = pz_record("ZEN056V260A16YC");
    CHECK_FALSE(has_code(V.validate(tight), c));
    CHECK_FALSE(has_code(V.validate(pz_with(tight, "interruptVoltageTestCurrent", "2.7")), c));
    CHECK(pz_only(V.validate(pz_with(tight, "interruptVoltageTestCurrent", "2.6")), c, Severity::Impossible));
    CHECK(pz_only(V.validate(pz_with(tight, "interruptVoltageTestCurrent", "1.0")), c, Severity::Impossible));
    const Verdict none = V.validate(pz_without(tight, "interruptVoltageTestCurrent"));
    CHECK(pz_skipped(none, c));
    CHECK_FALSE(has_code(none, c));
}
TEST_CASE("PRT_PZ_INPUT_VS_ZENER: a positive input rating at or below the Zener voltage",
          "[protection][polymerProtectedZener]") {
    const char* c = "PRT_PZ_INPUT_VS_ZENER";
    const char* r = "maximumInputVoltage";
    // printed: +28 V over 13.2 .. 13.8 V (ZEN132V130A16YM); +16 V over 5.35 V (ZEN056V175A12YM)
    CHECK_FALSE(has_code(V.validate(pz_ym132()), c));
    CHECK_FALSE(has_code(V.validate(pz_record("ZEN056V175A12YM")), c));
    CHECK_FALSE(has_code(V.validate(pz_side_with(pz_ym132(), r, "positive", "voltage", 13.3)), c));
    CHECK(pz_only(V.validate(pz_side_with(pz_ym132(), r, "positive", "voltage", 13.2)), c,
                  Severity::Impossible));
    CHECK(pz_only(V.validate(pz_side_with(pz_ym132(), r, "positive", "voltage", 2.8)), c,
                  Severity::Impossible));
    // reversed, the diode conducts forward: the negative rating is not compared with V_Z
    CHECK_FALSE(has_code(V.validate(pz_side_with(pz_ym132(), r, "negative", "voltage", 5.0)), c));
    // no positive side printed: skipped (the LS parts print no V_IN Max at all)
    json neg_only = pz_ym132();
    pz_el(neg_only)[r].erase("positive");
    for (const json& p : {neg_only, pz_ls()}) {
        const Verdict v = V.validate(p);
        CHECK(pz_skipped(v, c));
        CHECK_FALSE(has_code(v, c));
    }
}
TEST_CASE("PRT_PZ_FAULT_VOLTAGE_VS_ZENER: a positive fault test voltage at or below the Zener voltage",
          "[protection][polymerProtectedZener]") {
    const char* c = "PRT_PZ_FAULT_VOLTAGE_VS_ZENER";
    const char* r = "faultCurrent";
    // printed: +20 V over 13.2 .. 13.8 V with -12 V on the forward side (ZEN132V130A16YM);
    // +20 V over 13.2 V (ZEN132V230A16LS)
    CHECK_FALSE(has_code(V.validate(pz_ym132()), c));
    CHECK_FALSE(has_code(V.validate(pz_record("ZEN132V230A16LS")), c));
    CHECK_FALSE(has_code(V.validate(pz_side_with(pz_ym132(), r, "positive", "testVoltage", 13.3)), c));
    CHECK(pz_only(V.validate(pz_side_with(pz_ym132(), r, "positive", "testVoltage", 13.2)), c,
                  Severity::Impossible));
    CHECK(pz_only(V.validate(pz_side_with(pz_ym132(), r, "positive", "testVoltage", 12.0)), c,
                  Severity::Impossible));
    json neg_only = pz_ym132();
    pz_el(neg_only)[r].erase("positive");
    for (const json& p : {neg_only, pz_without(pz_ym132(), r)}) {
        const Verdict v = V.validate(p);
        CHECK(pz_skipped(v, c));
        CHECK_FALSE(has_code(v, c));
    }
}
TEST_CASE("PRT_PZ_FAULT_SIDES: a negative fault current below the positive one is suspicious",
          "[protection][polymerProtectedZener]") {
    const char* c = "PRT_PZ_FAULT_SIDES";
    const char* r = "faultCurrent";
    // the closest printed pair: +6 A beside -40 A (ZEN065V130A24LS)
    const json tight = pz_record("ZEN065V130A24LS");
    CHECK_FALSE(has_code(V.validate(tight), c));
    CHECK_FALSE(has_code(V.validate(pz_side_with(tight, r, "negative", "current", 6.0)), c));
    CHECK(pz_only(V.validate(pz_side_with(tight, r, "negative", "current", 5.0)), c, Severity::Suspicious));
    // the two cells swapped
    json swapped = pz_side_with(tight, r, "negative", "current", 6.0);
    pz_el(swapped)[r]["positive"]["current"] = 40;
    CHECK(pz_only(V.validate(swapped), c, Severity::Suspicious));
    json pos_only = tight;
    pz_el(pos_only)[r].erase("negative");
    const Verdict none = V.validate(pos_only);
    CHECK(pz_skipped(none, c));
    CHECK_FALSE(has_code(none, c));
}
TEST_CASE("PRT_PZ_TRIPPED_CURRENT_VS_HOLD: tripped power over its voltage against the hold current",
          "[protection][polymerProtectedZener]") {
    const char* c = "PRT_PZ_TRIPPED_CURRENT_VS_HOLD";
    // the largest printed ratio: 1 W at 12 V (83 mA) under a 1.75 A hold (ZEN056V175A12YM)
    const json tight = pz_record("ZEN056V175A12YM");
    CHECK_FALSE(has_code(V.validate(tight), c));
    CHECK_FALSE(has_code(V.validate(pz_with(tight, "maximumTrippedPowerDissipation", "20")), c));
    // 21 W at 12 V is 1.75 A, the hold current itself
    CHECK(pz_only(V.validate(pz_with(tight, "maximumTrippedPowerDissipation", "21")), c,
                  Severity::Suspicious));
    // 1 W stored as 1000 (mW), and 12 V stored as 0.012 (kV)
    CHECK(pz_only(V.validate(pz_with(tight, "maximumTrippedPowerDissipation", "1000")), c,
                  Severity::Suspicious));
    CHECK(pz_only(V.validate(pz_with(tight, "maximumTrippedPowerDissipationVoltage", "0.012")), c,
                  Severity::Suspicious));
    for (const char* k : {"maximumTrippedPowerDissipation", "maximumTrippedPowerDissipationVoltage"}) {
        const Verdict v = V.validate(pz_without(tight, k));
        INFO(k);
        CHECK(pz_skipped(v, c));
        CHECK_FALSE(has_code(v, c));
    }
}
TEST_CASE("PRT_PZ_ESD_BELOW_LEVEL_1: an ESD rating below IEC 61000-4-2 level 1 is suspicious",
          "[protection][polymerProtectedZener]") {
    const char* c = "PRT_PZ_ESD_BELOW_LEVEL_1";
    // printed: 30 kV contact and air (every YC/YM part)
    CHECK_FALSE(has_code(V.validate(pz_ym()), c));
    for (const char* k : {"esdVoltageContact", "esdVoltageAir"}) {
        INFO(k);
        CHECK_FALSE(has_code(V.validate(pz_with(pz_ym(), k, "2000")), c));
        // 30 kV stored as 30
        CHECK(pz_only(V.validate(pz_with(pz_ym(), k, "30")), c, Severity::Suspicious));
        CHECK(pz_only(V.validate(pz_with(pz_ym(), k, "1999")), c, Severity::Suspicious));
    }
    // one of the two is enough to run the check; neither printed is skipped (LS)
    CHECK_FALSE(pz_skipped(V.validate(pz_without(pz_ym(), "esdVoltageAir")), c));
    const Verdict none = V.validate(pz_ls());
    CHECK(pz_skipped(none, c));
    CHECK_FALSE(has_code(none, c));
}
TEST_CASE("PRT_PZ_RATING_TEMPERATURE: the temperature of the hold rating, both grades",
          "[protection][polymerProtectedZener]") {
    const char* c = "PRT_PZ_RATING_TEMPERATURE";
    // printed: I_HOLD at 20 C, operating range -40 .. 85 C
    CHECK_FALSE(has_code(V.validate(pz_ym()), c));
    CHECK_FALSE(has_code(V.validate(pz_with(pz_ym(), "ratingTemperature", "85")), c));
    CHECK_FALSE(has_code(V.validate(pz_with(pz_ym(), "ratingTemperature", "-40")), c));
    // 20 C stored as 293.15 (kelvin)
    CHECK(pz_only(V.validate(pz_with(pz_ym(), "ratingTemperature", "293.15")), c, Severity::Suspicious));
    CHECK(pz_only(V.validate(pz_with(pz_ym(), "ratingTemperature", "-41")), c, Severity::Suspicious));
    CHECK(pz_only(V.validate(pz_with(pz_ym(), "ratingTemperature", "-300")), c, Severity::Impossible));
    // without the part's operating range only absolute zero is left to compare with
    json bare = pz_with(pz_ym(), "ratingTemperature", "293.15");
    bare["protection"]["manufacturerInfo"]["datasheetInfo"].erase("thermal");
    CHECK_FALSE(has_code(V.validate(bare), c));
    pz_el(bare)["ratingTemperature"] = -300;
    CHECK(pz_only(V.validate(bare), c, Severity::Impossible));
    const Verdict none = V.validate(pz_without(pz_ym(), "ratingTemperature"));
    CHECK(pz_skipped(none, c));
    CHECK_FALSE(has_code(none, c));
}

// ============================================================================================
// [currentRatingKinds] -- SAS 126f669: currentRatingPoint.limitedBy (silicon | package) and
// the point without a temperature, in MOSFET continuousDrainCurrent / IGBT
// continuousCollectorCurrent.
//
// Reader rule (Alf 2026-12-31, "The lowest applicable figure (Recommended)"): the 25 C
// continuous rating is the smallest MAGNITUDE among the case points at 25 C and any
// PACKAGE-limited point printed without a temperature. A point without temperature is never
// a 25 C point by itself and never throws; an unlabelled or silicon point without temperature
// takes no part.
//
// Printed figures used: onsemi FDB016N04AL7 (SAS example 34: 306 A silicon at T_C = 25 C,
// 216 A silicon at 100 C, 160 A package at 25 C, I_DM 1224 A), AOS AOT1404L (SAS example 35:
// 220 A at 25 C, 157 A at 100 C, note G "limited by package is 120A", I_DM 500 A), onsemi
// FDB8870 (160 A at T_C = 25 C, note 1 "Package current limitation is 80A"), onsemi FDB088N08
// (silicon 85 A, package 120 A at 25 C). A `pulsedDrainCurrent` written by a test below is a
// PROBE, not a printed figure: MOS_IPULSE_VS_IDC reports the 25 C rating it compared with as
// the finding's threshold, which is how these tests read the reader rule's value through
// validate(). The IGBT record is synthetic (the shape Infineon prints as "value limited by
// bondwire"), not a datasheet.
//
// Each rule has a passing record and a failing mutation of exactly that rule. Assertions are
// on codes, severities, exception types and values, never on message text.
// ============================================================================================
namespace {

json crk_list(const char* points) { return json::parse(points); }

const char* const CRK_FDB016 = R"([{"value":306,"temperature":25,"limitedBy":"silicon"},
                                    {"value":216,"temperature":100,"limitedBy":"silicon"},
                                    {"value":160,"temperature":25,"limitedBy":"package"}])";
const char* const CRK_FDB8870 = R"([{"value":160,"temperature":25},
                                     {"value":80,"limitedBy":"package"}])";
const char* const CRK_AOT1404L = R"([{"value":220,"temperature":25},
                                      {"value":157,"temperature":100},
                                      {"value":120,"limitedBy":"package"}])";
const char* const CRK_FDB088N08 = R"([{"value":85,"temperature":25,"limitedBy":"silicon"},
                                       {"value":120,"temperature":25,"limitedBy":"package"}])";

std::optional<double> crk_rating(const char* points) {
    const json l = crk_list(points);
    return case_rating_at_25c(&l, "continuousDrainCurrent");
}

// onsemi FDB8870 with only the figures quoted above.
json crk_fdb8870() {
    return json::parse(std::string(R"({"semiconductor":{"mosfet":{"manufacturerInfo":{
      "name":"onsemi","reference":"FDB8870","datasheetInfo":{"part":{"partNumber":"FDB8870",
      "subType":"nChannel"},"electrical":{"continuousDrainCurrent":)") + CRK_FDB8870 + "}}}}}}");
}
json crk_fdb016() { return sas_example("34_mosfet_silicon_and_package_limit_fdb016n04al7.json"); }
json crk_aot1404l() {
    return sas_example("35_mosfet_package_limit_without_temperature_aot1404l.json");
}
json& crk_el(json& p) {
    return p["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
}
json& crk_idc(json& p) { return crk_el(p)["continuousDrainCurrent"]; }

const Finding* crk_find(const Verdict& v, const std::string& code) {
    for (const Finding& f : v.findings)
        if (f.code == code) return &f;
    return nullptr;
}
bool crk_skipped(const Verdict& v, const std::string& code) {
    return std::find(v.skipped.begin(), v.skipped.end(), code) != v.skipped.end();
}
const char* const CRK_CASE_25C_CODES[] = {"MOS_IPULSE_VS_IDC", "MOS_IDC_VS_THERMAL",
                                          "MOS_PD_VS_IDC", "MOS_AMB_ABOVE_CASE",
                                          "MOS_TA_IN_TC_FIELD"};

// The 25 C rating validate() used, read off MOS_IPULSE_VS_IDC with a 1 A pulse probe (below
// every rating, so the check fires and names what it compared with). nullopt = no finding.
std::optional<double> crk_rating_through_validate(json p) {
    crk_el(p)["pulsedDrainCurrent"] = 1.0;
    const Verdict v = V.validate(p);
    const Finding* f = crk_find(v, "MOS_IPULSE_VS_IDC");
    if (f == nullptr) return std::nullopt;
    REQUIRE(f->severity == Severity::Impossible);
    return f->threshold;
}

json crk_igbt(const char* points) {
    return json::parse(std::string(R"({"semiconductor":{"igbt":{"manufacturerInfo":{
      "reference":"TEST-IGBT-BONDWIRE","datasheetInfo":{"electrical":{
      "collectorEmitterVoltage":600,"continuousCollectorCurrent":)") + points + "}}}}}}");
}

}  // namespace

TEST_CASE("currentRatingKinds: limitedBy and a missing temperature are parsed point for point",
          "[currentRatingKinds]") {
    const json fdb016 = crk_list(CRK_FDB016);
    const auto p = current_rating_points(&fdb016, "id");
    REQUIRE(p.size() == 3);
    CHECK(p[0].value == 306.0);
    CHECK(p[0].temperature == std::optional<double>(25.0));
    CHECK(p[0].limit == RatingLimit::Silicon);
    CHECK(p[1].value == 216.0);
    CHECK(p[1].temperature == std::optional<double>(100.0));
    CHECK(p[1].limit == RatingLimit::Silicon);
    CHECK(p[2].value == 160.0);
    CHECK(p[2].temperature == std::optional<double>(25.0));
    CHECK(p[2].limit == RatingLimit::Package);
    for (const auto& pt : p) CHECK(pt.reference == RatingReference::Case);

    // AOT1404L: the package limit has NO temperature; none is put in its place.
    const json aot = crk_list(CRK_AOT1404L);
    const auto q = current_rating_points(&aot, "id");
    REQUIRE(q.size() == 3);
    CHECK(q[0].limit == RatingLimit::Unlabelled);
    CHECK(q[0].temperature == std::optional<double>(25.0));
    CHECK(q[1].limit == RatingLimit::Unlabelled);
    CHECK(q[2].value == 120.0);
    CHECK_FALSE(q[2].temperature.has_value());
    CHECK(q[2].limit == RatingLimit::Package);

    // The bare number stays one unlabelled case point at 25 C.
    const json bare = json::parse("75");
    const auto b = current_rating_points(&bare, "id");
    REQUIRE(b.size() == 1);
    CHECK(b[0].temperature == std::optional<double>(25.0));
    CHECK(b[0].reference == RatingReference::Case);
    CHECK(b[0].limit == RatingLimit::Unlabelled);
}

TEST_CASE("currentRatingKinds: case_rated_points keeps the kind and leaves out a point "
          "without temperature",
          "[currentRatingKinds]") {
    // A silicon / package pair at one case temperature is two points of different kind.
    const json fdb016 = crk_list(CRK_FDB016);
    const auto c = case_rated_points(&fdb016, "id");
    REQUIRE(c.size() == 3);
    CHECK(c[0].temperature == 25.0);
    CHECK(c[0].limit == RatingLimit::Silicon);
    CHECK(c[2].temperature == 25.0);
    CHECK(c[2].limit == RatingLimit::Package);
    CHECK(c[2].value == 160.0);
    // A point without temperature states no case temperature: it is not a case-rated point.
    const json aot = crk_list(CRK_AOT1404L);
    const auto d = case_rated_points(&aot, "id");
    REQUIRE(d.size() == 2);
    CHECK(d[0].value == 220.0);
    CHECK(d[1].value == 157.0);
    CHECK(d[1].temperature == 100.0);
}

TEST_CASE("currentRatingKinds: a malformed limitedBy / reference / temperature is a typed error",
          "[currentRatingKinds]") {
    // Valid, each one the unmutated form of a refused list below.
    for (const char* good : {R"([{"value":160,"temperature":25,"limitedBy":"package"}])",
                             R"([{"value":160,"temperature":25,"limitedBy":"silicon"}])",
                             R"([{"value":80,"limitedBy":"package"}])",
                             R"([{"value":80,"limitedBy":"silicon"}])",
                             R"([{"value":80}])",
                             R"([{"value":80,"temperature":25,"reference":"case"}])"}) {
        const json g = json::parse(good);
        INFO(good);
        CHECK_NOTHROW(current_rating_points(&g, "id"));
        CHECK_NOTHROW(case_rating_at_25c(&g, "id"));
        CHECK_NOTHROW(case_rated_points(&g, "id"));
    }
    for (const char* bad : {
             // limitedBy outside the closed enum (a bond-wire limit is written "package")
             R"([{"value":160,"temperature":25,"limitedBy":"bondwire"}])",
             R"([{"value":160,"temperature":25,"limitedBy":"Package"}])",
             R"([{"value":160,"temperature":25,"limitedBy":""}])",
             R"([{"value":160,"temperature":25,"limitedBy":null}])",
             R"([{"value":160,"temperature":25,"limitedBy":1}])",
             R"([{"value":80,"limitedBy":"wire"}])",
             // a reference stands only beside a temperature
             R"([{"value":80,"reference":"case"}])",
             R"([{"value":80,"limitedBy":"package","reference":"case"}])",
             R"([{"value":80,"limitedBy":"package","reference":"heatsink"}])",
             // absent is "no temperature"; present and not a number is still malformed
             R"([{"value":80,"temperature":null,"limitedBy":"package"}])",
             R"([{"value":80,"temperature":"25","limitedBy":"package"}])",
             // the value stays required on every shape
             R"([{"limitedBy":"package"}])", R"([{"temperature":25,"limitedBy":"silicon"}])"}) {
        const json b = json::parse(bad);
        INFO(bad);
        CHECK_THROWS_AS(current_rating_points(&b, "id"), MalformedField);
        CHECK_THROWS_AS(case_rating_at_25c(&b, "id"), MalformedField);
        CHECK_THROWS_AS(case_rated_points(&b, "id"), MalformedField);
    }
}

TEST_CASE("currentRatingKinds: the 25 C rating is the lowest applicable figure",
          "[currentRatingKinds]") {
    // The three sheets.
    CHECK(crk_rating(CRK_FDB016) == std::optional<double>(160.0));    // 306 silicon, 160 package
    CHECK(crk_rating(CRK_FDB8870) == std::optional<double>(80.0));    // 160 at 25 C, 80 package
    CHECK(crk_rating(CRK_AOT1404L) == std::optional<double>(120.0));  // 220 at 25 C, 120 package
    // The kind is never inferred from the values: FDB088N08's package figure (120 A) is ABOVE
    // its silicon figure (85 A). No contradiction; the lowest applicable figure is 85.
    CHECK(crk_rating(CRK_FDB088N08) == std::optional<double>(85.0));

    // Mutations of FDB8870, one rule each.
    // (a) only a PACKAGE figure without temperature caps the rating: silicon / unlabelled do not.
    CHECK(crk_rating(R"([{"value":160,"temperature":25},{"value":80,"limitedBy":"silicon"}])") ==
          std::optional<double>(160.0));
    CHECK(crk_rating(R"([{"value":160,"temperature":25},{"value":80}])") ==
          std::optional<double>(160.0));
    // (b) a package figure without temperature ABOVE the 25 C figure changes nothing.
    CHECK(crk_rating(R"([{"value":160,"temperature":25},{"value":200,"limitedBy":"package"}])") ==
          std::optional<double>(160.0));
    // (c) a point without temperature is never a 25 C point by itself: without a case point
    //     at 25 C there is no 25 C rating, whatever the list holds.
    CHECK_FALSE(crk_rating(R"([{"value":80,"limitedBy":"package"}])").has_value());
    CHECK_FALSE(crk_rating(R"([{"value":80}])").has_value());
    CHECK_FALSE(crk_rating(R"([{"value":157,"temperature":100},{"value":80,"limitedBy":"package"}])")
                    .has_value());

    // Mutations of FDB016N04AL7.
    // (d) without its package point the rating is the silicon figure.
    CHECK(crk_rating(R"([{"value":306,"temperature":25,"limitedBy":"silicon"},
                          {"value":216,"temperature":100,"limitedBy":"silicon"}])") ==
          std::optional<double>(306.0));
    // (e) a package figure at ANOTHER case temperature is not a 25 C figure.
    CHECK(crk_rating(R"([{"value":306,"temperature":25,"limitedBy":"silicon"},
                          {"value":160,"temperature":100,"limitedBy":"package"}])") ==
          std::optional<double>(306.0));
    // (f) a heatsink- or junction-referred figure at 25 C is not a case figure, labelled or not.
    CHECK(crk_rating(R"([{"value":306,"temperature":25,"limitedBy":"silicon"},
                          {"value":160,"temperature":25,"limitedBy":"package","reference":"heatsink"}])") ==
          std::optional<double>(306.0));
    CHECK(crk_rating(R"([{"value":306,"temperature":25,"limitedBy":"silicon"},
                          {"value":160,"temperature":25,"limitedBy":"package","reference":"junction"}])") ==
          std::optional<double>(306.0));
    // (g) an unlabelled 25 C figure beside the two labelled ones takes part like them.
    CHECK(crk_rating(R"([{"value":306,"temperature":25,"limitedBy":"silicon"},
                          {"value":160,"temperature":25,"limitedBy":"package"},
                          {"value":140,"temperature":25}])") == std::optional<double>(140.0));

    // Smallest MAGNITUDE, printed sign kept (a P-channel part prints its ratings negative).
    CHECK(crk_rating(R"([{"value":-60,"temperature":25,"limitedBy":"silicon"},
                          {"value":-40,"temperature":25,"limitedBy":"package"}])") ==
          std::optional<double>(-40.0));
    CHECK(crk_rating(R"([{"value":-60,"temperature":25},{"value":-35,"limitedBy":"package"}])") ==
          std::optional<double>(-35.0));
    CHECK(crk_rating(R"([{"value":-60,"temperature":25},{"value":-80,"limitedBy":"package"}])") ==
          std::optional<double>(-60.0));
}

TEST_CASE("currentRatingKinds: two figures of one kind for one condition that differ are a "
          "contradiction; a silicon / package pair is not",
          "[currentRatingKinds]") {
    // Pairs: two kinds at one temperature, at 25 C and elsewhere, whichever is larger.
    for (const char* pair : {CRK_FDB016, CRK_FDB088N08,
                             R"([{"value":216,"temperature":100,"limitedBy":"silicon"},
                                 {"value":160,"temperature":100,"limitedBy":"package"}])",
                             R"([{"value":216,"temperature":100,"limitedBy":"silicon"},
                                 {"value":200,"temperature":100}])",
                             // one kind, two conditions: case and heatsink at one temperature
                             R"([{"value":216,"temperature":100,"limitedBy":"silicon"},
                                 {"value":200,"temperature":100,"limitedBy":"silicon","reference":"heatsink"}])",
                             // without temperature: one of each kind
                             R"([{"value":160,"temperature":25},{"value":80,"limitedBy":"package"},
                                 {"value":90,"limitedBy":"silicon"},{"value":95}])",
                             // a figure with and one without temperature are two conditions
                             R"([{"value":160,"temperature":25,"limitedBy":"package"},
                                 {"value":80,"limitedBy":"package"}])"}) {
        const json l = json::parse(pair);
        INFO(pair);
        CHECK_NOTHROW(current_rating_points(&l, "id"));
        CHECK_NOTHROW(case_rating_at_25c(&l, "id"));
    }
    // The same lists with the second figure given the FIRST one's kind and condition.
    for (const char* clash : {
             R"([{"value":306,"temperature":25,"limitedBy":"silicon"},
                 {"value":160,"temperature":25,"limitedBy":"silicon"}])",
             R"([{"value":85,"temperature":25,"limitedBy":"package"},
                 {"value":120,"temperature":25,"limitedBy":"package"}])",
             // not only at 25 C: any temperature
             R"([{"value":216,"temperature":100,"limitedBy":"silicon"},
                 {"value":160,"temperature":100,"limitedBy":"silicon"}])",
             R"([{"value":216,"temperature":100},{"value":200,"temperature":100,"reference":"case"}])",
             R"([{"value":216,"temperature":100,"limitedBy":"silicon","reference":"heatsink"},
                 {"value":200,"temperature":100,"limitedBy":"silicon","reference":"heatsink"}])",
             // and among the figures without temperature
             R"([{"value":160,"temperature":25},{"value":80,"limitedBy":"package"},
                 {"value":90,"limitedBy":"package"}])",
             R"([{"value":160,"temperature":25},{"value":80},{"value":95}])"}) {
        const json l = json::parse(clash);
        INFO(clash);
        CHECK_THROWS_AS(current_rating_points(&l, "id"), MalformedField);
        CHECK_THROWS_AS(case_rating_at_25c(&l, "id"), MalformedField);
    }
}

TEST_CASE("currentRatingKinds: validate() takes the lowest applicable figure as the MOSFET's "
          "25 C rating",
          "[currentRatingKinds]") {
    // FDB8870: 160 A at 25 C, package limit 80 A without temperature -> 80 A.
    CHECK(crk_rating_through_validate(crk_fdb8870()) == std::optional<double>(80.0));
    {
        // A 100 A pulse probe sits between the two figures: at 80 A the check is quiet...
        json p = crk_fdb8870();
        crk_el(p)["pulsedDrainCurrent"] = 100.0;
        const Verdict ok = V.validate(p);
        CHECK_FALSE(has_code(ok, "MOS_IPULSE_VS_IDC"));
        for (const char* c : CRK_CASE_25C_CODES) CHECK_FALSE(crk_skipped(ok, c));
        // ...and with exactly the package label taken away (a silicon, then an unlabelled
        // figure without temperature takes no part) the rating is 160 A and the check fires.
        for (const char* kind : {R"("silicon")", ""}) {
            json m = p;
            if (std::string(kind).empty()) crk_idc(m)[1].erase("limitedBy");
            else crk_idc(m)[1]["limitedBy"] = json::parse(kind);
            const Verdict bad = V.validate(m);
            CHECK(has(bad, "MOS_IPULSE_VS_IDC", Severity::Impossible));
            const Finding* f = crk_find(bad, "MOS_IPULSE_VS_IDC");
            REQUIRE(f != nullptr);
            CHECK(f->threshold == 160.0);
            CHECK(f->value == 100.0);
        }
    }

    // FDB016N04AL7 (SAS example 34): 306 A silicon and 160 A package at 25 C -> 160 A.
    {
        const json real = crk_fdb016();
        Verdict v;
        REQUIRE_NOTHROW(v = V.validate(real));
        CHECK_FALSE(has_code(v, "MOS_IPULSE_VS_IDC"));  // I_DM 1224 A, above either figure
        for (const char* c : CRK_CASE_25C_CODES) CHECK_FALSE(crk_skipped(v, c));
        CHECK(crk_rating_through_validate(real) == std::optional<double>(160.0));
        json p = real;
        crk_el(p)["pulsedDrainCurrent"] = 200.0;  // probe between 160 and 306
        CHECK_FALSE(has_code(V.validate(p), "MOS_IPULSE_VS_IDC"));
        json m = p;
        crk_idc(m).erase(2);  // exactly the package point removed
        const Verdict bad = V.validate(m);
        CHECK(has(bad, "MOS_IPULSE_VS_IDC", Severity::Impossible));
        REQUIRE(crk_find(bad, "MOS_IPULSE_VS_IDC") != nullptr);
        CHECK(crk_find(bad, "MOS_IPULSE_VS_IDC")->threshold == 306.0);
    }

    // AOT1404L (SAS example 35): 220 A at 25 C, 157 A at 100 C, package limit 120 A -> 120 A.
    {
        const json real = crk_aot1404l();
        Verdict v;
        REQUIRE_NOTHROW(v = V.validate(real));
        CHECK_FALSE(has_code(v, "MOS_IPULSE_VS_IDC"));  // I_DM 500 A
        for (const char* c : CRK_CASE_25C_CODES) CHECK_FALSE(crk_skipped(v, c));
        CHECK(crk_rating_through_validate(real) == std::optional<double>(120.0));
        json p = real;
        crk_el(p)["pulsedDrainCurrent"] = 150.0;  // probe between 120 and 220
        CHECK_FALSE(has_code(V.validate(p), "MOS_IPULSE_VS_IDC"));
        json m = p;
        crk_idc(m)[2].erase("limitedBy");  // exactly the label removed
        const Verdict bad = V.validate(m);
        CHECK(has(bad, "MOS_IPULSE_VS_IDC", Severity::Impossible));
        REQUIRE(crk_find(bad, "MOS_IPULSE_VS_IDC") != nullptr);
        CHECK(crk_find(bad, "MOS_IPULSE_VS_IDC")->threshold == 220.0);
    }

    // FDB088N08's figures: package (120 A) above silicon (85 A) is no finding of any kind.
    {
        json p = crk_fdb8870();
        crk_idc(p) = crk_list(CRK_FDB088N08);
        Verdict v;
        REQUIRE_NOTHROW(v = V.validate(p));
        CHECK(v.valid);
        for (const char* c : CRK_CASE_25C_CODES) CHECK_FALSE(has_code(v, c));
        CHECK(crk_rating_through_validate(p) == std::optional<double>(85.0));
    }
}

TEST_CASE("currentRatingKinds: a MOSFET list without a 25 C case point is read, skipped for "
          "the 25 C checks and never thrown",
          "[currentRatingKinds]") {
    // Only figures without temperature: no 25 C rating, so the checks that need one are named
    // as skipped; the 1 A probe that fires on every rated record stays quiet.
    for (const char* only : {R"([{"value":80,"limitedBy":"package"}])", R"([{"value":80}])",
                             R"([{"value":80,"limitedBy":"silicon"}])"}) {
        json p = crk_fdb8870();
        crk_idc(p) = crk_list(only);
        crk_el(p)["pulsedDrainCurrent"] = 1.0;
        INFO(only);
        Verdict v;
        REQUIRE_NOTHROW(v = V.validate(p));
        CHECK_FALSE(has_code(v, "MOS_IPULSE_VS_IDC"));
        for (const char* c : CRK_CASE_25C_CODES) CHECK(crk_skipped(v, c));
    }
    // The counter-case: the same record WITH its 25 C case point is rated and checked.
    {
        json p = crk_fdb8870();
        crk_el(p)["pulsedDrainCurrent"] = 1.0;
        const Verdict v = V.validate(p);
        CHECK(has(v, "MOS_IPULSE_VS_IDC", Severity::Impossible));
        for (const char* c : CRK_CASE_25C_CODES) CHECK_FALSE(crk_skipped(v, c));
    }
    // Malformed points stay typed errors through the validator, never a pass.
    for (const char* bad : {R"([{"value":160,"temperature":25},{"value":80,"limitedBy":"bondwire"}])",
                            R"([{"value":160,"temperature":25},{"value":80,"limitedBy":"package","reference":"case"}])",
                            R"([{"value":160,"temperature":25},{"value":80,"limitedBy":"package"},
                                {"value":90,"limitedBy":"package"}])",
                            R"([{"value":216,"temperature":100,"limitedBy":"silicon"},
                                {"value":160,"temperature":100,"limitedBy":"silicon"}])"}) {
        json p = crk_fdb8870();
        crk_idc(p) = crk_list(bad);
        INFO(bad);
        CHECK_THROWS_AS(V.validate(p), MalformedField);
    }
}

TEST_CASE("currentRatingKinds: the ambient-vs-case check compares with the lowest applicable "
          "figure",
          "[currentRatingKinds]") {
    // Si7450DP (SAS example 15) rates 5.3 A at T_A = 25 C (10 s row). The case-side figures
    // written here are probes, not Si7450DP's: a 60 A case figure is above every ambient row.
    json p = si7450dp();
    mos_el(p)["continuousDrainCurrent"] = crk_list(R"([{"value":60,"temperature":25}])");
    CHECK_FALSE(has_code(V.validate(p), "MOS_AMB_ABOVE_CASE"));
    // A package limit of 5 A without temperature caps the 25 C rating at 5 A: an ambient
    // rating above what the package may carry is impossible.
    mos_el(p)["continuousDrainCurrent"] =
        crk_list(R"([{"value":60,"temperature":25},{"value":5,"limitedBy":"package"}])");
    const Verdict capped = V.validate(p);
    CHECK(has(capped, "MOS_AMB_ABOVE_CASE", Severity::Impossible));
    REQUIRE(crk_find(capped, "MOS_AMB_ABOVE_CASE") != nullptr);
    CHECK(crk_find(capped, "MOS_AMB_ABOVE_CASE")->threshold == 5.0);
    // The same 5 A as an unlabelled or a silicon figure without temperature takes no part.
    for (const char* other : {R"([{"value":60,"temperature":25},{"value":5}])",
                              R"([{"value":60,"temperature":25},{"value":5,"limitedBy":"silicon"}])"}) {
        mos_el(p)["continuousDrainCurrent"] = crk_list(other);
        INFO(other);
        CHECK_FALSE(has_code(V.validate(p), "MOS_AMB_ABOVE_CASE"));
    }
}

TEST_CASE("currentRatingKinds: an IGBT's bond-wire-limited figure is a package point, bounded "
          "like every other",
          "[currentRatingKinds]") {
    // Synthetic record: a 25 C figure limited by the bond wires (stored "package"), the 100 C
    // figure, and a figure without temperature.
    const char* good = R"([{"value":80,"temperature":25,"limitedBy":"package"},
                            {"value":75,"temperature":100},
                            {"value":90,"limitedBy":"package"}])";
    Verdict v;
    REQUIRE_NOTHROW(v = V.validate(crk_igbt(good)));
    CHECK_FALSE(has_code(v, "IGBT_POSITIVITY"));
    CHECK_FALSE(has_code(v, "IGBT_IC_RANGE"));
    {
        const json l = crk_list(good);
        const auto pts = current_rating_points(&l, "continuousCollectorCurrent");
        REQUIRE(pts.size() == 3);
        CHECK(pts[0].limit == RatingLimit::Package);
        CHECK_FALSE(pts[2].temperature.has_value());
        CHECK(case_rating_at_25c(&l, "continuousCollectorCurrent") == std::optional<double>(80.0));
    }
    // Positivity and the magnitude ceiling bound a printed current whatever its kind and
    // with or without a temperature: one figure mutated at a time.
    const Verdict zero_pkg = V.validate(crk_igbt(R"([{"value":0,"temperature":25,"limitedBy":"package"},
                                                      {"value":75,"temperature":100}])"));
    CHECK(has(zero_pkg, "IGBT_POSITIVITY", Severity::Impossible));
    const Verdict zero_bare = V.validate(crk_igbt(R"([{"value":80,"temperature":25,"limitedBy":"package"},
                                                       {"value":0,"limitedBy":"package"}])"));
    CHECK(has(zero_bare, "IGBT_POSITIVITY", Severity::Impossible));
    const Verdict huge_bare = V.validate(crk_igbt(R"([{"value":80,"temperature":25,"limitedBy":"package"},
                                                       {"value":16001200,"limitedBy":"package"}])"));
    CHECK(has(huge_bare, "IGBT_IC_RANGE", Severity::Impossible));
    REQUIRE(crk_find(huge_bare, "IGBT_IC_RANGE") != nullptr);
    CHECK(crk_find(huge_bare, "IGBT_IC_RANGE")->value == 16001200.0);
    const Verdict huge_si = V.validate(crk_igbt(R"([{"value":16001200,"temperature":25,"limitedBy":"silicon"},
                                                     {"value":80,"temperature":25,"limitedBy":"package"}])"));
    CHECK(has(huge_si, "IGBT_IC_RANGE", Severity::Impossible));

    // A malformed point is a typed error through the validator, never a pass (the premise the
    // reversed [ic-points] case used to carry on [{"value":50}], kept here on a point that
    // is still malformed).
    for (const char* bad : {R"([{"temperature":95}])",
                            R"([{"value":80,"temperature":25,"limitedBy":"bondwire"}])",
                            R"([{"value":80,"reference":"case"}])",
                            R"([{"value":80,"temperature":100},{"value":75,"temperature":100}])"}) {
        INFO(bad);
        CHECK_THROWS_AS(V.validate(crk_igbt(bad)), MalformedField);
    }
}


// --- SAS d07260a (optocouplers with a supply pin, BV_CEO) and CTAS e658995 (dead time per
// --- setting, brown-in level, trip as a pin current) ----------------------------------------
//
// The good records are the schema repos' own examples (real parts, read from the sibling
// checkouts). Every bad case changes one printed figure of one of them. A finding is
// identified by code, severity and its two numbers, never by its text, so each case belongs
// to one emitting site even where a code has several.
namespace {

json s0102_opto(const std::string& file) {
    const std::string path = std::string(TAS_VALIDATOR_ROOT_DIR) + "/../../SAS/examples/" + file;
    std::ifstream in(path);
    INFO("SAS example fixture: " << path);
    REQUIRE(in.good());
    json doc = json::parse(in);
    REQUIRE(doc.contains("optocoupler"));
    return json{{"semiconductor", doc}};
}
json fodm453() { return s0102_opto("39_optocoupler_photodiode_transistor_fodm453.json"); }
json hcpl0701() { return s0102_opto("40_optocoupler_split_darlington_hcpl0701.json"); }
json mct62() { return s0102_opto("41_optocoupler_breakdown_voltage_mct62.json"); }

json ncp51820() { return ctas_example("ncp51820-dead-time-by-resistor.json"); }
json ncp1618a() { return ctas_example("ncp1618a-sense-current-ocp.json"); }

// The first protection of ncp1618a that states `key`.
json& prot_with(json& p, const char* key) {
    for (json& x : p["controller"]["manufacturerInfo"]["datasheetInfo"]["protections"])
        if (x.contains(key)) return x;
    throw std::logic_error(std::string("no protection states ") + key);
}

// How many findings carry this code, severity, value and threshold.
int fired(const Verdict& v, const char* code, Severity sev, double value, double threshold) {
    int n = 0;
    for (const auto& f : v.findings)
        if (f.code == code && f.severity == sev && f.value == Catch::Approx(value).margin(0) &&
            f.threshold == Catch::Approx(threshold).margin(0))
            ++n;
    return n;
}
bool skips(const Verdict& v, const std::string& code) {
    return std::find(v.skipped.begin(), v.skipped.end(), code) != v.skipped.end();
}

}  // namespace

TEST_CASE("opto0102: the three SAS d07260a examples carry no finding", "[opto0102]") {
    for (const json& p : {fodm453(), hcpl0701(), mct62()}) {
        Verdict v;
        REQUIRE_NOTHROW(v = V.validate(p));
        CHECK(v.valid);
        for (const auto& f : v.findings) UNSCOPED_INFO(f.code << " on " << f.reference);
        CHECK(v.findings.empty());
    }
}

TEST_CASE("opto0102: the two new output stages are known, any other name still throws",
          "[opto0102]") {
    for (const char* known : {"photodiodeTransistor", "splitDarlington"}) {
        json p = fodm453();
        sas_ds(p, "optocoupler")["part"]["subType"] = known;
        INFO(known);
        CHECK_NOTHROW(V.validate(p));
    }
    for (const char* unknown : {"photoTriac", "PhotodiodeTransistor", "darlington", ""}) {
        json p = fodm453();
        sas_ds(p, "optocoupler")["part"]["subType"] = unknown;
        INFO(unknown);
        CHECK_THROWS_AS(V.validate(p), MalformedField);
    }
}

TEST_CASE("OPT_TEST_ABOVE_RATING: V_O of the CTR test against outputVoltageMax", "[opto0102]") {
    json p = fodm453();  // rated 20 V
    op_el(p)["currentTransferRatioVce"] = 20;
    CHECK_FALSE(has_code(V.validate(p), "OPT_TEST_ABOVE_RATING"));
    op_el(p)["currentTransferRatioVce"] = 20.5;
    const Verdict v = V.validate(p);
    CHECK(fired(v, "OPT_TEST_ABOVE_RATING", Severity::Impossible, 20.5, 20) == 1);
    CHECK_FALSE(v.valid);
}

TEST_CASE("OPT_TEST_ABOVE_RATING: V_CC of the CTR test against supplyVoltageMax", "[opto0102]") {
    json p = hcpl0701();  // rated 18 V
    op_el(p)["currentTransferRatioSupplyVoltage"] = 18;
    CHECK_FALSE(has_code(V.validate(p), "OPT_TEST_ABOVE_RATING"));
    op_el(p)["currentTransferRatioSupplyVoltage"] = 45;
    CHECK(fired(V.validate(p), "OPT_TEST_ABOVE_RATING", Severity::Impossible, 45, 18) == 1);
}

TEST_CASE("OPT_TEST_ABOVE_RATING: LED current of the CTR test against inputSurgeCurrent",
          "[opto0102]") {
    json p = fodm453();  // I_F 25 mA DC, 1 A transient
    op_el(p)["currentTransferRatioForwardCurrent"] = 0.05;  // pulsed above the DC rating
    CHECK_FALSE(has_code(V.validate(p), "OPT_TEST_ABOVE_RATING"));
    op_el(p)["currentTransferRatioForwardCurrent"] = 1.6;
    CHECK(fired(V.validate(p), "OPT_TEST_ABOVE_RATING", Severity::Impossible, 1.6, 1.0) == 1);
}

TEST_CASE("OPT_TEST_ABOVE_RATING: LED current of the delay test against inputSurgeCurrent",
          "[opto0102]") {
    json p = fodm453();
    op_el(p)["propagationDelayForwardCurrent"] = 0.05;
    CHECK_FALSE(has_code(V.validate(p), "OPT_TEST_ABOVE_RATING"));
    op_el(p)["propagationDelayForwardCurrent"] = 16;  // mA stored as A
    CHECK(fired(V.validate(p), "OPT_TEST_ABOVE_RATING", Severity::Impossible, 16, 1.0) == 1);
}

TEST_CASE("OPT_TEST_ABOVE_RATING: a rating the record does not state is reported as skipped",
          "[opto0102]") {
    json p = fodm453();
    const Verdict full = V.validate(p);
    for (const char* k : {"outputVoltageMax", "supplyVoltageMax", "inputSurgeCurrent"}) {
        const std::string code = std::string("OPT_TEST_ABOVE_RATING:") + k;
        CHECK_FALSE(skips(full, code));
        json q = p;
        op_el(q).erase(k);
        CHECK(skips(V.validate(q), code));
    }
}

TEST_CASE("OPT_CTR_OUTPUT_CURRENT: CTR x I_F against the peak output current", "[opto0102]") {
    json p = fodm453();  // I_O(pk) 16 mA, CTR test at I_F 16 mA
    op_el(p)["currentTransferRatio"] = {{"minimum", 0.99}};
    CHECK_FALSE(has_code(V.validate(p), "OPT_CTR_OUTPUT_CURRENT"));
    op_el(p)["currentTransferRatio"] = {{"minimum", 20}, {"maximum", 50}};  // percent
    Verdict v = V.validate(p);
    CHECK(fired(v, "OPT_CTR_OUTPUT_CURRENT", Severity::Impossible, 0.32, 0.016) == 1);
    CHECK_FALSE(v.valid);
    // the typical stands in for a minimum the sheet does not print
    op_el(p)["currentTransferRatio"] = {{"nominal", 20}};
    CHECK(fired(V.validate(p), "OPT_CTR_OUTPUT_CURRENT", Severity::Impossible, 0.32, 0.016) == 1);
    // a maximum alone does not say that the current flows
    op_el(p)["currentTransferRatio"] = {{"maximum", 50}};
    v = V.validate(p);
    CHECK_FALSE(has_code(v, "OPT_CTR_OUTPUT_CURRENT"));
    CHECK(skips(v, "OPT_CTR_OUTPUT_CURRENT"));
}

TEST_CASE("OPT_CTR_OUTPUT_CURRENT: against the average rating alone it is SUSPICIOUS",
          "[opto0102]") {
    json p = hcpl0701();  // I_O 60 mA average, no peak printed; 5.0 x 1.6 mA = 8 mA
    REQUIRE_FALSE(op_el(p).contains("collectorPeakCurrent"));
    CHECK_FALSE(has_code(V.validate(p), "OPT_CTR_OUTPUT_CURRENT"));
    op_el(p)["currentTransferRatio"] = {{"minimum", 500}, {"maximum", 2600}};  // percent
    const Verdict v = V.validate(p);
    CHECK(fired(v, "OPT_CTR_OUTPUT_CURRENT", Severity::Suspicious, 0.8, 0.06) == 1);
    CHECK(v.valid);
}

TEST_CASE("opto0102: the supplied-transistor checks leave a phototransistor alone", "[opto0102]") {
    json p = mct62();  // I_F(pk) 3 A, I_C 30 mA
    op_el(p)["currentTransferRatioForwardCurrent"] = 5;
    const Verdict v = V.validate(p);
    CHECK_FALSE(has_code(v, "OPT_TEST_ABOVE_RATING"));
    CHECK_FALSE(has_code(v, "OPT_CTR_OUTPUT_CURRENT"));
    CHECK_FALSE(skips(v, "OPT_CTR_OUTPUT_CURRENT"));
}

TEST_CASE("OPT_DELAY_POSITIVE: a zero or negative propagation delay fires on either edge",
          "[opto0102]") {
    for (const char* k : {"propagationDelayHighToLow", "propagationDelayLowToHigh"}) {
        INFO(k);
        json p = fodm453();
        op_el(p)[k] = {{"minimum", 0}, {"nominal", 4e-7}};  // a vacuous printed bound
        CHECK_FALSE(has_code(V.validate(p), "OPT_DELAY_POSITIVE"));
        op_el(p)[k] = {{"minimum", -1e-7}, {"nominal", 4e-7}};
        CHECK(fired(V.validate(p), "OPT_DELAY_POSITIVE", Severity::Impossible, -1e-7, 0) == 1);
        op_el(p)[k] = {{"nominal", 0}, {"maximum", 8e-7}};
        CHECK(fired(V.validate(p), "OPT_DELAY_POSITIVE", Severity::Impossible, 0, 0) == 1);
    }
}

TEST_CASE("OPT_DELAY_ORDER: a typical delay above its maximum fires on either edge",
          "[opto0102]") {
    for (const char* k : {"propagationDelayHighToLow", "propagationDelayLowToHigh"}) {
        INFO(k);
        json p = fodm453();
        op_el(p)[k] = {{"nominal", 8e-7}, {"maximum", 8e-7}};
        CHECK_FALSE(has_code(V.validate(p), "OPT_DELAY_ORDER"));
        op_el(p)[k] = {{"nominal", 9e-7}, {"maximum", 8e-7}};
        CHECK(fired(V.validate(p), "OPT_DELAY_ORDER", Severity::Impossible, 9e-7, 8e-7) == 1);
    }
}

TEST_CASE("OPT_ISOLATION_ORDER: transient and surge ratings are not below the working voltage",
          "[opto0102]") {
    json p = fodm453();  // the sheet's IEC figures: V_IORM 565 V, V_IOTM 4000 V
    json& iso = op_el(p)["isolation"];
    iso["workingVoltage"] = 565;
    iso["transientVoltage"] = 4000;
    iso["surgeVoltage"] = 565;
    CHECK_FALSE(has_code(V.validate(p), "OPT_ISOLATION_ORDER"));
    iso["transientVoltage"] = 400;
    CHECK(fired(V.validate(p), "OPT_ISOLATION_ORDER", Severity::Impossible, 400, 565) == 1);
    iso["transientVoltage"] = 4000;
    iso["surgeVoltage"] = 60;
    CHECK(fired(V.validate(p), "OPT_ISOLATION_ORDER", Severity::Impossible, 60, 565) == 1);
}

TEST_CASE("OPT_ISOLATION_CREEPAGE: a creepage below the clearance is SUSPICIOUS", "[opto0102]") {
    json p = fodm453();
    REQUIRE(op_el(p)["isolation"]["creepage"] == op_el(p)["isolation"]["clearance"]);
    CHECK_FALSE(has_code(V.validate(p), "OPT_ISOLATION_CREEPAGE"));
    op_el(p)["isolation"]["creepage"] = 0.008;  // HCPL2530M/D: package and wide-lead option
    op_el(p)["isolation"]["clearance"] = 0.01016;
    const Verdict v = V.validate(p);
    CHECK(fired(v, "OPT_ISOLATION_CREEPAGE", Severity::Suspicious, 0.008, 0.01016) == 1);
    CHECK(v.valid);
}

TEST_CASE("OPT_BREAKDOWN_POSITIVE: a zero breakdown voltage fires", "[opto0102]") {
    json p = mct62();
    CHECK_FALSE(has_code(V.validate(p), "OPT_BREAKDOWN_POSITIVE"));
    op_el(p)["collectorEmitterBreakdownVoltage"] = {{"minimum", 0}, {"nominal", 85}};
    CHECK(fired(V.validate(p), "OPT_BREAKDOWN_POSITIVE", Severity::Impossible, 0, 0) == 1);
    op_el(p)["collectorEmitterBreakdownVoltage"] = -30;
    CHECK(fired(V.validate(p), "OPT_BREAKDOWN_POSITIVE", Severity::Impossible, -30, 0) == 1);
}

TEST_CASE("OPT_BREAKDOWN_ORDER: a minimum above the typical fires", "[opto0102]") {
    json p = mct62();
    op_el(p)["collectorEmitterBreakdownVoltage"] = {{"minimum", 85}, {"nominal", 85}};
    CHECK_FALSE(has_code(V.validate(p), "OPT_BREAKDOWN_ORDER"));
    op_el(p)["collectorEmitterBreakdownVoltage"] = {{"minimum", 85}, {"nominal", 30}};
    CHECK(fired(V.validate(p), "OPT_BREAKDOWN_ORDER", Severity::Impossible, 85, 30) == 1);
}

TEST_CASE("OPT_BREAKDOWN_RATING: a breakdown below the V_CEO rating fires", "[opto0102]") {
    json p = mct62();  // BV_CEO 30 V minimum
    op_el(p)["collectorEmitterVoltage"] = 30;
    CHECK_FALSE(has_code(V.validate(p), "OPT_BREAKDOWN_RATING"));
    op_el(p)["collectorEmitterVoltage"] = 70;
    CHECK(fired(V.validate(p), "OPT_BREAKDOWN_RATING", Severity::Impossible, 30, 70) == 1);
}

TEST_CASE("OPT_BREAKDOWN_TEST: a test voltage above the guaranteed breakdown is SUSPICIOUS",
          "[opto0102]") {
    for (const char* k : {"collectorDarkCurrentVce", "currentTransferRatioVce"}) {
        INFO(k);
        json p = mct62();
        op_el(p)[k] = 30;
        CHECK_FALSE(has_code(V.validate(p), "OPT_BREAKDOWN_TEST"));
        op_el(p)[k] = 48;
        const Verdict v = V.validate(p);
        CHECK(fired(v, "OPT_BREAKDOWN_TEST", Severity::Suspicious, 48, 30) == 1);
        CHECK(v.valid);
        // a typical alone guarantees nothing
        op_el(p)["collectorEmitterBreakdownVoltage"] = {{"nominal", 30}};
        CHECK_FALSE(has_code(V.validate(p), "OPT_BREAKDOWN_TEST"));
    }
}

TEST_CASE("opto0102: a breakdown voltage without any stated end is malformed", "[opto0102]") {
    for (const char* bad : {R"({})", R"({"minimum":null,"nominal":null,"maximum":null})",
                            R"([30])", R"("30")"}) {
        INFO(bad);
        json p = mct62();
        op_el(p)["collectorEmitterBreakdownVoltage"] = json::parse(bad);
        CHECK_THROWS_AS(V.validate(p), MalformedField);  // no V_CEO rating beside it
        op_el(p)["collectorEmitterVoltage"] = 30;
        CHECK_THROWS_AS(V.validate(p), MalformedField);
    }
}

TEST_CASE("ctas0102: the six CTAS e658995 examples carry no finding", "[ctas0102]") {
    for (const char* file :
         {"ncp51820-dead-time-by-resistor.json", "fsb117h-pin-set-current-limit.json",
          "ncp1618a-sense-current-ocp.json", "ncv8152-dual-output-ldo.json",
          "fan5904uc00x-pfm-below-1v.json", "fan5904uc01x-pfm-at-all-outputs.json"}) {
        Verdict v;
        REQUIRE_NOTHROW(v = V.validate(ctas_example(file)));
        CHECK(v.valid);
        for (const auto& f : v.findings) UNSCOPED_INFO(file << ": " << f.code);
        CHECK(v.findings.empty());
    }
}

// NCP51820 is a gate driver without a switching frequency of its own, and no example states
// both facts, so the cases below ADD switchingFrequencyMin / Max to it (synthetic).
TEST_CASE("CTL_DEADTIME: a settable dead time beyond the longest period fires", "[ctas0102]") {
    json p = ncp51820();  // 30 ns and 200 ns typical
    CHECK_FALSE(has_code(V.validate(p), "CTL_DEADTIME"));
    ctl_elec(p)["switchingFrequencyMin"] = 1e5;
    ctl_elec(p)["switchingFrequencyMax"] = 1e7;  // 200 ns fits 10 us, not 100 ns
    CHECK_FALSE(has_code(V.validate(p), "CTL_DEADTIME"));
    ctl_elec(p)["switchingFrequencyMin"] = 8e6;  // 125 ns: the 200 ns point, not the 30 ns one
    const Verdict v = V.validate(p);
    CHECK(fired(v, "CTL_DEADTIME", Severity::Impossible, 2e-7, 1.25e-7) == 1);
    CHECK(fired(v, "CTL_DEADTIME", Severity::Impossible, 3e-8, 1.25e-7) == 0);
    CHECK_FALSE(v.valid);
}

TEST_CASE("CTL_DEADTIME: against the highest frequency alone it is SUSPICIOUS", "[ctas0102]") {
    json p = ncp51820();
    ctl_elec(p)["switchingFrequencyMax"] = 1e6;
    CHECK_FALSE(has_code(V.validate(p), "CTL_DEADTIME"));
    ctl_elec(p)["switchingFrequencyMax"] = 8e6;
    const Verdict v = V.validate(p);
    CHECK(fired(v, "CTL_DEADTIME", Severity::Suspicious, 2e-7, 1.25e-7) == 1);
    CHECK_FALSE(has(v, "CTL_DEADTIME", Severity::Impossible));
}

TEST_CASE("CTL_BAND_ORDER: an inverted dead-time band fires", "[ctas0102]") {
    json p = ncp51820();
    CHECK_FALSE(has_code(V.validate(p), "CTL_BAND_ORDER"));
    ctl_elec(p)["gateDrive"]["deadTimePoints"][0]["deadTime"]["minimum"] = 3.4e-8;  // typ 30 ns
    CHECK(fired(V.validate(p), "CTL_BAND_ORDER", Severity::Impossible, 3.4e-8, 3e-8) == 1);
}

TEST_CASE("CTL_BAND_ORDER: an inverted brown-in band fires", "[ctas0102]") {
    json p = ncp1618a();  // 103 / 111 / 119 V
    CHECK_FALSE(has_code(V.validate(p), "CTL_BAND_ORDER"));
    prot_with(p, "restartThreshold")["restartThreshold"]["maximum"] = 110;
    CHECK(fired(V.validate(p), "CTL_BAND_ORDER", Severity::Impossible, 111, 110) == 1);
}

TEST_CASE("CTL_BAND_ORDER: an inverted sense-current band fires", "[ctas0102]") {
    json p = ncp1618a();  // 185 / 200 / 215 uA
    prot_with(p, "senseCurrent")["senseCurrent"]["threshold"]["minimum"] = 2.05e-4;
    CHECK(fired(V.validate(p), "CTL_BAND_ORDER", Severity::Impossible, 2.05e-4, 2e-4) == 1);
}

TEST_CASE("CTL_RESTART_ORDER: the brown-in level lies above the trip, like ends compared",
          "[ctas0102]") {
    json p = ncp1618a();  // restart 103 / 111 / 119 V over trip 92 / 100 / 108 V
    REQUIRE(prot_with(p, "restartThreshold")["restartThreshold"]["minimum"] <
            prot_with(p, "restartThreshold")["threshold"]["maximum"]);  // the bands overlap
    CHECK_FALSE(has_code(V.validate(p), "CTL_RESTART_ORDER"));

    json q = p;
    prot_with(q, "restartThreshold")["restartThreshold"]["nominal"] = 100;  // equal: no gap
    CHECK(fired(V.validate(q), "CTL_RESTART_ORDER", Severity::Impossible, 100, 100) == 1);
    q = p;
    prot_with(q, "restartThreshold")["restartThreshold"]["minimum"] = 90;
    CHECK(fired(V.validate(q), "CTL_RESTART_ORDER", Severity::Impossible, 90, 92) == 1);
    q = p;
    prot_with(q, "restartThreshold")["threshold"]["maximum"] = 125;
    CHECK(fired(V.validate(q), "CTL_RESTART_ORDER", Severity::Impossible, 119, 125) == 1);
    q = p;
    prot_with(q, "restartThreshold")["threshold"] = 115;  // a bare number is the typical
    CHECK(fired(V.validate(q), "CTL_RESTART_ORDER", Severity::Impossible, 111, 115) == 1);
}

TEST_CASE("ctas0102: an uninterpretable point or protection is malformed, not skipped",
          "[ctas0102]") {
    json p = ncp51820();
    ctl_elec(p)["gateDrive"]["deadTimePoints"][1].erase("deadTime");
    CHECK_THROWS_AS(V.validate(p), MalformedField);
    p = ncp51820();
    ctl_elec(p)["gateDrive"]["deadTimePoints"][1] = 2e-7;
    CHECK_THROWS_AS(V.validate(p), MalformedField);
    p = ncp1618a();
    prot_with(p, "senseCurrent")["senseCurrent"].erase("threshold");
    CHECK_THROWS_AS(V.validate(p), MalformedField);
    p = ncp1618a();
    p["controller"]["manufacturerInfo"]["datasheetInfo"]["protections"][0] = "ocp";
    CHECK_THROWS_AS(V.validate(p), MalformedField);
}
