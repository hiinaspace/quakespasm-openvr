#!/usr/bin/env python3
"""Generates a 6-face starry Arctic Night + Northern Lights skybox for Workshop Hub v2.

    uv run --with pillow --with numpy python tools/utw_art/build_hub_sky.py

Outputs Misc/vq_pak/gfx/env/hub_aurora{rt,lf,bk,ft,up,dn}.png (512x512 RGB).
Uses vkQuake's exact cubemap face direction conventions (matching tools/giant/duel_sky.py).
"""
import argparse
from pathlib import Path
import numpy as np
from PIL import Image

REPO = Path(__file__).resolve().parents[2]


def smooth(x):
    x = np.clip(x, 0.0, 1.0)
    return x * x * (3.0 - 2.0 * x)


def mix(a, b, t):
    return a + (b - a) * np.asarray(t)[..., None]


def build_sky(out_dir: Path, n: int = 512):
    out_dir.mkdir(parents=True, exist_ok=True)
    rng = np.random.default_rng(20261221)
    table = rng.standard_normal((256, 256)).astype(np.float32)

    def noise2d(x, y):
        i = np.floor(x).astype(int)
        j = np.floor(y).astype(int)
        a = smooth(x - i)
        b = smooth(y - j)
        r0 = table[j % 256, i % 256] * (1.0 - a) + table[j % 256, (i + 1) % 256] * a
        r1 = table[(j + 1) % 256, i % 256] * (1.0 - a) + table[(j + 1) % 256, (i + 1) % 256] * a
        return r0 * (1.0 - b) + r1 * b

    def fbm(x, y):
        return (
            noise2d(x, y) * 0.50
            + noise2d(x * 2.03 + 17.1, y * 2.03 + 9.4) * 0.25
            + noise2d(x * 4.07 + 31.7, y * 4.07 + 42.3) * 0.13
            + noise2d(x * 8.11 + 5.2, y * 8.11 + 61.8) * 0.07
        )

    # Pre-generate crisp star unit vectors in the upper hemisphere
    n_stars = 2400
    sz = rng.uniform(0.05, 1.0, n_stars)
    sphi = rng.uniform(0.0, 2.0 * np.pi, n_stars)
    sr = np.sqrt(1.0 - sz * sz)
    star_dirs = np.stack([sr * np.cos(sphi), sr * np.sin(sphi), sz], axis=1).astype(np.float32)
    star_bright = rng.uniform(0.45, 1.0, n_stars).astype(np.float32) ** 1.6
    # Slight blue/white/warm-white star tints
    tint_sel = rng.random(n_stars)
    star_cols = np.where(
        tint_sel[:, None] < 0.35,
        np.array([190, 220, 255], dtype=np.float32),
        np.where(
            tint_sel[:, None] < 0.80,
            np.array([245, 248, 255], dtype=np.float32),
            np.array([255, 232, 195], dtype=np.float32),
        ),
    )

    v_idx, u_idx = np.indices((n, n), dtype=np.float32)
    u = (u_idx + 0.5) * 2.0 / n - 1.0
    v = 1.0 - (v_idx + 0.5) * 2.0 / n
    one = np.ones_like(u)

    faces = [
        ("rt", (one, -u, v)),
        ("lf", (-one, u, v)),
        ("bk", (u, one, v)),
        ("ft", (-u, -one, v)),
        ("up", (-v, -u, one)),
        ("dn", (v, -u, -one)),
    ]

    for suffix, (rx, ry, rz) in faces:
        inv_l = 1.0 / np.sqrt(rx * rx + ry * ry + rz * rz)
        x, y, z = rx * inv_l, ry * inv_l, rz * inv_l

        # 1. Deep midnight-indigo arctic sky gradient
        zenith = np.array([5.0, 10.0, 26.0], dtype=np.float32)
        mid_sky = np.array([11.0, 22.0, 52.0], dtype=np.float32)
        horizon = np.array([28.0, 52.0, 82.0], dtype=np.float32)
        sky = mix(horizon, mid_sky, smooth(z * 3.4 + 0.08))
        sky = mix(sky, zenith, smooth((z - 0.18) * 1.65))

        # Subtle icy horizon haze band
        haze = np.exp(-np.abs(z - 0.02) * 14.0)
        sky += np.array([22.0, 44.0, 62.0], dtype=np.float32) * haze[..., None]

        # 2. Volumetric multi-slice Northern Lights (Aurora Borealis) curtains
        aurora_rgb = np.zeros((n, n, 3), dtype=np.float32)
        above = z > 0.04
        if np.any(above):
            z_safe = np.maximum(z, 0.06)
            # Three sweeping sinuous aurora ribbons projected across 10 vertical slices
            for h_idx, h_alt in enumerate(np.linspace(0.70, 1.55, 10)):
                t_alt = h_idx / 9.0  # 0 = lower bright emerald base, 1 = upper violet fringe
                px = x * (h_alt / z_safe)
                py = y * (h_alt / z_safe)

                # Primary sweeping curtain across north/west/overhead + secondary arc
                w1 = py * 0.55 - 0.45 * np.sin(px * 0.95 + 0.6) - 0.22 * np.cos(px * 2.1 - 0.4) - 0.35
                w2 = (px * 0.45 + py * 0.38) - 0.40 * np.sin(px * 1.2 - py * 0.8 + 2.1) + 0.55
                w3 = (py * 0.65 - px * 0.25) + 0.35 * np.sin(px * 1.6 + 1.4) + 1.25

                # Fine vertical curtain pleats along horizontal coordinate
                pleat1 = 0.55 + 0.45 * np.sin(px * 14.0 + fbm(px * 1.4, py * 1.4) * 5.5)
                pleat2 = 0.55 + 0.45 * np.sin((px - py) * 12.0 + fbm(px * 1.8 + 11.0, py * 1.8) * 5.0)

                band1 = np.exp(-np.abs(w1) * 5.8) * pleat1
                band2 = np.exp(-np.abs(w2) * 6.5) * pleat2 * 0.78
                band3 = np.exp(-np.abs(w3) * 6.2) * pleat1 * 0.55
                ribbon = np.clip(band1 + band2 + band3, 0.0, 1.6)

                # Vertical emission profile: sharp glowing base, tapering upward
                v_env = smooth(t_alt * 4.0) * np.exp(-t_alt * 1.75)
                # Fade near horizon and extreme distance
                dist_fade = smooth((z - 0.06) * 5.5) * np.exp(-0.07 * (px * px + py * py))

                # Color transition: emerald green -> bright teal -> upper violet/magenta
                c_green = np.array([28.0, 235.0, 142.0], dtype=np.float32)
                c_teal = np.array([34.0, 205.0, 212.0], dtype=np.float32)
                c_violet = np.array([152.0, 62.0, 224.0], dtype=np.float32)
                col_slice = (
                    c_green * (1.0 - smooth(t_alt * 2.2))
                    + c_teal * (smooth(t_alt * 2.2) * (1.0 - smooth((t_alt - 0.35) * 2.4)))
                    + c_violet * smooth((t_alt - 0.40) * 2.2)
                )
                aurora_rgb += col_slice * (ribbon * v_env * dist_fade * 0.24)[..., None]

        # Subtle soft green/cyan sky glow from aurora scatter
        sky += aurora_rgb

        # 3. Crisp stars (projected onto face via inverse face map for razor-sharp 1-2px points)
        face_mask = np.zeros(n_stars, dtype=bool)
        sx, sy, sz_ = star_dirs[:, 0], star_dirs[:, 1], star_dirs[:, 2]
        if suffix == "rt":
            face_mask = sx > 0.2
            su, sv = -sy / np.maximum(sx, 1e-5), sz_ / np.maximum(sx, 1e-5)
        elif suffix == "lf":
            face_mask = sx < -0.2
            su, sv = sy / np.maximum(-sx, 1e-5), sz_ / np.maximum(-sx, 1e-5)
        elif suffix == "bk":
            face_mask = sy > 0.2
            su, sv = sx / np.maximum(sy, 1e-5), sz_ / np.maximum(sy, 1e-5)
        elif suffix == "ft":
            face_mask = sy < -0.2
            su, sv = -sx / np.maximum(-sy, 1e-5), sz_ / np.maximum(-sy, 1e-5)
        elif suffix == "up":
            face_mask = sz_ > 0.2
            su, sv = -sy / np.maximum(sz_, 1e-5), -sx / np.maximum(sz_, 1e-5)
        else:
            face_mask = sz_ < -0.2
            su, sv = -sy / np.maximum(-sz_, 1e-5), sx / np.maximum(-sz_, 1e-5)

        in_face = face_mask & (np.abs(su) <= 0.995) & (np.abs(sv) <= 0.995)
        if np.any(in_face):
            px_i = np.clip(((su[in_face] + 1.0) * 0.5 * n).astype(int), 1, n - 2)
            py_i = np.clip(((1.0 - sv[in_face]) * 0.5 * n).astype(int), 1, n - 2)
            br = star_bright[in_face]
            sc = star_cols[in_face]
            for k in range(len(px_i)):
                cx, cy = px_i[k], py_i[k]
                b = br[k]
                sky[cy, cx] += sc[k] * b
                if b > 0.55:
                    for ox, oy in ((-1, 0), (1, 0), (0, -1), (0, 1)):
                        sky[cy + oy, cx + ox] += sc[k] * (b * 0.35)

        # 4. Distant snowy Arctic mountain ridges around the horizon (z <= ridge)
        az = np.arctan2(y, x)
        # Periodic azimuthal coordinates so ridges match seamlessly across cubemap edges
        ca, sa = np.cos(az), np.sin(az)
        ridge_far = (
            0.035
            + 0.055 * np.abs(fbm(ca * 2.4 + 4.1, sa * 2.4 + 1.7))
            + 0.025 * np.abs(fbm(ca * 6.0 + 13.0, sa * 6.0 + 7.2))
        )
        ridge_near = (
            -0.01
            + 0.045 * np.abs(fbm(ca * 3.8 + 21.0, sa * 3.8 + 9.5))
            + 0.018 * np.abs(fbm(ca * 9.5 + 3.0, sa * 9.5 + 18.0))
        )
        mtn_far = np.array([15.0, 27.0, 48.0], dtype=np.float32)
        mtn_snow = np.array([56.0, 82.0, 114.0], dtype=np.float32)
        far_shade = mix(mtn_far, mtn_snow, smooth((z - (ridge_far - 0.03)) * 28.0) * 0.65)
        sky = mix(far_shade, sky, smooth((z - ridge_far) * 260.0))

        mtn_near = np.array([9.0, 16.0, 30.0], dtype=np.float32)
        near_snow = np.array([34.0, 54.0, 80.0], dtype=np.float32)
        near_shade = mix(mtn_near, near_snow, smooth((z - (ridge_near - 0.025)) * 32.0) * 0.55)
        sky = mix(near_shade, sky, smooth((z - ridge_near) * 280.0))

        # Deep abyss below horizon
        abyss = np.array([6.0, 11.0, 22.0], dtype=np.float32)
        sky = mix(abyss, sky, smooth((z + 0.14) * 14.0))

        out_path = out_dir / f"hub_aurora{suffix}.png"
        Image.fromarray(np.clip(sky, 0, 255).astype(np.uint8), mode="RGB").save(out_path)
        print(f"wrote {out_path} ({n}x{n})")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=str(REPO / "Misc/vq_pak/gfx/env"))
    ap.add_argument("--size", type=int, default=512)
    args = ap.parse_args()
    build_sky(Path(args.out), args.size)


if __name__ == "__main__":
    main()
