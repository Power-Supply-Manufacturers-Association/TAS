#!/usr/bin/env python3
"""Apply a READY fix manifest to psma.tas in ONE transaction (dry run = the same transaction rolled back).
Usage: tas_store_apply.py <catalogue.ndjson> <manifest.jsonl> [--dry-run]
Same semantics as staging/cleanup/apply_fixes.py, reusing ITS functions (key, apply, impossible, IngestGate), so the
two cannot drift: rows matched by normalised identity + manufacturer, the exact-spelling rule for keys with several
spellings, a set/unset refused when the record gains an ingest-gate or Blade Runner IMPOSSIBLE finding it did not
have, quarantine/delete remove the row, unchanged rows keep their exact line, changed rows are re-serialised in the
line's own style. Every change is logged in tas.part_history (old/new raw), the batch in tas.batch.
Prints the same JSON summary as apply_fixes.py."""
import collections, fcntl, hashlib, json, os, shutil, sys, time
import psycopg2, psycopg2.extras
TAS = '/home/alf/PSMA/TAS'
sys.path.insert(0, f'{TAS}/staging/cleanup')
import apply_fixes as A  # noqa: E402  (its main() is behind __name__ guard)
from ingest_gate import IngestGate, CATALOGUES, unwrap, identity_of  # noqa: E402


def match_key(body):
    k = A.key(identity_of(body), (body or {}).get('manufacturerInfo', {}).get('name'))
    return k[0] + '\x1f' + k[1]


def main():
    cat, ff = sys.argv[1], sys.argv[2]; dry = '--dry-run' in sys.argv
    stem = cat[:-len('.ndjson')]; disc = CATALOGUES[cat].disc
    fixes = collections.defaultdict(list)
    for l in open(ff):
        if l.strip():
            f = json.loads(l)
            if f.get('catalogue', cat) == cat:
                k = A.key(f['pn'], f['mfr']); fixes[k[0] + '\x1f' + k[1]].append(f)
    t0 = time.time()
    con = psycopg2.connect(dbname='psma'); cur = con.cursor()
    rel = os.path.relpath(os.path.abspath(ff), TAS)
    unit = rel.split('/')[-2] if '/' in rel else ''
    cur.execute("INSERT INTO tas.batch (unit, file, catalogue, kind, ops, status, logged_at) VALUES (%s,%s,%s,'fixes',%s,'built',now()) "
                "ON CONFLICT (file) DO UPDATE SET ops = EXCLUDED.ops RETURNING id", (unit, rel, stem, sum(map(len, fixes.values()))))
    bid = cur.fetchone()[0]; con.commit()   # the batch row survives a dry-run rollback
    cur.execute('SELECT id, raw, export_order FROM tas.part WHERE catalogue = %s AND match_key = ANY(%s) ORDER BY export_order FOR UPDATE',
                (stem, list(fixes)))
    rows = cur.fetchall()
    spellings = collections.defaultdict(set); parsed = []
    for pid, raw, eo in rows:
        rec = json.loads(raw); body = unwrap(rec, disc); k = match_key(body)
        spellings[k].add((identity_of(body) or '').strip().upper()); parsed.append((pid, raw, eo, rec, body, k))
    gate = IngestGate(cat); st = collections.Counter(); used = set(); removed = 0; hist = []; qrows = []
    for pid, line, eo, rec, body, k in parsed:
        fs = fixes.get(k)
        if fs and len(spellings[k]) > 1:
            exact = (identity_of(body) or '').strip().upper()
            fs = [f for f in fs if f['pn'].strip().upper() == exact]
            for f in fixes[k]:
                if f['pn'].strip().upper() not in spellings[k] and (f['pn'], 'ambiguous') not in used:
                    used.add((f['pn'], 'ambiguous')); st['refused_ambiguous_key'] += 1
        if not fs: continue
        before = json.dumps(rec, sort_keys=True)
        pre = {str(x) for x in gate.offer(json.loads(line))} | A.impossible(json.loads(line))
        gone = None
        for f in fs:
            kk = A.key(f['pn'], f['mfr']); used.add(kk[0] + '\x1f' + kk[1])
            r = A.apply(rec, body, f)
            if r in ('quarantine', 'delete'):
                gone = (r, f); break
            st[r or ('applied_' + f['op'])] += 1
        if gone:
            r, f = gone; removed += 1; st[r] += 1
            cur.execute('DELETE FROM tas.part WHERE catalogue = %s AND id = %s', (stem, pid))
            if r == 'quarantine':
                q = json.loads(line); q['quarantineReason'] = f['reason']; q['_quarantineSource'] = [stem]
                qraw = json.dumps(q, ensure_ascii=False)
                qrows.append(qraw + '\n')   # data/quarantine.ndjson stays file-owned until it migrates too
            hist.append((stem, pid, bid, r, None, json.dumps(line), None))
            continue
        if json.dumps(rec, sort_keys=True) == before: continue
        new = [x for x in [str(y) for y in gate.offer(rec)] + sorted(A.impossible(rec)) if x not in pre]
        if new:
            st['refused_by_gate'] += 1; continue
        compact = '":' in line and '": ' not in line
        out = json.dumps(rec, ensure_ascii=False, separators=(',', ':') if compact else (', ', ': '))
        cur.execute('UPDATE tas.part SET raw = %s, doc = %s::jsonb, doc_sha256 = %s, updated_batch = %s, updated_at = now(), '
                    'part_number = %s, reference = %s, match_key = %s WHERE catalogue = %s AND id = %s',
                    (out, out, hashlib.sha256(out.encode()).digest(), bid, identity_of(body), (body.get('manufacturerInfo') or {}).get('reference') or '', match_key(body), stem, pid))
        hist.append((stem, pid, bid, 'update', None, json.dumps(line), json.dumps(out)))
        st['rows_changed'] += 1
    st['unmatched_rows'] = len(set(fixes) - used)
    psycopg2.extras.execute_values(cur, 'INSERT INTO tas.part_history (catalogue, part_id, batch_id, op, path, old, new) VALUES %s', hist)
    summ = {'catalogue': cat, 'dry_run': dry, 'removed': removed, **st}
    clean = st.get('refused_by_gate', 0) == 0 and st.get('refused_ambiguous_key', 0) == 0 and st['unmatched_rows'] == 0
    if dry:
        con.rollback()
        cur.execute("UPDATE tas.batch SET status = %s, dry_run = %s WHERE file = %s",
                    ('dry_run_clean' if clean else 'dry_run_refused', json.dumps(summ), rel))
    else:
        cur.execute("UPDATE tas.batch SET status = 'applied', result = %s, applied_at = now() WHERE id = %s", (json.dumps(summ), bid))
        if qrows:   # same append discipline as apply_fixes.py: lock, backup, trailing-newline check, fsync
            qfile = f'{TAS}/data/quarantine.ndjson'
            with open(qfile + '.lock', 'w') as ql:
                fcntl.flock(ql, fcntl.LOCK_EX)
                os.makedirs(f'{TAS}/.backups', exist_ok=True)
                shutil.copy2(qfile, f'{TAS}/.backups/quarantine.ndjson.{time.strftime("%Y%m%dT%H%M%S")}.{time.time_ns() % 10**9:09d}')
                with open(qfile, 'rb+') as q:
                    q.seek(0, 2)
                    if q.tell():
                        q.seek(-1, 2)
                        if q.read(1) != b'\n': con.rollback(); sys.exit('quarantine lacks trailing newline')
                    q.write(''.join(qrows).encode()); q.flush(); os.fsync(q.fileno())
    con.commit()
    print(json.dumps(summ), f'({time.time() - t0:.1f}s)', file=sys.stderr)
    print(json.dumps(summ))


if __name__ == '__main__':
    main()
