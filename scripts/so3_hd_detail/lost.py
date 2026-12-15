"""For every FIS source: how far its 4x PNG, scaled back to 1x, is from the original (mean abs RGB error on opaque texels)
and how much fine detail the original has vs the HD. writes lost.tsv"""
import os, struct, sys
from PIL import Image, ImageChops, ImageStat, ImageFilter
P = os.environ.get('SO3_FIS_HD', str(__import__('pathlib').Path(__file__).resolve().parents[2] / 'games' / 'so3' / 'fis-hd')).replace(chr(92), '/')
rows = [l.split('\t') for l in open(P + '/sources.tsv').read().splitlines()[1:]]
ind = open(P + '/indices.bin', 'rb'); pal = open(P + '/palettes.bin', 'rb').read()
out = open(sys.argv[1], 'w')
out.write('id\tw\th\terr\tdetail_orig\tdetail_hd\n')
for k, r in enumerate(rows):
    i, w, h, off, png = int(r[0]), int(r[1]), int(r[2]), int(r[4]), r[5]
    try:
        ind.seek(off); ix = ind.read(w * h)
        p = struct.unpack_from('<256I', pal, i * 1024)
        lut = [(v & 255, (v >> 8) & 255, (v >> 16) & 255) for v in p]
        O = Image.new('RGB', (w, h)); O.putdata([lut[v] for v in ix])
        mask = Image.new('L', (w, h)); mask.putdata([255 if (p[v] >> 24) >= 64 else 0 for v in ix])
        hd = Image.open(P + '/' + png).convert('RGB')
        down = hd.resize((w, h), Image.BOX)
        err = sum(ImageStat.Stat(ImageChops.difference(O, down), mask).mean) / 3
        do = sum(ImageStat.Stat(ImageChops.difference(O, O.filter(ImageFilter.BoxBlur(1))), mask).mean) / 3
        dh = sum(ImageStat.Stat(ImageChops.difference(down, down.filter(ImageFilter.BoxBlur(1))), mask).mean) / 3
        out.write(f'{i}\t{w}\t{h}\t{err:.2f}\t{do:.2f}\t{dh:.2f}\n')
    except Exception as e:
        out.write(f'{i}\t{w}\t{h}\tERR {e}\t\t\n')
    if k % 500 == 0: out.flush(); print(k, flush=True)
