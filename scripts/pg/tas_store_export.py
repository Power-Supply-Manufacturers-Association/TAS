#!/usr/bin/env python3
"""Export one catalogue from psma.tas.part to NDJSON, byte-exact (raw ordered by export_order, '\\n' after each).
Usage: tas_store_export.py <catalogue> <out.ndjson> [--compare]
--compare: also sha256 the export against TAS/data/<catalogue>.ndjson and the per-row doc_sha256, and report the
first differing line. Exit 0 identical/ok, 1 differs, 2 could not run."""
import hashlib, sys, time
import psycopg2
cat, out = sys.argv[1], sys.argv[2]; cmp_ = '--compare' in sys.argv
t0 = time.time(); con = psycopg2.connect(dbname='psma')
cur = con.cursor(name='exp'); cur.itersize = 20000
cur.execute('SELECT raw, doc_sha256 FROM tas.part WHERE catalogue = %s ORDER BY export_order', (cat,))
h = hashlib.sha256(); n = bad = 0
with open(out, 'wb') as o:
    for raw, sha in cur:
        b = raw.encode('utf-8')
        if hashlib.sha256(b).digest() != bytes(sha): bad += 1
        o.write(b + b'\n'); h.update(b + b'\n'); n += 1
print(f'exported {n} rows in {time.time() - t0:.0f}s; row-hash mismatches: {bad}')
rc = 1 if bad else 0
if cmp_:
    src = f'/home/alf/PSMA/TAS/data/{cat}.ndjson'; g = hashlib.sha256()
    with open(src, 'rb') as fh:
        for chunk in iter(lambda: fh.read(1 << 24), b''): g.update(chunk)
    same = g.hexdigest() == h.hexdigest()
    print(f'export sha256 {h.hexdigest()}\nlive   sha256 {g.hexdigest()}\nIDENTICAL: {same}')
    if not same:
        rc = 1
        with open(src, 'rb') as a, open(out, 'rb') as b:
            for i, (x, y) in enumerate(zip(a, b), 1):
                if x != y: print(f'first difference at line {i}'); break
sys.exit(rc)
