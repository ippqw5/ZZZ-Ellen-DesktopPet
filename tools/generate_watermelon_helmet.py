#!/usr/bin/env python3
"""Generate Ellen's optional open-face watermelon helmet GLB.

Design matches the classic goofy meme open-face watermelon pilot helmet:
  - Compact rounded dome (low crown sitting closely above Ellen's hair)
  - True 门-shaped (doorway) front face opening: wide gently-arched brow,
    crisp rounded temple corners, and straight vertical cheek/ear sides
  - Extruded matte grey rubber U-channel gasket trim around the entire opening
  - Dark padded hollow interior lining
  - Natural 3D-projected dappled watermelon rind texture (stripes cut cleanly
    across the 门 doorway rim without UV stretching)

Coordinates are in Ellen's canonical head-bone space:
  origin = '頭' bone origin
  +X = character left (viewer right when facing her)
  +Y = up (crown)
  +Z = forward (nose)

Default output: assets/ellen/models/accessories/watermelon_helmet.glb
"""

from __future__ import annotations

import argparse
import io
import json
import math
import pathlib
import struct
import numpy as np
from PIL import Image


def fbm2d(u: np.ndarray, v: np.ndarray, seed: int = 42, octaves: int = 5, period_u: int = 8) -> np.ndarray:
    """Periodic-in-U multi-octave value noise for seamless spherical melon UVs."""
    rng = np.random.default_rng(seed)
    out = np.zeros_like(u, dtype=np.float32)
    amp = 0.5
    norm = 0.0
    freq_u = period_u
    freq_v = period_u
    for _ in range(octaves):
        grid = rng.random((freq_v + 2, freq_u), dtype=np.float32)
        gu = (u * freq_u) % freq_u
        gv = np.clip(v * freq_v, 0.0, freq_v)
        iu0 = np.floor(gu).astype(np.int32) % freq_u
        iu1 = (iu0 + 1) % freq_u
        iv0 = np.floor(gv).astype(np.int32)
        iv1 = iv0 + 1
        fu = gu - np.floor(gu)
        fv = gv - np.floor(gv)
        su = fu * fu * fu * (fu * (fu * 6.0 - 15.0) + 10.0)
        sv = fv * fv * fv * (fv * (fv * 6.0 - 15.0) + 10.0)
        c00 = grid[iv0, iu0]
        c10 = grid[iv0, iu1]
        c01 = grid[iv1, iu0]
        c11 = grid[iv1, iu1]
        c0 = c00 * (1.0 - su) + c10 * su
        c1 = c01 * (1.0 - su) + c11 * su
        out += amp * (c0 * (1.0 - sv) + c1 * sv)
        norm += amp
        amp *= 0.52
        freq_u *= 2
        freq_v *= 2
    return out / max(norm, 1e-6)


def generate_watermelon_texture(size: int = 1024) -> bytes:
    """Create a 1024x1024 RGBA PNG with crisp dappled watermelon rind (top),
    matte grey rubber gasket trim (mid), and dark interior lining (bottom).
    """
    # UV V layout (glTF / D3D12 V=0 top, V=1 bottom):
    #   v in [0.00, 0.72]: Outer watermelon rind (v=0 crown apex, v=0.72 lower rim)
    #   v in [0.72, 0.86]: Matte dark-grey rubber U-channel gasket trim
    #   v in [0.86, 1.00]: Dark charcoal-grey inner helmet padding/lining
    u = np.linspace(0.0, 1.0, size, endpoint=False, dtype=np.float32)[None, :]
    v = np.linspace(0.0, 1.0, size, endpoint=False, dtype=np.float32)[:, None]
    uu = np.broadcast_to(u, (size, size))
    vv = np.broadcast_to(v, (size, size))

    vr = np.clip(vv / 0.72, 0.0, 1.0)

    # Multi-scale fractal noise for crisp organic dappled watermelon skin
    n_macro = fbm2d(uu, vr, seed=17, octaves=4, period_u=6)
    n_med = fbm2d(uu, vr, seed=53, octaves=5, period_u=14)
    n_crisp = fbm2d(uu, vr, seed=97, octaves=5, period_u=28)
    n_speck = fbm2d(uu, vr, seed=131, octaves=3, period_u=64)

    # Natural muted watermelon rind palette matching original reference & Nano Banana views
    pale_patch = np.array([0.70, 0.76, 0.45], dtype=np.float32)  # pale yellow-green mottled flecks
    light_rind = np.array([0.52, 0.62, 0.34], dtype=np.float32)  # warm sage-olive green
    mid_rind = np.array([0.39, 0.50, 0.26], dtype=np.float32)    # rich dominant moss green
    dark_stripe = np.array([0.30, 0.41, 0.21], dtype=np.float32) # organic dark watermelon green
    deep_stripe = np.array([0.24, 0.35, 0.17], dtype=np.float32) # deeper mottled stripe core

    # 10 irregular longitudinal watermelon bands heavily broken up by organic dappled mottling
    # (dominant sage-moss green with irregular broken yellow-green speckled veins, like Nano Banana ref!)
    num_stripes = 10.0
    crown_fade = np.clip(vr * 2.6, 0.0, 1.0)
    warp_u = ((n_macro - 0.5) * 0.085 + (n_med - 0.5) * 0.048 + (n_crisp - 0.5) * 0.022) * crown_fade
    phase = (uu + warp_u) * num_stripes * 2.0 * math.pi

    # Heavy multi-scale fractal break-up so pale veins look naturally dappled/speckled rather than clean stripes
    dapple = (n_macro - 0.5) * 0.75 + (n_med - 0.5) * 1.35 + (n_crisp - 0.5) * 1.15 + (n_speck - 0.5) * 0.55
    stripe_field = np.cos(phase) * 0.68 + dapple * (0.78 + 0.24 * crown_fade)

    # Irregular mottled light-green patches & speckled pale yellow-green flecks (30-40% coverage)
    pale_mask = np.clip((-stripe_field - 0.05) / 0.58, 0.0, 1.0)
    pale_speck = np.clip((-stripe_field + (n_crisp - 0.50) * 1.40 - 0.42) / 0.28, 0.0, 1.0)
    pale_speck *= np.clip((n_med - 0.32) / 0.35, 0.0, 1.0)
    dark_mask = np.clip((stripe_field + 0.05) / 0.62, 0.0, 1.0)
    deep_mask = np.clip((stripe_field - 0.38) / 0.50, 0.0, 1.0)

    # Compose organic mottled watermelon rind
    rind_rgb = mid_rind[None, None, :] * (1.0 - pale_mask[..., None]) + light_rind[None, None, :] * pale_mask[..., None]
    rind_rgb = rind_rgb * (1.0 - 0.68 * pale_speck[..., None]) + pale_patch[None, None, :] * (0.68 * pale_speck[..., None])

    stripe_col = dark_stripe[None, None, :] * (1.0 - 0.48 * deep_mask[..., None]) + deep_stripe[None, None, :] * (0.48 * deep_mask[..., None])
    stripe_col *= (0.89 + 0.22 * n_crisp[..., None])
    rind_rgb = rind_rgb * (1.0 - 0.85 * dark_mask[..., None]) + stripe_col * (0.85 * dark_mask[..., None])

    # Subtle micro-grain so the melon skin feels tactile and organic (never plastic)
    rind_rgb *= (0.93 + 0.14 * n_speck[..., None])

    # Tiny subtle olive crown rosette right at top apex
    crown_spot = np.exp(-((vr / 0.036) ** 2))
    stem_col = np.array([0.28, 0.37, 0.20], dtype=np.float32)
    rind_rgb = rind_rgb * (1.0 - 0.42 * crown_spot[..., None]) + stem_col[None, None, :] * (0.42 * crown_spot[..., None])

    # Region 2: Matte medium-grey rubber U-channel gasket trim (v in [0.72, 0.86])
    vt = np.clip((vv - 0.72) / 0.14, 0.0, 1.0)
    trim_base = np.array([0.48, 0.50, 0.48], dtype=np.float32)
    trim_hi = np.array([0.58, 0.60, 0.58], dtype=np.float32)
    trim_lo = np.array([0.33, 0.35, 0.33], dtype=np.float32)
    prof = np.sin(vt * math.pi)
    trim_rgb = trim_lo[None, None, :] * (1.0 - prof[..., None]) + trim_base[None, None, :] * prof[..., None]
    trim_rgb = trim_rgb * 0.88 + trim_hi[None, None, :] * (0.12 * (prof ** 2)[..., None])
    # Crisp dark anime seam groove where rubber trim meets watermelon rind & inner lining
    seam = np.exp(-((vt / 0.055) ** 2)) + np.exp(-(((1.0 - vt) / 0.055) ** 2))
    trim_rgb *= (1.0 - 0.62 * np.clip(seam, 0.0, 1.0)[..., None])
    trim_rgb *= (0.96 + 0.08 * n_speck[..., None])

    # Region 3: Dark charcoal-grey inner helmet padding/lining (v in [0.86, 1.00])
    vi = np.clip((vv - 0.86) / 0.14, 0.0, 1.0)
    inner_edge = np.array([0.27, 0.28, 0.27], dtype=np.float32)
    inner_deep = np.array([0.14, 0.15, 0.15], dtype=np.float32)
    inner_rgb = inner_edge[None, None, :] * (1.0 - vi[..., None]) + inner_deep[None, None, :] * vi[..., None]
    inner_rgb *= (0.94 + 0.12 * n_med[..., None])

    rgb = np.where(vv[..., None] < 0.72, rind_rgb, np.where(vv[..., None] < 0.86, trim_rgb, inner_rgb))
    rgb_u8 = np.clip(np.round(rgb * 255.0), 0, 255).astype(np.uint8)
    alpha_u8 = np.full((size, size, 1), 255, dtype=np.uint8)
    rgba = np.concatenate([rgb_u8, alpha_u8], axis=-1)

    buf = io.BytesIO()
    Image.fromarray(rgba, mode="RGBA").save(buf, format="PNG", optimize=True)
    return buf.getvalue()


# Compact retro open-face pilot helmet ellipsoid parameters in Ellen canonical head space.
# Ellen's hair crown sits at Y ~ 0.197..0.200, sides |X| <= 0.103 (above Y=0.06), back Z >= -0.119.
# Center & radii chosen so the dome sits LOW & compact (apex Y = 0.214, only ~1.4 cm above hair)
# while hugging closely around her head just like the original reference image!
DOME_CENTER = np.array([0.0, 0.090, -0.008], dtype=np.float64)
RX_OUTER = 0.114   # compact side width (hugs closely around hair)
RY_TOP = 0.124     # LOW compact dome apex -> Y = 0.090 + 0.124 = 0.214 (1.3 cm lower than v4!)
RY_BOT = 0.122
RZ_FWD = 0.116     # forehead overhang clearing bangs
RZ_BACK = 0.128    # snug rounded back covering rear hair


def eval_dome_direction(d: np.ndarray) -> np.ndarray:
    """Project a unit direction d from DOME_CENTER onto the smooth compact helmet shell."""
    dx, dy, dz = float(d[0]), float(d[1]), float(d[2])
    z_blend = 0.5 + 0.5 * math.tanh(dz * 2.5)
    rz = RZ_BACK * (1.0 - z_blend) + RZ_FWD * z_blend
    y_blend = 0.5 + 0.5 * math.tanh(dy * 3.0)
    ry = RY_BOT * (1.0 - y_blend) + RY_TOP * y_blend

    # Very subtle cheek taper below the equator so lower cheek flaps sit sleek & vertical like a jet helmet
    below = max(0.0, -dy)
    frontness = max(0.0, dz)
    cheek_tuck = 1.0 - 0.08 * (below ** 1.15) * (0.50 + 0.50 * frontness)

    # Very gentle natural melon rib (barely perceptible, organic)
    th = math.atan2(dx, dz)
    horiz = math.hypot(dx, dz)
    rib = 1.0 + 0.003 * math.cos(12.0 * th) * horiz

    return DOME_CENTER + np.array([
        RX_OUTER * rib * cheek_tuck * dx,
        ry * dy,
        rz * rib * (1.0 - 0.03 * below) * dz,
    ], dtype=np.float64)


def project_to_dome(p: np.ndarray) -> np.ndarray:
    """Project any 3D target point p radially from DOME_CENTER onto the helmet outer shell."""
    v = p - DOME_CENTER
    n = np.linalg.norm(v)
    return eval_dome_direction(v / max(n, 1e-8))


def build_doorway_rim_curve(n_samples: int = 128) -> np.ndarray:
    """Construct the closed 3D rim curve on the helmet outer shell with a TRUE 门-shaped face opening.

    Key features (matching the original image & Nano Banana front/side views):
      - Wide, very gently arched top brow across the forehead (NOT a narrow round oval!)
      - Crisp rounded upper-left and upper-right temple corners (like the top shoulders of 门)
      - Straight, nearly vertical cheek/ear guard front pillars descending past ears to jaw level
      - Clean rounded lower cheek tips sweeping back along the jaw and lifting slightly at the nape
    """
    # Build the right half (X >= 0, from center-brow -> right temple corner -> right vertical cheek
    # -> right lower jaw curve -> center-back nape), then mirror symmetrically for X <= 0!
    pts_right = []

    # 1. Top brow half-span: X from 0.0 -> +0.084, Y gently curving from 0.147 -> 0.137 (very shallow brow arch!)
    #    Staying high & wide across the brow is what creates the iconic 门 shape instead of a circle!
    n_brow = 24
    for i in range(n_brow):
        t = i / float(n_brow)
        x = 0.082 * t
        y = 0.148 - 0.009 * (t ** 2.1)
        # Front half of dome: Z > 0
        z = math.sqrt(max(0.001, 1.0 - (x / RX_OUTER) ** 2 - ((y - DOME_CENTER[1]) / RY_TOP) ** 2)) * RZ_FWD + DOME_CENTER[2]
        pts_right.append(project_to_dome(np.array([x, y, z])))

    # 2. Tight rounded upper temple corner (the signature shoulder corner of 门!)
    #    Cubic Bezier from end of brow (x=0.082, y=0.139) turning cleanly downward into vertical pillar (x=0.095, y=0.114)
    p0 = np.array([0.082, 0.139, 0.070])
    p1 = np.array([0.094, 0.136, 0.062])
    p2 = np.array([0.096, 0.128, 0.056])
    p3 = np.array([0.096, 0.114, 0.052])
    n_corner = 14
    for i in range(n_corner):
        t = i / float(n_corner)
        mt = 1.0 - t
        p = (mt**3)*p0 + 3*(mt**2)*t*p1 + 3*mt*(t**2)*p2 + (t**3)*p3
        # Keep Z on front hemisphere matching (x, y)
        z_est = math.sqrt(max(0.0005, 1.0 - min(0.96, (p[0] / RX_OUTER) ** 2 + ((p[1] - DOME_CENTER[1]) / RY_TOP) ** 2))) * RZ_FWD + DOME_CENTER[2]
        p[2] = z_est
        pts_right.append(project_to_dome(p))

    # 3. Straight vertical front cheek/ear guard pillar (the vertical legs of 门!)
    #    Descends almost straight vertically at |X| ~ 0.096 -> 0.090 from Y=0.114 down to Y=-0.006,
    #    sitting right beside her cheeks/ears (Z ~ +0.050 -> +0.025) so her entire face & bangs stay open!
    n_pillar = 26
    for i in range(n_pillar):
        t = i / float(n_pillar)
        y = 0.114 * (1.0 - t) + (-0.005) * t
        # Very slight inward tuck only near the very bottom jaw tip (keeps front silhouette crisp & straight!)
        x = 0.096 - 0.007 * (t ** 2.2)
        # Z sits cleanly in front of ear/side-hair, curving subtly back as it approaches jaw tip
        z_front = 0.048 * (1.0 - t) + 0.020 * t
        pts_right.append(project_to_dome(np.array([x, y, z_front])))

    # 4. Lower jaw-tip rounded corner -> side bottom rim -> back nape lift
    #    Sweep smoothly from front-bottom cheek tip (x=0.089, y=-0.005, z=+0.020)
    #    around side (z ~ -0.04, y ~ -0.008) up to back nape (x=0, y=+0.024, z=-0.130)
    n_back = 36
    # Start angle in XZ plane around DOME_CENTER from cheek tip to back center (theta = pi)
    tip_pt = project_to_dome(np.array([0.089, -0.005, 0.020]))
    th_start = math.atan2(tip_pt[0] - DOME_CENTER[0], tip_pt[2] - DOME_CENTER[2])
    for i in range(n_back + 1):
        t = i / float(n_back)
        th = th_start + (math.pi - th_start) * t
        # Slight dip right under ear (t ~ 0.2), then smooth gentle rise toward back nape
        # Smoothstep for nape rise
        s_nape = max(0.0, min(1.0, (t - 0.18) / 0.82))
        s_nape = s_nape * s_nape * (3.0 - 2.0 * s_nape)
        y = -0.005 * (1.0 - s_nape) + 0.024 * s_nape - 0.005 * math.sin(min(1.0, t * 2.5) * math.pi)
        # Convert (th, y) to unit direction from DOME_CENTER
        dy = (y - DOME_CENTER[1]) / (RY_BOT if y < DOME_CENTER[1] else RY_TOP)
        dy = max(-0.92, min(0.92, dy))
        horiz = math.sqrt(max(1e-4, 1.0 - dy * dy))
        d = np.array([horiz * math.sin(th), dy, horiz * math.cos(th)], dtype=np.float64)
        pts_right.append(eval_dome_direction(d))

    pts_right = np.array(pts_right, dtype=np.float64)

    # Mirror right half to left half (starting from back center -> left -> front center -> right -> back center)
    # So seam is cleanly at back center (nape, X=0, Z<0)!
    # pts_right goes: front-center (idx 0) -> right side -> back-center (idx -1)
    left_back_to_front = pts_right[::-1].copy()
    left_back_to_front[:, 0] *= -1.0  # mirror X
    # Concatenate: back-center -> left -> front-center -> right -> back-center
    full_loop = np.concatenate([left_back_to_front[:-1], pts_right], axis=0)

    # Resample uniformly by 3D arc length (keeping exact symmetry!)
    # Resample half-curve (front-center -> right -> back-center) uniformly to n_samples // 2 + 1 points
    half_n = n_samples // 2
    diffs = np.linalg.norm(np.diff(pts_right, axis=0), axis=1)
    cum = np.concatenate([[0.0], np.cumsum(diffs)])
    target_s = np.linspace(0.0, cum[-1], half_n + 1)
    half_resampled = np.zeros((half_n + 1, 3), dtype=np.float64)
    for k in range(3):
        half_resampled[:, k] = np.interp(target_s, cum, pts_right[:, k])
    # Re-project onto exact dome surface and lightly smooth 2 iterations to eliminate any tiny kink
    for _ in range(2):
        sm = half_resampled.copy()
        for i in range(1, half_n):
            sm[i] = 0.25 * half_resampled[i - 1] + 0.50 * half_resampled[i] + 0.25 * half_resampled[i + 1]
        half_resampled = np.array([project_to_dome(p) for p in sm])
    # Lock exact X=0 symmetry at front-center (0) and back-center (half_n)
    half_resampled[0, 0] = 0.0
    half_resampled[-1, 0] = 0.0
    half_resampled[0] = project_to_dome(half_resampled[0])
    half_resampled[-1] = project_to_dome(half_resampled[-1])

    # Assemble closed loop starting & ending at back-center (seam invisible at nape)
    left_half = half_resampled[::-1].copy()
    left_half[:, 0] *= -1.0
    # left_half: back-center (0) -> left -> front-center (half_n)
    # half_resampled: front-center (0) -> right -> back-center (half_n)
    rim_pts = np.concatenate([left_half[:-1], half_resampled], axis=0)  # shape [n_samples + 1, 3]
    return rim_pts


def spherical_rind_uv(pt: np.ndarray) -> tuple[float, float]:
    """Compute distortion-free 3D spherical UV on the outer watermelon rind.

    u in [0, 1] wraps around azimuth (seam at back X=0, Z<0).
    v in [0.005, 0.710] maps polar angle from top crown apex (0) down to lower cheek (~130 deg).
    """
    v = pt - DOME_CENTER
    # Normalize by ellipsoid radii so stripes are evenly spaced around the melon
    nx = v[0] / RX_OUTER
    ny = v[1] / (RY_TOP if v[1] >= 0 else RY_BOT)
    nz = v[2] / (RZ_FWD if v[2] >= 0 else RZ_BACK)
    nlen = math.sqrt(nx * nx + ny * ny + nz * nz)
    if nlen < 1e-8:
        return 0.5, 0.005
    nx /= nlen
    ny /= nlen
    nz /= nlen
    # Azimuth: -pi at back (-Z), 0 at front (+Z), +pi at back (-Z)
    th = math.atan2(nx, nz)
    u = (th + math.pi) / (2.0 * math.pi)
    # Polar angle from crown apex (+Y): 0 at apex, ~2.25 rad at bottom cheek tip
    phi = math.acos(max(-1.0, min(1.0, ny)))
    v_tex = 0.005 + 0.705 * min(1.0, phi / 2.35)
    return u, v_tex


def build_helmet_mesh(n_rim_samples: int = 128, n_outer: int = 24, n_gasket: int = 10, n_inner: int = 12):
    """Build watertight open-face watermelon helmet with 门 opening, U-channel grey gasket, & inner lining."""
    rim_pts = build_doorway_rim_curve(n_rim_samples)  # [n_rim_samples + 1, 3]
    n_cols = n_rim_samples

    # Unit directions from DOME_CENTER to each rim point
    apex_dir = np.array([0.0, 1.0, 0.0], dtype=np.float64)
    rim_dirs = rim_pts - DOME_CENTER[None, :]
    rim_dirs /= np.maximum(np.linalg.norm(rim_dirs, axis=-1, keepdims=True), 1e-8)

    # Slerp from apex_dir (0, 1, 0) to each rim_dir along meridian s in [0, 1]
    s_outer = np.linspace(0.0, 1.0, n_outer + 1)
    s_outer = 0.5 - 0.5 * np.cos(s_outer * math.pi)

    outer_pts = np.zeros((n_outer + 1, n_cols + 1, 3), dtype=np.float64)
    for j in range(n_cols + 1):
        rd = rim_dirs[j]
        dot_a = max(-0.9999, min(0.9999, float(np.dot(apex_dir, rd))))
        omega = math.acos(dot_a)
        sin_o = math.sin(omega)
        for i, s in enumerate(s_outer):
            if omega < 1e-5:
                d = apex_dir
            else:
                w0 = math.sin((1.0 - s) * omega) / sin_o
                w1 = math.sin(s * omega) / sin_o
                d = w0 * apex_dir + w1 * rd
                d /= max(np.linalg.norm(d), 1e-8)
            outer_pts[i, j] = eval_dome_direction(d)

    # Compute outward normal and meridian tangent at rim edge for the U-channel rubber gasket trim
    rim_pos = outer_pts[n_outer]
    rim_tan = outer_pts[n_outer] - outer_pts[n_outer - 1]
    rim_tan /= np.maximum(np.linalg.norm(rim_tan, axis=-1, keepdims=True), 1e-8)

    az_tan = np.zeros_like(rim_pos)
    for j in range(n_cols + 1):
        jm = (j - 1) % n_cols
        jp = (j + 1) % n_cols
        v = rim_pos[jp] - rim_pos[jm]
        az_tan[j] = v / max(np.linalg.norm(v), 1e-8)

    rim_nrm = np.cross(az_tan, rim_tan)
    rim_nrm /= np.maximum(np.linalg.norm(rim_nrm, axis=-1, keepdims=True), 1e-8)
    radial = rim_pos - DOME_CENTER[None, :]
    rim_nrm[np.sum(rim_nrm * radial, axis=-1) < 0] *= -1.0

    # Orthonormalize rim_tan perpendicular to rim_nrm so gasket cross-section is uniform everywhere
    rim_tan = rim_tan - rim_nrm * np.sum(rim_tan * rim_nrm, axis=-1, keepdims=True)
    rim_tan /= np.maximum(np.linalg.norm(rim_tan, axis=-1, keepdims=True), 1e-8)

    # Shell thickness & protruding matte grey rubber U-channel trim (like Nano Banana reference!)
    wall_thick = 0.0086
    gasket_proud_out = 0.0018   # rubber lip slightly raised above green shell
    gasket_lip_fwd = 0.0052     # rubber gasket rounded front lip depth

    # Build rings and UVs cleanly.
    # Important: separate outer rind ring vertices vs gasket vertices at the seam so the outer rind
    # uses true 3D spherical UVs while the gasket & lining use crisp parametric trim UVs!
    rings = []
    ring_uv_modes = []  # ("rind", None) or ("band", v_val)

    # 1. Outer watermelon rind shell (rings 0 .. n_outer)
    for i in range(n_outer + 1):
        rings.append(outer_pts[i])
        ring_uv_modes.append(("rind", 0.0))

    # 2. Matte grey rubber U-channel gasket wrapping from outer edge -> proud bead -> front edge -> inner edge
    #    Duplicate boundary ring at outer edge so UV switches cleanly from rind [0..0.72] to trim [0.72..0.86]
    gasket_center = rim_pos - rim_nrm * (wall_thick * 0.5)
    for k in range(n_gasket + 1):
        t = k / float(n_gasket)
        alpha = t * math.pi  # 0 = outer shell surface, pi/2 = front lip apex, pi = inner shell surface
        # Slight raised rubber lip stepping cleanly out from outer shell
        step_out = gasket_proud_out * math.sin(min(1.0, t * 2.0) * math.pi * 0.85) * (1.0 - 0.7 * t)
        p = (
            gasket_center
            + rim_nrm * (math.cos(alpha) * (wall_thick * 0.5) + step_out)
            + rim_tan * (math.sin(alpha) * gasket_lip_fwd)
        )
        rings.append(p)
        ring_uv_modes.append(("band", 0.722 + 0.136 * t))

    # 3. Inner dark padded shell returning from inner rim back up to inner crown apex
    #    Duplicate boundary ring at inner edge for crisp UV transition from trim [0.72..0.86] to lining [0.86..1.0]
    for k in range(n_inner + 1):
        t = k / float(n_inner)
        s_in = 1.0 - t
        ring = np.zeros((n_cols + 1, 3), dtype=np.float64)
        for j in range(n_cols + 1):
            rd = rim_dirs[j]
            dot_a = max(-0.9999, min(0.9999, float(np.dot(apex_dir, rd))))
            omega = math.acos(dot_a)
            sin_o = math.sin(omega)
            if omega < 1e-5:
                d = apex_dir
            else:
                w0 = math.sin((1.0 - s_in) * omega) / sin_o
                w1 = math.sin(s_in * omega) / sin_o
                d = w0 * apex_dir + w1 * rd
                d /= max(np.linalg.norm(d), 1e-8)
            op = eval_dome_direction(d)
            rad = op - DOME_CENTER
            n_out = rad / max(np.linalg.norm(rad), 1e-8)
            inset = wall_thick * (1.0 - 0.12 * t)
            ring[j] = op - n_out * inset
        rings.append(ring)
        ring_uv_modes.append(("band", 0.866 + 0.126 * t))

    grid = np.stack(rings, axis=0)  # [n_rings, n_cols + 1, 3]
    n_rings = grid.shape[0]
    stride = n_cols + 1

    # Indices where UV domain switches (don't emit degenerate zero-area triangles across duplicated boundary rings)
    uv_seam_after = {n_outer, n_outer + 1 + n_gasket}

    positions = []
    uvs = []
    for i in range(n_rings):
        mode, v_band = ring_uv_modes[i]
        for j in range(n_cols + 1):
            pt = grid[i, j]
            positions.append(pt)
            if mode == "rind":
                u_s, v_s = spherical_rind_uv(pt)
                # Ensure clean UV seam at j=0 (u=0) and j=n_cols (u=1) on back center
                if j == 0:
                    u_s = 0.0
                elif j == n_cols:
                    u_s = 1.0
                uvs.append([u_s, v_s])
            else:
                uvs.append([j / float(n_cols), v_band])

    positions = np.array(positions, dtype=np.float32)
    uvs = np.array(uvs, dtype=np.float32)

    indices = []
    for i in range(n_rings - 1):
        if i in uv_seam_after:
            continue
        for j in range(n_cols):
            a = i * stride + j
            b = (i + 1) * stride + j
            c = (i + 1) * stride + (j + 1)
            d = i * stride + (j + 1)
            indices.extend([a, c, b, a, d, c])
    indices = np.array(indices, dtype=np.uint32)

    # Verify outward triangle winding on front-center of outer shell
    mid_i = n_outer // 2
    mid_j = n_cols // 2  # front center
    a = mid_i * stride + mid_j
    b = (mid_i + 1) * stride + mid_j
    c = (mid_i + 1) * stride + (mid_j + 1)
    p0, p1, p2 = positions[a], positions[c], positions[b]
    if np.dot(np.cross(p1 - p0, p2 - p0), p0 - DOME_CENTER.astype(np.float32)) < 0:
        indices = indices.reshape(-1, 3)[:, [0, 2, 1]].reshape(-1)

    # Smooth vertex normals, welding the back azimuth seam, poles, AND UV-split rim boundaries
    normals = np.zeros_like(positions, dtype=np.float64)
    tris = indices.reshape(-1, 3)
    v0 = positions[tris[:, 0]].astype(np.float64)
    v1 = positions[tris[:, 1]].astype(np.float64)
    v2 = positions[tris[:, 2]].astype(np.float64)
    fn = np.cross(v1 - v0, v2 - v0)
    for k in range(3):
        np.add.at(normals, tris[:, k], fn)

    # Weld azimuth seam (j=0 and j=n_cols)
    for i in range(n_rings):
        i0 = i * stride
        i1 = i * stride + n_cols
        s = normals[i0] + normals[i1]
        normals[i0] = s
        normals[i1] = s
    # Weld outer & inner crown apex poles
    for pole_i in (0, n_rings - 1):
        sl = slice(pole_i * stride, (pole_i + 1) * stride)
        normals[sl] = np.sum(normals[sl], axis=0)

    nlen = np.linalg.norm(normals, axis=-1, keepdims=True)
    normals = (normals / np.maximum(nlen, 1e-8)).astype(np.float32)

    return positions, normals, uvs, indices


def write_glb(path: pathlib.Path, positions: np.ndarray, normals: np.ndarray, uvs: np.ndarray,
              indices: np.ndarray, png_bytes: bytes) -> None:
    def pad4(b: bytes, fill: bytes = b"\x00") -> bytes:
        rem = len(b) % 4
        return b if rem == 0 else b + fill * (4 - rem)

    pos_bytes = positions.astype("<f4").tobytes()
    nrm_bytes = normals.astype("<f4").tobytes()
    uv_bytes = uvs.astype("<f4").tobytes()
    idx_bytes = indices.astype("<u4").tobytes()

    chunks = []
    views = []

    def add_view(data: bytes, target: int | None = None) -> int:
        offset = sum(len(c) for c in chunks)
        padded = pad4(data)
        chunks.append(padded)
        view = {"buffer": 0, "byteOffset": offset, "byteLength": len(data)}
        if target is not None:
            view["target"] = target
        views.append(view)
        return len(views) - 1

    bv_pos = add_view(pos_bytes, 34962)
    bv_nrm = add_view(nrm_bytes, 34962)
    bv_uv = add_view(uv_bytes, 34962)
    bv_idx = add_view(idx_bytes, 34963)
    bv_img = add_view(png_bytes, None)
    bin_blob = b"".join(chunks)

    gltf = {
        "asset": {"version": "2.0", "generator": "ZZZ-Ellen-DesktopPet generate_watermelon_helmet.py"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"name": "WatermelonHelmet", "mesh": 0}],
        "meshes": [{
            "name": "WatermelonHelmet",
            "primitives": [{
                "attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2},
                "indices": 3,
                "material": 0,
                "mode": 4,
            }],
        }],
        "materials": [{
            "name": "WatermelonHelmet",
            "pbrMetallicRoughness": {
                "baseColorFactor": [1.0, 1.0, 1.0, 1.0],
                "baseColorTexture": {"index": 0},
                "metallicFactor": 0.0,
                "roughnessFactor": 0.65,
            },
            "extras": {"surface": 2},
        }],
        "textures": [{"source": 0, "sampler": 0}],
        "samplers": [{"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 33071}],
        "images": [{"bufferView": bv_img, "mimeType": "image/png", "name": "watermelon_helmet"}],
        "buffers": [{"byteLength": len(bin_blob)}],
        "bufferViews": views,
        "accessors": [
            {"bufferView": bv_pos, "componentType": 5126, "count": len(positions), "type": "VEC3",
             "min": positions.min(axis=0).tolist(), "max": positions.max(axis=0).tolist()},
            {"bufferView": bv_nrm, "componentType": 5126, "count": len(normals), "type": "VEC3"},
            {"bufferView": bv_uv, "componentType": 5126, "count": len(uvs), "type": "VEC2"},
            {"bufferView": bv_idx, "componentType": 5125, "count": len(indices), "type": "SCALAR"},
        ],
    }

    json_bytes = pad4(json.dumps(gltf, separators=(",", ":")).encode("utf-8"), b" ")
    total_len = 12 + 8 + len(json_bytes) + 8 + len(bin_blob)
    header = struct.pack("<III", 0x46546C67, 2, total_len)
    chunk0 = struct.pack("<II", len(json_bytes), 0x4E4F534A) + json_bytes
    chunk1 = struct.pack("<II", len(bin_blob), 0x004E4942) + bin_blob

    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(header + chunk0 + chunk1)


def main() -> None:
    parser = argparse.ArgumentParser(description="Generate Ellen's optional watermelon helmet GLB.")
    parser.add_argument(
        "--output",
        type=pathlib.Path,
        default=pathlib.Path("assets/ellen/models/accessories/watermelon_helmet.glb"),
        help="Output GLB path",
    )
    parser.add_argument(
        "--save-texture",
        type=pathlib.Path,
        default=None,
        help="Optional path to also write the generated albedo PNG for inspection",
    )
    args = parser.parse_args()

    png_bytes = generate_watermelon_texture(1024)
    if args.save_texture is not None:
        args.save_texture.parent.mkdir(parents=True, exist_ok=True)
        args.save_texture.write_bytes(png_bytes)

    positions, normals, uvs, indices = build_helmet_mesh()
    write_glb(args.output, positions, normals, uvs, indices, png_bytes)
    print(
        f"Wrote {args.output} ({args.output.stat().st_size / 1024:.1f} KiB): "
        f"{len(positions)} verts, {len(indices) // 3} tris, "
        f"bounds min={positions.min(0).round(4).tolist()} max={positions.max(0).round(4).tolist()}"
    )


if __name__ == "__main__":
    main()
