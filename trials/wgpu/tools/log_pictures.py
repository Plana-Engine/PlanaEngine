"""Prints small copies of pictures into the job log as base64 JPEG: log_pictures.py <picture>..."""
import base64, io, sys
from PIL import Image

for path in sys.argv[1:]:
    small = io.BytesIO()
    Image.open(path).convert("RGB").resize((480, 270)).save(small, "JPEG", quality=70)
    print("PICTURE", path, base64.b64encode(small.getvalue()).decode())
