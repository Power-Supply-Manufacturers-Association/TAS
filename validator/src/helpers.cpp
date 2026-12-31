// SPDX-License-Identifier: MIT
#include "tas_validator/helpers.hpp"

#include "DimensionJson.hpp"  // PEAS resolve_dimensional_values

#include <algorithm>
#include <cctype>
#include <cmath>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace tas {

namespace {

// The one place a field is collapsed to a scalar: PEAS resolve_dimensional_values
// (DimensionJson.hpp, the mirror of MKF's OpenMagnetics::resolve_dimensional_values),
// called directly -- Alf ruling 236: "use MKF method for decoding dimensionWithTolerance".
// NOMINAL: nominal, else (minimum + maximum) / 2, else maximum, else minimum;
// MINIMUM / MAXIMUM: that end, else nominal, else the other end.
//
// Around the resolver only the shape is checked, as before: a non-finite number
// (bare or as a member) and a value that is neither a number nor an object are
// MalformedField, and so is an object with no numeric member -- the resolver's own
// refusal, caught by its type and rethrown as the typed error.
std::optional<double> resolve(const json* field, PEAS::DimensionalValues preferred,
                              const std::string& path) {
    if (field == nullptr || field->is_null()) return std::nullopt;

    if (field->is_number()) {
        const double v = field->get<double>();
        if (!std::isfinite(v)) throw MalformedField(path + ": non-finite number");
        return v;
    }

    if (field->is_object()) {
        for (const char* k : {"nominal", "minimum", "maximum"})
            if (field->contains(k) && (*field)[k].is_number() &&
                !std::isfinite((*field)[k].get<double>()))
                throw MalformedField(path + "." + k + ": non-finite number");
        try {
            return PEAS::resolve_dimensional_values(*field, preferred);
        } catch (const std::runtime_error&) {
            throw MalformedField(path + ": object has no numeric nominal/minimum/maximum");
        }
    }

    throw MalformedField(path + ": expected number or {nominal,minimum,maximum}, got " +
                         std::string(field->type_name()));
}

}  // namespace

std::optional<double> scalar(const json* field, const std::string& path) {
    return resolve(field, PEAS::DimensionalValues::NOMINAL, path);
}

std::optional<double> scalar_at(const json& node, const std::vector<std::string>& path) {
    const json* cur = &node;
    std::string label;
    for (const auto& key : path) {
        if (!label.empty()) label += ".";
        label += key;
        if (cur == nullptr || !cur->is_object() || !cur->contains(key)) return std::nullopt;
        cur = &(*cur)[key];
    }
    return scalar(cur, label);
}

std::optional<double> scalar_toward(const json* field, BandEnd end, const std::string& path) {
    return resolve(field,
                   end == BandEnd::Minimum ? PEAS::DimensionalValues::MINIMUM
                                           : PEAS::DimensionalValues::MAXIMUM,
                   path);
}

std::optional<double> scalar_at_toward(const json& node, const std::vector<std::string>& path,
                                       BandEnd end) {
    const json* cur = &node;
    std::string label;
    for (const auto& key : path) {
        if (!label.empty()) label += ".";
        label += key;
        if (cur == nullptr || !cur->is_object() || !cur->contains(key)) return std::nullopt;
        cur = &(*cur)[key];
    }
    return scalar_toward(cur, end, label);
}

namespace {

const char* rating_limit_name(RatingLimit l) {
    switch (l) {
        case RatingLimit::Unlabelled: return "unlabelled";
        case RatingLimit::Silicon: return "silicon-limited";
        case RatingLimit::Package: return "package-limited";
    }
    throw std::logic_error("rating_limit_name: unknown RatingLimit");
}

}  // namespace

std::vector<CurrentRatingPoint> current_rating_points(const json* field, const std::string& path) {
    std::vector<CurrentRatingPoint> out;
    if (field == nullptr || field->is_null()) return out;
    if (!field->is_array()) {
        // The bare-number branch: the schema defines it as the Tc = 25 C rating. It
        // carries no kind of limit.
        if (auto v = scalar(field, path))
            out.push_back({*v, 25.0, RatingReference::Case, RatingLimit::Unlabelled});
        return out;
    }
    if (field->empty()) throw MalformedField(path + ": empty list of rating points");
    for (std::size_t i = 0; i < field->size(); ++i) {
        const json& p = (*field)[i];
        const std::string label = path + "[" + std::to_string(i) + "]";
        if (!p.is_object())
            throw MalformedField(label + ": expected {value, temperature}, got " +
                                 std::string(p.type_name()));
        // A number that must be finite; `required` false = the key may be absent.
        const auto number = [&](const char* key, bool required) -> std::optional<double> {
            const auto it = p.find(key);
            if (it == p.end()) {
                if (required) throw MalformedField(label + "." + key + ": expected a number");
                return std::nullopt;
            }
            if (!it->is_number() || it->is_boolean())
                throw MalformedField(label + "." + key + ": expected a number");
            const double d = it->get<double>();
            if (!std::isfinite(d)) throw MalformedField(label + "." + key + ": non-finite number");
            return d;
        };
        const double value = *number("value", true);
        // SAS 126f669: temperature is optional. Absent = the sheet prints no temperature
        // for this figure; nothing is put in its place. Present, it is a number as before
        // (JSON null is not "absent": the schema refuses it and so does this reader).
        const std::optional<double> temperature = number("temperature", false);
        RatingReference ref = RatingReference::Case;  // absent = case, by the schema
        const auto r = p.find("reference");
        if (r != p.end()) {
            if (!r->is_string())
                throw MalformedField(label + ".reference: expected \"case\", \"heatsink\" or \"junction\", got " +
                                     std::string(r->type_name()));
            const std::string& v = r->get_ref<const std::string&>();
            if (v == "case") ref = RatingReference::Case;
            else if (v == "heatsink") ref = RatingReference::Heatsink;
            else if (v == "junction") ref = RatingReference::Junction;
            else throw MalformedField(label + ".reference: '" + v + "' is not case, heatsink or junction");
            // dependentRequired {reference: [temperature]}: a point without temperature
            // states no thermal condition and takes no reference.
            if (!temperature)
                throw MalformedField(label + ".reference: a point without temperature takes no reference");
        }
        RatingLimit limit = RatingLimit::Unlabelled;  // absent = the sheet states no kind
        const auto lb = p.find("limitedBy");
        if (lb != p.end()) {
            if (!lb->is_string())
                throw MalformedField(label + ".limitedBy: expected \"silicon\" or \"package\", got " +
                                     std::string(lb->type_name()));
            const std::string& v = lb->get_ref<const std::string&>();
            if (v == "silicon") limit = RatingLimit::Silicon;
            else if (v == "package") limit = RatingLimit::Package;
            else throw MalformedField(label + ".limitedBy: '" + v + "' is not silicon or package");
        }
        // Two figures of one kind for one condition that differ: the list contradicts
        // itself. One kind = the same limitedBy; one condition = the same temperature and
        // reference, or no temperature on both. A silicon / package pair is two kinds.
        for (std::size_t j = 0; j < out.size(); ++j) {
            const CurrentRatingPoint& q = out[j];
            if (q.limit != limit || q.temperature.has_value() != temperature.has_value()) continue;
            if (temperature && (*q.temperature != *temperature || q.reference != ref)) continue;
            if (q.value != value)
                throw MalformedField(path + "[" + std::to_string(j) + "] and " + label + ": two " +
                                     rating_limit_name(limit) + " ratings for the same " +
                                     (temperature ? "temperature and reference" : "figure without temperature") +
                                     " disagree");
        }
        out.push_back({value, temperature, ref, limit});
    }
    return out;
}

std::vector<CaseRatedPoint> case_rated_points(const json* field, const std::string& path) {
    std::vector<CaseRatedPoint> out;
    for (const auto& p : current_rating_points(field, path))
        if (p.temperature && p.reference == RatingReference::Case)
            out.push_back({p.value, *p.temperature, p.limit});
    return out;
}

std::optional<double> case_rating_at_25c(const json* field, const std::string& path) {
    // Reader rule (Alf 2026-12-31, "The lowest applicable figure"): the smallest
    // magnitude among the Case points at 25 C and any package-limited point printed
    // without a temperature. The package figure only CAPS a 25 C rating that exists:
    // by itself it is not a 25 C point, so a list without a Case point at 25 C has no
    // 25 C rating whatever else it holds.
    std::optional<double> at25;         // smallest magnitude among the Case points at 25 C
    std::optional<double> package_cap;  // package-limited figure printed without temperature
    for (const auto& p : current_rating_points(field, path)) {
        if (!p.temperature) {
            // An unlabelled or silicon figure without temperature takes no part.
            if (p.limit == RatingLimit::Package &&
                (!package_cap || std::fabs(p.value) < std::fabs(*package_cap)))
                package_cap = p.value;
            continue;
        }
        if (p.reference != RatingReference::Case || *p.temperature != 25.0) continue;
        if (!at25 || std::fabs(p.value) < std::fabs(*at25)) at25 = p.value;
    }
    if (at25 && package_cap && std::fabs(*package_cap) < std::fabs(*at25)) return package_cap;
    return at25;
}

std::optional<double> box_volume_m3(const json& dims) {
    if (!dims.is_object()) return std::nullopt;
    auto l = scalar_at(dims, {"length"});
    auto w = scalar_at(dims, {"width"});
    auto h = scalar_at(dims, {"height"});
    if (!l || !w || !h) return std::nullopt;
    // A non-positive dimension is bad data, not a fatal type error: return nullopt
    // so the volume-dependent check skips while the caller surfaces it as a finding.
    if (*l <= 0 || *w <= 0 || *h <= 0) return std::nullopt;
    return (*l) * (*w) * (*h);
}

bool has_nonpositive_dimension(const json& dims) {
    if (!dims.is_object()) return false;
    for (const char* k : {"length", "width", "height"}) {
        // scalar_at validates the shape (throws MalformedField on a wrong type or an
        // object with no numeric end, intended); the sign is then tested on EVERY
        // printed end (Alf ruling 236), so a {minimum <= 0, maximum > 0} band whose
        // midpoint is positive is still a non-positive dimension.
        if (!scalar_at(dims, {k})) continue;
        for (const auto& [end, v] : printed_ends(at(dims, k), k))
            if (v <= 0) return true;
    }
    return false;
}

std::string fmt(const std::string& msg, double value) {
    std::ostringstream os;
    os << msg << " (value=" << value << ")";
    return os.str();
}

std::string fmt(const std::string& msg, double value, double threshold) {
    std::ostringstream os;
    os << msg << " (value=" << value << ", threshold=" << threshold << ")";
    return os.str();
}

namespace {

// ASCII transliteration of Latin-1 Supplement (U+00C0..U+00FF) and Latin
// Extended-A (U+0100..U+017F). norm_tech used to DELETE every non-ASCII byte,
// which made an accented brand name and its ASCII-folded twin normalise to
// different strings ("Wurth Elektronik" -> "wurthelektronik" but
// "Wurth Elektronik" -> "wrthelektronik"). Every equality test built on
// norm_tech silently lost the pair - GEN_SERIES_IS_MANUFACTURER above all,
// whose original defect (ABT #506) was an importer copying a vendor feed's
// brand column, and feeds routinely ASCII-fold. Transliterating instead of
// deleting repairs every consumer at once.
const char* translit_latin1(unsigned cp) {
    switch (cp) {
        case 0xC0: case 0xC1: case 0xC2: case 0xC3: case 0xC4: case 0xC5:
        case 0xE0: case 0xE1: case 0xE2: case 0xE3: case 0xE4: case 0xE5: return "a";
        case 0xC6: case 0xE6: return "ae";
        case 0xC7: case 0xE7: return "c";
        case 0xC8: case 0xC9: case 0xCA: case 0xCB:
        case 0xE8: case 0xE9: case 0xEA: case 0xEB: return "e";
        case 0xCC: case 0xCD: case 0xCE: case 0xCF:
        case 0xEC: case 0xED: case 0xEE: case 0xEF: return "i";
        case 0xD0: case 0xF0: return "d";
        case 0xD1: case 0xF1: return "n";
        case 0xD2: case 0xD3: case 0xD4: case 0xD5: case 0xD6: case 0xD8:
        case 0xF2: case 0xF3: case 0xF4: case 0xF5: case 0xF6: case 0xF8: return "o";
        case 0xD9: case 0xDA: case 0xDB: case 0xDC:
        case 0xF9: case 0xFA: case 0xFB: case 0xFC: return "u";
        case 0xDD: case 0xFD: case 0xFF: return "y";
        case 0xDE: case 0xFE: return "th";
        case 0xDF: return "ss";
        default: return nullptr;
    }
}

// U+0100..U+017F, one entry per code point, base letter only.
const char* const LATIN_EXT_A[0x80] = {
    "a","a","a","a","a","a",              // 0100-0105
    "c","c","c","c","c","c","c","c",      // 0106-010D
    "d","d","d","d",                      // 010E-0111
    "e","e","e","e","e","e","e","e","e","e", // 0112-011B
    "g","g","g","g","g","g","g","g",      // 011C-0123
    "h","h","h","h",                      // 0124-0127
    "i","i","i","i","i","i","i","i","i","i", // 0128-0131
    "ij","ij",                            // 0132-0133
    "j","j",                              // 0134-0135
    "k","k","k",                          // 0136-0138
    "l","l","l","l","l","l","l","l","l","l", // 0139-0142
    "n","n","n","n","n","n","n","n","n",  // 0143-014B
    "o","o","o","o","o","o",              // 014C-0151
    "oe","oe",                            // 0152-0153
    "r","r","r","r","r","r",              // 0154-0159
    "s","s","s","s","s","s","s","s",      // 015A-0161
    "t","t","t","t","t","t",              // 0162-0167
    "u","u","u","u","u","u","u","u","u","u","u","u", // 0168-0173
    "w","w",                              // 0174-0175
    "y","y","y",                          // 0176-0178
    "z","z","z","z","z","z",              // 0179-017E
    "s"                                   // 017F
};

// Minimal UTF-8 decoder. Invalid bytes yield no code point (they are skipped),
// which preserves the old behaviour for genuinely undecodable input.
std::vector<unsigned> utf8_codepoints(const std::string& s) {
    std::vector<unsigned> cps;
    size_t i = 0;
    while (i < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        unsigned cp = 0;
        size_t extra = 0;
        if (c < 0x80) { cp = c; extra = 0; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1Fu; extra = 1; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0Fu; extra = 2; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07u; extra = 3; }
        else { ++i; continue; }                       // stray continuation byte
        if (i + extra >= s.size()) break;             // truncated sequence
        bool ok = true;
        for (size_t k = 1; k <= extra; ++k) {
            const unsigned char cc = static_cast<unsigned char>(s[i + k]);
            if ((cc & 0xC0) != 0x80) { ok = false; break; }
            cp = (cp << 6) | (cc & 0x3Fu);
        }
        if (!ok) { ++i; continue; }
        cps.push_back(cp);
        i += extra + 1;
    }
    return cps;
}

}  // namespace

std::string norm_tech(const json* field) {
    if (field == nullptr || !field->is_string()) return "";
    std::string out;
    for (unsigned cp : utf8_codepoints(field->get<std::string>())) {
        if (cp < 0x80) {
            if (std::isalnum(static_cast<unsigned char>(cp)))
                out += static_cast<char>(std::tolower(static_cast<int>(cp)));
            continue;
        }
        const char* t = nullptr;
        if (cp >= 0xC0 && cp <= 0xFF) t = translit_latin1(cp);
        else if (cp >= 0x100 && cp <= 0x17F) t = LATIN_EXT_A[cp - 0x100];
        if (t != nullptr) out += t;   // unmapped code points are dropped, as before
    }
    return out;
}

bool tech_has(const std::string& normalised, const char* needle) {
    return normalised.find(needle) != std::string::npos;
}

bool is_search_query_url(const std::string& url) {
    static const std::regex RE(R"(\?q=|/search\?|\?search=)", std::regex::icase);
    return std::regex_search(url, RE);
}

bool has_search_query_citation(const json& datasheet, const json* component_obj) {
    if (component_obj != nullptr) {
        const json* mi = at(*component_obj, "manufacturerInfo");
        if (mi != nullptr && mi->contains("datasheetUrl") && (*mi)["datasheetUrl"].is_string() &&
            is_search_query_url((*mi)["datasheetUrl"].get<std::string>()))
            return true;
    }
    const json* prov = at(datasheet, "provenance");
    if (prov != nullptr && prov->is_array())
        for (const auto& p : *prov)
            if (p.is_object() && p.contains("sourceUrl") && p["sourceUrl"].is_string() &&
                is_search_query_url(p["sourceUrl"].get<std::string>()))
                return true;
    return false;
}

std::optional<double> thermal_power_ceiling(const json& datasheet) {
    const json* th = at(datasheet, "thermal");
    if (th == nullptr) return std::nullopt;
    auto tjmax = scalar_at(*th, {"junctionTemperatureMax"});
    auto rjc = scalar_at(*th, {"thermalResistanceJunctionCase"});
    if (!tjmax || *tjmax <= 25.0) return std::nullopt;
    // Junction-to-case is REQUIRED: without it we cannot tell an ambient-
    // referenced Rth from a case-referenced Pd, and accusing that pair is the
    // documented false positive this helper exists to prevent.
    if (!rjc || *rjc <= 0) return std::nullopt;
    double ceiling = (*tjmax - 25.0) / *rjc;
    if (auto rja = scalar_at(*th, {"thermalResistanceJunctionAmbient"})) {
        if (*rja > 0) ceiling = std::max(ceiling, (*tjmax - 25.0) / *rja);
    }
    return ceiling;
}

const json* array_at(const json& obj, const char* key, const std::string& label) {
    const json* a = at(obj, key);
    if (a == nullptr || a->is_null()) return nullptr;
    if (!a->is_array()) throw MalformedField(label + " is not an array");
    return a;
}

std::optional<std::string> string_at(const json& obj, const char* key,
                                     const std::string& label) {
    const json* s = at(obj, key);
    if (s == nullptr || s->is_null()) return std::nullopt;
    if (!s->is_string()) throw MalformedField(label + " is not a string");
    return s->get<std::string>();
}

std::optional<double> band_end(const json* dim, const char* end, const std::string& label) {
    if (dim == nullptr || dim->is_null()) return std::nullopt;
    if (dim->is_number()) return std::nullopt;  // a bare number has no printed ends
    if (!dim->is_object()) throw MalformedField(label + " is neither a number nor an object");
    return scalar(at(*dim, end), label + "." + end);
}

std::vector<std::pair<std::string, double>> printed_ends(const json* dim,
                                                        const std::string& label) {
    std::vector<std::pair<std::string, double>> out;
    if (dim == nullptr || dim->is_null()) return out;
    if (dim->is_number()) {
        out.emplace_back("value", *scalar(dim, label));
        return out;
    }
    for (const char* end : {"minimum", "nominal", "maximum"})
        if (const auto v = band_end(dim, end, label)) out.emplace_back(end, *v);
    return out;
}

std::vector<BandOrderViolation> band_order_violations(const json* dim, const std::string& label) {
    std::vector<BandOrderViolation> out;
    const auto mn = band_end(dim, "minimum", label);
    const auto nom = band_end(dim, "nominal", label);
    const auto mx = band_end(dim, "maximum", label);
    if (mn && nom && *mn > *nom) out.push_back({"minimum", "nominal", *mn, *nom});
    if (nom && mx && *nom > *mx) out.push_back({"nominal", "maximum", *nom, *mx});
    // With a nominal printed, minimum > maximum always breaks one of the two pairs
    // above (it would only repeat the finding); without one it is the only pair.
    if (!nom && mn && mx && *mn > *mx) out.push_back({"minimum", "maximum", *mn, *mx});
    return out;
}

}  // namespace tas


