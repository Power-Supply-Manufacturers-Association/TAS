#!/usr/bin/env python3
"""Load one TAS catalogue NDJSON into psma.tas.part (main session 2026-12-29, Alf: "implement the postgres DB").
Usage: tas_store_load.py <catalogue>     e.g. magnetics  (reads TAS/data/<catalogue>.ndjson, read-only)
- Takes the catalogue's shared flock (<file>.lock, LOCK_SH... apply_fixes takes LOCK_EX, so a load never sees a half write).
- Replaces the catalogue's partition contents in ONE transaction (TRUNCATE partition + COPY).
- raw = the exact line without its newline; doc = the same text as jsonb; doc_sha256 = sha256(raw).
- A row whose (manufacturer, part_number) repeats inside the file is REPORTED and the load aborts: the
  unique key is the store's identity and must hold before the store can be trusted (no silent dedupe).
Prints: rows loaded, seconds, duplicates. Exit 0 ok, 1 refused, 2 could not run."""
import csv, fcntl, hashlib, io, json, sys, time
from pathlib import Path
import psycopg2
TAS = Path('/home/alf/PSMA/TAS'); sys.path.insert(0, str(TAS / 'scripts'))
from ingest_gate import CATALOGUES, unwrap, identity_of, manufacturer_of  # noqa: E402
sys.path.insert(0, str(TAS / 'staging' / 'cleanup')); import apply_fixes as A  # noqa: E402

def main():
    cat = sys.argv[1]; f = TAS / 'data' / f'{cat}.ndjson'
    entry = CATALOGUES.get(f'{cat}.ndjson') or CATALOGUES.get(cat)
    if entry is None:
        print(f'unknown catalogue {cat}'); sys.exit(2)
    disc = entry.disc if hasattr(entry, 'disc') else entry[0]
    t0 = time.time(); seen = {}; dups = []; n = 0
    con = psycopg2.connect(dbname='psma'); cur = con.cursor()
    with open(str(f) + '.lock', 'w') as lk:
        fcntl.flock(lk, fcntl.LOCK_SH)
        cur.execute(f'TRUNCATE tas.part_{cat}')
        buf = io.StringIO(); w = csv.writer(buf)
        def flush():
            buf.seek(0)
            cur.copy_expert("COPY tas.part (catalogue, manufacturer, part_number, raw, doc, doc_sha256, export_order, match_key, reference) "
                            "FROM STDIN WITH (FORMAT csv)", buf)
            buf.seek(0); buf.truncate()
        with open(f, 'rb') as fh:
            for order, bline in enumerate(fh):
                line = bline.decode('utf-8')
                if line.endswith('\n'): line = line[:-1]
                if not line.strip():
                    print(f'line {order + 1}: empty line (export would differ)'); sys.exit(1)
                rec = json.loads(line)
                body = unwrap(rec, disc)
                pn = identity_of(body); mfr = manufacturer_of(body)
                if not pn:
                    print(f'line {order + 1}: no identity'); sys.exit(1)
                ref = ((body or {}).get('manufacturerInfo') or {}).get('reference') or ''
                k = (mfr, pn, ref)
                if k in seen: dups.append((k, seen[k] + 1, order + 1))
                else: seen[k] = order
                mk = A.key(pn, (body or {}).get('manufacturerInfo', {}).get('name')); mk = mk[0] + '\x1f' + mk[1]
                w.writerow([cat, mfr, pn, line, line, '\\x' + hashlib.sha256(line.encode()).hexdigest(), order, mk, ref])
                n += 1
                if n % 20000 == 0: flush()
        if dups:
            con.rollback()
            print(f'REFUSED: {len(dups)} repeated (manufacturer, part_number, reference) keys in {cat}.ndjson, e.g.:')
            for d in dups[:15]: print('  ', d)
            json.dump(dups, open(f'/home/alf/PSMA/TAS/staging/pg/dups_{cat}.json', 'w'))
            sys.exit(1)
        flush(); con.commit()
    print(f'loaded {n} rows of {cat} in {time.time() - t0:.0f}s')

main()
