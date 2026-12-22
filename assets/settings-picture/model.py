# Blender (background): the h2nx Settings picture, an original handheld model as a hologram (h2nx, GPL-3.0).
import bpy, math, json, sys
from mathutils import Vector
from bpy_extras.object_utils import world_to_camera_view

argv = sys.argv[sys.argv.index('--') + 1:]
OUT, RES, SAMPLES = argv[0], int(argv[1]), int(argv[2])

bpy.ops.wm.read_factory_settings(use_empty=True)
sc = bpy.context.scene

def holo(name, strength=1.6, base=0.10):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    nt.nodes.clear()
    out = nt.nodes.new('ShaderNodeOutputMaterial')
    lw = nt.nodes.new('ShaderNodeLayerWeight'); lw.inputs['Blend'].default_value = 0.45
    pw = nt.nodes.new('ShaderNodeMath'); pw.operation = 'POWER'; pw.inputs[1].default_value = 2.2
    mr = nt.nodes.new('ShaderNodeMapRange')
    mr.inputs['To Min'].default_value = base; mr.inputs['To Max'].default_value = 0.95
    em = nt.nodes.new('ShaderNodeEmission')
    em.inputs['Color'].default_value = (0.45, 0.75, 1.0, 1.0); em.inputs['Strength'].default_value = strength
    tr = nt.nodes.new('ShaderNodeBsdfTransparent')
    mix = nt.nodes.new('ShaderNodeMixShader')
    nt.links.new(lw.outputs['Facing'], pw.inputs[0])
    nt.links.new(pw.outputs[0], mr.inputs['Value'])
    nt.links.new(mr.outputs['Result'], mix.inputs['Fac'])
    nt.links.new(tr.outputs[0], mix.inputs[1])
    nt.links.new(em.outputs[0], mix.inputs[2])
    nt.links.new(mix.outputs[0], out.inputs['Surface'])
    return m

M_BODY = holo('body', 1.3, 0.035)
M_SCREEN = holo('screen', 1.0, 0.06)
M_PART = holo('part', 1.6, 0.06)
M_LAYER = holo('layer', 1.0, 0.03)
M_LINE = holo('line', 3.2, 0.75)

def smooth(ctrl, n=10, closed=True):
    pts = ctrl + ctrl[:3] if closed else ctrl
    out = []
    m = len(ctrl)
    for i in range(m if closed else m - 1):
        p0, p1, p2, p3 = (pts[(i - 1) % len(pts)], pts[i], pts[i + 1], pts[i + 2]) if closed else \
            (ctrl[max(i - 1, 0)], ctrl[i], ctrl[i + 1], ctrl[min(i + 2, m - 1)])
        for k in range(n):
            t = k / n
            out.append(tuple(0.5 * (2 * p1[j] + (-p0[j] + p2[j]) * t + (2 * p0[j] - 5 * p1[j] + 4 * p2[j] - p3[j]) * t * t
                                    + (-p0[j] + 3 * p1[j] - 3 * p2[j] + p3[j]) * t ** 3) for j in (0, 1)))
    return out

def slab(name, outline, extrude, bevel, z, mat, x=0.0):
    cu = bpy.data.curves.new(name, 'CURVE')
    cu.dimensions = '2D'; cu.fill_mode = 'BOTH'
    cu.extrude = extrude; cu.bevel_depth = bevel; cu.bevel_resolution = 5
    sp = cu.splines.new('POLY'); sp.points.add(len(outline) - 1)
    for p, (u, v) in zip(sp.points, outline):
        p.co = (u, v, 0, 1)
    sp.use_cyclic_u = True
    ob = bpy.data.objects.new(name, cu); sc.collection.objects.link(ob)
    ob.location = (x, 0, z); ob.data.materials.append(mat)
    return ob

def rrect(w, h, r, n=8):
    pts = []
    for (cx, cy, a0) in ((w / 2 - r, h / 2 - r, 0), (-w / 2 + r, h / 2 - r, 90), (-w / 2 + r, -h / 2 + r, 180), (w / 2 - r, -h / 2 + r, 270)):
        for k in range(n + 1):
            a = math.radians(a0 + 90 * k / n)
            pts.append((cx + math.cos(a) * r, cy + math.sin(a) * r))
    return pts

def box(name, size, loc, mat, bevel=0.08):
    bpy.ops.mesh.primitive_cube_add(size=1, location=loc)
    ob = bpy.context.object; ob.name = name; ob.scale = size
    bpy.ops.object.transform_apply(scale=True)
    if bevel:
        b = ob.modifiers.new('b', 'BEVEL'); b.width = bevel; b.segments = 3
    ob.data.materials.append(mat)
    return ob

def cyl(name, r, h, loc, mat, bevel=0.06, verts=40):
    bpy.ops.mesh.primitive_cylinder_add(vertices=verts, radius=r, depth=h, location=loc)
    ob = bpy.context.object; ob.name = name
    if bevel:
        b = ob.modifiers.new('b', 'BEVEL'); b.width = bevel; b.segments = 3
    bpy.ops.object.shade_smooth()
    ob.data.materials.append(mat)
    return ob

def stick(name, x, y, z):
    cyl(name + '_base', 0.95, 0.18, (x, y, z + 0.09), M_PART, 0.05)
    cyl(name + '_neck', 0.45, 0.35, (x, y, z + 0.35), M_PART, 0)
    bpy.ops.mesh.primitive_torus_add(major_radius=0.62, minor_radius=0.2, location=(x, y, z + 0.62))
    t = bpy.context.object; t.name = name + '_cap'; bpy.ops.object.shade_smooth(); t.data.materials.append(M_PART)
    cyl(name + '_top', 0.6, 0.1, (x, y, z + 0.58), M_PART, 0.03)

# the body: the screen's slab
BW, BH = 15.0, 8.6
slab('body', rrect(BW, BH, 1.0), 0.35, 0.25, 0.0, M_BODY)
box('screen', (13.0, 7.2, 0.04), (0, 0, 0.62), M_SCREEN, 0)
bpy.ops.object.text_add(location=(0, -0.1, 0.66))
tx = bpy.context.object; tx.name = 'logo'
tx.data.body = 'h2nx'; tx.data.size = 3.4; tx.data.extrude = 0.03
tx.data.align_x = 'CENTER'; tx.data.align_y = 'CENTER'
tx.data.materials.append(M_LINE)

# the grips: thick and round, pulled a little away from the slab
GAP = 1.3
G = [(0, 4.3), (-2.8, 4.4), (-4.6, 3.4), (-5.5, 1.0), (-5.8, -2.2), (-5.4, -5.4), (-4.2, -7.4), (-2.6, -7.8),
     (-1.5, -6.8), (-0.9, -5.2), (-0.2, -4.3)]
gl = smooth(G)
slab('grip_l', gl, 0.6, 0.42, -0.12, M_BODY, -BW / 2 - GAP)
slab('grip_r', [(-u, v) for (u, v) in reversed(gl)], 0.6, 0.42, -0.12, M_BODY, BW / 2 + GAP)
GT = 0.88   # the grips' top
XL, XR = -BW / 2 - GAP, BW / 2 + GAP
stick('stick_l', XL - 2.7, 2.0, GT)
box('pad_a', (1.9, 0.62, 0.22), (XL - 2.9, -2.2, GT + 0.1), M_PART, 0.06)
box('pad_b', (0.62, 1.9, 0.22), (XL - 2.9, -2.2, GT + 0.1), M_PART, 0.06)
for (dx, dy) in ((0, 0.85), (0.85, 0), (0, -0.85), (-0.85, 0)):
    cyl('btn', 0.42, 0.26, (XR + 2.8 + dx, 2.1 + dy, GT + 0.12), M_PART, 0.07)
stick('stick_r', XR + 2.6, -2.4, GT)
box('shoulder_l', (3.0, 0.8, 0.8), (XL - 2.4, 4.45, 0.1), M_PART, 0.25)
box('shoulder_r', (3.0, 0.8, 0.8), (XR + 2.4, 4.45, 0.1), M_PART, 0.25)
for k in range(5):      # grip vents
    box('vent', (0.12, 1.6, 0.05), (XL - 4.6 + k * 0.32, -4.9, GT - 0.02), M_LINE, 0)
    box('vent', (0.12, 1.6, 0.05), (XR + 3.3 + k * 0.32, -4.9, GT - 0.02), M_LINE, 0)

# the screen's layers, lifted off it
ZS, ZG = 5.5, 10.5
box('scan_frame', (13.0, 7.2, 0.06), (0, 0, ZS), M_LAYER, 0)
for k in range(1, 18):
    box('scan', (12.6, 0.035, 0.03), (0, -3.6 + k * 7.2 / 18, ZS + 0.05), M_LINE, 0)
box('glass_frame', (13.0, 7.2, 0.06), (0, 0, ZG), M_LAYER, 0)
for k in range(1, 16):
    box('gx', (0.035, 7.0, 0.03), (-6.5 + k * 13.0 / 16, 0, ZG + 0.05), M_LINE, 0)
for k in range(1, 9):
    box('gy', (12.8, 0.035, 0.03), (0, -3.6 + k * 7.2 / 9, ZG + 0.05), M_LINE, 0)

# camera
tgt = bpy.data.objects.new('target', None); sc.collection.objects.link(tgt); tgt.location = (0, -0.6, 4.6)
cam = bpy.data.cameras.new('cam'); cam.lens = 46
co = bpy.data.objects.new('cam', cam); sc.collection.objects.link(co); sc.camera = co
co.location = (24.0, -30.0, 22.0)
c = co.constraints.new('TRACK_TO'); c.target = tgt; c.track_axis = 'TRACK_NEGATIVE_Z'; c.up_axis = 'UP_Y'

r = sc.render
r.engine = 'CYCLES'; sc.cycles.device = 'CPU'; sc.cycles.samples = SAMPLES
sc.cycles.transparent_max_bounces = 32
r.film_transparent = True
r.resolution_x = r.resolution_y = RES; r.resolution_percentage = 100
r.use_freestyle = True; r.line_thickness_mode = 'ABSOLUTE'; r.line_thickness = max(1.0, RES / 600)
vl = sc.view_layers[0]; vl.use_freestyle = True
fs = vl.freestyle_settings; fs.crease_angle = math.radians(150)
ls = fs.linesets[0] if len(fs.linesets) else fs.linesets.new('lines')
ls.select_by_visibility = True; ls.visibility = 'VISIBLE'
ls.select_silhouette = True; ls.select_border = True; ls.select_crease = True
ls.linestyle = ls.linestyle or bpy.data.linestyles.new('holo')
ls.linestyle.color = (0.78, 0.92, 1.0); ls.linestyle.alpha = 0.95; ls.linestyle.thickness = 1.5 * RES / 600
sc.view_settings.view_transform = 'Standard'
r.image_settings.file_format = 'PNG'; r.image_settings.color_mode = 'RGBA'
r.filepath = OUT + '.png'
bpy.context.view_layer.update()

def px(p):
    v = world_to_camera_view(sc, co, Vector(p))
    return [round(v.x * RES, 1), round((1 - v.y) * RES, 1)]
anchors = {
    'glass': px((6.5, -1.8, ZG)), 'scan': px((6.5, -1.8, ZS)), 'buttons': px((XR + 2.8, 2.1, GT + 0.25)),
    'logo': px((0, -0.1, 0.7)), 'stick': px((XL - 2.7, 2.0, GT + 0.7)),
    'corners': [[px((sx * 6.5, sy * 3.6, z)) for z in (0.62, ZS, ZG)] for (sx, sy) in ((-1, -1), (1, -1), (1, 1), (-1, 1))],
    'gaps': [[px((s * BW / 2, y, 0.3)), px((s * (BW / 2 + GAP), y, 0.3))] for s in (-1, 1) for y in (3.0, -3.0)],
}
json.dump(anchors, open(OUT + '.json', 'w'))
bpy.ops.render.render(write_still=True)
