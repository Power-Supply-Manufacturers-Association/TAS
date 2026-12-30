"""AAS analogInputOutput (AAS 5b48e90): an ADC and one or more DACs in one package.

Three consumers must know the family:

  * Blade Runner (tas_validator): the ADC half is judged by the checks of a standalone
    adc record and the DAC half by those of a standalone dac record; the blocks a sheet
    prints once for the part (supply, reference) get the same supply and reference rules;
    a fact stored at part level AND in a half is AIO_FACT_TWO_HOMES; a missing half is
    malformed; an unknown analog family is still refused.
  * the QUALITY scorer (tas_metrics + scripts/metrics_spec.json): the fields of each half
    count as the standalone family's fields do.
  * the ingest gate: the family's own schema is loaded and applied (rule 6).

The record is AAS example ad7569-analog-io.json (AD7569JN), read from the sibling AAS
checkout. Findings are compared by code and severity, never by message text, and the
converter a finding concerns is read from the typed attribute `Finding.half`
(`tas_validator.Half`: Adc, Dac, None_), never from the message either.
"""
import copy
import json
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO / "scripts"))
import ingest_gate as g  # noqa: E402

BUILD = REPO / "validator" / "build"
if BUILD.exists():
    sys.path.insert(0, str(BUILD))

tas_validator = pytest.importorskip(
    "tas_validator", reason=f"build the module first (see TAS/validator/BUILD.md); looked in {BUILD}")

EXAMPLE = REPO.parent / "AAS" / "examples" / "ad7569-analog-io.json"
SPEC = REPO / "scripts" / "metrics_spec.json"
FAMILY = "analogInputOutput"
# The keys AAS analogInputOutput.json stores once for the whole part.
PART_LEVEL = ("referenceSource", "referenceVoltage", "digitalInterface", "supply",
              "digitalSupplyVoltage", "powerConsumption")


def document():
    return json.loads(EXAMPLE.read_text())


def ad7569():
    """The example as the catalogue stores an analog row: PEAS-wrapped."""
    return {"analog": {FAMILY: document()[FAMILY]}}


def electrical(rec):
    return rec["analog"][FAMILY]["manufacturerInfo"]["datasheetInfo"]["electrical"]


def standalone(family, block):
    """A standalone adc / dac record with the AD7569's identity and `block` as its electrical."""
    body = copy.deepcopy(document()[FAMILY])
    body["manufacturerInfo"]["datasheetInfo"]["electrical"] = block
    return {"analog": {family: body}}


# The typed half of a finding (tas_validator.Half), by the key of the half under electrical.
HALF = {"adc": tas_validator.Half.Adc, "dac": tas_validator.Half.Dac}


def halves(rec, code):
    """The `half` of every finding with `code`, read from the enum attribute, sorted."""
    return sorted(f.half for f in tas_validator.validate(rec).findings if f.code == code)


def fired(rec):
    """(code, severity, value, threshold) of every physics finding, sorted."""
    return sorted((f.code, str(f.severity), f.value, f.threshold)
                  for f in tas_validator.validate(rec).findings if not f.code.startswith("GEN_"))


# ---------------------------------------------------------------------------
# Blade Runner
# ---------------------------------------------------------------------------

def test_example_is_judged_and_carries_no_finding():
    for rec in (ad7569(), document(), {FAMILY: document()[FAMILY]}):
        v = tas_validator.validate(rec)
        assert v.valid
        assert [f.code for f in v.findings if f.severity == tas_validator.Severity.Impossible] == []
        assert [f.code for f in v.findings] == []
        assert v.completeness == 1.0
        assert "ANA_UNKNOWN_SUBTYPE" not in v.skipped


# (half, key, value, code, severity): one violation of an existing converter check.
HALF_VIOLATIONS = [
    ("adc", "resolution", 64, "CONV_RES", "IMPOSSIBLE"),
    ("adc", "sampleRate", -400000.0, "CONV_RATE", "IMPOSSIBLE"),
    ("adc", "dynamics", {"signalToNoiseRatio": 250.0}, "CONV_SNR", "IMPOSSIBLE"),
    ("adc", "numberOfChannels", 0, "ANA_CHANNELS", "IMPOSSIBLE"),
    ("adc", "referenceVoltage", {"nominal": 50.0}, "CONV_VREF", "IMPOSSIBLE"),
    ("dac", "resolution", 0, "CONV_RES", "IMPOSSIBLE"),
    ("dac", "updateRate", 2.0e12, "CONV_RATE", "IMPOSSIBLE"),
    ("dac", "dynamics", {"signalToNoiseRatio": -3.0}, "CONV_SNR", "IMPOSSIBLE"),
    ("dac", "numberOfChannels", 100, "ANA_CHANNELS", "SUSPICIOUS"),
    ("dac", "supply", {"maximumSupplyVoltage": 2000.0}, "ANA_SUPPLY", "IMPOSSIBLE"),
]


@pytest.mark.parametrize("half,key,value,code,severity", HALF_VIOLATIONS,
                         ids=[f"{h}.{k}:{c}" for h, k, _, c, _ in HALF_VIOLATIONS])
def test_a_half_fires_the_code_of_its_standalone_family(half, key, value, code, severity):
    combined = ad7569()
    electrical(combined)[half][key] = value
    if key in PART_LEVEL:
        # the per-converter layout (AD5590): the key lives in the halves, not at part level
        del electrical(combined)[key]
    alone = standalone(half, copy.deepcopy(electrical(combined)[half]))
    got_alone, got_combined = fired(alone), fired(combined)
    assert (code, severity) in {(c, s) for c, s, _, _ in got_alone}
    assert got_combined == got_alone
    # the half's finding carries its half and is the only one that carries one;
    # the standalone record's findings carry none
    want = HALF[half]
    assert halves(combined, code) == [want]
    assert [f.half for f in tas_validator.validate(combined).findings if f.half] == [want]
    assert halves(alone, code) == [tas_validator.Half.None_]
    assert all(f.half is tas_validator.Half.None_ for f in tas_validator.validate(alone).findings)


def test_part_level_supply_and_reference_get_the_converter_rules():
    rec = ad7569()
    electrical(rec)["supply"] = {"minimumSupplyVoltage": 5.25, "maximumSupplyVoltage": 4.75}
    electrical(rec)["referenceVoltage"] = {"nominal": 50.0}
    assert [(c, s) for c, s, _, _ in fired(rec)] == [("ANA_SUPPLY", "IMPOSSIBLE"), ("CONV_VREF", "IMPOSSIBLE")]
    # findings about the part, not about one converter
    assert halves(rec, "ANA_SUPPLY") == [tas_validator.Half.None_]
    assert halves(rec, "CONV_VREF") == [tas_validator.Half.None_]


# ---------------------------------------------------------------------------
# Finding.half: which converter a finding concerns, as an enum
# ---------------------------------------------------------------------------

def test_half_tells_the_same_code_from_three_places_apart():
    """The part's rail and each converter's rail, all three with minimum above maximum:
    one code, one severity, one value. Only `half` says which is which."""
    Half = tas_validator.Half
    bad = {"minimumSupplyVoltage": 5.25, "maximumSupplyVoltage": 4.75}
    rec = ad7569()
    electrical(rec)["supply"] = dict(bad)
    electrical(rec)["adc"]["supply"] = dict(bad)
    electrical(rec)["dac"]["supply"] = dict(bad)
    found = [f for f in tas_validator.validate(rec).findings if f.code == "ANA_SUPPLY"]
    assert len({(f.code, f.severity, f.value, f.threshold) for f in found}) == 1
    assert sorted(f.half for f in found) == sorted([Half.None_, Half.Adc, Half.Dac])
    assert halves(rec, "AIO_FACT_TWO_HOMES") == [Half.None_]


def test_half_is_none_outside_an_analog_io_half():
    Half = tas_validator.Half
    # a standalone adc and a standalone dac with the violation a half would carry
    for family in ("adc", "dac"):
        block = copy.deepcopy(electrical(ad7569())[family])
        block["resolution"] = 64
        v = tas_validator.validate(standalone(family, block))
        assert [f.half for f in v.findings if f.code == "CONV_RES"] == [Half.None_]
        assert all(f.half is Half.None_ for f in v.findings)
    # a non-analog family
    cap = {"capacitor": {"manufacturerInfo": {
        "reference": "MLCC123456",
        "datasheetInfo": {"part": {"technology": "ceramic-class-2"},
                          "electrical": {"capacitance": {"nominal": 1e-7}, "ratedVoltage": 50.0},
                          "provenance": [{"source": "manufacturerDatasheet"}]}}}}
    v = tas_validator.validate(cap)
    assert v.findings, "fixture no longer produces any finding"
    assert all(f.half is Half.None_ for f in v.findings)


def test_half_is_a_real_enum_with_fixed_names():
    Half = tas_validator.Half
    assert [(m.name, m.value) for m in Half] == [("None_", "none"), ("Adc", "adc"), ("Dac", "dac")]
    rec = ad7569()
    electrical(rec)["dac"]["resolution"] = 0
    (f,) = [f for f in tas_validator.validate(rec).findings if f.code == "CONV_RES"]
    assert isinstance(f.half, Half)
    assert f.half is Half.Dac
    assert f.half == Half.Dac and f.half != Half.Adc and f.half != Half.None_
    assert f.half in {Half.Dac}
    # a serializer writes the plain value, and reads it back to the same member
    assert json.loads(json.dumps({"half": f.half})) == {"half": "dac"}
    assert Half("dac") is Half.Dac
    assert str(f.half) == "dac" and f"{f.half}" == "dac"
    # `if f.half:` means "this finding concerns one half"
    assert f.half and Half.Adc and not Half.None_
    # read-only, like every other attribute of a finding
    with pytest.raises(AttributeError):
        f.half = Half.Adc


@pytest.mark.parametrize("key", PART_LEVEL)
@pytest.mark.parametrize("half", ["adc", "dac"])
def test_a_fact_at_part_level_and_in_a_half_has_two_homes(key, half):
    rec = ad7569()
    el = electrical(rec)
    el.setdefault("digitalSupplyVoltage", 5.0)
    el.setdefault("powerConsumption", 0.06)
    el[half][key] = copy.deepcopy(el[key])
    assert [(c, s) for c, s, _, _ in fired(rec)] == [("AIO_FACT_TWO_HOMES", "IMPOSSIBLE")]
    assert halves(rec, "AIO_FACT_TWO_HOMES") == [tas_validator.Half.None_]
    # the same key in the halves only (per-converter layout) is one home each
    del el[key]
    el["adc" if half == "dac" else "dac"][key] = copy.deepcopy(el[half][key])
    assert fired(rec) == []


@pytest.mark.parametrize("half", ["adc", "dac"])
def test_a_missing_half_is_malformed(half):
    rec = ad7569()
    del electrical(rec)[half]
    # MalformedField reaches Python as RuntimeError; the Catch2 case asserts the type.
    with pytest.raises(RuntimeError):
        tas_validator.validate(rec)


def test_an_unknown_analog_family_is_still_refused():
    body = document()[FAMILY]
    for rec in ({"analog": {"analogOutputInput": body}}, {"analogOutputInput": body}):
        with pytest.raises(ValueError):
            tas_validator.validate(rec)


def test_the_new_code_is_declared():
    assert "AIO_FACT_TWO_HOMES" in set(tas_validator.check_codes())


# ---------------------------------------------------------------------------
# QUALITY scorer
# ---------------------------------------------------------------------------

def _wrap_paths(kind, prefix):
    spec = json.loads(SPEC.read_text())
    out = set()
    for f in spec["catalogues"]["analog_ics"]["fields"]:
        if isinstance(f, dict) and kind in f.get("when", {}).get("$wrap", []):
            for alt in f["path"].split("|"):
                if alt.startswith(prefix):
                    out.add(alt[len(prefix):])
    return out


@pytest.mark.parametrize("half", ["adc", "dac"])
def test_spec_counts_each_half_as_its_standalone_family(half):
    alone = _wrap_paths(half, "electrical.")
    assert alone, f"the spec scores no electrical field for {half}"
    assert _wrap_paths(FAMILY, f"electrical.{half}.") == alone


def test_scorer_counts_the_fields_of_both_halves():
    tas_metrics = pytest.importorskip("tas_metrics", reason=f"build validator first; looked in {BUILD}")
    scorer = tas_metrics.Scorer(SPEC.read_text())
    spec = json.loads(SPEC.read_text())
    fields = spec["catalogues"]["analog_ics"]["fields"]
    n = sum(1 for f in fields
            if isinstance(f, str) or "when" not in f or FAMILY in f["when"].get("$wrap", []))
    n_halves = len(_wrap_paths(FAMILY, "electrical.adc.")) + len(_wrap_paths(FAMILY, "electrical.dac."))
    assert n_halves == len(_wrap_paths("adc", "electrical.")) + len(_wrap_paths("dac", "electrical."))

    full = scorer.score(json.dumps(ad7569()), "analog_ics", True, 0.0)
    assert full["kind"] == FAMILY
    assert not full["blade_error"]
    assert full["checks"]["valid"] == 1.0
    # one field fewer in a half is one point fewer, for the ADC half and for the DAC half
    for half, key in (("adc", "sampleRate"), ("dac", "outputType")):
        rec = ad7569()
        del electrical(rec)[half][key]
        less = scorer.score(json.dumps(rec), "analog_ics", True, 0.0)
        assert (full["checks"]["fields"] - less["checks"]["fields"]) * n == pytest.approx(1.0)


# ---------------------------------------------------------------------------
# ingest gate
# ---------------------------------------------------------------------------

@pytest.fixture
def evidence(tmp_path):
    """A temporary document store holding the AD7569 sheet's ordering line, so rule 2
    (a citation must name the part) is answered from this file alone."""
    store = g.DocEvidenceStore(str(tmp_path))
    url = document()[FAMILY]["manufacturerInfo"]["datasheetUrl"]
    store.register(url, "ORDERING GUIDE\nAD7569JN  0 C to +70 C  +/-1 LSB  N-24\n", "2025-03-20", "test")
    prev = g.set_evidence_store(store)
    yield store
    g.set_evidence_store(prev)


def test_ingest_gate_validates_the_family_against_its_own_schema(evidence):
    gate = g.IngestGate("analog_ics.ndjson", validate=True)
    refusals = gate.offer(ad7569())
    assert refusals == [], [str(r) for r in refusals]
    assert gate.accepted == 1
    # the schema's own rules reach the gate: both halves are required
    for half in ("adc", "dac"):
        rec = ad7569()
        del electrical(rec)[half]
        refusals = g.IngestGate("analog_ics.ndjson", validate=True).offer(rec)
        assert [r.rule for r in refusals] == [6], [str(r) for r in refusals]


def test_ingest_gate_still_refuses_an_unknown_analog_family(evidence):
    rec = {"analog": {"analogOutputInput": document()[FAMILY]}}
    refusals = g.IngestGate("analog_ics.ndjson", validate=True).offer(rec)
    assert [r.rule for r in refusals] == [6], [str(r) for r in refusals]
