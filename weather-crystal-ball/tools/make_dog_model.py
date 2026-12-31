#!/usr/bin/env python3
"""Build the diorama dog model from the reference GLBs in ref/.

Usage (from the project root):
    blender -b --python tools/make_dog_model.py -- <out.glb> [decimate_ratio]

The three files ref/dog-animated-{trot,jump,run}.glb share one mesh, one
skeleton and one skin; they only differ in their animation. This script
loads the trot file as the base, imports the jump and run files only for
their actions, decimates the mesh to reduce triangle count, keeps only the
base-colour texture and exports a single GLB with all three animations.
"""
import os
import sys

import bpy


def main():
    argv = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
    if not argv:
        raise SystemExit("usage: blender -b --python tools/make_dog_model.py -- <out.glb> [ratio]")
    out_glb = os.path.abspath(argv[0])
    ratio = float(argv[1]) if len(argv) > 1 else 0.5
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    ref = os.path.join(root, "ref")
    os.makedirs(os.path.dirname(out_glb), exist_ok=True)

    # --- 1. base file (trot: mesh, rig and Trot action) ---
    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.ops.import_scene.gltf(filepath=os.path.join(ref, "dog-animated-trot.glb"))
    for name in ["Icosphere"]:
        o = bpy.data.objects.get(name)
        if o:
            bpy.data.objects.remove(o, do_unlink=True)

    arm = bpy.data.objects["Armature"]
    obj = bpy.data.objects["mesh_0"]
    bpy.context.scene.render.fps = 24
    base_actions = {a.name: a for a in bpy.data.actions}

    # --- 2. jump and run files contribute their actions only ---
    for src in ("dog-animated-jump.glb", "dog-animated-run.glb"):
        before = set(bpy.data.objects)
        bpy.ops.import_scene.gltf(filepath=os.path.join(ref, src))
        for o in [o for o in bpy.data.objects if o not in before]:
            bpy.data.objects.remove(o, do_unlink=True)
    # drop any action that came from the base file besides Trot
    for a in list(bpy.data.actions):
        if a.name not in ("Jump", "Run", "Trot"):
            bpy.data.actions.remove(a)

    # --- 3. put all actions on the armature as NLA tracks for export ---
    ad = arm.animation_data
    ad.action = None
    for t in list(ad.nla_tracks):
        ad.nla_tracks.remove(t)
    order = ("Trot", "Run", "Jump")
    for aname in order:
        a = bpy.data.actions.get(aname)
        if a is None:
            raise SystemExit("missing action: " + aname)
        tr = ad.nla_tracks.new()
        tr.name = aname
        st = tr.strips.new(aname, int(round(a.frame_range[0])), a)
        try:
            st.action_slot = a.slots[0]
        except Exception as e:  # pragma: no cover - blender version detail
            print("slot err", e)

    # --- 4. retopo: collapse-decimate and keep at most 4 weights per vertex ---
    print("before:", len(obj.data.vertices), "verts", len(obj.data.polygons), "tris")
    mod = obj.modifiers.new("Decimate", "DECIMATE")
    mod.decimate_type = "COLLAPSE"
    mod.ratio = ratio
    mod.use_collapse_triangulate = True
    mod.use_symmetry = False
    with bpy.context.temp_override(object=obj, active_object=obj, selected_objects=[obj]):
        bpy.ops.object.modifier_move_up(modifier="Decimate")
        bpy.ops.object.modifier_apply(modifier="Decimate")
    bpy.context.view_layer.objects.active = obj
    obj.select_set(True)
    with bpy.context.temp_override(object=obj, active_object=obj, selected_objects=[obj]):
        bpy.ops.object.vertex_group_limit_total(group_select_mode="ALL", limit=4)
        bpy.ops.object.vertex_group_normalize_all(group_select_mode="ALL", lock_active=False)
    print("after:", len(obj.data.vertices), "verts", len(obj.data.polygons), "tris")

    # --- 5. material: keep only the base-colour texture ---
    mat = bpy.data.materials.get("Material_0")
    if mat and mat.use_nodes:
        nt = mat.node_tree
        bsdf = next((n for n in nt.nodes if n.type == "BSDF_PRINCIPLED"), None)
        base_link = next(
            (l for l in nt.links if l.to_node == bsdf and l.to_socket.name == "Base Color"), None)
        keep_img = base_link.from_node if base_link and base_link.from_node.type == "TEX_IMAGE" else None
        for l in list(nt.links):
            if l.to_node == bsdf and l.to_socket.name in ("Metallic", "Roughness", "Normal"):
                nt.links.remove(l)
        for n in list(nt.nodes):
            if n in (bsdf, keep_img) or n.type == "OUTPUT_MATERIAL":
                continue
            nt.nodes.remove(n)
        if bsdf:
            bsdf.inputs["Metallic"].default_value = 0.0
            bsdf.inputs["Roughness"].default_value = 0.9

    # --- 6. export ---
    bpy.ops.export_scene.gltf(
        filepath=out_glb, export_format="GLB", export_yup=True,
        export_texcoords=True, export_normals=True, export_tangents=False,
        export_materials="EXPORT", export_image_format="AUTO",
        export_skins=True, export_def_bones=False, export_all_influences=False,
        export_morph=False, export_apply=False,
        export_animations=True, export_animation_mode="ACTIONS",
        export_force_sampling=True, export_frame_range=False,
        export_optimize_animation_size=True, export_anim_slide_to_zero=True,
        export_reset_pose_bones=True, export_cameras=False, export_lights=False,
        export_vertex_color="NONE")
    print("exported", out_glb, os.path.getsize(out_glb), "bytes")


main()
