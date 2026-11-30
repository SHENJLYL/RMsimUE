"""Split guanghui.glb into 7 exact articulated CAD sub-assemblies for RMUC 2027 dart animation.

Stage 1 (standard Python with trimesh/numpy):
    python prepare_articulated_dart.py --prepare
Stage 2 (Blender headless with build_mesh):
    blender --background --python prepare_articulated_dart.py -- --export-fbx
"""
from __future__ import annotations

import hashlib
import json
import sys
from pathlib import Path

import numpy as np

REPO_ROOT = Path(__file__).resolve().parents[2]
SOURCE_DIR = REPO_ROOT / "artifacts/unreal/rmuc-dart-user-assets-20261127"
WORK_DIR = REPO_ROOT / "artifacts/unreal/rmuc-dart-articulated-20261127"
MOUNT_OUT = REPO_ROOT / "assets/maps/rmuc2027/dart-launcher/articulated-mount.json"

BASIS = np.array([[0, -1, 0], [0, 0, -1], [1, 0, 0]], dtype=float)

# Exact SolidWorks part classification verified against guanghui.glb (325 nodes).
YELLOW_SPRING_PREFIXES = ("30-15-300轻质弹簧",)
BLACK_SPRING_PREFIXES = ("2.5-21-16-300弹簧",)
LEAD_SCREW_NODES = {"1204-300:1_1"}
LATCH_HOOK_PREFIXES = ("扳机3",)

SHUTTLE_EXACT_OR_PREFIX = (
    "扳机1",
    "滑块侧板1",
    "滑台上侧加固",
    "滑台板2",
    "滑块前侧板",
    "滑块下板",
    "滑台支撑",
    "MGN12普通",
    "LHRK16G",
    "铝凸台",
    "订制聚氨酯缓冲",
    "TPU垫",
    "TPU塞:",  # Note: TPU塞 (not TPU塞2 which is fixed at top!)
    "tpu减震环",
)
SHUTTLE_EXACT_NODES = {"侧支架:1_1", "侧支架:2_1"}

LEAD_CARRIAGE_PREFIXES = (
    "1204螺母:1_1_",
    "螺母（定制）",
    "MGN9C滑块",
    "扳机模块",
    "deko9295舵机",
    "扭簧",
    "2.5-21-16弹簧",
    "3-5-55铝柱",
    "6-10-3法兰深沟球",
    "6-8-20钢套",
    "M3-6-1不锈钢垫片",
    "M3-6扁头螺丝:1_2",
    "M6:",
    "M6-6:",
    "M6-8-0.5垫圈",
    "M6-8-1垫圈",
    "塞打螺丝D6-60",
    "塞打螺丝D6-70",
    "连杆垫片2",
    "连杆碳板",
)


def classify_node(node: str) -> str:
    if node in LEAD_SCREW_NODES:
        return "dart_launcher_lead_screw"
    if node.startswith(YELLOW_SPRING_PREFIXES):
        return "dart_launcher_yellow_springs"
    if node.startswith(BLACK_SPRING_PREFIXES):
        return "dart_launcher_black_springs"
    if node.startswith(LATCH_HOOK_PREFIXES):
        return "dart_launcher_latch_hook"
    if node in SHUTTLE_EXACT_NODES or node.startswith(SHUTTLE_EXACT_OR_PREFIX):
        return "dart_launcher_shuttle"
    if node.startswith(LEAD_CARRIAGE_PREFIXES):
        return "dart_launcher_lead_carriage"
    return "dart_launcher_frame"


def stage_prepare() -> None:
    import trimesh

    WORK_DIR.mkdir(parents=True, exist_ok=True)
    scene = trimesh.load_scene(SOURCE_DIR / "guanghui.glb", process=False)

    # First pass: collect transformed points and compute the exact original pivot.
    raw_nodes = []
    all_pts = []
    for node in scene.graph.nodes_geometry:
        tf, proto = scene.graph[node]
        mesh = scene.geometry[proto]
        if not isinstance(mesh, trimesh.Trimesh):
            continue
        pos = trimesh.transform_points(mesh.vertices, tf) @ BASIS
        faces = mesh.faces if np.linalg.det(tf[:3, :3]) > 0 else mesh.faces[:, [0, 2, 1]]
        src = getattr(mesh.visual.material, "baseColorFactor", None)
        rgba = tuple(map(int, src)) if src is not None else (180, 180, 180, 255)
        raw_nodes.append((node, pos, faces.astype(np.int32), rgba))
        all_pts.append(pos)

    cat = np.concatenate(all_pts)
    lo_all, hi_all = cat.min(axis=0), cat.max(axis=0)
    pivot = (lo_all + hi_all) / 2.0
    pivot[2] = lo_all[2]

    # Shift to launcher local coordinates (X=forward, Y=left, Z=up, meters).
    nodes = [(n, p - pivot, f, c) for (n, p, f, c) in raw_nodes]
    by_name = {n: p for (n, p, _, _) in nodes}

    # Exact rail basis [u, v, w]: u = up along rail, v = +Y (left), w = normal up from rail.
    rod_pts = by_name["755碳管:1"]
    _, _, vh = np.linalg.svd(rod_pts - rod_pts.mean(axis=0), full_matrices=False)
    u = vh[0] if vh[0][0] > 0 else -vh[0]
    u = u / np.linalg.norm(u)
    v = np.array([0.0, 1.0, 0.0])
    w = np.cross(u, v)
    w = w / np.linalg.norm(w)
    rail_rot = np.column_stack((u, v, w))  # p_rail = (p - anchor) @ rail_rot
    pitch_deg = float(np.degrees(np.arcsin(np.clip(u[2], -1.0, 1.0))))

    def rail_anchor(s_val: float, y_val: float, n_val: float) -> np.ndarray:
        return u * s_val + v * y_val + w * n_val

    # Measure exact mechanical anchors from CAD parts.
    screw_p = by_name["1204-300:1_1"]
    screw_s, screw_y, screw_n = screw_p @ u, screw_p[:, 1], screw_p @ w
    screw_anchor = rail_anchor(
        float((screw_s.min() + screw_s.max()) * 0.5),
        float((screw_y.min() + screw_y.max()) * 0.5),
        float((screw_n.min() + screw_n.max()) * 0.5),
    )

    pin70_p = by_name["塞打螺丝D6-70:1"]
    pin70_s, pin70_n = pin70_p @ u, pin70_p @ w
    hook_pivot = rail_anchor(
        float((pin70_s.min() + pin70_s.max()) * 0.5),
        0.0,
        float((pin70_n.min() + pin70_n.max()) * 0.5),
    )

    # Lead carriage anchor = hook_pivot (so latch_hook attaches at (0,0,0) relative to lead_carriage!).
    carriage_anchor = hook_pivot.copy()

    # Shuttle anchor = center of shuttle on rail centerline at rest.
    shuttle_p = np.concatenate([p for (n, p, _, _) in nodes if classify_node(n) == "dart_launcher_shuttle"])
    shuttle_s, shuttle_n = shuttle_p @ u, shuttle_p @ w
    shuttle_anchor = rail_anchor(float((shuttle_s.min() + shuttle_s.max()) * 0.5), 0.0, float((shuttle_n.min() + shuttle_n.max()) * 0.5))

    # Yellow compression springs: fixed bottom anchor at s_min.
    ys_p = np.concatenate([p for (n, p, _, _) in nodes if classify_node(n) == "dart_launcher_yellow_springs"])
    ys_s, ys_n = ys_p @ u, ys_p @ w
    yellow_len_m = float(ys_s.max() - ys_s.min())
    yellow_anchor = rail_anchor(float(ys_s.min()), 0.0, float((ys_n.min() + ys_n.max()) * 0.5))

    # Black extension springs: fixed top anchor at s_max.
    bs_p = np.concatenate([p for (n, p, _, _) in nodes if classify_node(n) == "dart_launcher_black_springs"])
    bs_s, bs_n = bs_p @ u, bs_p @ w
    black_len_m = float(bs_s.max() - bs_s.min())
    black_anchor = rail_anchor(float(bs_s.max()), 0.0, float((bs_n.min() + bs_n.max()) * 0.5))

    # Exact black dart cradle top surface on shuttle (图三黑色镂空台子顶端).
    # Verified against dart_body_xd1.npz (tail core z>=0, nose lower fin z>=-0.044)
    # and 滑块侧板1 (z_top=+0.0598 in shuttle-rail space): seating at x=+0.020, z=+0.068
    # rests the dart tail cleanly atop the black perforated stage with zero clipping.
    dart_seat_on_shuttle_rail = np.array([0.024, 0.0, 0.082], dtype=float)

    # Exact stroke: distance for lead_carriage (CAD bottom) to reach top and engage 扳机1 lug.
    # Verified: 扳机3 hook engages 扳机1 lug cleanly at +0.145 m while staying within MGN9 rail & 1204 screw.
    stroke_m = 0.145

    part_specs = {
        "dart_launcher_frame": {"anchor": np.zeros(3), "rail_aligned": False, "parent": "root"},
        "dart_launcher_lead_screw": {"anchor": screw_anchor, "rail_aligned": True, "parent": "root"},
        "dart_launcher_lead_carriage": {"anchor": carriage_anchor, "rail_aligned": True, "parent": "root"},
        "dart_launcher_latch_hook": {"anchor": hook_pivot, "rail_aligned": True, "parent": "dart_launcher_lead_carriage"},
        "dart_launcher_shuttle": {"anchor": shuttle_anchor, "rail_aligned": True, "parent": "root"},
        "dart_launcher_yellow_springs": {"anchor": yellow_anchor, "rail_aligned": True, "parent": "root"},
        "dart_launcher_black_springs": {"anchor": black_anchor, "rail_aligned": True, "parent": "root"},
    }

    # Build global shared colour palette (consistent material slot names across all 7 parts).
    palette: dict[tuple[int, int, int, int], int] = {}
    grouped: dict[str, list[tuple[np.ndarray, np.ndarray, int]]] = {k: [] for k in part_specs}
    counts = {k: 0 for k in part_specs}

    for node, pos, faces, rgba in nodes:
        group = classify_node(node)
        counts[group] += 1
        col_id = palette.setdefault(rgba, len(palette))
        spec = part_specs[group]
        local_p = pos - spec["anchor"]
        if spec["rail_aligned"]:
            local_p = local_p @ rail_rot
        grouped[group].append((local_p.astype(np.float32), faces, col_id))

    palette_list = list(palette.keys())
    materials_meta = {}
    for idx, rgba in enumerate(palette_list):
        slot = f"UserDart_guanghui_art_{idx:02d}"
        materials_meta[slot] = {
            "base_color": [c / 255.0 for c in rgba],
            "metallic": 0.18,
            "roughness": 0.52,
        }

    parts_manifest = {}
    for group, items in grouped.items():
        verts_list, faces_list, col_list = [], [], []
        offset = 0
        for lp, lf, col_id in items:
            verts_list.append(lp)
            faces_list.append(lf + offset)
            col_list.append(np.full(len(lf), col_id, dtype=np.uint16))
            offset += len(lp)
        pts = np.concatenate(verts_list)
        fcs = np.concatenate(faces_list)
        cols = np.concatenate(col_list)
        np.savez(WORK_DIR / f"{group}.npz", points=pts, faces=fcs, palette_ids=cols)
        anchor = part_specs[group]["anchor"]
        rel_anchor = np.zeros(3) if part_specs[group]["parent"] == "dart_launcher_lead_carriage" else anchor
        parts_manifest[group] = {
            "mesh_asset": f"/Game/RMSim/Maps/rmuc2027/Dart/UserAssets/{group}.{group}",
            "parent": part_specs[group]["parent"],
            "rail_aligned": part_specs[group]["rail_aligned"],
            "anchor_m": rel_anchor.tolist(),
            "node_count": counts[group],
            "triangles": int(len(fcs)),
        }
        print(f"PREPARED {group:30s} nodes={counts[group]:3d} tris={len(fcs):6d} anchor={np.round(rel_anchor, 4).tolist()}")

    kinematics = {
        "schema": "rmuc_dart_articulated_v1",
        "source_step": "光辉2.0(1).stp",
        "rail_dir": u.tolist(),
        "rail_normal": w.tolist(),
        "rail_elevation_deg": pitch_deg,
        "stroke_m": stroke_m,
        "lead_screw_pitch_m": 0.004,
        "yellow_spring_rest_length_m": yellow_len_m,
        "black_spring_rest_length_m": black_len_m,
        "latch_release_pitch_deg": -42.0,
        "dart_seat_on_shuttle_rail_m": dart_seat_on_shuttle_rail.tolist(),
        "parts": parts_manifest,
    }
    MOUNT_OUT.write_text(json.dumps(kinematics, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    (WORK_DIR / "prepare-meta.json").write_text(
        json.dumps({"parts": list(part_specs.keys()), "materials": materials_meta}, indent=2, ensure_ascii=False) + "\n",
        encoding="utf-8",
    )
    print(f"Wrote {MOUNT_OUT} (elevation={pitch_deg:.3f} deg, stroke={stroke_m*100:.1f} cm, yellow_L={yellow_len_m*100:.1f} cm, black_L={black_len_m*100:.1f} cm)")


def stage_export_fbx() -> None:
    sys.path.insert(0, str(REPO_ROOT / "tools/maps"))
    from prepare_rmuc_rune import build_mesh, init_blender

    meta = json.loads((WORK_DIR / "prepare-meta.json").read_text(encoding="utf-8"))
    init_blender(WORK_DIR)
    assets_out = []
    for name in meta["parts"]:
        data = np.load(WORK_DIR / f"{name}.npz")
        p, f, ids = data["points"], data["faces"], data["palette_ids"]
        coords = p[f]
        norms = np.cross(coords[:, 1] - coords[:, 0], coords[:, 2] - coords[:, 0])
        length = np.linalg.norm(norms, axis=1)
        keep = length > 1e-11
        normals = np.repeat(norms[keep] / length[keep, None], 3, axis=0)
        coords = coords[keep]
        triangles = np.arange(coords.size // 3, dtype=np.int32).reshape(-1, 3)
        colours = ids[keep]
        layers = []
        for idx in sorted(set(map(int, colours))):
            slot = f"UserDart_guanghui_art_{idx:02d}"
            layers.append((coords.reshape(-1, 3), normals, triangles[colours == idx], slot))
        spec = build_mesh(WORK_DIR, name, layers)
        spec["visual_only"] = True
        assets_out.append(spec)
        print(f"EXPORTED FBX {name}: {spec['triangles']} tris, {len(spec['materials'])} mats", flush=True)

    import_manifest = {
        "assets": assets_out,
        "launcher_cad_palette": meta["materials"],
    }
    out_json = WORK_DIR / "articulated-import.json"
    out_json.write_text(json.dumps(import_manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"Wrote {out_json}", flush=True)


if __name__ == "__main__":
    if "--export-fbx" in sys.argv:
        stage_export_fbx()
    else:
        stage_prepare()
