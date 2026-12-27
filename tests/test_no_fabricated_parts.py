"""The fabricated-parts guard must keep catching what it was taught.

scripts/check_no_fabricated_parts.py is the last gate before a catalogue ships, and
its rules are deliberately narrow — each one demands corroborating evidence rather
than a lone resemblance, because a guard that cries wolf gets switched off. That
narrowness is exactly what makes silent regression easy: widen a regex by one
character and a whole fabrication batch walks through.

These tests pin the ABT #351 signature (a sole provenance URL that is not a product
page) together with the negative cases that keep it honest.
"""
from __future__ import annotations

import importlib.util
import json
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[1]
_spec = importlib.util.spec_from_file_location(
    "check_no_fabricated_parts", REPO / "scripts" / "check_no_fabricated_parts.py")
guard = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(guard)

FAKE_URL = "https://www.coilcraft.com/en-us/products/power-inductors/epl2010/"
REAL_URL = ("https://www.coilcraft.com/en-us/products/power/shielded-inductors/"
            "ferrite-drum/lps/lps4018/")


def record(reference, provenance):
    """A magnetic shaped the way the corpus stores one."""
    return {"magnetic": {"manufacturerInfo": {
        "name": "Coilcraft", "reference": reference,
        "datasheetInfo": {
            "part": {"partNumber": reference},
            "electrical": [{"inductance": {"nominal": 1e-6},
                            "dcResistances": [{"maximum": 0.03}],
                            "ratedCurrents": [8.0]}],
            "mechanical": {"length": {"nominal": 0.005}},
            "provenance": provenance}}}}


def findings_for(tmp_path, *records):
    path = tmp_path / "magnetics.ndjson"
    path.write_text("".join(json.dumps(r) + "\n" for r in records))
    return guard.check_file(path)


def test_fabricated_provenance_url_is_caught(tmp_path):
    """The ABT #351 batch: a real-looking MPN whose only source is a category page."""
    found = findings_for(tmp_path, record("EPL2010-100ML", [
        {"source": "scrape", "sourceName": "Coilcraft parametric API (scraped JSON)",
         "sourceUrl": FAKE_URL}]))
    assert len(found) == 1, found
    assert "not a product page" in found[0][2]


def test_rule_generalises_beyond_the_quarantined_references(tmp_path):
    """It must catch a family nobody has quarantined yet, not just the known 195.

    check_file() is called WITHOUT the denylist here on purpose — a fabricator who
    mints a new family name would otherwise sail through.
    """
    found = findings_for(tmp_path, record("XYZ9999-100ML", [
        {"source": "scrape",
         "sourceUrl": "https://www.coilcraft.com/en-us/products/power-inductors/xyz9999/"}]))
    assert len(found) == 1, found


def test_real_product_url_is_not_flagged(tmp_path):
    """Identical record, genuine deep product URL — the guard must stay quiet."""
    assert findings_for(tmp_path, record("LPS4018-102MRB", [
        {"source": "scrape", "sourceUrl": REAL_URL}])) == []


def test_corroborated_record_is_not_flagged(tmp_path):
    """A second, independent source means someone did read a real page.

    Genuine Coilcraft rows in this catalogue routinely carry both a scrape and a
    manufacturerParametric entry; only the fabricated batch cites the bad URL alone.
    """
    assert findings_for(tmp_path, record("EPL2010-102ML", [
        {"source": "scrape", "sourceUrl": FAKE_URL},
        {"source": "manufacturerParametric",
         "sourceName": "Coilcraft parametric search API"}])) == []


def test_unfamiliar_url_alone_is_not_evidence(tmp_path):
    """Only URL shapes VERIFIED to resolve to a non-product page belong in the list.

    Guards the design rule in the script's header: a merely unrecognised source is
    not proof of fabrication, and treating it as such is how a gate becomes noise.
    """
    assert findings_for(tmp_path, record("ABC1234-100ML", [
        {"source": "scrape", "sourceUrl": "https://example.com/parts/abc1234/"}])) == []


@pytest.mark.parametrize("url", [
    "https://www.coilcraft.com/en-us/products/power-inductors/ser2918/",
    "https://coilcraft.com/en-us/products/power-inductors/pa4310",
    "https://www.coilcraft.com/en-us/products/power-inductors/SLC0402T/",
])
def test_fake_url_variants(url):
    """www-less, trailing-slash-less and mixed-case forms are the same fabrication."""
    assert guard.fake_provenance(
        {"datasheetInfo": {"provenance": [{"source": "scrape", "sourceUrl": url}]}})


def test_live_magnetics_catalogue_is_clean():
    """The 195 rows are quarantined; the live file must not regrow them."""
    path = REPO / "data" / "magnetics.ndjson"
    if not path.exists() or path.stat().st_size < 10_000:
        pytest.skip("magnetics.ndjson not materialised (git-lfs pointer)")
    assert guard.check_file(path, guard.load_quarantined_fabricated(REPO / "data")) == []


# ── backfill_provenance.py must stay retired (ABT #391) ─────────────────────────

def _load(name):
    spec = importlib.util.spec_from_file_location(name, REPO / "scripts" / f"{name}.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def test_backfill_provenance_refuses_to_run():
    """It invented provenance for 318,391 records; it must never run again.

    That script inferred a source from a record's own datasheetUrl host and stamped a
    concrete retrievedDate, without ever fetching anything. It is the step that made
    five separate batches of fabricated parts indistinguishable from sourced ones
    (ABT #247, #256, #351, #391). There is no correct version of it: writing
    provenance for records whose origin nobody recorded is inventing evidence.

    If this test fails, someone has re-enabled it. Do not "fix" the test.
    """
    mod = _load("backfill_provenance")
    with pytest.raises(SystemExit) as exc:
        mod.main()
    assert exc.value.code != 0


def test_the_retired_maps_survive_for_fingerprinting():
    """Retired, but not deleted — its tables identify its own output.

    relabel_url_inferred_provenance.py matches the exact (sourceName, retrievedDate)
    pairs this script invented, to find records still carrying its stamps. Deleting
    the maps would blind that check, so the module must still import cleanly even
    though it will not execute.
    """
    mod = _load("backfill_provenance")
    assert len(mod.DOMAIN_MAP) > 20
    assert len(mod.MANUF_MAP) > 20
    relabel = _load("relabel_url_inferred_provenance")
    assert len(relabel.BACKFILL_STAMPS) > 10


# ── ABT #1014: arithmetic ladders ────────────────────────────────────────────
# Two fabricated batches were found on 2026-09-04 that every other rule in the
# guard passed, because their fields VARY — by formula. The ROHM batch of ABT
# #1011 is the specimen these tests are built from: forwardVoltage = 0.20 +
# 0.01*i and powerDissipation = 10*forwardVoltage held exactly across 25 parts
# while every other field held one identical value.
#
# The negatives matter as much as the positive. This rule looks at a whole
# cohort rather than a row, so a careless version condemns real product families
# that legitimately step one parameter — and quarantining a real part is the
# more expensive mistake.

def ladder_record(part_number, manufacturer="ROHM", **electrical):
    """A part shaped the way the corpus stores one, with given scalar electricals."""
    return {"semiconductor": {"diode": {"manufacturerInfo": {
        "name": manufacturer, "reference": part_number,
        "datasheetInfo": {
            "part": {"partNumber": part_number},
            "electrical": dict(electrical),
            "provenance": [{"source": "scrape", "sourceUrl": REAL_URL}]}}}}}


def ladder_findings(tmp_path, records, name="diodes.ndjson"):
    path = tmp_path / name
    path.write_text("".join(json.dumps(r) + "\n" for r in records))
    return guard.check_file(path)


def test_arithmetic_ladder_is_caught(tmp_path):
    """The ABT #1011 shape: one field walks in exact steps, the rest are identical."""
    rows = [ladder_record(
        f"RSR012E{i}",
        forwardVoltage=0.20 + 0.01 * i,
        powerDissipation=10 * (0.20 + 0.01 * i),
        reverseVoltage=200.0, forwardCurrent=1.0, surgeCurrent=8.0,
    ) for i in range(25)]
    found = ladder_findings(tmp_path, rows)
    assert len(found) == 25, found
    assert "exact linear function of the part index" in found[0][2]


def test_real_family_that_steps_one_parameter_is_not_flagged(tmp_path):
    """A genuine voltage ladder: the OTHER parameters move too, so it is a family.

    This is the false positive that would make the rule unusable — real
    catalogues are full of families whose part numbers step a rating.
    """
    rows = [ladder_record(
        f"MBR{i}",
        reverseVoltage=20.0 + 10 * i,          # steps exactly, like a real ladder
        forwardVoltage=0.35 + 0.004 * i * i,   # but the rest are not affine in i
        forwardCurrent=1.0 + (i % 3),
        surgeCurrent=25.0 + (i % 5) * 3,
    ) for i in range(20)]
    assert ladder_findings(tmp_path, rows) == []


def test_short_run_is_not_flagged(tmp_path):
    """Below the minimum length a coincidence is likely; the rule must not fire."""
    rows = [ladder_record(f"ABC{i}", forwardVoltage=0.2 + 0.01 * i,
                          reverseVoltage=200.0) for i in range(guard.LADDER_MIN - 1)]
    assert ladder_findings(tmp_path, rows) == []


def test_non_contiguous_indices_are_not_flagged(tmp_path):
    """Real families skip numbers; a generator's for-loop does not."""
    rows = [ladder_record(f"ABC{i}", forwardVoltage=0.2 + 0.01 * i,
                          reverseVoltage=200.0) for i in (0, 1, 2, 5, 8, 13, 21, 34, 55, 89)]
    assert ladder_findings(tmp_path, rows) == []


# ── 2026-09-06: mid-string ladders ───────────────────────────────────────────
# The cohort key was ``^(stem)(index)$`` -- a TRAILING numeric run only. Real
# vendor numbering puts the varying digits in the MIDDLE (IPW60R080P7,
# C3M0075120K, FDMU81000), so a generator imitating a real family produced a
# different stem per member and the rule was inert against exactly the shape it
# was written to catch. These tests pin the widened key: revert ladder_keys() to
# a trailing-run-only key and the first one fails with an empty finding list.

def test_mid_string_arithmetic_ladder_is_caught(tmp_path):
    """ACME100N65..ACME124N65: the index is mid-string, the package token trails."""
    rows = [ladder_record(
        f"ACME{100 + i}N65",
        forwardVoltage=0.20 + 0.01 * i,
        powerDissipation=10 * (0.20 + 0.01 * i),
        reverseVoltage=650.0, forwardCurrent=1.0, surgeCurrent=8.0,
    ) for i in range(25)]
    found = ladder_findings(tmp_path, rows)
    assert len(found) == 25, found
    assert "exact linear function of the part index" in found[0][2]


def test_mid_string_cohort_is_reported_once_per_row(tmp_path):
    """A label has several numeric runs, so it joins several candidate cohorts.

    Two of them (the mid-string index and the trailing '65') can both look like a
    ladder; the row must still be reported exactly once, or a human reading the
    guard's output cannot count the damage.
    """
    rows = [ladder_record(
        f"ACME{100 + i}N65",
        forwardVoltage=0.20 + 0.01 * i,
        powerDissipation=10 * (0.20 + 0.01 * i),
        reverseVoltage=650.0,
    ) for i in range(12)]
    found = ladder_findings(tmp_path, rows)
    assert len(found) == 12, found
    assert len({(lineno, label) for lineno, label, _ in found}) == 12


def test_value_coded_mid_string_family_is_not_flagged(tmp_path):
    """THE calibration case: Bourns CE0603G-2N0C..2N9C and Murata GCQ..6R0..6R9.

    A value-coded MPN spells its own quantity, so that ONE quantity is affine in
    the index by construction and the rest of the row is legitimately identical.
    Without the >= LADDER_MIN_MIDSTRING_FIELDS condition this shape condemns
    13,142 real live records (11,473 capacitors, 1,669 magnetics). Its three
    tolerance bounds are ONE measurement, not three independent ladders.
    """
    rows = [ladder_record(
        f"CE0603G-2N{i}C", manufacturer="Bourns",
        inductance={"nominal": 2.0e-9 + 1.0e-10 * i,
                    "minimum": 1.8e-9 + 1.0e-10 * i,
                    "maximum": 2.2e-9 + 1.0e-10 * i},
        selfResonantFrequency=6.0e9,
    ) for i in range(10)]
    assert ladder_findings(tmp_path, rows, name="magnetics.ndjson") == []


def test_mid_string_single_quantity_ladder_is_the_stated_gap(tmp_path):
    """Pins the COST the rule accepts, so a future relaxation is a deliberate act.

    One affine quantity mid-string is not condemned -- it is the Murata/Bourns
    shape above. If this ever starts failing, the value-coded families are being
    condemned again; check the live counts before 'fixing' it.
    """
    rows = [ladder_record(
        f"ACME{100 + i}N65",
        forwardVoltage=0.20 + 0.01 * i,
        reverseVoltage=650.0,
    ) for i in range(12)]
    assert ladder_findings(tmp_path, rows) == []


# ── 2026-10-18: the vendor witness reads both description slots and RKM codes ─
# TE's Neohm CPF 2-1614895-0..9 step 9.54k -> 9.72k in exact 20 ohm increments at a
# fixed 0.1 %, 0.1 W, 25 ppm: the ladder signature, and real (TE confirms all ten).
# Nine rows restate their value in part.description ("9.54K ohm, Thin Film, ...");
# -3 came from TE's current API with only manufacturerInfo.description
# "CPF 0805 9K6 0.1% 25PPM 1K RL". Reading one slot, and not knowing 9K6 = 9.6k,
# condemned the whole cohort.

def cpf_record(i, description=None, short=None):
    ohms = 9540.0 + 20 * i
    rec = {"resistor": {"manufacturerInfo": {
        "name": "TE Connectivity", "reference": f"2-1614895-{i}",
        "datasheetInfo": {
            "part": {"partNumber": f"2-1614895-{i}"},
            "electrical": {"resistance": {"nominal": ohms}, "tolerance": 0.001,
                           "powerRating": 0.1, "temperatureCoefficient": 25.0},
            "provenance": [{"source": "manufacturerParametric",
                            "sourceUrl": f"https://www.te.com/en/product-2-1614895-{i}.html"}]}}}}
    mi = rec["resistor"]["manufacturerInfo"]
    if description:
        mi["datasheetInfo"]["part"]["description"] = description.format(k=f"{ohms / 1000:g}")
    if short:
        mi["description"] = short
    return rec


LONG = "{k}K ohm, Thin Film, Precision Resistor, .1 %, 0805, .1 W, ±25 ppm/°C, NEOHM CPF"


def test_vendor_restated_ladder_with_one_rkm_short_description_is_not_flagged(tmp_path):
    """The live TE cohort: nine long descriptions, one RKM short line in the other slot."""
    rows = [cpf_record(i, description=LONG) for i in range(10) if i != 3]
    rows.insert(3, cpf_record(3, short="CPF 0805 9K6 0.1% 25PPM 1K RL"))
    assert ladder_findings(tmp_path, rows, name="resistors.ndjson") == []


def test_ladder_whose_descriptions_do_not_state_the_values_is_still_flagged(tmp_path):
    """Descriptions in both slots that never print the stepped value witness nothing."""
    rows = [cpf_record(i, description="Thin Film, Precision Resistor, .1 %, 0805",
                       short="CPF 0805 0.1% 25PPM 1K RL") for i in range(10)]
    found = ladder_findings(tmp_path, rows, name="resistors.ndjson")
    assert len(found) == 10, found


def test_rkm_code_for_a_neighbouring_value_is_not_a_witness(tmp_path):
    """9K6 states 9.6k only: a row worth 9.62k whose text says 9K6 stays unwitnessed."""
    rows = [cpf_record(i, short="CPF 0805 9K6 0.1% 25PPM 1K RL") for i in range(10)]
    found = ladder_findings(tmp_path, rows, name="resistors.ndjson")
    assert len(found) == 10, found


@pytest.mark.parametrize("value,text,expected", [
    (9600.0, "CPF 0805 9K6 0.1%", True),
    (9600.0, "CPF 0805 9K66 0.1%", False),
    (4.7, "MF 4R7 1%", True),
    (0.47, "R47 shunt", True),
    (2.2e6, "2M2 5%", True),
    (4.7e-9, "4n7 X7R", True),
    (4.7, "SN4R7", False),
])
def test_states_value_reads_rkm_codes(value, text, expected):
    assert guard._states_value(value, text) is expected


def test_mid_string_real_family_is_not_flagged(tmp_path):
    """The widened key must not start condemning families the old key never saw.

    Same mid-string shape as above, but the other parameters move too -- which is
    what a real family looks like and what the corroboration exists to require.
    """
    rows = [ladder_record(
        f"ACME{100 + i}N65",
        reverseVoltage=650.0 + 10 * i,
        forwardVoltage=0.35 + 0.004 * i * i,
        forwardCurrent=1.0 + (i % 3),
        surgeCurrent=25.0 + (i % 5) * 3,
    ) for i in range(20)]
    assert ladder_findings(tmp_path, rows) == []


def test_ladder_keys_enumerates_every_numeric_run():
    """The trailing run is still produced (suffix ''), plus the mid-string ones."""
    assert set(guard.ladder_keys("ACME100N65")) == {
        ("ACME", "N65", 100), ("ACME100N", "", 65)}
    # A part number that STARTS with its digits has no stem for that run.
    assert set(guard.ladder_keys("1N4001")) == {("1N", "", 4001)}


def test_identical_cohort_is_not_a_ladder(tmp_path):
    """Every field constant is a duplicate problem, not this rule's business.

    Reporting it here would put the wrong reason on the row, and 'fabricated' is
    not a label to apply loosely.
    """
    rows = [ladder_record(f"ABC{i}", forwardVoltage=0.4, reverseVoltage=200.0)
            for i in range(20)]
    assert ladder_findings(tmp_path, rows) == []


# ── the two-seed MOSFET generator ────────────────────────────────────────────
# 2026-09-06. Both MOSFET batches condemned this week were found by cohort
# reasoning and both nearly escaped it: the trailing-run key cannot see a
# mid-string ladder (NTH2312P6..NTH2452P12), and the mid-string key demands two
# laddering quantities because one is indistinguishable from a Murata value code.
# Neither of those weaknesses matters here, because the generator's real
# signature is an identity WITHIN ONE ROW:
#
#     powerDissipation == 0.3 * drainSourceVoltage * |continuousDrainCurrent|
#
# with Id@100C = 0.65*Id, onResistanceId = Id/2, capacitanceMeasurementVds =
# Vds/2, Coss = Ciss/5 and Crss = Ciss/50 written beside it.
#
# The negative half is the whole calibration. The identity ALONE has a measured
# false positive in the live corpus -- onsemi's NDT3055 stores 72.0 W against
# 0.3 x 60 V x 4 A = 72.0 exactly, and it is a real SOT-223 part with a
# mis-mapped dissipation column -- so the derived constants must corroborate.

SEED_MOS_MARK = "powerDissipation = 0.3 * drainSourceVoltage * continuousDrainCurrent"


def mosfet_record(part_number, manufacturer="onsemi", **electrical):
    return {"semiconductor": {"mosfet": {"manufacturerInfo": {
        "name": manufacturer, "reference": part_number,
        "datasheetInfo": {
            "part": {"partNumber": part_number},
            "electrical": dict(electrical),
            "provenance": [{"source": "scrape", "sourceUrl": REAL_URL}]}}}}}


# The row exactly as data/mosfets.ndjson held it before 2026-09-06, recovered
# from the git-LFS object of commit 4f7de90. Kept verbatim so the fixture cannot
# quietly become a synthetic ideal case that the real data would not match.
FDMU8100L = dict(
    drainSourceVoltage=100, gateSourceVoltageMax=20, continuousDrainCurrent=80,
    continuousDrainCurrentAt100C=52.0, powerDissipation=2400.0,
    onResistance=0.013, onResistanceVgs=10, onResistanceId=40.0,
    inputCapacitance=5.2e-08, outputCapacitance=1.04e-08,
    reverseTransferCapacitance=1.0400000000000001e-09,
    capacitanceMeasurementVds=50.0, totalGateCharge=4e-06,
    bodyDiodeForwardVoltage=0.85, bodyDiodeContinuousCurrent=80,
    figureOfMerit=6.499999999999999e-10,
)


def seed_findings(tmp_path, *records):
    path = tmp_path / "mosfets.ndjson"
    path.write_text("".join(json.dumps(r) + "\n" for r in records))
    return guard.check_file(path)


def test_the_real_deleted_fdmu81000_row_is_refused(tmp_path):
    """A fixture built from the genuine FDMU8100L record must be condemned."""
    found = seed_findings(tmp_path, mosfet_record("FDMU8100L", **FDMU8100L))
    assert len(found) == 1, found
    assert SEED_MOS_MARK in found[0][2]
    assert "corroborated by 5 derived constant(s)" in found[0][2]


def test_a_real_mosfet_near_the_identity_is_accepted(tmp_path):
    """onsemi NDT014: 43.0 W stored against 0.3 x 60 x 2.7 = 48.6, 11.5% off.

    'Near' is not the signature -- the generator's arithmetic is exact -- and the
    nearest live miss in the whole catalogue is this part, so a tolerance loose
    enough to catch it would have no calibration behind it at all.
    """
    assert seed_findings(tmp_path, mosfet_record(
        "NDT014", drainSourceVoltage=60.0, continuousDrainCurrent=2.7,
        powerDissipation=43.0, onResistance=0.2, onResistanceVgs=10,
        totalGateCharge=5e-09)) == []


def test_the_identity_alone_is_not_enough(tmp_path):
    """onsemi NDT3055 lands on the identity by coincidence and is a real part.

    0.3 x 60 V x 4 A = 72.0 and the row stores 72.0. It came from the onsemi
    parametric CSV whose dissipation column was mis-mapped -- its neighbours
    NDT014 (43 W) and NDT014L (115 W in a SOT-223) carry the same defect -- so
    it is a broken real part, not an invented one. Condemning it would delete a
    part onsemi ships, which is the SQJQ141EL mistake with a different name.
    """
    assert seed_findings(tmp_path, mosfet_record(
        "NDT3055", drainSourceVoltage=60.0, continuousDrainCurrent=4.0,
        powerDissipation=72.0, onResistance=0.1, onResistanceVgs=10,
        totalGateCharge=9e-09)) == []


def test_one_corroborating_ratio_is_below_the_bar(tmp_path):
    """The bar is two independent derived constants, not one."""
    row = dict(FDMU8100L)
    for key in ("continuousDrainCurrentAt100C", "capacitanceMeasurementVds",
                "outputCapacitance", "reverseTransferCapacitance"):
        row.pop(key)
    assert seed_findings(tmp_path, mosfet_record("FDMU8100L", **row)) == []
    row["capacitanceMeasurementVds"] = 50.0          # the second corroboration
    assert len(seed_findings(tmp_path, mosfet_record("FDMU8100L", **row))) == 1


def test_p_channel_ratings_are_compared_as_magnitudes(tmp_path):
    """A P-channel row stores Vds and Id negative; the generator multiplied
    magnitudes, so the identity must be read on magnitudes too."""
    found = seed_findings(tmp_path, mosfet_record(
        "PCH1", drainSourceVoltage=-100.0, continuousDrainCurrent=-80.0,
        powerDissipation=2400.0, onResistanceId=-40.0,
        capacitanceMeasurementVds=-50.0))
    assert len(found) == 1, found


def test_a_single_generated_row_needs_no_cohort(tmp_path):
    """The gap this rule closes: one row, no siblings, no ladder to fit."""
    assert len(seed_findings(tmp_path, mosfet_record("FDMU8100L", **FDMU8100L))) == 1


def test_seed_rule_is_silent_on_a_row_that_omits_the_ratings(tmp_path):
    assert seed_findings(tmp_path, mosfet_record(
        "SILENT1", onResistance={"maximum": 0.02}, totalGateCharge=3e-08)) == []


def test_live_mosfet_catalogue_has_no_seed_expanded_rows():
    """The live file must carry none of them once the block is adjudicated.

    Skipped only when the data file is an unfetched git-LFS pointer -- a gate
    that cannot run must say so, not report clean.
    """
    path = REPO / "data" / "mosfets.ndjson"
    if not path.is_file() or path.read_bytes()[:20].startswith(b"version https"):
        pytest.skip("data/mosfets.ndjson is not checked out (git-LFS pointer)")
    seeded = [f for f in guard.check_file(path) if SEED_MOS_MARK in f[2]]
    assert seeded == [], f"{len(seeded)} seed-expanded MOSFET row(s) still live"


# ── identity: partNumber first, reference as fallback, NEITHER is a failure ──
# Two fabricated batches reached production because every screen in the corpus
# keyed on manufacturerInfo.reference, which is optional: 35,966 live capacitors
# and (until 2026-09-04) the 448 fabricated TDK magnetics had no such field, and
# a screen keyed on it reported them clean by never looking. The other identity
# is not universal either -- 51,741 live magnetics carry reference and no
# partNumber -- so the guard keys on both, partNumber first, and a row carrying
# neither is a loud failure rather than a silent skip.

TEMPLATE_MPN = "7443HCF-1000-0100"           # a KNOWN_TEMPLATES shape, always flagged


def identified(manufacturer_info, family="magnetic"):
    return {family: {"manufacturerInfo": manufacturer_info}}


def stats_and_findings(tmp_path, *records, name="magnetics.ndjson"):
    path = tmp_path / name
    path.write_text("".join(json.dumps(r) + "\n" for r in records))
    stats = guard.new_stats()
    return stats, guard.check_file(path, stats=stats)


def test_partnumber_only_row_is_screened(tmp_path):
    """The TDK shape: partNumber, no reference. Every rule must still see it."""
    stats, found = stats_and_findings(tmp_path, identified({
        "name": "Wuerth", "datasheetInfo": {"part": {"partNumber": TEMPLATE_MPN}}}))
    assert stats["screened"] == 1 and stats["unidentifiable"] == 0
    assert [f[1] for f in found] == [TEMPLATE_MPN], found
    assert "generator template" in found[0][2]


def test_reference_only_row_is_screened(tmp_path):
    """The other population: 51,741 live magnetics have reference and no partNumber."""
    stats, found = stats_and_findings(tmp_path, identified({
        "name": "Wuerth", "reference": TEMPLATE_MPN, "datasheetInfo": {}}))
    assert stats["screened"] == 1
    assert [f[1] for f in found] == [TEMPLATE_MPN], found


def test_partnumber_is_the_label_and_reference_the_fallback():
    assert guard.part_ids({"reference": "REF-1",
                           "datasheetInfo": {"part": {"partNumber": "PN-1"}}}) == ["PN-1", "REF-1"]
    assert guard.part_ids({"reference": "REF-1"}) == ["REF-1"]
    assert guard.part_ids({"datasheetInfo": {"part": {"partNumber": "PN-1"}}}) == ["PN-1"]
    assert guard.part_ids({"name": "TDK", "reference": None,
                           "datasheetInfo": {"part": {"partNumber": ""}}}) == []


def test_template_on_the_reference_is_caught_when_partnumber_is_clean(tmp_path):
    """Both identities are screened, not just the first one found."""
    stats, found = stats_and_findings(tmp_path, identified({
        "name": "Wuerth", "reference": TEMPLATE_MPN,
        "datasheetInfo": {"part": {"partNumber": "744314100"}}}))
    assert len(found) == 1 and found[0][1] == "744314100", found


def test_row_with_neither_identity_fails_loudly(tmp_path):
    """A record nothing can key on is a FAILURE. It used to be skipped in silence."""
    stats, found = stats_and_findings(tmp_path, identified({
        "name": "TDK", "datasheetInfo": {"part": {"description": "1 mH power inductor"},
                                          "electrical": [{"inductance": {"nominal": 1e-3}}]}}))
    assert stats["unidentifiable"] == 1 and stats["screened"] == 0
    assert len(found) == 1, found
    assert found[0][1] == "<no identity>"
    assert found[0][2].startswith("UNIDENTIFIABLE")


def test_component_row_without_manufacturer_info_fails_loudly(tmp_path):
    """An empty seed in a LIVE catalogue has nothing to screen -- so it fails."""
    stats, found = stats_and_findings(tmp_path, {"capacitor": {}}, name="capacitors.ndjson")
    assert stats["unidentifiable"] == 1
    assert len(found) == 1 and found[0][2].startswith("UNIDENTIFIABLE"), found


def test_bricks_and_converters_are_not_unidentified_parts(tmp_path):
    """circuits.ndjson and converters.ndjson carry no manufacturerInfo by design."""
    brick = {"name": "half-bridge", "ports": [{"name": "sw"}],
             "components": [{"name": "Qh", "data": "TAS/data/mosfets.ndjson?partNumber=X"}],
             "connections": []}
    converter = {"inputs": {"designRequirements": {}}, "topology": {"stages": []}}
    stats, found = stats_and_findings(tmp_path, brick, converter, name="circuits.ndjson")
    assert found == []
    assert stats["nonComponentRows"] == 2 and stats["unidentifiable"] == 0


def test_nested_building_block_without_identity_is_not_the_part(tmp_path):
    """A core's or wire's manufacturerInfo naming only the vendor is not a missing MPN.

    The part's OWN manufacturerInfo is what identifies the record; a building
    block inside it is counted, not condemned -- otherwise the first MAS magnetic
    with a bare core manufacturer would block every shard build.
    """
    stats, found = stats_and_findings(tmp_path, {"magnetic": {
        "manufacturerInfo": {"name": "Wuerth", "datasheetInfo": {"part": {"partNumber": "744314100"}}},
        "core": {"manufacturerInfo": {"name": "TDK"}}}})
    assert found == []
    assert stats["screened"] == 1 and stats["nestedUnidentified"] == 1


def test_nested_building_block_with_a_template_mpn_is_screened(tmp_path):
    stats, found = stats_and_findings(tmp_path, {"magnetic": {
        "manufacturerInfo": {"name": "Wuerth", "datasheetInfo": {"part": {"partNumber": "744314100"}}},
        "core": {"manufacturerInfo": {"name": "Wuerth", "reference": TEMPLATE_MPN}}}})
    assert stats["nestedScreened"] == 1
    assert [f[1] for f in found] == [TEMPLATE_MPN], found


def test_inline_part_inside_a_brick_component_list_is_screened(tmp_path):
    """A CIAS brick may inline a PEAS document under components[].data -- a list."""
    brick = {"name": "b", "ports": [], "connections": [], "components": [
        {"name": "L1", "data": identified({"name": "Wuerth", "reference": TEMPLATE_MPN})}]}
    stats, found = stats_and_findings(tmp_path, brick, name="circuits.ndjson")
    assert [f[1] for f in found] == [TEMPLATE_MPN], found


def test_provenance_rule_screens_partnumber_only_rows(tmp_path):
    """The ABT #351 signature on a row shaped like the TDK batch (no reference)."""
    r = record("EPL2010-100ML", [{"source": "scrape", "sourceUrl": FAKE_URL}])
    del r["magnetic"]["manufacturerInfo"]["reference"]
    found = findings_for(tmp_path, r)
    assert len(found) == 1 and found[0][1] == "EPL2010-100ML", found


def test_formula_dcr_rule_labels_a_partnumber_only_row(tmp_path):
    """The bare-stub DCR rule used to report reference, i.e. '' for this shape."""
    stats, found = stats_and_findings(tmp_path, identified({
        "name": "Wuerth", "datasheetInfo": {
            "part": {"partNumber": "WE-FAKE-1"},
            "electrical": [{"inductance": {"nominal": 1e-6}, "dcResistance": {"maximum": 0.0062}}]}}))
    assert len(found) == 1 and found[0][1] == "WE-FAKE-1", found
    assert "generator formula" in found[0][2]


def test_arithmetic_ladder_screens_partnumber_only_rows(tmp_path):
    """The rule added the same day builds cohorts on the reported label -- so a
    generator that wrote partNumber only lands in the same cohort."""
    rows = []
    for i in range(25):
        r = ladder_record(f"RSR012E{i}", forwardVoltage=0.20 + 0.01 * i,
                          powerDissipation=10 * (0.20 + 0.01 * i), reverseVoltage=200.0)
        del r["semiconductor"]["diode"]["manufacturerInfo"]["reference"]
        rows.append(r)
    found = ladder_findings(tmp_path, rows)
    assert len(found) == 25, found
    assert {f[1] for f in found} == {f"RSR012E{i}" for i in range(25)}


def test_stats_report_what_the_guard_saw(tmp_path):
    stats, _ = stats_and_findings(
        tmp_path,
        identified({"name": "A", "reference": "R1"}),
        identified({"name": "A", "datasheetInfo": {"part": {"partNumber": "P1"}}}),
        identified({"name": "A"}))
    assert stats["rows"] == 3 and stats["screened"] == 2 and stats["unidentifiable"] == 1


def test_denylist_includes_batches_condemned_inline(tmp_path):
    """The 448 TDK rows were tagged 'magnetics.ndjson (fabricated cohort 13, ...)'.

    The denylist used to select on the literal 'quarantine_fabricated' and so did
    not contain them -- the old guard passed all 448 when replayed as live rows.
    Duplicates and incomplete rows are still NOT fabricated and stay out.
    """
    (tmp_path / "quarantine.ndjson").write_text("".join(json.dumps(r) + "\n" for r in [
        dict(identified({"name": "TDK", "datasheetInfo": {"part": {"partNumber": "TDK001m08051065_50"}}}),
             _quarantineSource=["magnetics.ndjson (fabricated cohort 13, TDK Meister provenance refuted, 2026-09-04)"]),
        dict(identified({"name": "X", "reference": "OLDFAB"}),
             _quarantineSource=["magnetics.quarantine_fabricated.ndjson"]),
        dict(identified({"name": "X", "reference": "REALDUP"}),
             _quarantineSource=["magnetics.quarantine_duplicates.ndjson"]),
        dict(identified({"name": "X", "reference": "REALINC"}),
             _quarantineSource="connectors.quarantine_incomplete.ndjson"),
    ]))
    assert guard.load_quarantined_fabricated(tmp_path) == {"TDK001m08051065_50", "OLDFAB"}


def test_cli_fails_on_an_unidentifiable_row(tmp_path):
    """End to end: the shard build calls the CLI and trusts its exit code."""
    import subprocess, sys
    (tmp_path / "magnetics.ndjson").write_text(json.dumps(identified({"name": "TDK"})) + "\n")
    proc = subprocess.run([sys.executable, str(REPO / "scripts" / "check_no_fabricated_parts.py"),
                           "--data", str(tmp_path)], capture_output=True, text=True)
    assert proc.returncode == 1, proc.stdout + proc.stderr
    assert "CANNOT IDENTIFY" in proc.stderr
    assert "1 UNIDENTIFIABLE" in proc.stdout


def test_cli_passes_and_reports_what_it_screened(tmp_path):
    import subprocess, sys
    (tmp_path / "magnetics.ndjson").write_text(
        json.dumps(identified({"name": "Wuerth", "reference": "744314100"})) + "\n")
    proc = subprocess.run([sys.executable, str(REPO / "scripts" / "check_no_fabricated_parts.py"),
                           "--data", str(tmp_path)], capture_output=True, text=True)
    assert proc.returncode == 0, proc.stdout + proc.stderr
    assert "magnetics.ndjson: 1 rows, 1 part(s) screened" in proc.stdout


def test_phase5_template_knows_every_unit_letter():
    """Cohort 13 was the phase5 generator writing 'm' where the template knew 'u'."""
    for mpn in ("TDK001m08051065_50", "Coi010u0603_1", "Bou100n1210_3"):
        assert any(p.match(mpn) for p, _ in guard.KNOWN_TEMPLATES), mpn
    for mpn in ("TDK001k08051065_50", "SLF7032T-331MR22-2PF", "B82559A0472A033"):
        assert not any(p.match(mpn) for p, _ in guard.KNOWN_TEMPLATES), mpn


# ── impossible Schottky ratings ───────────────────────────────────────────────

def schottky(ref, vrrm, vf, vf_at=None, verification="partNamed", fields=True):
    el = {"reverseVoltage": vrrm, "forwardCurrent": 20.0, "forwardVoltage": {"nominal": vf}}
    if vf_at is not None:
        el["forwardVoltageAt"] = vf_at
    prov = [{"source": "manufacturerDatasheet", "sourceUrl": "https://www.vishay.com/docs/89059/v20150s.pdf",
             "retrievedDate": "2026-10-10", "verification": verification,
             **({"fields": ["electrical.forwardVoltage", "electrical.forwardVoltageAt"]} if fields else {})}]
    return {"semiconductor": {"diode": {"manufacturerInfo": {"name": "Vishay", "reference": ref,
            "datasheetInfo": {"part": {"partNumber": ref, "subType": "schottky", "technology": "Si"},
                              "electrical": el, "provenance": prov}}}}}


def schottky_findings(tmp_path, *records):
    path = tmp_path / "diodes.ndjson"
    path.write_text("".join(json.dumps(r) + "\n" for r in records))
    return guard.check_file(path)


def test_documented_high_voltage_schottky_vf_is_accepted(tmp_path):
    """Vishay V20150S prints 1.43 V max at 20 A, 25 degC; stored with its test current and cited."""
    assert schottky_findings(tmp_path, schottky("V20150S-E3/4W", 150.0, 1.43, vf_at=20.0)) == []


def test_low_voltage_schottky_over_1v2_is_still_refused(tmp_path):
    """The BAS40 failure mode: a 40 V Schottky with a rectifier's VF is a mis-mapping."""
    found = schottky_findings(tmp_path, schottky("BAS40", 40.0, 1.43, vf_at=0.2))
    assert len(found) == 1 and "forward drop" in found[0][2]


def test_high_vf_without_test_current_is_refused(tmp_path):
    found = schottky_findings(tmp_path, schottky("V20150S-X", 150.0, 1.43))
    assert len(found) == 1 and "forward drop" in found[0][2]


def test_high_vf_with_a_series_citation_passes(tmp_path):
    """Rewritten 2026-12-07 (Alf approved): the cap is now set by voltage class, not by
    citation strength. A series-cited (seriesConfirmed) 150 V Schottky at 1.43 V with its
    test current stated is a real TMBS figure and passes; it was refused before."""
    assert schottky_findings(tmp_path, schottky("V20150S-Y", 150.0, 1.43, vf_at=20.0,
                                                verification="seriesConfirmed")) == []


# Schottky VF cap by voltage class (Alf, 2026-12-07): rows as the Vishay rectifier pull
# writes them -- series datasheet, seriesConfirmed, VF max at the rated current, 25 degC.

def test_200v_tmbs_schottky_vf_passes(tmp_path):
    """Vishay VSSB420S (200 V TMBS) prints VF 1.9 V max at 4 A; V8P20 1.40 V at 8 A."""
    assert schottky_findings(tmp_path,
                             schottky("VSSB420S-M3/52T", 200.0, 1.9, vf_at=4.0,
                                      verification="seriesConfirmed"),
                             schottky("V8P20-M3/86A", 200.0, 1.40, vf_at=8.0,
                                      verification="seriesConfirmed"),
                             schottky("VI30150C-M3/4W", 150.0, 1.36, vf_at=15.0,
                                      verification="seriesConfirmed")) == []


def test_40v_schottky_at_1v9_still_fails(tmp_path):
    """The same 1.9 V on a 40 V part is a rectifier column on a Schottky, cited or not."""
    found = schottky_findings(tmp_path, schottky("SS34-X", 40.0, 1.9, vf_at=3.0))
    assert len(found) == 1 and "forward drop" in found[0][2]


@pytest.mark.parametrize("vrrm,vf,ok", [(60.0, 1.2, True), (60.0, 1.25, False),
                                         (100.0, 1.6, True), (120.0, 1.65, False),
                                         (150.0, 2.0, True), (200.0, 2.05, False)])
def test_schottky_vf_cap_class_edges(tmp_path, vrrm, vf, ok):
    found = schottky_findings(tmp_path, schottky("EDGE-%g-%g" % (vrrm, vf), vrrm, vf, vf_at=5.0))
    assert (found == []) == ok, found


# ── manufacturer-aware denylist (ABT #2310) ───────────────────────────────────

def diode(part_number, manufacturer):
    return {"semiconductor": {"diode": {"manufacturerInfo": {
        "name": manufacturer, "reference": part_number,
        "datasheetInfo": {"part": {"partNumber": part_number, "subType": "ultrafast"},
                          "electrical": {"reverseVoltage": 400.0}}}}}}


def denylist_findings(tmp_path, entries, *records):
    (tmp_path / "fabricated_denylist.ndjson").write_text(
        "".join(json.dumps(e) + "\n" for e in entries))
    refs = guard.load_quarantined_fabricated(tmp_path)
    path = tmp_path / "diodes.ndjson"
    path.write_text("".join(json.dumps(r) + "\n" for r in records))
    return {label for _l, label, why in guard.check_file(path, refs)
            if "previously quarantined as fabricated" in why}


HER105G_VISHAY = {"id": "HER105G", "source": "diodes.ndjson (fabricated letter cohort, 2026-09-04)",
                  "date": "2026-09-04", "manufacturer": "Vishay"}


def test_denylist_condemns_the_mpn_only_under_its_recorded_manufacturer(tmp_path):
    """HER105G was condemned as an invented Vishay row; TSC's real HER105G is another part."""
    assert denylist_findings(tmp_path, [HER105G_VISHAY], diode("HER105G", "Taiwan Semiconductor")) == set()


def test_denylisted_mpn_under_the_condemned_manufacturer_is_still_caught(tmp_path):
    assert denylist_findings(tmp_path, [HER105G_VISHAY], diode("HER105G", "Vishay")) == {"HER105G"}


@pytest.mark.parametrize("spelling", ["Vishay General Semiconductor - Diodes Division",
                                      "VISHAY", "Vishay Intertechnology, Inc."])
def test_manufacturer_spelling_variants_do_not_clear_a_condemned_part(tmp_path, spelling):
    assert denylist_findings(tmp_path, [HER105G_VISHAY], diode("HER105G", spelling)) == {"HER105G"}


def test_acquisition_alias_does_not_clear_a_condemned_part(tmp_path):
    entry = {"id": "FAKE1", "source": "x", "date": "2026-09-04", "manufacturer": "ON Semiconductor"}
    assert denylist_findings(tmp_path, [entry], diode("FAKE1", "onsemi")) == {"FAKE1"}


def test_row_without_a_manufacturer_cannot_clear_itself(tmp_path):
    rec = diode("HER105G", "Vishay")
    del rec["semiconductor"]["diode"]["manufacturerInfo"]["name"]
    assert denylist_findings(tmp_path, [HER105G_VISHAY], rec) == {"HER105G"}


def test_denylist_entry_without_a_manufacturer_still_matches_on_mpn_alone(tmp_path):
    entry = {"id": "HER105G", "source": "x", "date": "2026-09-04"}
    assert denylist_findings(tmp_path, [entry], diode("HER105G", "Taiwan Semiconductor")) == {"HER105G"}


# ── 2026-11-12: per-part ladder exemptions (Taiyo Yuden RF MLCC) ─────────────
# A vendor that prints a FORMULA quantity (EIA class-1 Q >= 400 + 20*C) makes a
# real 0.1 pF value-coded family look like a two-quantity generator. Alf approved
# exempting such parts one by one, each with the page it was read from. The
# exemption must reach ONLY the listed parts: the same cohort unlisted still fails.

def _rf_cohort():
    return [ladder_record(f"MLASE042SCG{i}R1BWNA01", manufacturer="Taiyo Yuden",
                          capacitance=(1 + i) * 1e-12, qFactor=400 + 20 * (1 + i),
                          ratedVoltage=16.0, dissipationFactor=0.001)
            for i in range(9)]


def test_listed_ladder_cohort_is_exempt(tmp_path):
    path = tmp_path / "capacitors.ndjson"
    path.write_text("".join(json.dumps(r) + "\n" for r in _rf_cohort()))
    exempt = frozenset((guard._canonical_manufacturer("Taiyo Yuden"), f"MLASE042SCG{i}R1BWNA01")
                       for i in range(9))
    assert guard.check_file(path, ladder_exemptions=exempt) == []


def test_unlisted_identical_cohort_still_fails(tmp_path):
    path = tmp_path / "capacitors.ndjson"
    path.write_text("".join(json.dumps(r) + "\n" for r in _rf_cohort()))
    found = guard.check_file(path, ladder_exemptions=frozenset())
    assert len(found) == 9, found
    assert "exact linear function of the part index" in found[0][2]


def test_exemption_without_evidence_is_an_error(tmp_path):
    f = tmp_path / "ex.ndjson"
    f.write_text(json.dumps({"manufacturer": "Taiyo Yuden", "partNumber": "X1"}) + "\n")
    with pytest.raises(ValueError):
        guard.load_ladder_exemptions(f)
