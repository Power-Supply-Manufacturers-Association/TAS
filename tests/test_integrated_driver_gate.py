"""Ruling 216 (2026-12-22, ABT #3049): SAS mosfet part.gateInterface = externalGate |
integratedDriver (SAS d5332e2). An integrated-driver GaN power stage (TI LMG3624, SLUSFB7C)
has no gate pin and its sheet prints no V_GS(th) and no Q_g.

  * the ingest gate must not refuse such a record for its absent V_GS(th) / Q_g -- and must
    still refuse the same record once it claims an external gate (rule 6, schema);
  * the shipped QUALITY spec must not count V_GS(th) / Q_g as missing fields for it.

The record is SAS example 22 (printed values only), read from the sibling SAS checkout.
"""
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

EXAMPLE = REPO.parent / "SAS" / "examples" / "22_mosfet_integrated_driver_lmg3624.json"


def lmg3624():
    rec = json.loads(EXAMPLE.read_text())
    return {"semiconductor": rec}


def ds(rec):
    return rec["semiconductor"]["mosfet"]["manufacturerInfo"]["datasheetInfo"]


def test_example_is_integrated_driver_without_gate_figures():
    rec = lmg3624()
    assert ds(rec)["part"]["gateInterface"] == "integratedDriver"
    assert "gateThresholdVoltage" not in ds(rec)["electrical"]
    assert "totalGateCharge" not in ds(rec)["electrical"]


def test_ingest_gate_accepts_integrated_driver_without_vth_or_qg():
    gate = g.IngestGate("mosfets.ndjson", validate=True)
    refusals = gate.offer(lmg3624())
    assert refusals == [], [str(r) for r in refusals]


def test_ingest_gate_still_refuses_the_same_record_as_external_gate():
    for gi in (None, "externalGate"):
        rec = lmg3624()
        if gi is None:
            del ds(rec)["part"]["gateInterface"]
        else:
            ds(rec)["part"]["gateInterface"] = gi
        refusals = g.IngestGate("mosfets.ndjson", validate=True).offer(rec)
        assert [r.rule for r in refusals] == [6], [str(r) for r in refusals]


def test_quality_spec_does_not_count_vth_or_qg_for_integrated_driver():
    tas_metrics = pytest.importorskip("tas_metrics", reason=f"build validator first; looked in {BUILD}")
    scorer = tas_metrics.Scorer((REPO / "scripts" / "metrics_spec.json").read_text())
    integrated = lmg3624()
    external = lmg3624()
    del ds(external)["part"]["gateInterface"]
    fi = scorer.score(json.dumps(integrated), "mosfets", True, 0.0)["checks"]["fields"]
    fe = scorer.score(json.dumps(external), "mosfets", True, 0.0)["checks"]["fields"]
    spec = json.loads((REPO / "scripts" / "metrics_spec.json").read_text())
    n = len(spec["catalogues"]["mosfets"]["fields"])
    # The same present fields over two fewer applicable ones.
    assert fe * n == pytest.approx(fi * (n - 2))
    assert fi > fe
