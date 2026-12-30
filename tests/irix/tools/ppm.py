"""ppm.py IN.ppm OUT.png ...: converts sg_ip19's pictures."""
import sys
from PIL import Image
for a, b in zip(sys.argv[1::2], sys.argv[2::2]): Image.open(a).save(b)
