#!/usr/bin/env python3
"""Generate a Blender scene for judging lens distortion by eye.

  blender --background --python make-lens-test-scene.py -- out.blend

Builds a room of straight grid lines around the viewer. Straight lines are the
only reliable way to see residual distortion: curvature at the periphery is
obvious against them and invisible against organic content. Geometry rather
than a texture, so it shows up in Solid shading, which is what the VR viewport
runs fast enough to use.
"""
import sys

import bpy
import bmesh

ROOM = 4.0        # metres, half-extent
CELL = 0.25       # grid spacing
THICK = 0.006     # line thickness
EYE = 1.6         # nominal standing eye height

out = "lens-test.blend"
if "--" in sys.argv:
    rest = sys.argv[sys.argv.index("--") + 1:]
    if rest:
        out = rest[0]

# Clean slate.
bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene


def grid_plane(name, size, cells, location, rotation):
    """A subdivided plane turned into solid wire tubes."""
    mesh = bpy.data.meshes.new(name)
    obj = bpy.data.objects.new(name, mesh)
    scene.collection.objects.link(obj)

    bm = bmesh.new()
    bmesh.ops.create_grid(bm, x_segments=cells, y_segments=cells, size=size)
    bm.to_mesh(mesh)
    bm.free()

    obj.location = location
    obj.rotation_euler = rotation

    wf = obj.modifiers.new("Wireframe", "WIREFRAME")
    wf.thickness = THICK
    wf.use_replace = True
    return obj


cells = int((ROOM * 2) / CELL)
half = 1.5708  # pi/2

# Floor, ceiling and four walls, all centred on the viewer.
grid_plane("Floor", ROOM, cells, (0, 0, 0), (0, 0, 0))
grid_plane("Ceiling", ROOM, cells, (0, 0, ROOM), (0, 0, 0))
grid_plane("Wall_+Y", ROOM, cells, (0, ROOM, ROOM / 2), (half, 0, 0))
grid_plane("Wall_-Y", ROOM, cells, (0, -ROOM, ROOM / 2), (half, 0, 0))
grid_plane("Wall_+X", ROOM, cells, (ROOM, 0, ROOM / 2), (0, half, 0))
grid_plane("Wall_-X", ROOM, cells, (-ROOM, 0, ROOM / 2), (0, half, 0))

# Reference objects at known distances, to judge scale and depth as well as
# straightness. A correct FOV makes a 1m cube at 2m look like a 1m cube at 2m.
for i, dist in enumerate((1.0, 2.0, 4.0)):
    bpy.ops.mesh.primitive_cube_add(size=0.5, location=(0, dist, EYE))
    bpy.context.active_object.name = f"Ref_{dist}m"

# A sphere is the harshest test for chromatic aberration: a curved silhouette
# against the grid shows colour fringing clearly.
bpy.ops.mesh.primitive_uv_sphere_add(radius=0.35, location=(-1.2, 2.0, EYE))
bpy.context.active_object.name = "Sphere"
bpy.ops.object.shade_smooth()

# Put the viewport camera at eye height looking down +Y, so the VR landmark
# starts somewhere sensible.
bpy.ops.object.camera_add(location=(0, -0.5, EYE), rotation=(half, 0, 0))
scene.camera = bpy.context.active_object

bpy.ops.wm.save_as_mainfile(filepath=out)
print(f"wrote {out}: {len(scene.collection.objects)} objects, "
      f"{ROOM*2:.0f}m room, {CELL*100:.0f}cm grid")
