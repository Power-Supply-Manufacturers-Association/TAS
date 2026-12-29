"""Series-level consistency check for magnetics (scripts/series_check.py; Alf approved
2026-12-29). It FLAGS only: findings are SUSPICIOUS, never refusals, so the ingest gate's
batch_refusals() must not change. Assertions are on SeriesRule codes, never on text.

The must-flag cases reproduce two real defects found among Sumida rows on 2026-12-29:
  * CDRH8D43RT125NP: inductance stored 1000x low on some value codes (L1000 suspects);
  * CDRH74NP-...-B: rated current stored 100x high (34.0 A where the sheet prints .34 A).
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from ingest_gate import IngestGate  # noqa: E402
from series_check import SeriesRule, check_bodies  # noqa: E402


def mag(pn, L, dcr=None, isat=None, irated=None, mfr="Sumida", series=None, dims=None):
    e = {"subtype": "inductor", "inductance": {"nominal": L}}
    if dcr is not None:
        e["dcResistance"] = {"nominal": dcr}
    if isat is not None:
        e["saturationCurrentPeak"] = isat
    if irated is not None:
        e["ratedCurrents"] = [irated]
    part = {"partNumber": pn}
    if series:
        part["series"] = series
    di = {"part": part, "electrical": [e]}
    if dims:
        di["mechanical"] = {k: {"maximum": v} for k, v in zip(("length", "width", "height"), dims)}
    return {"magnetic": {"manufacturerInfo": {
        "name": mfr, "reference": pn,
        "datasheetUrl": "https://example.com/datasheet/%s.pdf" % pn,
        "datasheetInfo": di}}}


def body(rec):
    return rec["magnetic"]


def flagged(recs):
    return sorted((f.part, str(f.rule)) for f in check_bodies([body(r) for r in recs]))


# Coilcraft-style series: three-digit nH codes (102 = 1 uH), DCR rising, currents
# falling. Values as stored for XAL4020 on 2026-12-29.
CLEAN = [
    mag("XAL4020-102MEC", 1.0e-6, 0.01325, 8.7, 9.6, mfr="Coilcraft"),
    mag("XAL4020-152MEC", 1.5e-6, 0.0185, 7.2, 8.0, mfr="Coilcraft"),
    mag("XAL4020-222MEC", 2.2e-6, 0.0302, 5.6, 6.7, mfr="Coilcraft"),
    mag("XAL4020-332MEC", 3.3e-6, 0.0396, 4.5, 5.5, mfr="Coilcraft"),
    mag("XAL4020-472MEC", 4.7e-6, 0.0598, 3.6, 4.5, mfr="Coilcraft"),
    mag("XAL4020-682MEC", 6.8e-6, 0.0878, 3.0, 3.5, mfr="Coilcraft"),
]

# Sumida uH codes; 101 / 151 stored at 1e-7 / 1.5e-7 H (1000x low) with the DCR
# and current of the real 100 / 150 uH parts.
L1000 = [
    mag("CDRH8D43RT125NP-4R7MC", 4.7e-6, 0.012, 4.0),
    mag("CDRH8D43RT125NP-100MC", 10e-6, 0.024, 2.8),
    mag("CDRH8D43RT125NP-220MC", 22e-6, 0.053, 1.9),
    mag("CDRH8D43RT125NP-470MC", 47e-6, 0.11, 1.3),
    mag("CDRH8D43RT125NP-680MC", 68e-6, 0.16, 1.1),
    mag("CDRH8D43RT125NP-101MC", 1.0e-7, 0.23, 0.9),
    mag("CDRH8D43RT125NP-151MC", 1.5e-7, 0.34, 0.75),
]

# Rated current 100x high on one code (34.0 A for .34 A).
IR100 = [
    mag("CDRH74NP-100MC-B", 10e-6, 0.049, irated=1.84),
    mag("CDRH74NP-150MC-B", 15e-6, 0.081, irated=1.47),
    mag("CDRH74NP-220MC-B", 22e-6, 0.11, irated=1.23),
    mag("CDRH74NP-270MC-B", 27e-6, 0.15, irated=1.12),
    mag("CDRH74NP-271MC-B", 270e-6, 1.64, irated=34.0),
    mag("CDRH74NP-331MC-B", 330e-6, 1.86, irated=0.32),
]


def test_clean_series_is_not_flagged():
    assert flagged(CLEAN) == []


def test_inductance_1000x_low_is_flagged():
    got = flagged(L1000)
    assert ("CDRH8D43RT125NP-101MC", SeriesRule.VALUE_CODE) in got
    assert ("CDRH8D43RT125NP-151MC", SeriesRule.VALUE_CODE) in got
    assert {p for p, _ in got} <= {"CDRH8D43RT125NP-101MC", "CDRH8D43RT125NP-151MC"}


def test_rated_current_100x_high_is_flagged():
    assert flagged(IR100) == [("CDRH74NP-271MC-B", SeriesRule.NONMONOTONIC)]


def test_series_of_three_is_not_judged():
    assert flagged(IR100[3:]) == []


def test_leading_zero_code_is_not_read():
    # TDK NLV32T-015J is 15 nH; '015' is not an EIA code
    recs = [mag("NLV32T-0%d2J-EF" % i, i * 1e-8, mfr="TDK") for i in (1, 2, 3, 4, 5)]
    assert flagged(recs) == []


def test_gate_reports_findings_and_refuses_nothing_more():
    """The gate holds the findings beside its refusals: batch_refusals() is what it was."""
    def gate_over(recs):
        g = IngestGate("magnetics.ndjson", validate=False)
        for r in recs:
            assert g.offer(r) == []
        return g

    bad, clean = gate_over(IR100), gate_over(CLEAN)
    assert [str(f.rule) for f in bad.series_suspicious()] == [SeriesRule.NONMONOTONIC]
    assert clean.series_suspicious() == []
    assert [str(r.rule) for r in bad.batch_refusals()] == \
        [str(r.rule) for r in clean.batch_refusals()]
