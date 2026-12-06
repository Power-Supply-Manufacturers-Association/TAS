"""Rule 8 of the ingest gate: manufacturerInfo.orderableCodes (PEAS, landed 2026-12-06; Alf
approved the proposal and its consumers 2026-12-05, docs/proposals/orderable_codes_2026-12-05).

A code is another orderable number of the SAME part, kept exactly as the maker prints it. The
gate refuses a code that repeats the row's identity or another code of the row, a list no
provenance entry claims, and a code that equals or spelling-twins another known identity or
code of the same maker; a candidate whose identity is a known row's code is an ordering-code
variant of that row. Every assertion is on Refusal.rule (a CodeRule), never on message text.
"""
import json
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from ingest_gate import CodeRule, IngestGate, KnownSpellings  # noqa: E402

CLAIM = {"source": "manufacturerParametric", "sourceName": "orderable list",
         "verification": "partNamed", "fields": ["manufacturerInfo.orderableCodes"]}


def mos(pn, codes=None, mfr="Texas Instruments", prov=(CLAIM,), reference=None):
    mi = {"name": mfr, "reference": reference or pn,
          "datasheetUrl": "https://example.com/datasheet/%s.pdf" % pn,
          "datasheetInfo": {"part": {"partNumber": pn}, "electrical": {}}}
    if codes is not None:
        mi["orderableCodes"] = [c if isinstance(c, dict) else {"code": c} for c in codes]
    if prov is not None:
        mi["datasheetInfo"]["provenance"] = [dict(p) for p in prov]
    return {"semiconductor": {"mosfet": {"manufacturerInfo": mi}}}


def rules(refusals):
    return sorted(str(r.rule) for r in refusals)


def offer(rec, known=None):
    return IngestGate("mosfets.ndjson", validate=False, known=known).offer(rec)


@pytest.fixture
def known(tmp_path):
    live = tmp_path / "mosfets.ndjson"
    live.write_text("".join(json.dumps(r) + "\n" for r in (
        mos("UCC21520", ["UCC21520DWR", "UCC21520ADW"]),
        mos("LM324-N"),
        mos("IRF530N", mfr="Infineon"),
    )))
    return KnownSpellings().add_file(live, "live")


# -- per row --------------------------------------------------------------------------

def test_sourced_distinct_codes_pass():
    assert offer(mos("TPS7A47", ["TPS7A4701RGWR", "TPS7A4701RGWT"])) == []


def test_row_without_codes_is_untouched():
    assert offer(mos("TPS7A47", prov=None)) == []


def test_code_equal_to_own_identity_is_refused():
    assert rules(offer(mos("TPS7A47", ["tps7a47", "TPS7A4701RGWR"]))) == [CodeRule.SELF]
    # the reference counts as the row's identity too, not only partNumber
    assert rules(offer(mos("TPS7A47", ["TPS7A47-Q1"], reference="TPS7A47-Q1"))) == [CodeRule.SELF]


def test_hyphen_twin_of_own_identity_is_not_self():
    # TI: LM324N is the PDIP code of LM324, while LM324-N is another device. Only an exact
    # spelling is "the same"; a hyphen can be identity.
    assert offer(mos("LM324-N", ["LM324N"])) == []


def test_repeated_code_is_refused():
    assert rules(offer(mos("TPS7A47", ["TPS7A4701RGWR", "tps7a4701rgwr"]))) == [CodeRule.REPEATED]


def test_unsourced_codes_are_refused():
    assert rules(offer(mos("TPS7A47", ["TPS7A4701RGWR"], prov=None))) == [CodeRule.UNSOURCED]
    other = dict(CLAIM, fields=["electrical.onResistance"])
    assert rules(offer(mos("TPS7A47", ["TPS7A4701RGWR"], prov=(other,)))) == [CodeRule.UNSOURCED]


def test_claim_may_sit_on_manufacturerInfo_provenance_or_name_a_sub_path():
    rec = mos("TPS7A47", ["TPS7A4701RGWR"], prov=None)
    rec["semiconductor"]["mosfet"]["manufacturerInfo"]["provenance"] = [dict(CLAIM)]
    assert offer(rec) == []
    sub = dict(CLAIM, fields=["manufacturerInfo.orderableCodes[0].code"])
    assert offer(mos("TPS7A47", ["TPS7A4701RGWR"], prov=(sub,))) == []


@pytest.mark.parametrize("codes", ["TPS7A4701RGWR", [{"packing": "tube"}], [{"code": " "}], [42]])
def test_malformed_codes_are_refused(codes):
    rec = mos("TPS7A47", [])
    rec["semiconductor"]["mosfet"]["manufacturerInfo"]["orderableCodes"] = codes
    assert CodeRule.MALFORMED in rules(offer(rec))


# -- against the known catalogue ------------------------------------------------------

def test_index_holds_live_codes(known):
    assert [o for _, o, _ in known.code_owners("ucc21520dwr", "TI")] == ["UCC21520"]
    assert known.code_owners("UCC21520DWR", "Infineon") == []
    assert known.verdict("UCC21520-DWR", "Texas Instruments")[0] == "twin"


def test_candidate_that_is_a_live_code_is_a_variant(known):
    assert rules(offer(mos("UCC21520DWR"), known)) == [CodeRule.VARIANT]


def test_code_equal_to_a_live_identity_is_refused(known):
    assert rules(offer(mos("UCC21521", ["UCC21520"]), known)) == [CodeRule.KNOWN]


def test_code_equal_to_another_live_code_is_refused(known):
    assert rules(offer(mos("UCC21521", ["UCC21520ADW"]), known)) == [CodeRule.KNOWN]


def test_code_that_twins_a_live_identity_or_code_is_refused(known):
    assert rules(offer(mos("LM324", ["LM324N"]), known)) == [CodeRule.TWIN]          # live LM324-N
    assert rules(offer(mos("UCC21521", ["UCC21520-ADW"]), known)) == [CodeRule.TWIN]


def test_same_code_from_another_maker_is_a_second_source(known):
    assert offer(mos("XYZ1", ["UCC21520DWR"], mfr="Infineon"), known) == []
    assert offer(mos("UCC21520DWR", mfr="Infineon"), known) == []


def test_unrelated_candidate_with_codes_passes(known):
    assert offer(mos("UCC21530", ["UCC21530DWKR"]), known) == []


def test_malformed_live_codes_stop_the_index(tmp_path):
    rec = mos("UCC21520", [])
    rec["semiconductor"]["mosfet"]["manufacturerInfo"]["orderableCodes"] = [{"package": "SOIC"}]
    live = tmp_path / "mosfets.ndjson"
    live.write_text(json.dumps(rec) + "\n")
    with pytest.raises(ValueError):
        KnownSpellings().add_file(live, "live")


def test_explicit_identity_fields_still_exclude_codes(tmp_path):
    live = tmp_path / "mosfets.ndjson"
    live.write_text(json.dumps(mos("UCC21520", ["UCC21520DWR"])) + "\n")
    ks = KnownSpellings().add_file(live, "live", fields=("partNumber", "reference"))
    assert ks.verdict("UCC21520DWR", "Texas Instruments") is None


# -- within one batch -----------------------------------------------------------------

def batch(*recs):
    g = IngestGate("mosfets.ndjson", validate=False)
    per_row = [r for rec in recs for r in g.offer(rec)]
    assert per_row == []
    return rules(g.batch_refusals())


def test_batch_two_rows_listing_one_code():
    assert batch(mos("UCC21520", ["UCC21520DWR"]), mos("UCC21521", ["UCC21520DWR"])) == [CodeRule.KNOWN]


def test_batch_row_that_is_an_earlier_rows_code():
    assert batch(mos("UCC21520", ["UCC21520DWR"]), mos("UCC21520DWR")) == [CodeRule.VARIANT]


def test_batch_code_that_is_an_earlier_rows_identity():
    assert batch(mos("UCC21520"), mos("UCC21521", ["UCC21520"])) == [CodeRule.KNOWN]


def test_batch_distinct_codes_and_other_makers_pass():
    assert batch(mos("UCC21520", ["UCC21520DWR"]), mos("UCC21521", ["UCC21521DWR"]),
                 mos("XYZ1", ["UCC21520DWR"], mfr="Infineon")) == []
