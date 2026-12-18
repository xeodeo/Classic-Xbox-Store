"""Create assets/data/artindex.tsv: for each redump game, its art in the
MobCat repository (https://github.com/MobCat/MobCats-original-xbox-game-list).

    python scripts/make_art_index.py

One tab-separated line per game:
    redump name (= ZIP name without .zip)  XMID  TitleID  cover  background  icon
The three paths are relative to the thumbnail/, background/ and icon/ folders of
the repository, and are empty when that art does not exist (the Xbox does not
request what is absent). Run by hand when MobCat updates the repository; not
part of the build.
"""
import json
import os
import sqlite3
import tempfile
import urllib.request

REPO = 'MobCat/MobCats-original-xbox-game-list'
RAW = f'https://raw.githubusercontent.com/{REPO}/main/'
OUT = os.path.join(os.path.dirname(__file__), '..', 'assets', 'data', 'artindex.tsv')


def get(url, attempts=4):
    req = urllib.request.Request(url, headers={'User-Agent': 'ClassicXboxStore'})
    for attempt in range(attempts):
        try:
            with urllib.request.urlopen(req, timeout=60) as r:
                return r.read()
        except Exception as e:   # includes truncated reads (IncompleteRead)
            if attempt == attempts - 1:
                raise
            print(f'retry {attempt + 1}: {e}')


def tree(folder_sha):
    t = json.loads(get(f'https://api.github.com/repos/{REPO}/git/trees/{folder_sha}?recursive=1'))
    if t.get('truncated'):
        raise SystemExit('GitHub truncated the file list: pagination is needed')
    return {e['path'] for e in t['tree'] if e['type'] == 'blob'}


def main():
    redump = json.loads(get(RAW + 'redump-xbox-info.json'))
    with tempfile.TemporaryDirectory() as tmp:
        db_path = os.path.join(tmp, 'titles.db')
        open(db_path, 'wb').write(get(RAW + 'MobCatsOGXboxTitleIDs.db'))
        db = sqlite3.connect(db_path)
        xmid_to_tid = {}
        for xmid, tid in db.execute('select XMID, Title_ID from TitleIDs'):
            if xmid and tid:
                xmid_to_tid.setdefault(xmid, tid.upper())
        db.close()

    root = json.loads(get(f'https://api.github.com/repos/{REPO}/git/trees/main'))
    sha = {e['path']: e['sha'] for e in root['tree']}
    thumbs, backgrounds, icons = tree(sha['thumbnail']), tree(sha['background']), tree(sha['icon'])

    def thumb_for(xmid):
        base = f'{xmid[:2]}/{xmid}.jpg'
        if base in thumbs:
            return base
        # No base cover: take the first regional variant (MS10003W-PAL-GBR.jpg...).
        variants = sorted(p for p in thumbs if p.startswith(f'{xmid[:2]}/{xmid}-'))
        return variants[0] if variants else ''

    lines = []
    for xmid, info in redump.items():
        name = info.get('Filename', '').strip()
        if not name or '\t' in name:
            continue
        tid = xmid_to_tid.get(xmid, '')
        bg = f'{tid[:4]}/{tid}.jpg' if tid and f'{tid[:4]}/{tid}.jpg' in backgrounds else ''
        icon = f'{tid[:4]}/{tid}.png' if tid and f'{tid[:4]}/{tid}.png' in icons else ''
        lines.append('\t'.join([name, xmid, tid, thumb_for(xmid), bg, icon]))
    # Sorted by bytes: the Xbox uses binary search (strcmp).
    lines.sort(key=lambda s: s.split('\t', 1)[0].encode('utf-8'))
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    with open(OUT, 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(lines) + '\n')
    with_thumb = sum(1 for l in lines if l.split('\t')[3])
    with_bg = sum(1 for l in lines if l.split('\t')[4])
    print(f'{len(lines)} games, {with_thumb} with a cover, {with_bg} with a background -> {os.path.normpath(OUT)}')


if __name__ == '__main__':
    main()
