"""Build the lift lantern. Run with uv run --with pillow --with numpy python tools/utw_art/build_lift.py."""
import json
import tempfile
from pathlib import Path

import numpy as np
from PIL import Image

from build_drill import Mesh, REPO, mdltool, pak_files, read


def build():
    # Origin is the existing extraction contact point, 20 units above the floor.
    m = Mesh()
    for bottom, top, r0, r1, material in [
        (-22, -17, 24, 24, "steel"), (-17, -14, 24, 21, "steel"),
        (-14, -10, 16, 14, "steel"), (-10, -2, 13, 13, "collar"),
        (-2, 15, 11, 11, "tier"), (15, 19, 15, 15, "steel"),
        (19, 22, 15, 11, "steel"),
    ]:
        m.frustum(bottom, top, r0, r1, material, cap_top="steel", cap_bot="steel")
    for x in (-8, 8):
        for y in (-8, 8):
            m.bar((x, y, -2), (x, y, 15), 2.5, "feet", up=(1, 0, 0))
    for z in (25, 33):
        for x, y in [(9, 0), (-9, 0), (0, 9), (0, -9)]:
            m.bar((x, y, z), (0, 0, z + 5), 3, "beacon")

    y, x = np.indices((128, 128))
    rgb = np.full((128, 128, 3), [64, 52, 49])
    rgb[56:88] = (28, 65, 66)
    rgb[40:56] = (166, 36, 16)
    rgb[40:56][((x + y) % 16 < 7)[40:56]] = (214, 186, 146)
    rgb[:40] = (255, 126, 12)
    rgb[:40, :, 1] += (110 - 5 * abs(y[:40] - 20))
    rgb[112:] = (255, 246, 184)
    rgb += np.random.default_rng(17).integers(-16, 17, (128, 128, 1))
    with tempfile.TemporaryDirectory() as root:
        d = Path(root)
        m.write(d / "lift.obj")
        Image.fromarray(np.clip(rgb, 0, 255).astype("uint8")).save(d / "skin.png")
        Image.fromarray(((y < 40) | (y >= 112)).astype("uint8") * 255).save(d / "lit.png")
        pal = d / "palette.lmp"
        pal.write_bytes(read(pak_files(str(REPO / "run/id1/pak0.pak")), "gfx/palette.lmp"))
        spec = d / "lift.json"
        spec.write_text(json.dumps(dict(frames=["lift.obj"], frame_names=["idle"], skins=["skin.png"], fullbright="lit.png")))
        mdltool.build(spec, REPO / "Misc/vq_pak/progs/utw/lift.mdl", pal)


if __name__ == "__main__":
    build()
