#!/usr/bin/env python3
"""Export a database-owned catalogue to TAS/data/<catalogue>.ndjson (Alf 2026-12-29: nightly at 04:00, or on request).
Usage: export_live.py <catalogue> [--init]
- Takes the catalogue's file lock exclusively.
- GUARD: the current file's sha256 must equal the last export's (tas.export_state). Otherwise someone wrote the file
  outside the database; the export STOPS and changes nothing (exit 1). --init records the current file as the baseline,
  and only after proving the database export equals it byte for byte.
- Writes to <file>.dbexport, fsyncs, hardlinks the old file into .backups/, os.replace, records the new sha256.
Exit 0 written (or unchanged), 1 refused, 2 could not run."""
import fcntl, hashlib, os, sys, time
import psycopg2
TAS = '/home/alf/PSMA/TAS'
cat = sys.argv[1]; init = '--init' in sys.argv
live = f'{TAS}/data/{cat}.ndjson'; tmp = live + '.dbexport'

def sha(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for c in iter(lambda: f.read(1 << 24), b''): h.update(c)
    return h.hexdigest()

con = psycopg2.connect(dbname='psma'); cur = con.cursor()
with open(live + '.lock', 'w') as lk:
    fcntl.flock(lk, fcntl.LOCK_EX)
    t0 = time.time(); cur_sha = sha(live)
    cur.execute('SELECT file_sha256 FROM tas.export_state WHERE catalogue = %s', (cat,)); r = cur.fetchone()
    if not init and (r is None or r[0] != cur_sha):
        print(f'REFUSED: {live} was changed outside the database since the last export (sha {cur_sha[:12]} vs {(r or ["none"])[0][:12]}). Nothing written.')
        sys.exit(1)
    rd = con.cursor(name='e'); rd.itersize = 20000
    rd.execute('SELECT raw FROM tas.part WHERE catalogue = %s ORDER BY export_order', (cat,))
    h = hashlib.sha256(); n = 0
    with open(tmp, 'wb') as o:
        for (raw,) in rd:
            b = raw.encode('utf-8') + b'\n'; o.write(b); h.update(b); n += 1
        o.flush(); os.fsync(o.fileno())
    rd.close(); new_sha = h.hexdigest()
    if init:
        if new_sha != cur_sha:
            os.remove(tmp); print(f'REFUSED --init: database export differs from {live}'); sys.exit(1)
        os.remove(tmp)
    elif new_sha == cur_sha:
        os.remove(tmp); print(f'{cat}: unchanged ({n} rows)')
    else:
        os.makedirs(f'{TAS}/.backups', exist_ok=True)
        os.link(live, f'{TAS}/.backups/{cat}.ndjson.{time.strftime("%Y%m%dT%H%M%S")}.preexport')
        os.replace(tmp, live)
    cur.execute('INSERT INTO tas.export_state (catalogue, file_sha256, rows) VALUES (%s,%s,%s) ON CONFLICT (catalogue) '
                'DO UPDATE SET file_sha256 = EXCLUDED.file_sha256, rows = EXCLUDED.rows, exported_at = now()', (cat, new_sha, n))
    con.commit()
print(f'{cat}: exported {n} rows, sha {new_sha[:12]}, {time.time() - t0:.0f}s')
