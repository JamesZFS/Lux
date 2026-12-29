"""Build and bake the Cornell Box smoke asset in Blender's Z-up coordinates."""

import argparse
import json
import shutil
import struct
import sys
from pathlib import Path

import bpy
from mathutils import Vector


def box(name, center, size):
    bpy.ops.mesh.primitive_cube_add(size=1, location=center)
    mesh = bpy.context.object
    mesh.name = name
    mesh.dimensions = size
    bpy.ops.object.transform_apply(location=False, rotation=False, scale=True)
    return mesh


def mesh_object(name, positions, indices):
    mesh = bpy.data.meshes.new(name)
    mesh.from_pydata(positions, [], indices)
    mesh.update()
    obj = bpy.data.objects.new(name, mesh)
    bpy.context.collection.objects.link(obj)
    return obj


def import_fire_pit(path):
    bpy.ops.wm.ply_import(filepath=str(path), merge_verts=False)
    obj = bpy.context.object
    # The fixture's shared PLY stores per-vertex UVs as u/v, which Blender's importer skips.
    with path.open("rb") as stream:
        while line := stream.readline():
            if line == b"end_header\n":
                break
        vertex = struct.Struct("<8f")
        data = stream.read(len(obj.data.vertices) * vertex.size)
    uvs = [values[-2:] for values in vertex.iter_unpack(data)]
    layer = obj.data.uv_layers.new()
    for loop in obj.data.loops:
        layer.uv[loop.index].vector = uvs[loop.vertex_index]
    return obj


def assign_material(obj, definition, emission, root):
    material = bpy.data.materials.new(obj.name)
    material.use_nodes = True
    shader = material.node_tree.nodes.get("Principled BSDF")
    reflectance = (*definition.get("reflectance", [1, 1, 1]), 1)
    shader.inputs["Base Color"].default_value = reflectance
    material.diffuse_color = reflectance
    if "texture" in definition:
        albedo = material.node_tree.nodes.new("ShaderNodeTexImage")
        albedo.image = bpy.data.images.load(str(root / definition["texture"]["file"]))
        albedo.image.pack()
        material.node_tree.links.new(
            albedo.outputs["Color"], shader.inputs["Base Color"]
        )
    if emission is not None:
        shader.inputs["Emission Color"].default_value = (*emission, 1)
        shader.inputs["Emission Strength"].default_value = 1
    obj.data.materials.append(material)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("scene", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--frame", type=int, default=52)
    parser.add_argument("--resolution", type=int, default=104)
    parser.add_argument(
        "--setup-only",
        action="store_true",
        help="Save the Blender scene without baking",
    )
    args = parser.parse_args(sys.argv[sys.argv.index("--") + 1 :])
    args.output.mkdir(parents=True, exist_ok=True)
    bpy.ops.wm.read_factory_settings(use_empty=True)

    scene = bpy.context.scene
    native = json.loads(args.scene.read_text())
    root = args.scene.resolve().parent
    for item in native["scene"]:
        if item["type"] != "mesh":
            continue
        name = item["material"]
        definition = native["materials"][name]
        if definition["type"] == "null":
            continue
        if "file" in item:
            obj = import_fire_pit(root / item["file"])
        else:
            positions, indices = item["positions"], item["indices"]
            vertices = [positions[i : i + 3] for i in range(0, len(positions), 3)]
            obj = mesh_object(
                name, vertices, [indices[i : i + 3] for i in range(0, len(indices), 3)]
            )
        assign_material(obj, definition, item.get("emission"), root)

    bpy.ops.object.camera_add(location=native["camera"]["origin"])
    camera = bpy.context.object
    direction = Vector(native["camera"]["target"]) - camera.location
    camera.rotation_euler = direction.to_track_quat("-Z", "Y").to_euler()
    camera.data.lens_unit = "FOV"
    camera.data.angle = 0.3403392
    scene.camera = camera
    scene.render.resolution_x = scene.render.resolution_y = 1024
    scene.render.resolution_percentage = 100

    bpy.ops.mesh.primitive_uv_sphere_add(
        segments=16, ring_count=12, radius=1, location=(0, 0, 0.15)
    )
    source = bpy.context.object
    source.name = "Smoke source"
    source.scale = (0.095, 0.08, 0.075)
    bpy.ops.object.transform_apply(location=False, rotation=False, scale=True)
    flow = source.modifiers.new("Smoke inflow", "FLUID")
    flow.fluid_type = "FLOW"
    flow.flow_settings.flow_type = "SMOKE"
    flow.flow_settings.flow_behavior = "INFLOW"
    flow.flow_settings.density = 0.8
    flow.flow_settings.temperature = 1.15
    for frame, x in [(1, -0.065), (18, 0.07), (38, -0.055), (58, 0.055)]:
        source.location.x = x
        source.keyframe_insert(data_path="location", frame=frame)
    source.hide_render = True

    bpy.ops.object.effector_add(type="TURBULENCE", location=(0, 0, 0.74))
    turbulence = bpy.context.object
    turbulence.name = "Plume turbulence"
    turbulence.field.strength = 0.65
    turbulence.field.size = 0.32

    domain = box("Smoke domain", (0, 0, 0.92), (1.36, 1.20, 1.78))
    modifier = domain.modifiers.new("Gas simulation", "FLUID")
    modifier.fluid_type = "DOMAIN"
    settings = modifier.domain_settings
    settings.domain_type = "GAS"
    settings.resolution_max = args.resolution
    settings.vorticity = 0.64
    settings.use_dissolve_smoke = True
    settings.dissolve_speed = 45
    settings.cache_type = "ALL"
    settings.cache_frame_start = 1
    settings.cache_frame_end = args.frame
    settings.cache_data_format = "OPENVDB"
    settings.cache_directory = "//cache"
    scene.frame_start = 1
    scene.frame_end = args.frame
    bpy.ops.wm.save_as_mainfile(filepath=str(args.output / "cbox-smoke.blend"))
    if args.setup_only:
        return
    bpy.ops.fluid.bake_all()
    cache = args.output / "cache" / "data"
    smoke = next(cache.glob(f"*{args.frame:04d}.vdb"), None)
    if smoke is None:
        raise RuntimeError(f"No smoke grid for frame {args.frame} in {cache}")
    shutil.copyfile(smoke, args.output / "smoke.vdb")


if __name__ == "__main__":
    main()
