"""Put back the detail an upscale lost: HD' = HD + up(orig_1x - down(HD)). usage: restore.py <hd.png> <orig1x.png> <out.png>"""
import sys
from PIL import Image, ImageChops
def restore(hd, src):
    hd = hd.convert('RGBA'); r, g, b, a = hd.split(); rgb = Image.merge('RGB', (r, g, b))
    O = src.convert('RGB'); down = rgb.resize(O.size, Image.BOX)
    pos = ImageChops.subtract(O, down).resize(hd.size, Image.BICUBIC)
    neg = ImageChops.subtract(down, O).resize(hd.size, Image.BICUBIC)
    out = ImageChops.subtract(ImageChops.add(rgb, pos), neg)
    return Image.merge('RGBA', (*out.split(), a))
if __name__ == '__main__':
    restore(Image.open(sys.argv[1]), Image.open(sys.argv[2])).save(sys.argv[3])
