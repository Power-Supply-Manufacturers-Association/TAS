#!/usr/bin/env python3
"""Database twin of staging/vendor_pull/ingest.py for database-owned catalogues (Alf 2026-12-29).
Same arguments and the same rules: identity (partNumber, manufacturer); exact duplicates under the lock skipped;
spelling twins refuse the whole ingest unless listed in --allow-twins; a row naming no manufacturer refuses the whole
ingest. The known identities are indexed with ingest_gate.KnownSpellings.add_file over the CURRENT database rows (the
same function ingest.py uses on the live file), so the two cannot disagree. New rows are appended at the end of the
export order, in one transaction, logged in tas.batch / tas.part_history.
    python3 tas_store_ingest.py CATALOGUE.ndjson ACCEPTED.ndjson [OLD=NEW ...] [--allow-twins FILE]"""
import fcntl, hashlib, json, os, sys, tempfile, time
import psycopg2, psycopg2.extras
TAS = '/home/alf/PSMA/TAS'
sys.path.insert(0, f'{TAS}/scripts'); sys.path.insert(0, f'{TAS}/staging/cleanup')
from ingest_gate import KnownSpellings, exact_spelling, twin_reason, manufacturer_key, CATALOGUES, unwrap, identity_of  # noqa: E402
import apply_fixes as A  # noqa: E402

args = sys.argv[1:]; allow_file = None
if '--allow-twins' in args:
    i = args.index('--allow-twins')
    if i + 1 >= len(args): sys.exit('--allow-twins needs a FILE')
    allow_file = args[i + 1]; del args[i:i + 2]
cat, src = args[0], args[1]; stem = cat[:-len('.ndjson')]; disc = CATALOGUES[cat].disc
rename = dict(a.split('=', 1) for a in args[2:])
allowed = set()
if allow_file:
    for l in open(allow_file, encoding='utf-8'):
        l = l.split('#', 1)[0].strip()
        if l: allowed.add(exact_spelling(l))
con = psycopg2.connect(dbname='psma'); cur = con.cursor()
cur.execute('LOCK TABLE tas.part_%s IN SHARE ROW EXCLUSIVE MODE' % stem)   # one ingest per catalogue at a time; applies wait
cur.execute('SELECT count(*), coalesce(max(export_order), -1) FROM tas.part WHERE catalogue = %s', (stem,))
n_old, max_order = cur.fetchone()
with tempfile.NamedTemporaryFile('wb', dir='/tmp/claude-1000/s/359836819734/scratchpad', suffix='.ndjson', delete=True) as t:
    rd = con.cursor(name='k'); rd.itersize = 20000
    rd.execute('SELECT raw FROM tas.part WHERE catalogue = %s', (stem,))
    for (raw,) in rd: t.write(raw.encode() + b'\n')
    rd.close(); t.flush()
    ids = KnownSpellings().add_file(t.name, 'live', fields=('partNumber', 'reference'))
rows, skipped, twins, allowed_used = [], 0, [], set()
for l in open(src):
    r = json.loads(l)
    body = next(iter(r.values()))
    if 'manufacturerInfo' not in body: body = next(iter(body.values()))
    mi = body['manufacturerInfo']
    if mi.get('name') in rename: mi['name'] = rename[mi['name']]
    pn = mi['datasheetInfo'].get('part', {}).get('partNumber') or mi['reference']
    if manufacturer_key(mi.get('name')) is None:
        sys.exit('INGEST REFUSED -- %s names no manufacturer; nothing was written' % pn)
    v = ids.verdict(pn, mi['name'])
    if v and v[0] == 'duplicate': skipped += 1; continue
    if v:
        if exact_spelling(pn) not in allowed:
            twins.append((pn, twin_reason(v[1]))); continue
        allowed_used.add(exact_spelling(pn))
    ids.add(pn, mi['name'], 'earlier row of this file'); rows.append(r)
if twins:
    sys.stderr.write('INGEST REFUSED -- %d spelling twin(s) not in an --allow-twins file; nothing was written:\n' % len(twins))
    for pn, why in twins: sys.stderr.write('  %s: %s\n' % (pn, why))
    sys.exit(2)
rel = os.path.relpath(os.path.abspath(src), TAS); unit = rel.split('/')[-2] if '/' in rel else ''
cur.execute("INSERT INTO tas.batch (unit, file, catalogue, kind, ops, status, logged_at) VALUES (%s,%s,%s,'ingest',%s,'built',now()) "
            "ON CONFLICT (file) DO UPDATE SET ops = EXCLUDED.ops RETURNING id", (unit, rel, stem, len(rows)))
bid = cur.fetchone()[0]
vals = []
for j, r in enumerate(rows, 1):
    raw = json.dumps(r, ensure_ascii=False); b = unwrap(r, disc)
    mk = A.key(identity_of(b), (b or {}).get('manufacturerInfo', {}).get('name'))
    vals.append((stem, (b.get('manufacturerInfo') or {}).get('name'), identity_of(b), raw, raw,
                 hashlib.sha256(raw.encode()).digest(), max_order + j, bid, bid, mk[0] + '\x1f' + mk[1], (b.get('manufacturerInfo') or {}).get('reference') or ''))
psycopg2.extras.execute_values(cur, 'INSERT INTO tas.part (catalogue, manufacturer, part_number, raw, doc, doc_sha256, export_order, '
                               'created_batch, updated_batch, match_key, reference) VALUES %s', vals,
                               template='(%s,%s,%s,%s,%s::jsonb,%s,%s,%s,%s,%s,%s)')
cur.execute("INSERT INTO tas.part_history (catalogue, part_id, batch_id, op) SELECT catalogue, id, %s, 'insert' FROM tas.part "
            "WHERE catalogue = %s AND created_batch = %s", (bid, stem, bid))
cur.execute('SELECT count(*) FROM tas.part WHERE catalogue = %s', (stem,)); n_new = cur.fetchone()[0]
assert n_new == n_old + len(rows), (n_new, n_old, len(rows))
summ = {'catalogue': cat, 'before': n_old, 'appended': len(rows), 'skipped_dup_under_lock': skipped,
        'admitted_allowed_twins': len(allowed_used), 'unused_allow_twins': sorted(allowed - allowed_used), 'after': n_new,
        'backup': 'database transaction (tas.part_history batch %d)' % bid}
cur.execute("UPDATE tas.batch SET status = 'applied', result = %s, applied_at = now() WHERE id = %s", (json.dumps(summ), bid))
con.commit()
print(json.dumps(summ))
