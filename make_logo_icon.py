"""Make the icon of Historyviewer from a picture.

    python make_logo_icon.py Historyviewer/logo/tapiola2000.png

writes tapiola2000.ico next to it. Its pictures are stored as bitmaps, because
Windows XP cannot read icons with PNG pictures inside.
"""

import sys
from pathlib import Path

from PIL import Image

SIZES = (16, 32, 48, 64)

if len(sys.argv) != 2:
    sys.exit(__doc__)

path = Path(sys.argv[1])
image = Image.open(path).convert("RGBA")
side = max(image.size)
square = Image.new("RGBA", (side, side))
square.paste(image, ((side - image.width) // 2, (side - image.height) // 2))
square.save(path.with_suffix(".ico"), bitmap_format="bmp",
            sizes=[(size, size) for size in SIZES])
print(f"Ready: {path.with_suffix('.ico')}")
