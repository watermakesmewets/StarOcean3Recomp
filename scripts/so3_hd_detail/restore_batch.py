"""Restore lost fine detail in FIS pack sheets the AI upscale flattened (detail kept < 60%).
usage: restore_batch.py <lost.tsv> <backup_dir> [--dry]"""
import os, shutil, struct, sys
from PIL import Image
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from restore import restore
LIMIT = float(os.environ.get('RESTORE_LIMIT', '0.35'))
P = os.environ.get('SO3_FIS_HD', str(__import__('pathlib').Path(__file__).resolve().parents[2] / 'games' / 'so3' / 'fis-hd')).replace(chr(92), '/')
src = {int(l.split('\t')[0]): l.split('\t') for l in open(P + '/sources.tsv').read().splitlines()[1:]}
ind = open(P + '/indices.bin', 'rb'); pal = open(P + '/palettes.bin', 'rb').read()
pick = []
for l in open(sys.argv[1]).read().splitlines()[1:]:
    r = l.split('\t')
    if len(r) != 6 or 'ERR' in l: continue
    i, err, do, dh = int(r[0]), float(r[3]), float(r[4]), float(r[5])
    if not (do >= 2.0 and dh / do < LIMIT): continue
    # opaque sheets only (ground, rock, walls): on sprites with clear parts the 1x detail comes back as halos and dither
    w, h, off = int(src[i][1]), int(src[i][2]), int(src[i][4])
    ind.seek(off); ix = ind.read(w * h)
    pa = struct.unpack_from('<256I', pal, i * 1024)
    clear = sum(ix.count(bytes([v])) for v in set(ix) if (pa[v] >> 24) < 120)
    if clear <= w * h // 200: pick.append(i)
print(len(pick), 'sheets to restore')
if '--dry' in sys.argv: sys.exit()
os.makedirs(sys.argv[2], exist_ok=True)
with open(sys.argv[2] + '/restored.txt', 'a') as log:
    for k, i in enumerate(pick):
        r = src[i]; w, h, off, png = int(r[1]), int(r[2]), int(r[4]), r[5]
        ind.seek(off); ix = ind.read(w * h)
        p = struct.unpack_from('<256I', pal, i * 1024)
        lut = [(v & 255, (v >> 8) & 255, (v >> 16) & 255) for v in p]
        O = Image.new('RGB', (w, h)); O.putdata([lut[v] for v in ix])
        bk = sys.argv[2] + '/' + png
        if not os.path.exists(bk): shutil.copy2(P + '/' + png, bk)
        restore(Image.open(bk), O).save(P + '/' + png + '.tmp.png', compress_level=6)
        os.replace(P + '/' + png + '.tmp.png', P + '/' + png)
        log.write(png + '\n')
        if k % 100 == 0: print(k, flush=True)
print('done')
