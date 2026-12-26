"""Ruling 235 (2026-12-26): QUALITY counts the PEAS junction-to-lead thermal resistance
(thermal.thermalResistanceJunctionLead, ruling 231) as one more alternative of the
semiconductor R_th field, beside junction-to-case / junction-to-ambient. A sheet that prints
only R_th(j-l) (axial rectifiers, SOD-123 Schottkys) has its thermal field present.

The condition slots of the same landing (reverseLeakageCurrentVoltage,
forwardVoltageJunctionTemperature, surgeCurrentDuration, surgeCurrentShape) say WHERE a value
was measured; they are not fields a part is scored on, so they stay out of the denominator.
"""
import json
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[1]
BUILD = REPO / "validator" / "build"
if BUILD.exists():
    sys.path.insert(0, str(BUILD))
SPEC_TEXT = (REPO / "scripts" / "metrics_spec.json").read_text()
SPEC = json.loads(SPEC_TEXT)

# catalogue -> (SAS kind, part block that makes every R_th entry apply)
CATALOGUES = {
    "mosfets": ("mosfet", {"technology": "Si", "subType": "nChannel"}),
    "igbts": ("igbt", {"technology": "Si"}),
    "diodes": ("diode", {"technology": "Si", "subType": "rectifier"}),
    "bjts": ("bjt", {"technology": "Si", "subType": "npn"}),
    "rf_transistors": ("rfTransistor", {"technology": "Si"}),
    "modules": ("module", {"technology": "Si"}),
}
RTH = ("thermalResistanceJunctionCase", "thermalResistanceJunctionAmbient",
       "thermalResistanceJunctionLead")


def record(kind, part, thermal):
    ds = {"part": dict(part)}
    if thermal:
        ds["thermal"] = thermal
    return {"semiconductor": {kind: {"manufacturerInfo": {
        "name": "Vendor", "reference": "RTH-JL-TEST", "datasheetInfo": ds}}}}


def fields_score(scorer, catalogue, rec):
    return scorer.score(json.dumps(rec), catalogue, True, 0.0)["checks"]["fields"]


@pytest.mark.parametrize("catalogue", sorted(CATALOGUES))
def test_junction_lead_rth_counts_like_junction_case(catalogue):
    tas_metrics = pytest.importorskip("tas_metrics", reason=f"build validator first; looked in {BUILD}")
    scorer = tas_metrics.Scorer(SPEC_TEXT)
    kind, part = CATALOGUES[catalogue]
    none = fields_score(scorer, catalogue, record(kind, part, {}))
    jc = fields_score(scorer, catalogue, record(kind, part,
                                                {"thermalResistanceJunctionCase": {"nominal": 2.0}}))
    jl = fields_score(scorer, catalogue, record(kind, part,
                                                {"thermalResistanceJunctionLead": {"nominal": 15.0}}))
    assert jc > none
    assert jl == pytest.approx(jc)


def test_rth_entries_name_the_junction_lead_alternative():
    """Every R_th entry of the SAS catalogues lists junction-to-lead, so no catalogue is
    left scoring a j-l-only sheet as missing its thermal path."""
    for catalogue in CATALOGUES:
        entries = [e if isinstance(e, str) else e["path"] for e in SPEC["catalogues"][catalogue]["fields"]]
        rth = [e for e in entries if any(k in e for k in RTH)]
        assert rth, catalogue
        for e in rth:
            assert "thermal.thermalResistanceJunctionLead" in e.split("|"), (catalogue, e)


def test_condition_slots_are_not_scored_fields():
    for catalogue, entry in SPEC["catalogues"].items():
        for e in entry.get("fields", []):
            path = e if isinstance(e, str) else e["path"]
            for slot in ("reverseLeakageCurrentVoltage", "forwardVoltageJunctionTemperature",
                         "surgeCurrentDuration", "surgeCurrentShape"):
                assert slot not in path, (catalogue, path)
