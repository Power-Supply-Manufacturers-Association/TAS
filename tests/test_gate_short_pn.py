"""Alf 2027-01-02 (ruling 393): a part number shorter than MIN_TEXT_MATCH_LEN
normalised characters is named by a stored document only when the text prints it
exactly as recorded, as a delimited token."""
import sys
import tempfile
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import ingest_gate as g  # noqa: E402

# A URL that does not spell the part, as on the Amphenol CL-60 sheet.
URL = "https://example.org/hubfs/AS-920-NTC-Inrush.pdf"


def _kind(text, pn="CL-60", url=URL):
    with tempfile.TemporaryDirectory() as d:
        store = g.DocEvidenceStore(d)
        store.register(url, text, "2027-01-02", "test")
        prev = g.set_evidence_store(store)
        try:
            return g.classify_citation(url, pn, None)
        finally:
            g.set_evidence_store(prev)


@pytest.mark.parametrize("text", [
    "CL-60     10     5     18\n",
    "Part number: CL-60",
    "the (CL-60) limiter",
    "CL-50, CL-60, CL-70",
    "| CL-60 |",
    "We recommend the CL-60.",
])
def test_exact_delimited_token_names_the_part(text):
    assert _kind(text) == "DOCUMENT_NAMES_PART"


@pytest.mark.parametrize("text", [
    "CL-601  10\n",
    "CL-600  10\n",
    "CL-60A  10\n",
    "ACL-60  10\n",
    "SCL-60  10\n",
    "CL-60-1 10\n",
    "XX-CL-60 10\n",
    "CL-60/A 10\n",
    "CL-60*  10\n",
    "CL-60.5 10\n",
    "CL60    10\n",
    "CL 60   10\n",
    "CL--60  10\n",
    "cl-60   10\n",
    "CL-\n60 10\n",
    "CL-70 only\n",
])
def test_anything_else_does_not_name_it(text):
    assert _kind(text) == "LANDING"


def test_unhyphenated_record_does_not_match_hyphenated_text():
    assert _kind("CL-60  10\n", pn="CL60") == "LANDING"


def test_search_url_never_counts():
    url = "https://example.org/search?q=NTC"
    assert _kind("CL-60  10\n", url=url) == "SEARCH"


def test_long_identity_keeps_the_normalised_match():
    assert _kind("CM150EXS-24S rated\n", pn="CM150EXS24S") == "DOCUMENT_NAMES_PART"


def test_register_check_uses_the_same_test():
    assert g.text_names_identity("CL-60 10", "CL-60")
    assert not g.text_names_identity("CL60 10", "CL-60")


# Alf 2027-01-02 (ruling 396): a short part number must contain a letter.
def _mag_body(pn):
    return {"manufacturerInfo": {"name": "Amphenol",
                                 "datasheetInfo": {"part": {"partNumber": pn}}}}


@pytest.mark.parametrize("pn", ["100", "1", "2-4", "12 34", "0603", "---"])
def test_all_digit_short_identity_is_refused_with_its_own_rule(pn):
    rules = [r.rule for r in g.check_identity(_mag_body(pn))]
    assert rules == [g.IdentityRule.ALL_DIGIT_SHORT]


@pytest.mark.parametrize("pn", ["CL-60", "A100", "10A", "12345", "1-2-3-4-5", "2N7002"])
def test_short_with_a_letter_or_five_characters_passes(pn):
    assert g.check_identity(_mag_body(pn)) == []


def test_reference_identity_is_checked_too():
    body = {"manufacturerInfo": {"name": "X", "reference": "470"}}
    assert [r.rule for r in g.check_identity(body)] == [g.IdentityRule.ALL_DIGIT_SHORT]
