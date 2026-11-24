# Filename: tools\mirage_tools\texture_ops.py

"""
Bulk texture operations for the PNGs in a mod's content/textures (the engine behind `mirage textures`).
 
No CLI or UI in here: an operation is a function on an RGBA image, a *step* is {"op", "params", "match"}, and
`process_file` runs a list of steps on one PNG. Needs Pillow (imported by texturetools only when a command runs, so
`mirage` itself still starts without it).
"""

from __future__ import annotations

import fnmatch
import json
import shutil
from dataclasses import dataclass
from pathlib import Path

from PIL import Image, ImageChops, ImageColor, ImageEnhance, ImageFilter, ImageOps



