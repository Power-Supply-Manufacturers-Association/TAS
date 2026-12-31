// SPDX-License-Identifier: MIT
// TAS Physics Validator — shared helpers for navigating MAS/TAS datasheet JSON.
//
// Records are draft-2020-12 documents. Physical scalars are either bare numbers
// or {nominal, minimum, maximum} objects. All values are SI (metre, henry,
// farad, ohm, hertz, volt, ampere, kelvin/celsius).
//
// Guardrail (global CLAUDE.md): no fallbacks. A *malformed* field (present but
// the wrong shape) throws MalformedField. A *missing* field yields std::nullopt
// so the calling check can skip itself — missing data must never read as valid.
#pragma once

#include <nlohmann/json.hpp>

#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace tas {

using json = nlohmann::json;

// Thrown when a required field is present but cannot be interpreted (wrong type,
// non-finite). Distinct from "absent", which is represented by std::nullopt.
struct MalformedField : std::runtime_error {
    explicit MalformedField(const std::string& what) : std::runtime_error(what) {}
};

// Walk a dotted path of object keys, e.g. at(part, "manufacturerInfo",
// "datasheetInfo", "electrical"). Returns nullptr if any segment is absent or
// not an object. Never throws.
template <typename... Keys>
const json* at(const json& node, Keys&&... keys) {
    const json* cur = &node;
    for (const std::string key : {std::string(keys)...}) {
        if (cur == nullptr || !cur->is_object() || !cur->contains(key)) return nullptr;
        cur = &(*cur)[key];
    }
    return cur;
}

// Extract a scalar from a field that is either a bare number or a
// {nominal|minimum|maximum} object by CALLING PEAS resolve_dimensional_values
// (DimensionJson.hpp, the mirror of MKF's resolver; Alf rulings 231 and 236) with
// preferred = NOMINAL: nominal, else (minimum + maximum) / 2 when both are printed,
// else maximum, else minimum. A check that needs a particular end of the band asks
// for it (scalar_toward / band_end / printed_ends), never relies on this order.
// Returns:
//   - std::nullopt        if the field is absent or JSON null
//   - the double          if it is a finite number (or such an object member)
// Throws MalformedField if present-but-uninterpretable (e.g. a string, or an
// object with no usable numeric member).
std::optional<double> scalar(const json* field, const std::string& path);

// Convenience: scalar(at(node, keys...)). The final key is also used in the
// error/skip path label.
std::optional<double> scalar_at(const json& node, const std::vector<std::string>& path);

// The end of a band a check is tuned to.
enum class BandEnd { Minimum, Maximum };

// scalar() for a check tuned to one END of a band: PEAS resolve_dimensional_values
// with preferred = MINIMUM (minimum, else nominal, else maximum) or MAXIMUM
// (maximum, else nominal, else minimum). A bare number passes through. scalar()'s
// own order (nominal, else the midpoint) is right for a check about the typical
// value; a limit or ordering check calibrated on a band's printed minimum asks for
// that end here, so a {minimum, maximum} band is not read at its midpoint (Alf
// ruling 235). nullopt when the field is absent or JSON null; MalformedField as
// scalar() (wrong type, a non-finite member, an object with no numeric end).
std::optional<double> scalar_toward(const json* field, BandEnd end, const std::string& path);

// Convenience: scalar_toward(at(node, keys...)), labelled as scalar_at().
std::optional<double> scalar_at_toward(const json& node, const std::vector<std::string>& path,
                                       BandEnd end);

// Which limit the datasheet states for a continuous current figure: SAS
// currentRatingPoint `limitedBy` (SAS 126f669). Unlabelled = the key is absent, the
// sheet states no kind. Silicon = the figure the die allows at that temperature
// ("Silicon Limited", "Die Limited", "chip limited"); Package = the figure the package
// allows (bond wires, clip, leads: "Package Limited", "Wire Bond Limited"). The kind is
// never inferred from the values: onsemi FDB088N08 prints a package figure of 120 A
// ABOVE its silicon figure of 85 A, which is no contradiction and no finding.
enum class RatingLimit { Unlabelled, Silicon, Package };

// One current rating at a stated case temperature: SAS currentRatingPoint
// ({value [A], temperature [C]}) with its kind of limit. A sheet that prints a
// silicon-limited and a package-limited figure at one case temperature is TWO such
// points, alike in temperature and different in `limit`: a pair, not a duplicate and
// not a contradiction.
struct CaseRatedPoint {
    double value;
    double temperature;
    RatingLimit limit = RatingLimit::Unlabelled;
};

// SAS's current-rating union (igbt.json continuousCollectorCurrent): a bare number
// is, BY THE SCHEMA'S DEFINITION, the rating at Tc = 25 C, so it comes back as one
// point at 25 C; a list of {value, temperature} states each rating's own case
// temperature and comes back point for point -- nothing is converted to or
// inferred at 25 C. Only CASE-referred points come back: a point with reference
// "heatsink" or "junction" is left out, and so is a point WITHOUT a temperature (it
// states no case temperature, so it is not a case-rated point; see
// current_rating_points for every point). A {nominal|minimum|maximum} object is read as scalar() reads
// it (the bare-number branch). Empty when the field is absent or JSON null.
// Throws MalformedField as current_rating_points does.
std::vector<CaseRatedPoint> case_rated_points(const json* field, const std::string& path);

// What a current rating point's temperature is measured at: SAS currentRatingPoint
// `reference` (Alf 2026-12-27). Absent means Case -- the schema's own definition,
// the meaning of every point written before the field existed. A Heatsink point
// (Infineon XHP: "I_D 1000 A at T_H = 45 C") and a Junction point (TI LMG3410R070:
// "continuous drain current 40 A at T_J = 25 C") are NOT case ratings and are never
// read as one.
enum class RatingReference { Case, Heatsink, Junction };

// One continuous current rating as the datasheet prints it. `temperature` is absent
// when the sheet prints NO temperature for the figure (SAS 126f669: onsemi FDB8870
// "Package current limitation is 80A"): such a point is never a 25 C point, no
// temperature is ever invented for it, and every temperature-dependent use skips it.
// `reference` says what the temperature is measured at and means something only
// beside one (a point without temperature carries Case, the enum's zero, and is
// never a case-rated point). `limit` is the kind of limit the sheet states.
struct CurrentRatingPoint {
    double value;
    std::optional<double> temperature;
    RatingReference reference;
    RatingLimit limit = RatingLimit::Unlabelled;
};

// Every point of the union; a bare number is one unlabelled Case point at 25 C.
// Throws MalformedField when the field is neither a number / {nominal|minimum|maximum}
// object nor a list, the list is empty, a point is not an object, `value` is missing
// or not a finite number, `temperature` is PRESENT and not a finite number (absent is
// a point without temperature), `reference` is not one of the strings "case" /
// "heatsink" / "junction" or stands on a point without temperature, `limitedBy` is
// not one of the strings "silicon" / "package", or two points of the same kind of
// limit at the same temperature and reference (or two of the same kind without
// temperature) state DIFFERENT values -- a contradiction, at any temperature. A
// silicon / package pair at one temperature is two kinds and never a contradiction.
std::vector<CurrentRatingPoint> current_rating_points(const json* field, const std::string& path);

// The T_C = 25 C continuous rating every case-referred check needs. Reader rule
// (Alf 2026-12-31, "The lowest applicable figure"): the smallest MAGNITUDE among the
// Case points stated at exactly 25 C (unlabelled, silicon, package) and any
// PACKAGE-limited point printed without a temperature; the value comes back with its
// printed sign. onsemi FDB016N04AL7 (306 A silicon, 160 A package at 25 C) -> 160;
// onsemi FDB8870 (160 A at 25 C, package limit 80 A without temperature) -> 80.
// nullopt when the field is absent or the list has no Case point at 25 C: a point
// without temperature is never a 25 C point by itself (a list holding only such
// points has no 25 C rating), an unlabelled or silicon point without temperature
// takes no part, and a Heatsink or Junction point and a Case point at another
// temperature are never derated, extrapolated or substituted. Throws as
// current_rating_points.
std::optional<double> case_rating_at_25c(const json* field, const std::string& path);

// Volume in m^3 from three linear dimensions in metres. nullopt if any is absent
// OR non-positive (the caller may emit its own finding for a bad dimension);
// throws MalformedField only if a present dimension is the wrong TYPE.
std::optional<double> box_volume_m3(const json& mechanical_dims_or_node);

// True if `dims` is an object with a present length/width/height of which any
// printed end (bare value, minimum, nominal or maximum) is <= 0.
// Lets a family check surface a bad dimension as a finding instead of aborting.
bool has_nonpositive_dimension(const json& dims);

// Format a finding message: "<msg> (value=<a>)" or, with the 3-arg overload,
// "<msg> (value=<a>, threshold=<b>)". Two overloads (not a default arg) so a
// genuine threshold of 0 is still printed — no in-band sentinel.
std::string fmt(const std::string& msg, double value);
std::string fmt(const std::string& msg, double value, double threshold);

// Normalise a technology / material string to a lowercase, punctuation-stripped
// token for bucket lookups (e.g. "Alum. Electrolytic" -> "alumelectrolytic",
// "MLCC Class I" -> "mlccclassi"). Returns "" for absent/non-string.
std::string norm_tech(const json* field);

// True if `haystack` (already norm_tech'd or raw string) contains `needle`.
bool tech_has(const std::string& normalised, const char* needle);

// True if `url` is shaped like a search-engine query (?q=, /search?, ?search=)
// rather than a direct link to a document. The ONE definition: this used to be
// duplicated independently in corpus.cpp and validator.cpp -- exactly the trap
// ABT #397 is named for, applied to a predicate instead of a build: tightening
// one copy (e.g. to exempt a manufacturer's own product-finder) silently leaves
// the other one condemning under the old, looser rule.
bool is_search_query_url(const std::string& url);

// True if `component_obj`'s manufacturerInfo.datasheetUrl OR any
// datasheetInfo.provenance[].sourceUrl matches is_search_query_url. Used to
// corroborate a per-record statistical signature (e.g. MOS_CAP_FORMULA) with the
// citation shape most confirmed fabricated batches share -- NOT a standalone
// verdict (see GEN_CITATION_SEARCH_QUERY for that), and not load-bearing on its
// own for any cohort-shaped rule (citation practice is a property of a sourcing
// BATCH, not of the part -- see GEN_COHORT_LETTER_SUFFIX's own comment).
bool has_search_query_citation(const json& datasheet, const json* component_obj);

// The most GENEROUS steady-state power ceiling the record's own thermal block
// implies, in watts: max over the references it carries of (Tjmax - 25) / Rth,
// with the case held at 25 C. `datasheet` is a family datasheetInfo object; the
// thermal block is read from datasheet.thermal.
//
// Returns nullopt -- so the calling check SKIPS -- unless
// thermalResistanceJunctionCase is present and positive and
// junctionTemperatureMax exceeds 25 C.
//
// THE TRAP this exists for (adversarial physics review, 2026-09-04, and it
// produced that review's only near-miss false accusation): powerDissipation in
// this corpus mixes two incompatible references with NO discriminator field --
// some rows are the datasheet's Ptot at Tcase = 25 C, others the ambient-
// referenced P_D of a minimum-pad application. A case-referenced Pd measured
// against an ambient-referenced Rth(j-a) is off by the ratio of the two
// resistances (30x is ordinary), which condemns perfectly good records:
// Vishay SIHP065N60E-GE3 stores a real 250 W Ptot with only Rth(j-a) = 62 K/W,
// i.e. 124x the 2.0 W that reference implies. So:
//   * the j-c reference is REQUIRED -- an ambient-only record is skipped, never
//     accused;
//   * the ceiling is the MAXIMUM over the available references, which also
//     absorbs a record whose j-c and j-a values were written into each other's
//     fields (then the smaller resistance, whichever field it sits in, wins).
// Only a Pd that contradicts the record's own j-c path by a wide margin can then
// fire.
std::optional<double> thermal_power_ceiling(const json& datasheet);

// An array field: nullptr when absent or JSON null; MalformedField when present but
// not an array. `label` names the field in the error.
const json* array_at(const json& obj, const char* key, const std::string& label);

// A string field: nullopt when absent or JSON null; MalformedField when present but
// not a string.
std::optional<std::string> string_at(const json& obj, const char* key,
                                     const std::string& label);

// One explicit end ("minimum" / "nominal" / "maximum") of a dimensionWithTolerance.
// Band and ordering checks compare the ends the datasheet PRINTS, so this
// deliberately does not collapse the object to a scalar the way scalar() does: an
// absent end is absent, never inferred from the others, and a bare number has no
// printed ends (nullopt). MalformedField when the field is neither a number nor an
// object, or the end is present but not a finite number.
std::optional<double> band_end(const json* dim, const char* end, const std::string& label);

// Every value a dimensionWithTolerance PRINTS, as {end, value} pairs: a bare number
// yields one pair named "value"; an object yields one pair per present end
// (minimum, nominal, maximum, in that order). Empty when the field is absent or
// JSON null. For sign and positivity checks that hold for every printed figure, so
// no end is preferred over another. MalformedField as band_end().
std::vector<std::pair<std::string, double>> printed_ends(const json* dim,
                                                        const std::string& label);

// One violated pair of a dimensionWithTolerance's printed band: `lower` ("minimum" or
// "nominal") is printed above `upper` ("nominal" or "maximum").
struct BandOrderViolation {
    std::string lower, upper;
    double lower_value = 0.0, upper_value = 0.0;
};

// The pairs of PRINTED ends that break minimum <= nominal <= maximum (each pair
// compared only when both ends are printed; minimum against maximum only when no
// nominal is printed, since a nominal makes that pair redundant; a bare number has
// no ends and yields none). For band-ordering checks whose emit() call site stays in the family file,
// so the check code is a literal there. MalformedField as band_end().
std::vector<BandOrderViolation> band_order_violations(const json* dim, const std::string& label);

}  // namespace tas
