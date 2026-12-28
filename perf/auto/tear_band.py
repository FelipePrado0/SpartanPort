"""The tear with every native switch on: a flat light band
on the floor right of the character's feet in route-end.png. Prints, per run's route-end.png in the
result folders given, the brightest 6-pixel band there and TORN when it is over 100 (clean shots
76-84, torn 117-139). Sees only a tear near the character, at the plaza route's end."""
import glob
import sys

from PIL import Image, ImageStat

for d in sys.argv[1:]:
    for f in sorted(glob.glob(f"{d}/*/route-end.png")):
        im = Image.open(f).convert("L")
        W, H = im.size
        best = max(ImageStat.Stat(im.crop((int(W * .45), y, int(W * .75), y + 6))).mean[0]
                   for y in range(int(H * .60), int(H * .90), 4))
        print(f"{f} {best:.1f} {'TORN' if best > 100 else 'ok'}")
