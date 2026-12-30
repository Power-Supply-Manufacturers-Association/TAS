-- PSMA working store, schema "tas" (proposal, Alf 2026-12-29: "PostgreSQL + DuckDB", local Ubuntu server).
-- The NDJSON files in TAS/data stay the PUBLISHED format: a deterministic export of this store is what git
-- commits and Kelvin consume. This store only replaces the whole-file rewrites of the working loop.
-- Every record keeps its full PEAS-wrapped document unchanged (doc); nothing here re-models the JSON Schemas.

CREATE SCHEMA IF NOT EXISTS tas;
SET search_path = tas;

-- One row per live orderable part: exactly one line of data/<catalogue>.ndjson.
-- ONE logical table, PARTITIONED BY FAMILY (catalogue): each family is its own physical table
-- (tas.part_magnetics, tas.part_capacitors, ...) with its own indexes, size and vacuum, so a magnetics batch never
-- touches capacitor pages, while all code paths (apply, ingest, export, checks) stay one and family-agnostic.
-- Family-specific shapes live inside doc, as the JSON Schemas define them; typed per-family VIEWS (below) expose the
-- handful of fields people filter on.
CREATE TABLE part (
    id               bigint GENERATED ALWAYS AS IDENTITY,
    catalogue        text        NOT NULL,                 -- 'magnetics', 'capacitors', ... (the NDJSON file stem)
    manufacturer     text        NOT NULL,                 -- manufacturerInfo.name as stored
    part_number      text        NOT NULL,                 -- manufacturerInfo.reference, EXACT (hyphens are identity)
    raw              text        NOT NULL,                 -- the EXACT NDJSON line (no newline): the export source of truth
    doc              jsonb       NOT NULL,                 -- the same record as jsonb, for queries/indexes (derived from raw;
                                                           -- jsonb reorders keys and normalises numbers, so never export it)
    doc_sha256       bytea       NOT NULL,                 -- sha256(raw); detects drift
    export_order     bigint      NOT NULL,                 -- original line position, keeps the export stable
    created_batch    bigint,
    updated_batch    bigint,
    updated_at       timestamptz NOT NULL DEFAULT now(),
    PRIMARY KEY (catalogue, id),
    UNIQUE (catalogue, manufacturer, part_number)
) PARTITION BY LIST (catalogue);
CREATE INDEX part_cat_mfr     ON part (catalogue, manufacturer);
CREATE INDEX part_pn          ON part (part_number);
CREATE INDEX part_doc_gin     ON part USING gin (doc jsonb_path_ops);   -- containment queries (@>)

-- One partition per TAS catalogue (the active list in TAS/CLAUDE.md); a new catalogue = one more line.
DO $$
DECLARE c text;
BEGIN
  FOREACH c IN ARRAY ARRAY['mosfets','diodes','igbts','bjts','modules','rf_transistors','thyristors','capacitors',
      'resistors','varistors','thermistors','potentiometers','magnetics','controllers','analog_ics','connectors',
      'connector_accessories','relays','switches','timing_devices','filters','rf_filters','protection','leds',
      'optocouplers','circuits','converters','reference_designs'] LOOP
    EXECUTE format('CREATE TABLE part_%s PARTITION OF part FOR VALUES IN (%L)', c, c);
  END LOOP;
END $$;

-- Quarantine keeps the single-file semantics of data/quarantine.ndjson: a reason, the catalogue it came from.
CREATE TABLE quarantine (
    id               bigserial PRIMARY KEY,
    source_catalogue text        NOT NULL,
    manufacturer     text,
    part_number      text,
    raw              text        NOT NULL,                 -- exact line of data/quarantine.ndjson
    doc              jsonb       NOT NULL,                 -- includes quarantineReason / _quarantineSource as today
    batch_id         bigint,
    moved_at         timestamptz NOT NULL DEFAULT now(),
    export_order     bigint      NOT NULL
);
CREATE INDEX quarantine_pn ON quarantine (part_number);

-- Fabricated parts never come back (data/fabricated_denylist.ndjson).
CREATE TABLE denylist (
    id           bigserial PRIMARY KEY,
    catalogue    text,
    manufacturer text,
    part_number  text NOT NULL,
    raw          text  NOT NULL,                           -- exact line of data/fabricated_denylist.ndjson
    entry        jsonb NOT NULL,
    added_batch  bigint,
    added_at     timestamptz NOT NULL DEFAULT now(),
    export_order bigint NOT NULL
);
CREATE INDEX denylist_pn ON denylist (part_number);

-- A batch = one READY manifest (fixes) or one READY rows file (ingest). Replaces w25_READY.log / w26_applied.txt.
CREATE TABLE batch (
    id           bigserial PRIMARY KEY,
    unit         text        NOT NULL,                     -- e.g. 'w29c_pulse_mag'
    file         text        NOT NULL UNIQUE,              -- staging/vendor_pull/<unit>/READYn.<cat>.fixes.jsonl
    catalogue    text        NOT NULL,
    kind         text        NOT NULL CHECK (kind IN ('fixes', 'ingest')),
    note         text,                                     -- the READY line's description
    ops          integer,
    status       text        NOT NULL CHECK (status IN ('built', 'dry_run_clean', 'dry_run_refused', 'held', 'applied', 'failed')),
    dry_run      jsonb,                                    -- {"applied": N, "refused": 0, "unmatched": 0, ...}
    result       jsonb,
    logged_at    timestamptz,
    applied_at   timestamptz
);

-- Every change, reversible: which batch set which path on which part, and what was there before.
CREATE TABLE part_history (
    id          bigserial PRIMARY KEY,
    catalogue   text        NOT NULL,
    part_id     bigint      NOT NULL,
    batch_id    bigint      REFERENCES batch(id),
    op          text        NOT NULL,                      -- set / unset / delete / quarantine / insert
    path        text,                                      -- dotted path as in the manifest
    old         jsonb,
    new         jsonb,
    at          timestamptz NOT NULL DEFAULT now()
);
CREATE INDEX part_history_part  ON part_history (catalogue, part_id);
CREATE INDEX part_history_batch ON part_history (batch_id);

-- Read-only convenience view: one row per provenance entry (provenance stays inside doc, as the schemas define it).
CREATE VIEW provenance AS
SELECT p.id AS part_id, p.catalogue, p.manufacturer, p.part_number,
       e.ord AS entry_no, e.value->>'source' AS source, e.value->>'sourceUrl' AS source_url,
       e.value->>'verification' AS verification, e.value->>'verificationMethod' AS note,
       e.value->'fields' AS fields, e.value->>'verificationDate' AS verification_date
FROM part p
CROSS JOIN LATERAL jsonb_path_query(p.doc, 'strict $.**.provenance ? (@.type() == "array")') AS pv(arr)  -- any family's nesting depth
CROSS JOIN LATERAL jsonb_array_elements(pv.arr) WITH ORDINALITY AS e(value, ord);

-- Typed per-family view (example; one per family, added as needed). Values stay in doc; the view only extracts.
CREATE VIEW magnetics AS
SELECT p.id, p.manufacturer, p.part_number,
       (p.doc #>> '{magnetic,manufacturerInfo,datasheetInfo,electrical,0,inductance,nominal}')::double precision AS inductance_h,
       p.doc #> '{magnetic,manufacturerInfo,datasheetInfo,electrical,0,saturationCurrents}'   AS saturation_currents,
       p.doc #> '{magnetic,manufacturerInfo,datasheetInfo,electrical,0,inductancePoints}' IS NOT NULL AS has_l_vs_i_curve,
       p.doc
FROM part p WHERE p.catalogue = 'magnetics';

-- 2026-12-29: the identity apply_fixes.py matches on (normalised pn + lower-case manufacturer), so tas_store_apply can find rows by index.
ALTER TABLE tas.part ADD COLUMN IF NOT EXISTS match_key text;
CREATE INDEX IF NOT EXISTS part_match_key ON tas.part (catalogue, match_key);

-- 2026-12-29: last export per catalogue. export_live.py refuses to overwrite a file whose sha256 is not the last export's
-- (someone wrote the file outside the database).
CREATE TABLE IF NOT EXISTS tas.export_state (catalogue text PRIMARY KEY, file_sha256 text NOT NULL, rows bigint NOT NULL,
                                             exported_at timestamptz NOT NULL DEFAULT now());
CREATE TABLE IF NOT EXISTS tas.part_thermal_management PARTITION OF tas.part FOR VALUES IN ('thermal_management');

-- 2026-12-29: SiTime timing devices share a generic partNumber across distinct references (SiT3921-V1/-V2), so the
-- identity key is (catalogue, manufacturer, part_number, reference). reference = manufacturerInfo.reference or ''.
ALTER TABLE tas.part ADD COLUMN IF NOT EXISTS reference text NOT NULL DEFAULT '';
ALTER TABLE tas.part DROP CONSTRAINT IF EXISTS part_catalogue_manufacturer_part_number_key;
ALTER TABLE tas.part ADD CONSTRAINT part_identity_key UNIQUE (catalogue, manufacturer, part_number, reference);
