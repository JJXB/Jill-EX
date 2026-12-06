"""Generate the small PSP XMB icon used by the EBOOT.PBP."""
from pathlib import Path

from PIL import Image, ImageDraw

out = Path(__file__).resolve().parents[1] / "port" / "psp" / "sce_sys" / "ICON0.PNG"
out.parent.mkdir(parents=True, exist_ok=True)

img = Image.new("RGB", (16, 16), (12, 16, 28))
d = ImageDraw.Draw(img)
d.rectangle((1, 1, 14, 14), outline=(38, 190, 96))
d.line((11, 3, 11, 10, 8, 13, 5, 13), fill=(232, 244, 208), width=2)
d.line((8, 13, 4, 11), fill=(232, 244, 208), width=2)
img.save(out)
print(out)
