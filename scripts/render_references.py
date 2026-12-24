# Render all scenes with Mitsuba3 at a high sample count as the reference rendering.

from pathlib import Path
import subprocess
from xml.etree import ElementTree
from os import remove


mitsuba_exe = "mitsuba"
spp = 4096


scenes_dir = Path(__file__).parent.parent / "scenes"
for scene_dir in scenes_dir.iterdir():
    scene_file = scene_dir / "scene.xml"
    if not scene_file.exists():
        continue
    print(f"Rendering reference for scene {scene_dir.name}...")
    # Create a temporary xml file, replacing the sample_count's value with the spp
    tree = ElementTree.parse(scene_file)
    root = tree.getroot()
    for sample_count in root.iter("integer"):
        if sample_count.attrib.get("name") == "sample_count":
            sample_count.attrib["value"] = str(spp)
            break
    else:
        raise ValueError(f"Scene file {scene_file} does not contain an integer named 'sample_count'.")
    temp_scene_file = scene_dir / "temp_scene.xml"
    tree.write(temp_scene_file)
    outname = scene_dir / "reference.exr"
    # if outname.exists():
    #     print(f"Reference already exists at {outname}, skipping rendering.")
    #     continue
    # Mitsuba render
    subprocess.run([mitsuba_exe, temp_scene_file, "-o", outname], check=True)
    remove(temp_scene_file)
    print(f"Reference rendered at {outname}.")
