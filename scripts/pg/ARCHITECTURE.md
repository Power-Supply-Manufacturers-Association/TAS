# TAS working store on PostgreSQL + DuckDB: proposal (2026-12-29)

Alf 2026-12-29: "PostgreSQL + DuckDB", on the local Ubuntu server (PostgreSQL 16, port 5432), database `psma`, schema `tas`.
Status: PROPOSAL. Nothing in the live pipeline uses it yet.

## Today vs proposed
- Today: each catalogue is one NDJSON file. Every batch, dry run and check rewrites or scans the whole file (5–6.6 GB) under one lock.
- Proposed: PostgreSQL holds the live records, one row per part, with the full PEAS document in `doc jsonb`.
  - A batch is one transaction.
  - A dry run is the same transaction, rolled back.
  - Checks run on the changed rows.
  - NDJSON becomes a deterministic EXPORT: git commits, Kelvin shards, test_data.py, contributors and Heaviside keep reading files exactly as now.

## Data flow
  vendor sheets → unit agents → READY manifest (unchanged format)
      → tas_store.apply(manifest, dry_run)   [Python library, one transaction]
           per changed row: ingest gate + JSON Schema + Blade Runner (same code as today)
           writes part, part_history, batch rows; commit only if 0 refused, 0 unmatched
      → nightly / before commit: tas_store.export()  → data/*.ndjson (sorted by export_order, canonical JSON)
           → round-trip check: re-import the export and compare doc_sha256 for every row
           → git commit (LFS) / Kelvin build-kelvin-shards.sh, as today
  DuckDB: read-only analysis over the export files or over Postgres (postgres_scanner):
           KPIs, coverage-gap surveys, "curves per maker", in seconds, never writing.

## Schema `tas` (staging/pg/001_tas_store.sql)
- `part` is one logical table PARTITIONED BY LIST (catalogue). Each family is its own physical table (`part_magnetics`, `part_capacitors`, ...) with its own indexes and size, so a batch on one family never touches another's pages. Apply, ingest, export and the checks stay one family-agnostic code path. Typed per-family views (e.g. `tas.magnetics`) expose the fields people filter on; the values stay in doc.
  - Columns: catalogue, manufacturer, part_number EXACT, doc jsonb, doc_sha256, export_order, created/updated batch.
  - Unique key: (catalogue, manufacturer, part_number).
  - Indexes: maker, part number, and a GIN index on doc.
- `quarantine`: same document plus the source catalogue and reason; the single quarantine file stays as one export.
- `denylist`: the fabricated-parts denylist; ingest refuses these.
- `batch`: replaces w25_READY.log and w26_applied.txt. Fields: unit, file, kind, ops, status (built / dry_run_clean / applied / held / failed), dry-run counts and result.
- `part_history`: every op (part, batch, op, path, old, new, time), so any batch can be reverted exactly.
- `provenance`: a VIEW that unpacks provenance entries from doc; provenance stays inside the record, as the schemas define it.
- No JSON Schema changes. The records are byte-for-byte the same documents.

## What changes in the tooling
Live pipeline, moved first, behind one small library `tas_store`:
- staging/cleanup/apply_fixes.py
- staging/vendor_pull/ingest.py
- check_candidates.py: the duplicate lookup becomes an indexed query
- post_write_check.py
- the loader lanes
- db_metrics (via DuckDB)

The ~540 historical one-off scripts that read data/*.ndjson keep working on the exported files. They are not ported.

## Rollout, one catalogue at a time, each step reversible
1. Create the database. Load magnetics from data/magnetics.ndjson; export it and prove the export equals the original file byte-for-byte.
2. Shadow run: for one day, apply magnetics batches to both the file and Postgres, and compare the exports after every batch.
3. Switch magnetics: lanes write Postgres; data/magnetics.ndjson is exported, never hand-written.
4. Repeat for capacitors, resistors, connectors (the big four), then the small catalogues.
5. Retire w25_READY.log / w26_applied.txt into `batch`, keeping the files as an exported log.

## Expected effect (to be measured in the pilot, not assumed)
- Applying a 15,000-op batch: today one 5 GB rewrite (≈10–15 min under load); proposed, row updates in one transaction (seconds).
- Dry run: today a full 5 GB temp copy; proposed, a rolled-back transaction.
- Post-write check: changed rows only.
- Several lanes can write the same catalogue at once: row locks instead of one file lock.
- Export cost: once per commit or night, not per batch.

## Risks
- The export must be exact (key order, number formatting), or every commit rewrites every line. Step 1 proves this.
- The Postgres data directory needs disk: about 1.5–2× the NDJSON size with indexes (≈20–25 GB for all catalogues). Disk is checked before each step.
- Backups: a nightly pg_dump of schema tas, plus the NDJSON export already in git.
- Prod is untouched. This is the local server only; nothing goes to the coredatax EC2 host.
