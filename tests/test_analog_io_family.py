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
checkout. Findings are compared by code and severity, never by message text.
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


def test_part_level_supply_and_reference_get_the_converter_rules():
    rec = ad7569()
    electrical(rec)["supply"] = {"minimumSupplyVoltage": 5.25, "maximumSupplyVoltage": 4.75}
    electrical(rec)["referenceVoltage"] = {"nominal": 50.0}
    assert [(c, s) for c, s, _, _ in fired(rec)] == [("ANA_SUPPLY", "IMPOSSIBLE"), ("CONV_VREF", "IMPOSSIBLE")]


@pytest.mark.parametrize("key", PART_LEVEL)
@pytest.mark.parametrize("half", ["adc", "dac"])
def test_a_fact_at_part_level_and_in_a_half_has_two_homes(key, half):
    rec = ad7569()
    el = electrical(rec)
    el.setdefault("digitalSupplyVoltage", 5.0)
    el.setdefault("powerConsumption", 0.06)
    el[half][key] = copy.deepcopy(el[key])
    assert [(c, s) for c, s, _, _ in fired(rec)] == [("AIO_FACT_TWO_HOMES", "IMPOSSIBLE")]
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
