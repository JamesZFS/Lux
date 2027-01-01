"""Bake two reproducible Mantaflow fire fixtures in Blender's Z-up coordinates."""

import argparse
import math
import random
import shutil
import sys
from pathlib import Path

import bpy
from mathutils import Vector


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("fixture", choices=("cbox-flame", "fire"))
    parser.add_argument("output", type=Path)
    parser.add_argument("--frame", type=int)
    parser.add_argument("--resolution", type=int)
    parser.add_argument("--noise-upres", type=int, default=2)
    args = parser.parse_args(sys.argv[sys.argv.index("--") + 1 :])
    args.output = args.output.resolve()
    args.output.mkdir(parents=True, exist_ok=True)
    bpy.ops.wm.read_factory_settings(use_empty=True)
    box = args.fixture == "cbox-flame"
    frame = args.frame or (56 if box else 43)
    resolution = args.resolution or (92 if box else 108)
    size = (1.35, 1.18, 1.95) if box else (3.3, 1.55, 2.45)
    center = (0, 0, size[2] / 2 - 0.025)
    scene = bpy.context.scene
    rng = random.Random(13)

    def inflow(position, radii, index):
        bpy.ops.mesh.primitive_uv_sphere_add(
            segments=16, ring_count=12, radius=1, location=position
        )
        source = bpy.context.object
        source.name = f"Flame inflow {index + 1}"
        source.scale = radii
        bpy.ops.object.transform_apply(location=False, rotation=False, scale=True)
        modifier = source.modifiers.new("Fire and smoke inflow", "FLUID")
        modifier.fluid_type = "FLOW"
        flow = modifier.flow_settings
        flow.flow_type = "BOTH"
        flow.flow_behavior = "INFLOW"
        flow.density = 0.8 if box else 0.34
        flow.fuel_amount = rng.uniform(0.72, 1.35)
        flow.temperature = 1.0
        flow.surface_distance = 1.1
        source.hide_render = True
        for time in (1, 13, 26, 40, 56):
            source.location.x = position[0] + rng.uniform(-0.027, 0.027)
            source.location.y = position[1] + rng.uniform(-0.025, 0.025)
            source.keyframe_insert(data_path="location", frame=time)

    for i in range(5 if box else 11):
        if box:
            angle = i * 2 * math.pi / 5
            pos = (0.105 * math.cos(angle), 0.095 * math.sin(angle), 0.055)
            radius = (0.09, 0.084, 0.067)
        else:
            pos = (-1.38 + i * 0.253, rng.uniform(-0.24, 0.24), rng.uniform(0.04, 0.14))
            radius = (
                rng.uniform(0.19, 0.29),
                rng.uniform(0.17, 0.24),
                rng.uniform(0.105, 0.17),
            )
        inflow(pos, radius, i)

    bpy.ops.object.effector_add(type="TURBULENCE", location=(0, 0, 0.66))
    turbulence = bpy.context.object
    turbulence.field.strength = 0.62 if box else 0.82
    turbulence.field.size = 0.48

    bpy.ops.mesh.primitive_cube_add(size=1, location=center)
    domain = bpy.context.object
    domain.name = "Fire domain"
    domain.dimensions = size
    bpy.ops.object.transform_apply(location=False, rotation=False, scale=True)
    modifier = domain.modifiers.new("Mantaflow gas", "FLUID")
    modifier.fluid_type = "DOMAIN"
    settings = modifier.domain_settings
    settings.domain_type = "GAS"
    settings.resolution_max = resolution
    settings.vorticity = 0.57 if box else 0.68
    settings.flame_vorticity = 0.73 if box else 0.92
    settings.burning_rate = 0.85 if box else 0.69
    settings.flame_ignition = 1.2
    settings.flame_max_temp = 2.1
    settings.flame_smoke = 0.72 if box else 0.43
    settings.use_dissolve_smoke = True
    settings.dissolve_speed = 45 if box else 32
    settings.cache_type = "ALL"
    settings.cache_frame_start = 1
    settings.cache_frame_end = frame
    settings.cache_data_format = "OPENVDB"
    settings.cache_noise_format = "OPENVDB"
    settings.cache_directory = "//cache"
    settings.use_noise = args.noise_upres > 1
    if settings.use_noise:
        settings.noise_scale = args.noise_upres
        settings.noise_strength = 0.62 if box else 0.78
    scene.frame_start = 1
    scene.frame_end = frame

    eye, target = (
        ((0, -6.8, 1), (0, 0, 1)) if box else ((2.65, -5.3, 1.46), (0, 0, 0.83))
    )
    bpy.ops.object.camera_add(location=eye)
    camera = bpy.context.object
    camera.rotation_euler = (
        (Vector(target) - camera.location).to_track_quat("-Z", "Y").to_euler()
    )
    scene.camera = camera
    bpy.ops.wm.save_as_mainfile(filepath=str(args.output / f"{args.fixture}.blend"))
    bpy.context.view_layer.objects.active = domain
    bpy.ops.fluid.bake_all()
    cache = args.output / "cache"
    base = next((cache / "data").glob(f"*{frame:04d}.vdb"))
    shutil.copyfile(base, args.output / "base.vdb")
    noise = next((cache / "noise").glob(f"*{frame:04d}.vdb"), None)
    if noise is not None:
        shutil.copyfile(noise, args.output / "detail.vdb")


if __name__ == "__main__":
    main()
