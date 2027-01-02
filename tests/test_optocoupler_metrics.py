"""Optocouplers in the QUALITY score (scripts/metrics_spec.json, ruled 2027-01-02).

The fields a part is scored on depend on its output stage, part.subType. The records are the
SAS examples (sibling checkout), each scored by tas_metrics as the report does.
"""
import copy
import json
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[1]
BUILD = REPO / "validator" / "build"
if BUILD.exists():
    sys.path.insert(0, str(BUILD))
SAS = REPO.parent / "SAS"
SPEC_TEXT = (REPO / "scripts" / "metrics_spec.json").read_text()
ENTRY = json.loads(SPEC_TEXT)["catalogues"]["optocouplers"]
# Output stages scored on the fields every optocoupler has, and on nothing of their own.
COMMON_ONLY = {"linear"}


def named_subtypes():
    return {s for f in ENTRY["fields"] if isinstance(f, dict) for s in f["when"]["part.subType"]}


def examples():
    """{(subType, prints BV_CEO): catalogue row} of the SAS optocoupler examples."""
    out = {}
    for p in sorted((SAS / "examples").glob("*.json")):
        doc = json.loads(p.read_text())
        if "optocoupler" in doc:  # SAS examples carry no PEAS wrap; the catalogue row does
            ds = doc["optocoupler"]["manufacturerInfo"]["datasheetInfo"]
            out.setdefault((ds["part"]["subType"],
                            "collectorEmitterBreakdownVoltage" in ds["electrical"]),
                           {"semiconductor": doc})
    return out


def sheet(doc):
    return doc["semiconductor"]["optocoupler"]["manufacturerInfo"]["datasheetInfo"]


def fields_score(doc):
    tas_metrics = pytest.importorskip("tas_metrics", reason=f"build validator first; looked in {BUILD}")
    return tas_metrics.Scorer(SPEC_TEXT).score(json.dumps(doc), "optocouplers", True, 0.0)["checks"]["fields"]


def test_every_output_stage_of_the_schema_is_decided():
    """A subType added to SAS must be scored on its own fields or listed as COMMON_ONLY."""
    schema = json.loads((SAS / "schemas" / "optocoupler.json").read_text())
    stages = set(schema["$defs"]["subType"]["enum"])
    assert named_subtypes() | COMMON_ONLY == stages
    assert not named_subtypes() & COMMON_ONLY


def test_breakdown_voltage_satisfies_the_collector_emitter_criterion():
    doc = examples()[("phototransistor", True)]
    assert "collectorEmitterVoltage" not in sheet(doc)["electrical"]
    without = copy.deepcopy(doc)
    del sheet(without)["electrical"]["collectorEmitterBreakdownVoltage"]
    rated = copy.deepcopy(without)
    sheet(rated)["electrical"]["collectorEmitterVoltage"] = 30
    assert fields_score(doc) > fields_score(without)
    assert fields_score(doc) == pytest.approx(fields_score(rated))


@pytest.mark.parametrize("stage", ["photodiodeTransistor", "splitDarlington"])
def test_supplied_transistor_outputs_are_scored_on_their_own_fields(stage):
    doc = examples()[(stage, False)]
    base = fields_score(doc)
    for field in ("supplyVoltageMax", "outputVoltageMax", "propagationDelayHighToLow",
                  "currentTransferRatio"):
        less = copy.deepcopy(doc)
        del sheet(less)["electrical"][field]
        assert fields_score(less) < base, field
    # fields this output stage does not have cost it nothing
    more = copy.deepcopy(doc)
    sheet(more)["electrical"].update(collectorEmitterVoltage=30, peakBlockingVoltage=400)
    assert fields_score(more) == pytest.approx(base)
