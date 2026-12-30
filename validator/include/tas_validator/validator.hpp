// SPDX-License-Identifier: MIT
// TAS Physics Validator — public API.
//
// Given a single TAS catalog part record (one NDJSON line as JSON), decide
// whether it is physically valid and explain why. Verdict model (per user
// decision): each check yields a Finding only when it fires; a part is INVALID
// iff it has at least one IMPOSSIBLE finding. SUSPICIOUS findings are warnings
// that do not, by themselves, invalidate a part.
#pragma once

#include <nlohmann/json.hpp>

#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

namespace tas {

using json = nlohmann::json;

enum class Severity { Ok, Suspicious, Impossible };

const char* to_string(Severity s);

// Which converter of an AAS analogInputOutput record a finding concerns. Such a
// record holds an ADC and a DAC, and each is judged by the checks of the
// standalone family (see check_analog_io in analog.cpp), so the same code can
// fire once per converter. A consumer tells the two apart by this field, never
// by the message text. None on everything else: a finding about the part as a
// whole (its part-level blocks, AIO_FACT_TWO_HOMES, the record-level GEN_*
// findings) and every finding of every other family.
enum class Half { None, Adc, Dac };

const char* to_string(Half h);  // "none" | "adc" | "dac"; throws on a value outside the enum

struct Finding {
    std::string code;       // stable check id, e.g. "MAG_ENERGY_DENSITY"
    Severity severity = Severity::Ok;
    std::string component;  // "magnetic" | "capacitor" | "resistor" | "mosfet" | "diode" | "igbt"
    std::string reference;  // manufacturer part reference, for traceability
    std::string message;    // human-readable explanation
    double value = 0.0;     // the computed quantity that tripped the check
    double threshold = 0.0; // the bound it violated (0 if not applicable)
    Half half = Half::None; // analogInputOutput only: the converter the finding concerns
};

struct Verdict {
    bool valid = true;                 // false iff any finding is Impossible
    std::vector<Finding> findings;     // all fired checks (Suspicious + Impossible)
    std::vector<std::string> skipped;  // check codes skipped for missing input data
    // Fraction of the family's core datasheet fields that are present (0..1), or
    // -1 if no manifest exists for the component. A non-binary authenticity signal:
    // a near-empty fabricated record scores low. Does NOT affect `valid`.
    double completeness = -1.0;
};

// Context threaded into every per-family check.
struct Ctx {
    std::string component;  // discriminator, set by the dispatcher
    std::string reference;  // part reference for findings
    // The whole component object, not just its datasheetInfo. Set by the
    // dispatcher; null on the record-level findings raised before dispatch. A
    // check needs this when the fact that reinterprets a datasheet scalar lives
    // OUTSIDE datasheetInfo — CONAS puts the per-contact tier-2 detail in
    // connector.contactSystem, a sibling of manufacturerInfo.
    const json* component_obj = nullptr;
};

// Append a fired finding. `message` should already name the offending quantity.
//
// TAS_VALIDATOR_REVERT_HARNESS (tests only, never the shipped library or the
// Python module -- see CMakeLists.txt) compiles in a switch that makes named
// check codes behave as though the check had never been written. It exists for
// the counter-check this codebase learned the hard way: "a test that passes with
// the fix REVERTED proves nothing, and looks identical to one that works." With
// it, proving that is one run per code instead of one rebuild per code:
//     TAS_VALIDATOR_SUPPRESS=REL_COIL_ORDER ./build/tas_validator_tests_revert "[relay]"
// must turn that check's must-fire test RED, and must leave its must-stay-quiet
// test GREEN.
inline void emit(std::vector<Finding>& out, const Ctx& ctx, std::string code, Severity sev,
                 double value, double threshold, std::string message) {
#ifdef TAS_VALIDATOR_REVERT_HARNESS
    if (const char* suppress = std::getenv("TAS_VALIDATOR_SUPPRESS");
        suppress != nullptr && *suppress != '\0') {
        const std::string list = std::string(",") + suppress + ",";
        if (list.find("," + code + ",") != std::string::npos) return;
    }
#endif
    Finding f;
    f.code = std::move(code);
    f.severity = sev;
    f.component = ctx.component;
    f.reference = ctx.reference;
    f.message = std::move(message);
    f.value = value;
    f.threshold = threshold;
    out.push_back(std::move(f));
}

class PartValidator {
public:
    // Validate one part record (top-level object with a magnetic/capacitor/
    // resistor/semiconductor discriminator). Throws std::invalid_argument if no
    // known discriminator is present; throws MalformedField if a field a check
    // needs is present but uninterpretable.
    Verdict validate(const json& part) const;

    // Parse `text` as JSON and validate. Throws nlohmann::json::parse_error on
    // bad JSON.
    Verdict validate_json(const std::string& text) const;

    // All check codes this validator can emit (for documentation / tests).
    static std::vector<std::string> check_codes();
};

// --- build freshness (ABT #397) -----------------------------------------------
// A content fingerprint (sha256) over validator/src/*.cpp +
// validator/include/tas_validator/*.hpp, computed by tools/gen_build_fingerprint.py
// at BUILD time and baked into the module. Any consumer that loads a compiled
// tas_validator (Python binding or this static lib) can recompute the SAME
// fingerprint from a checkout's current validator/ tree (calling the same
// script -- see tools/check_freshness.py) and compare: a mismatch means the
// loaded artifact predates source changes it should reflect, regardless of
// which build-* directory it came from or what its mtime claims. Several
// build-* trees in this checkout all configure against the one validator/src;
// only a content comparison -- never a timestamp -- can tell a rebuilt tree
// from a stale sibling (mtimes survive touch/checkout/rsync unchanged).
std::string build_fingerprint();

// --- circuits -----------------------------------------------------------------
// A CIAS brick is not a part: it has no discriminator to dispatch on and no
// manufacturerInfo, so it gets its own entry point rather than a branch inside
// PartValidator::validate. The per-record contract for parts is unchanged.
//
// Verdict semantics are identical: `valid` is false iff some finding is IMPOSSIBLE.
// Throws std::invalid_argument if `brick` is not a JSON object; MalformedField if a
// field a check needs is present but uninterpretable.
//
// This is the physics gate for circuits. Shape belongs to CIAS.json, graph integrity to
// CIAS::validate_cias_structure, emittability to CiasCircuitConverter — none of which
// can see a 0 F capacitor or an inductance matrix that stores negative energy.
Verdict validate_circuit(const json& brick);

// All CIR_* check codes (for documentation / tests).
std::vector<std::string> circuit_check_codes();

// A corpus-level finding: produced by validate_corpus, which screens a whole batch
// of records for anomalies invisible to per-record validation. Every corpus rule
// is a STATISTICAL/cohort-shaped signature, never a physics violation on its own
// (see corpus.cpp) -- `severity` must be set explicitly at each emission site
// (never left to a silent default) so a downstream consumer (a corpus-driven
// quarantine campaign, the way earlier fabrication batches were actually handled)
// has an in-band signal to stop on, instead of treating every corpus finding as
// equally actionable.
struct CorpusFinding {
    std::size_t index = 0;    // index into the input records vector
    std::string code;         // e.g. "GEN_COHORT_OUTLIER"
    Severity severity = Severity::Suspicious;  // set explicitly at every emission site
    std::string reference;    // the offending part's reference
    std::string message;
    double value = 0.0;       // the outlier value
    double score = 0.0;       // robust z-score (Iglewicz-Hoaglin) that tripped it
};

// Batch screen: within each (manufacturer, component) cohort, flag a numeric field
// value that is a robust-z (median/MAD) outlier far from its cohort mates — a typo
// or fabricated value that per-record physics bounds pass. SCREENING only; this is
// kept entirely separate from validate() so the per-record contract is unchanged.
std::vector<CorpusFinding> validate_corpus(const std::vector<json>& records);

// --- per-family check entry points (implemented in the matching .cpp) ---------
// Each appends Findings for fired checks and skipped-codes for missing inputs.
void check_magnetics(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
void check_capacitors(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
void check_resistors(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
void check_mosfets(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
// SAS power module (semiconductor.module): screens the per-switch block, which
// reuses the discrete mosfet/igbt electrical shape -- see mosfets.cpp.
void check_power_modules(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
void check_diodes(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
void check_igbts(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
void check_bjts(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
// SAS thyristor (scr/triac/sidac/diac/surgeProtector), jfet and optocoupler kinds;
// each reads the package electrical block or every dies[] block -- see thyristor.cpp,
// jfet.cpp, optocoupler.cpp.
void check_thyristors(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
void check_jfets(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
void check_optocouplers(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
// SAS LED (semiconductor.led): per-emitter checks over datasheetInfo.emitters[] -- see leds.cpp.
void check_leds(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
// SAS RF power transistor (semiconductor.rfTransistor, SAS-RFC 0004): the package
// electrical block or every dies[] block, plus the printed RF rows -- see rf_transistors.cpp.
void check_rf_transistors(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
void check_varistors(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
void check_connectors(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
// Electromechanical (EMAS) and the two families that were previously undispatchable.
void check_relays(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
void check_switches(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
// EMAS protection: dispatches on part.family (fuse, resettableFuse, gasDischargeTube,
// sparkGap, surgeProtectiveDevice, fuseHolder, thermalCutoff) -- see protection.cpp.
void check_protection(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
void check_potentiometers(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
void check_connector_accessories(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
// TMAS thermal management: dispatches on the pinned `family` of the
// thermalManagement object (read from ctx.component_obj) -- see thermal.cpp.
void check_thermal_management(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
// FAS EMI line filters: {"filter": {"signalLineFilter"|"powerLineFilter": ...}}. The
// family key is parsed ONCE into FilterFamily by filter_family(): nullopt for the
// empty pre-sourcing seed, MalformedField for an unknown key or more than one.
enum class FilterFamily { SignalLine, PowerLine };
const char* to_string(FilterFamily f);  // the FAS family key, e.g. "signalLineFilter"
std::optional<FilterFamily> filter_family(const json& filter_obj);
void check_signal_line_filters(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
void check_power_line_filters(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
// RFAS RF parts: {"rf": {"antenna"|"rfFilter": ...}}. The family key is parsed ONCE
// into RfFamily by rf_family(): nullopt for the empty pre-sourcing seed,
// MalformedField for an unknown key or more than one. Only rfFilter has checks
// (rf_filters.cpp); an antenna record is refused by the dispatcher as unjudgeable.
enum class RfFamily { Antenna, Filter };
const char* to_string(RfFamily f);  // the RFAS family key, e.g. "rfFilter"
std::optional<RfFamily> rf_family(const json& rf_obj);
void check_rf_filters(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
// Shared by relays AND switches: EMAS models both families' switched circuit
// with the same contactSet/isolation types, so the contact physics lives once
// (contacts.cpp) instead of being mirrored into two files. Takes the family's
// datasheetInfo.electrical object, not a datasheetInfo.
// What closes the circuit: a metallic contact interface (every switch, and the
// electromechanical / reed / hybrid / mercury-wetted relay) or a semiconductor
// output stage (a solid-state relay, e.g. PhotoMOS: its "contact resistance" is
// a MOSFET on-resistance). The caller decides from a typed field (relay
// part.technology == "solidState"), never from description text.
enum class ContactKind { Metallic, SemiconductorOutput };
void check_contact_block(const json& electrical, ContactKind, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
void check_thermistors(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
void check_analog(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
void check_controllers(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
// Time bases (TDAS): the timeBase wrap dispatches on the oscillator/timer/latch
// sub-discriminator (ctx.component carries the subtype).
void check_oscillators(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
void check_timers(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
void check_latches(const json& datasheet, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
// Light unit-slip screening of the ideal `behavioral` atom (a TDAS record may be
// a part-less behavioral-only document, so this runs even without datasheetInfo).
void check_time_base_behavioral(const json& behavioral, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);
// CIAS bricks (see validate_circuit above). Takes the WHOLE brick, not a datasheetInfo.
void check_circuit(const json& brick, const Ctx&, std::vector<Finding>&, std::vector<std::string>& skipped);

}  // namespace tas
