#!/usr/bin/env python3
"""Turns the CRT styles' RetroArch shader presets into one pack the renderer links in
(docs/superpowers/specs/2026-12-19-crt-styles-design.md).

Reading presets and shaders follows librashader 0.12.1 (MPL-2.0 OR GPL-3.0), the behaviour
reference: librashader-presets (parse/token.rs, parse/value.rs, parse/preset.rs) and
librashader-preprocess (include.rs, stage.rs, pragma.rs). Python 3 standard library only.
"""
import os
import re
import sys
from dataclasses import dataclass, field


# ── presets (.slangp) ─────────────────────────────────────────────────────

def _read_text(path):
    with open(path, 'rb') as f:
        data = f.read()
    try:
        return data.decode('utf-8')
    except UnicodeDecodeError:
        return data.decode('cp1252')


def _unquote(v):
    v = v.strip()
    if v.startswith('"') and len(v) > 1 and v[1] != '"':     # as librashader, "" stays as it is
        end = v.find('"', 1)
        return v[1:end] if end >= 0 else v[1:]
    return v


def lex(text):
    """(key, value) pairs of a preset, in order. Block comments, # and // line comments are
    skipped; "#reference" is a key."""
    text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    out = []
    for line in text.splitlines():
        s = line.strip()
        if not s:
            continue
        if s.startswith('#reference'):
            out.append(('#reference', _unquote(s[len('#reference'):])))
            continue
        if s.startswith('#') or s.startswith('//') or '=' not in s:
            continue
        k, v = s.split('=', 1)
        k = k.strip()
        if not k:
            continue
        # as librashader: the value is cut at // and # before its quotes are taken off
        v = v.split('//', 1)[0].split('#', 1)[0]
        out.append((k, _unquote(v)))
    return out


@dataclass
class Pass:
    path: str
    alias: str = ''
    linear: bool = False
    wrap: str = 'clamp_to_border'
    mipmap_input: bool = False
    float_fb: bool = False
    srgb_fb: bool = False
    frame_count_mod: int = 0
    scale_valid: bool = False
    scale_x: tuple = ('source', 1.0)
    scale_y: tuple = ('source', 1.0)


@dataclass
class Texture:
    name: str
    path: str
    linear: bool = True
    wrap: str = 'clamp_to_border'
    mipmap: bool = False


@dataclass
class Preset:
    path: str
    passes: list
    textures: list
    params: dict                    # overrides, the last one read winning
    files: list = field(default_factory=list)   # the preset and every file it references


WRAPS = ('clamp_to_border', 'clamp_to_edge', 'repeat', 'mirrored_repeat')
SCALE_TYPES = ('source', 'viewport', 'absolute', 'original')


def _bool(v):
    v = v.strip()
    if v in ('1', '0'):
        return v == '1'
    if v in ('true', 'false'):
        return v == 'true'
    raise ValueError('not a boolean: %r' % v)


def _int(v):
    v = v.strip().rstrip(';')
    try:
        return int(v)
    except ValueError:
        return int(float(v))


def _float(v):
    return float(v.strip().rstrip(';'))


def _wrap(v):
    return v.strip() if v.strip() in WRAPS else 'clamp_to_border'


def _indexed(key, name):
    m = re.fullmatch(re.escape(name) + r'(\d+)', key)
    return int(m.group(1)) if m else None


def parse_preset(path):
    """A preset with its #reference chain: the deepest reference read first, this file last."""
    path = os.path.realpath(path)
    tokens = lex(_read_text(path))
    files = [path]
    chain = []                      # (dir, tokens), deepest first
    queue = [(os.path.dirname(path), [v for k, v in tokens if k == '#reference'])]
    depth = 0
    while queue:
        base, refs = queue.pop(0)
        depth += 1
        if depth > 16:
            raise ValueError('%s: references nest too deep' % path)
        for ref in refs:
            rp = os.path.realpath(os.path.join(base, ref))
            rt = lex(_read_text(rp))
            files.append(rp)
            chain.insert(0, (os.path.dirname(rp), [t for t in rt if t[0] != '#reference']))
            sub = [v for k, v in rt if k == '#reference']
            if sub:
                queue.insert(0, (os.path.dirname(rp), sub))
    chain.append((os.path.dirname(path), [t for t in tokens if t[0] != '#reference']))

    param_names, tex_names = [], []
    for _, toks in chain:
        for k, v in toks:
            if k == 'parameters':
                param_names += [s.strip() for s in v.split(';')]
            elif k == 'textures':
                tex_names += [s.strip() for s in v.split(';') if s.strip()]

    # every token with the folder of the file it came from, in reading order
    flat = [(d, k, v) for d, toks in chain for k, v in toks if k not in ('parameters', 'textures')]

    def first(pred):
        for i, (d, k, v) in enumerate(flat):
            if pred(k):
                return flat.pop(i)
        return None

    shader_paths = {}
    for d, k, v in list(flat):
        i = _indexed(k, 'shader')
        if i is not None:
            shader_paths.setdefault(i, os.path.realpath(os.path.join(d, v)))
            flat.remove((d, k, v))

    textures = []
    for name in tex_names:
        t = first(lambda k: k == name)
        if not t:
            continue
        tex = Texture(name, os.path.realpath(os.path.join(t[0], t[2])))
        m = first(lambda k: k == name + '_mipmap')
        tex.mipmap = _bool(m[2]) if m else False
        lin = first(lambda k: k == name + '_linear')
        tex.linear = _bool(lin[2]) if lin else True
        w = first(lambda k: k in (name + '_wrap_mode', name + '_repeat_mode'))
        tex.wrap = _wrap(w[2]) if w else 'clamp_to_border'
        f = first(lambda k: k == 'filter_' + name)
        if f:
            tex.linear = f[2].strip() == 'linear'
        textures.append(tex)

    count_t = first(lambda k: k == 'shaders')
    count = _int(count_t[2]) if count_t else 0

    per_pass = {}                   # index -> {kind: first value}
    params = {}
    keys = ('filter_linear', 'wrap_mode', 'repeat_mode', 'texture_wrap_mode', 'frame_count_mod',
            'srgb_framebuffer', 'float_framebuffer', 'mipmap_input', 'mipmap', 'alias',
            'scale_type_x', 'scale_type_y', 'scale_type', 'scale_x', 'scale_y', 'scale')
    for d, k, v in flat:
        for kind in keys:
            i = _indexed(k, kind)
            if i is not None:
                kind = {'repeat_mode': 'wrap_mode', 'texture_wrap_mode': 'wrap_mode', 'mipmap': 'mipmap_input'}.get(kind, kind)
                per_pass.setdefault(i, {}).setdefault(kind, v)
                break
        else:
            if k in param_names:
                try:
                    params[k] = _float(v)
                except ValueError:
                    params[k] = 0.0
                continue
            try:
                params[k] = _float(v)
            except ValueError:
                pass                # an undeclared texture or something unknown: not a parameter

    passes = []
    for i in range(count):
        if i not in shader_paths:
            continue
        m = per_pass.get(i, {})
        p = Pass(shader_paths[i])
        p.alias = m.get('alias', '').strip()
        p.linear = _bool(m['filter_linear']) if 'filter_linear' in m else False
        p.wrap = _wrap(m['wrap_mode']) if 'wrap_mode' in m else 'clamp_to_border'
        p.frame_count_mod = _int(m['frame_count_mod']) if 'frame_count_mod' in m else 0
        p.srgb_fb = _bool(m['srgb_framebuffer']) if 'srgb_framebuffer' in m else False
        p.float_fb = _bool(m['float_framebuffer']) if 'float_framebuffer' in m else False
        p.mipmap_input = _bool(m['mipmap_input']) if 'mipmap_input' in m else False
        st = m.get('scale_type')
        stx = st or m.get('scale_type_x')
        sty = st or m.get('scale_type_y')
        p.scale_valid = bool(stx or sty)
        stx = (stx or 'source').strip()
        sty = (sty or 'source').strip()
        for t in (stx, sty):
            if t not in SCALE_TYPES:
                raise ValueError('%s: pass %d: scale type %r' % (path, i, t))
        sc = m.get('scale')
        sx = sc or m.get('scale_x')
        sy = sc or m.get('scale_y')
        p.scale_x = (stx, (_int(sx) if stx == 'absolute' else _float(sx)) if sx else 1.0)
        p.scale_y = (sty, (_int(sy) if sty == 'absolute' else _float(sy)) if sy else 1.0)
        passes.append(p)
    return Preset(path, passes, textures, params, files)


# ── shaders (.slang) ──────────────────────────────────────────────────────

@dataclass
class Source:
    vertex: str
    fragment: str
    params: list                    # (id, description, initial, minimum, maximum, step)
    name: object                    # #pragma name, or None
    format: object                  # #pragma format, or None
    files: list


def _expand(lines, base, out, files):
    """lines with their #include and #pragma include_optional files inlined, into out"""
    for line in lines:
        if line.startswith('#include '):
            inc = line[len('#include '):].split('//', 1)[0].strip().strip('"')
            if not inc:
                raise ValueError('empty #include in %s' % base)
            ip = os.path.join(base, inc)
        elif line.startswith('#pragma include_optional'):
            inc = line[len('#pragma include_optional'):].strip().strip('"')
            ip = os.path.join(base, inc)
            if not os.path.exists(ip):
                out.append('// include_optional not found: %s' % inc)
                continue
        else:
            out.append(line)
            continue
        files.append(os.path.realpath(ip))
        _expand(_read_text(ip).strip().splitlines(), os.path.dirname(ip), out, files)


_PARAM = re.compile(r'#pragma parameter (\S+)\s+"([^"]*)"\s+(.*)$')
_NUM = r'[-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?'


def _param(line):
    m = _PARAM.match(line)
    if not m:
        raise ValueError('cannot read: %s' % line)
    name, desc, rest = m.group(1), m.group(2), m.group(3)
    nums = re.match(r'\s*(%s)\s+(%s)\s+(%s)(?:\s+(%s))?' % ((_NUM,) * 4), rest)
    if not nums:
        return (name, desc, 0.0, 0.0, 0.0, 0.0)
    step = float(nums.group(4)) if nums.group(4) else 0.02
    return (name, desc, float(nums.group(1)), float(nums.group(2)), float(nums.group(3)), step)


def preprocess(path):
    """The shader with its includes inlined, split into its two stages, and its pragmas."""
    text = _read_text(path).strip()
    lines = text.splitlines()
    if not lines or not lines[0].startswith('#version '):
        raise ValueError('%s: no #version on the first line' % path)
    body, files = [], [os.path.realpath(path)]
    _expand(lines[1:], os.path.dirname(path), body, files)
    params, name, fmt = [], None, None
    for line in body:
        if line.startswith('#pragma parameter '):
            p = _param(line)
            if not any(q[0] == p[0] for q in params):
                params.append(p)
        elif line.startswith('#pragma format '):
            fmt = line[len('#pragma format '):].strip()
        elif line.startswith('#pragma name '):
            name = line[len('#pragma name '):].strip()
    vert, frag, stage = [lines[0]], [lines[0]], 'both'
    for line in body:
        if line.startswith('#pragma stage '):
            stage = line[len('#pragma stage '):].strip()
            if stage not in ('vertex', 'fragment'):
                raise ValueError('%s: stage %r' % (path, stage))
            continue
        if line.startswith(('#pragma name ', '#pragma format ', '#pragma parameter ')):
            continue
        if stage in ('both', 'vertex'):
            vert.append(line)
        if stage in ('both', 'fragment'):
            frag.append(line)
    return Source('\n'.join(vert) + '\n', '\n'.join(frag) + '\n', params, name, fmt, files)


# ── the styles and the files they reach ───────────────────────────────────

@dataclass
class Style:
    token: str
    name: str
    preset_hh: str
    preset_dk: str
    lines_hh: int
    lines_dk: int


def read_styles(path):
    out = []
    for line in _read_text(path).splitlines():
        s = line.strip()
        if not s or s.startswith('#'):
            continue
        f = s.split('|')
        if len(f) != 6:
            raise ValueError('%s: %r: want 6 fields' % (path, s))
        out.append(Style(f[0], f[1], f[2], f[3], int(f[4]), int(f[5])))
    return out


def closure(root, styles, styles_file='styles.txt'):
    """Every file the styles reach, relative to root, sorted."""
    root = os.path.realpath(root)
    seen = {os.path.join(root, styles_file)}
    for st in styles:
        for rel in (st.preset_hh, st.preset_dk):
            pr = parse_preset(os.path.join(root, rel))
            seen.update(pr.files)
            for p in pr.passes:
                seen.update(preprocess(p.path).files)
            for t in pr.textures:
                seen.add(t.path)
    return sorted(os.path.relpath(p, root) for p in seen)


# ── compiling and reflection ──────────────────────────────────────────────

FORMATS = {   # librashader-common ImageFormat names (#pragma format) to VkFormat numbers
    'R8_UNORM': 9, 'R8_UINT': 13, 'R8_SINT': 14, 'R8G8_UNORM': 16, 'R8G8_UINT': 20, 'R8G8_SINT': 21,
    'R8G8B8A8_UNORM': 37, 'R8G8B8A8_UINT': 41, 'R8G8B8A8_SINT': 42, 'R8G8B8A8_SRGB': 43,
    'A2B10G10R10_UNORM_PACK32': 64, 'A2B10G10R10_UINT_PACK32': 68,
    'R16_UINT': 74, 'R16_SINT': 75, 'R16_SFLOAT': 76, 'R16G16_UINT': 81, 'R16G16_SINT': 82, 'R16G16_SFLOAT': 83,
    'R16G16B16A16_UINT': 95, 'R16G16B16A16_SINT': 96, 'R16G16B16A16_SFLOAT': 97,
    'R32_UINT': 98, 'R32_SINT': 99, 'R32_SFLOAT': 100, 'R32G32_UINT': 101, 'R32G32_SINT': 102, 'R32G32_SFLOAT': 103,
    'R32G32B32A32_UINT': 107, 'R32G32B32A32_SINT': 108, 'R32G32B32A32_SFLOAT': 109}


def pass_format(p, src):
    """As librashader: the preset's sRGB or float choice, else the shader's #pragma format, else RGBA8."""
    if p.srgb_fb:
        return FORMATS['R8G8B8A8_SRGB']
    if p.float_fb:
        return FORMATS['R16G16B16A16_SFLOAT']
    if src.format:
        if src.format not in FORMATS:
            raise ValueError('%s: #pragma format %s' % (p.path, src.format))
        return FORMATS[src.format]
    return FORMATS['R8G8B8A8_UNORM']


@dataclass
class Reflection:
    ubo_binding: int                # -1: none
    ubo_size: int
    push_size: int
    members: dict                   # name -> ('ubo' | 'push', offset, bytes)
    samplers: dict                  # name -> binding


@dataclass
class Compiled:
    vert_spv: bytes
    frag_spv: bytes
    reflect: Reflection


def _words(spv):
    import array
    a = array.array('I')
    a.frombytes(spv)
    if a[0] != 0x07230203:
        a.byteswap()
    return a


def _string(words):
    b = b''.join(w.to_bytes(4, 'little') for w in words)
    return b.split(b'\0', 1)[0].decode('utf-8', 'replace')


def _reflect_one(spv):
    w = _words(spv)
    names, member_names, deco, mdeco, types, consts, variables = {}, {}, {}, {}, {}, {}, []
    i = 5
    while i < len(w):
        op, n = w[i] & 0xffff, w[i] >> 16
        a = w[i + 1:i + n]
        if op == 5:
            names[a[0]] = _string(a[1:])
        elif op == 6:
            member_names[(a[0], a[1])] = _string(a[2:])
        elif op == 71:
            deco.setdefault(a[0], {})[a[1]] = list(a[2:])
        elif op == 72:
            mdeco.setdefault((a[0], a[1]), {})[a[2]] = list(a[3:])
        elif op in (19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 30, 32):
            types[a[0] if op != 32 else a[0]] = (op, list(a[1:]))
        elif op == 43:
            consts[a[1]] = a[2]
        elif op == 59:
            variables.append((a[0], a[1], a[2]))
        i += n

    def size(t, stride=None):
        op, a = types[t]
        if op in (21, 22):                    # int, float
            return a[0] // 8
        if op == 23:                          # vector
            return size(a[0]) * a[1]
        if op == 24:                          # matrix: columns of MatrixStride
            return (stride or size(a[0])) * a[1]
        if op == 28:                          # array
            st = deco.get(t, {}).get(6, [size(a[0])])[0]
            return st * consts[a[1]]
        if op == 30:
            return max((mdeco[(t, k)][35][0] + size(m, mdeco[(t, k)].get(7, [None])[0]) for k, m in enumerate(a)),
                       default=0)
        raise ValueError('type op %d' % op)

    ubo, push, members, samplers = None, None, {}, {}
    for ptype, vid, storage in variables:
        _, pa = types[ptype]
        pointee = pa[1]
        if storage in (2, 9) and types[pointee][0] == 30:
            st = pointee
            where = 'ubo' if storage == 2 else 'push'
            blk_size = size(st)
            if where == 'ubo':
                ubo = (deco.get(vid, {}).get(33, [0])[0], blk_size)
            else:
                push = blk_size
            for k, m in enumerate(types[st][1]):
                nm = member_names.get((st, k))
                if not nm:
                    raise ValueError('a block member has no name (compile without -O to reflect)')
                md = mdeco[(st, k)]
                members[nm] = (where, md[35][0], size(m, md.get(7, [None])[0]))
        elif storage == 0 and types[pointee][0] == 27:    # sampled image
            samplers[names.get(vid, '')] = deco.get(vid, {}).get(33, [0])[0]
    return ubo, push, members, samplers


def _round16(n):
    return (n + 15) & ~15


def reflect(vert_spv, frag_spv):
    u1, p1, m1, s1 = _reflect_one(vert_spv)
    u2, p2, m2, s2 = _reflect_one(frag_spv)
    for name in set(m1) & set(m2):
        if m1[name] != m2[name]:
            raise ValueError('%s: the stages disagree on its place' % name)
    if u1 and u2 and u1[0] != u2[0]:
        raise ValueError('the stages put the UBO at different bindings')
    ubo = u1 or u2
    members = dict(m1)
    members.update(m2)
    samplers = dict(s1)
    samplers.update(s2)
    return Reflection(ubo[0] if ubo else -1, _round16(max(u[1] for u in (u1, u2) if u)) if ubo else 0,
                      _round16(max(p1 or 0, p2 or 0)), members, samplers)


def _run(cmd):
    import subprocess
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError('%s\n%s%s' % (' '.join(cmd), r.stdout, r.stderr))


def compile_pass(src, glslc):
    """Both stages to SPIR-V: optimised to ship, and (with glslc) a second time unoptimised to read
    the names from, since glslc -O drops them; the layout is the source's either way."""
    import tempfile
    is_glslc = os.path.basename(glslc).startswith('glslc')
    out = {}
    with tempfile.TemporaryDirectory() as d:
        for stage, text in (('vert', src.vertex), ('frag', src.fragment)):
            sp = os.path.join(d, 'pass.' + stage)
            with open(sp, 'w') as f:
                f.write(text)
            ship, names = os.path.join(d, stage + '.spv'), os.path.join(d, stage + '.names.spv')
            if is_glslc:
                _run([glslc, '--target-env=vulkan1.3', '-O', '-fshader-stage=' + stage, '-o', ship, sp])
                _run([glslc, '--target-env=vulkan1.3', '-fshader-stage=' + stage, '-o', names, sp])
            else:
                _run([glslc, '-V', '--target-env', 'vulkan1.3', '-S', stage, '-o', ship, sp])
                names = ship
            with open(ship, 'rb') as f:
                out[stage] = f.read()
            with open(names, 'rb') as f:
                out[stage + '_names'] = f.read()
    return Compiled(out['vert'], out['frag'], reflect(out['vert_names'], out['frag_names']))


# What a uniform member or a texture is, by its name (the slang shader spec; librashader-reflect semantics.rs)
U_MVP, U_OUTPUT, U_FINAL_VIEWPORT, U_FRAME_COUNT, U_FRAME_DIRECTION, U_ROTATION, U_TOTAL_SUBFRAMES, \
    U_CURRENT_SUBFRAME, U_PARAM, U_TEX_SIZE, U_ORIGINAL_ASPECT, U_ORIGINAL_ASPECT_ROTATED, U_ORIGINAL_FPS, \
    U_FRAME_TIME_DELTA = range(14)
T_ORIGINAL, T_SOURCE, T_HISTORY, T_PASS_OUTPUT, T_PASS_FEEDBACK, T_USER = range(6)
_UNIQUE = {'MVP': U_MVP, 'OutputSize': U_OUTPUT, 'FinalViewportSize': U_FINAL_VIEWPORT,
           'FrameCount': U_FRAME_COUNT, 'FrameDirection': U_FRAME_DIRECTION, 'Rotation': U_ROTATION,
           'TotalSubFrames': U_TOTAL_SUBFRAMES, 'CurrentSubFrame': U_CURRENT_SUBFRAME,
           'OriginalAspect': U_ORIGINAL_ASPECT, 'OriginalAspectRotated': U_ORIGINAL_ASPECT_ROTATED,
           'OriginalFPS': U_ORIGINAL_FPS, 'FrameTimeDelta': U_FRAME_TIME_DELTA}


def texture_semantic(name, aliases, luts):
    if name == 'Original':
        return (T_ORIGINAL, 0)
    if name == 'Source':
        return (T_SOURCE, 0)
    for base, sem in (('OriginalHistory', T_HISTORY), ('PassOutput', T_PASS_OUTPUT),
                      ('PassFeedback', T_PASS_FEEDBACK), ('User', T_USER)):
        m = re.fullmatch(base + r'(\d+)', name)
        if m:
            return (sem, int(m.group(1)))
    for i, a in enumerate(aliases):
        if a and name == a:
            return (T_PASS_OUTPUT, i)
        if a and name == a + 'Feedback':
            return (T_PASS_FEEDBACK, i)
    if name in luts:
        return (T_USER, luts.index(name))
    raise ValueError('unknown texture %r' % name)


def uniform_semantic(name, aliases, luts, params):
    if name in _UNIQUE:
        return (_UNIQUE[name], 0)
    if name in params:
        return (U_PARAM, params.index(name))
    if name.endswith('Size'):
        try:
            sem, idx = texture_semantic(name[:-4], aliases, luts)
            return (U_TEX_SIZE, sem << 16 | idx)
        except ValueError:
            pass
    # "OriginalHistorySize3": the index after "Size"
    for base, sem in (('OriginalHistorySize', T_HISTORY), ('PassOutputSize', T_PASS_OUTPUT),
                      ('PassFeedbackSize', T_PASS_FEEDBACK), ('UserSize', T_USER)):
        m = re.fullmatch(base + r'(\d+)', name)
        if m:
            return (U_TEX_SIZE, sem << 16 | int(m.group(1)))
    raise ValueError('unknown uniform %r' % name)


# ── PNG (the lookup textures), standard library only ──────────────────────

def decode_png(path):
    """(width, height, RGBA8 bytes)"""
    import struct
    import zlib
    with open(path, 'rb') as f:
        data = f.read()
    if data[:8] != b'\x89PNG\r\n\x1a\n':
        raise ValueError('%s: not a PNG' % path)
    pos, idat, plte, trns = 8, b'', None, None
    while pos < len(data):
        n, t = struct.unpack('>I4s', data[pos:pos + 8])
        d = data[pos + 8:pos + 8 + n]
        pos += 12 + n
        if t == b'IHDR':
            w, h, depth, ctype, _, _, inter = struct.unpack('>IIBBBBB', d)
        elif t == b'IDAT':
            idat += d
        elif t == b'PLTE':
            plte = d
        elif t == b'tRNS':
            trns = d
        elif t == b'IEND':
            break
    if inter:
        raise ValueError('%s: interlaced PNG' % path)
    chans = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[ctype]
    bits = depth * chans
    bpp = max(1, bits // 8)
    stride = (w * bits + 7) // 8
    raw = zlib.decompress(idat)
    out, prev = bytearray(), bytearray(stride)
    for y in range(h):
        ft = raw[y * (stride + 1)]
        row = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            a = row[i - bpp] if i >= bpp else 0
            b = prev[i]
            c = prev[i - bpp] if i >= bpp else 0
            if ft == 1:
                row[i] = row[i] + a & 255
            elif ft == 2:
                row[i] = row[i] + b & 255
            elif ft == 3:
                row[i] = row[i] + (a + b) // 2 & 255
            elif ft == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                row[i] = row[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c) & 255
        out += row
        prev = row
    px = bytearray()
    for y in range(h):
        r = out[y * stride:(y + 1) * stride]
        for x in range(w):
            if depth == 16:
                v = [r[(x * chans + k) * 2] for k in range(chans)]
            elif depth == 8:
                v = list(r[x * chans:(x + 1) * chans])
            else:                               # 1, 2, 4 bits: grey or palette
                per = 8 // depth
                byte = r[x // per]
                v = [byte >> (8 - depth * (x % per + 1)) & (1 << depth) - 1]
                if ctype == 0:
                    v = [v[0] * 255 // ((1 << depth) - 1)]
            if ctype == 0:
                px += bytes((v[0], v[0], v[0], 255))
            elif ctype == 2:
                px += bytes((v[0], v[1], v[2], 255))
            elif ctype == 3:
                k = v[0]
                a = trns[k] if trns and k < len(trns) else 255
                px += plte[k * 3:k * 3 + 3] + bytes((a,))
            elif ctype == 4:
                px += bytes((v[0], v[0], v[0], v[1]))
            else:
                px += bytes(v)
    return (w, h, bytes(px))


# ── the pack (nx/vk/crt_chain.c reads it) ─────────────────────────────────

WRAP_NUM = {w: i for i, w in enumerate(WRAPS)}
SCALE_NUM = {'source': 0, 'viewport': 1, 'absolute': 2, 'original': 3}
NONE = 0xFFFFFFFF


class _W:
    def __init__(self):
        self.b = bytearray()

    def u32(self, v):
        import struct
        self.b += struct.pack('<I', v & 0xFFFFFFFF)

    def f32(self, v):
        import struct
        self.b += struct.pack('<f', v)

    def blob(self, data):
        self.u32(len(data))
        self.b += data
        self.b += b'\0' * (-len(data) % 4)

    def str(self, s):
        self.blob(s.encode('utf-8'))


def bake_preset(path, glslc):
    """One preset as the pack holds it (a dict, as read_pack gives back)."""
    import zlib
    pr = parse_preset(path)
    srcs = [preprocess(p.path) for p in pr.passes]
    params = []                                     # (id, value)
    for s in srcs:
        for q in s.params:
            if not any(q[0] == n for n, _ in params):
                params.append((q[0], q[2]))
    params = [(n, pr.params.get(n, v)) for n, v in params]
    pnames = [n for n, _ in params]
    aliases = [p.alias if p.alias != '""' else '' for p in pr.passes]
    luts = [t.name for t in pr.textures]
    out = {'path': path, 'params': params, 'luts': [], 'passes': []}
    for t in pr.textures:
        w, h, rgba = decode_png(t.path)
        out['luts'].append({'name': t.name, 'w': w, 'h': h, 'linear': int(t.linear), 'wrap': WRAP_NUM[t.wrap],
                            'mipmap': int(t.mipmap), 'rgba': rgba, 'z': zlib.compress(rgba, 9)})
    for i, (p, s) in enumerate(zip(pr.passes, srcs)):
        c = compile_pass(s, glslc)
        r = c.reflect
        uniforms = []
        for name, (where, off, nbytes) in sorted(r.members.items(), key=lambda kv: (kv[1][0], kv[1][1])):
            try:
                kind, idx = uniform_semantic(name, aliases, luts, pnames)
            except ValueError:
                continue        # a member nothing names (guest's LUTLOW, a #define): left at zero, as librashader
            uniforms.append({'kind': kind, 'index': idx, 'ubo': off if where == 'ubo' else NONE,
                             'push': off if where == 'push' else NONE, 'bytes': nbytes, 'name': name})
        textures = []
        for name, binding in sorted(r.samplers.items(), key=lambda kv: kv[1]):
            sem, idx = texture_semantic(name, aliases, luts)
            textures.append({'semantic': sem, 'index': idx, 'binding': binding, 'name': name})
        out['passes'].append({
            'alias': aliases[i], 'vk_format': pass_format(p, s), 'linear': int(p.linear), 'wrap': WRAP_NUM[p.wrap],
            'mipmap_input': int(p.mipmap_input), 'frame_count_mod': p.frame_count_mod,
            'scale_valid': int(p.scale_valid),
            'sx': (SCALE_NUM[p.scale_x[0]], float(p.scale_x[1])), 'sy': (SCALE_NUM[p.scale_y[0]], float(p.scale_y[1])),
            'ubo_binding': r.ubo_binding if r.ubo_binding >= 0 else NONE, 'ubo_size': r.ubo_size,
            'push_size': r.push_size, 'uniforms': uniforms, 'textures': textures,
            'vert': c.vert_spv, 'frag': c.frag_spv})
    return out


def build_pack(root, styles, glslc):
    presets, index = [], {}
    rows = []
    for st in styles:
        ids = []
        for rel in (st.preset_hh, st.preset_dk):
            if rel not in index:
                index[rel] = len(presets)
                presets.append(bake_preset(os.path.join(root, rel), glslc))
            ids.append(index[rel])
        rows.append((st, ids))
    w = _W()
    w.b += b'H2CRTPK1'
    w.u32(len(rows))
    for st, (hh, dk) in rows:
        w.str(st.token)
        w.str(st.name)
        w.u32(hh)
        w.u32(dk)
        w.u32(st.lines_hh)
        w.u32(st.lines_dk)
    w.u32(len(presets))
    for pr in presets:
        w.str(os.path.relpath(pr['path'], root))
        w.u32(len(pr['params']))
        for n, v in pr['params']:
            w.str(n)
            w.f32(v)
        w.u32(len(pr['luts']))
        for l in pr['luts']:
            w.str(l['name'])
            for k in ('w', 'h', 'linear', 'wrap', 'mipmap'):
                w.u32(l[k])
            w.blob(l['z'])
        w.u32(len(pr['passes']))
        for p in pr['passes']:
            w.str(p['alias'])
            for k in ('vk_format', 'linear', 'wrap', 'mipmap_input', 'frame_count_mod', 'scale_valid'):
                w.u32(p[k])
            w.u32(p['sx'][0])
            w.f32(p['sx'][1])
            w.u32(p['sy'][0])
            w.f32(p['sy'][1])
            for k in ('ubo_binding', 'ubo_size', 'push_size'):
                w.u32(p[k])
            w.u32(len(p['uniforms']))
            for u in p['uniforms']:
                for k in ('kind', 'index', 'ubo', 'push', 'bytes'):
                    w.u32(u[k])
            w.u32(len(p['textures']))
            for t in p['textures']:
                for k in ('semantic', 'index', 'binding'):
                    w.u32(t[k])
            w.blob(p['vert'])
            w.blob(p['frag'])
    return bytes(w.b)


def read_pack(blob):
    """The pack back as dicts (tests; the C reader is nx/vk/crt_chain.c)."""
    import struct
    import zlib
    pos = [8]
    assert blob[:8] == b'H2CRTPK1'

    def u32():
        v = struct.unpack_from('<I', blob, pos[0])[0]
        pos[0] += 4
        return v

    def f32():
        v = struct.unpack_from('<f', blob, pos[0])[0]
        pos[0] += 4
        return v

    def raw():
        n = u32()
        d = blob[pos[0]:pos[0] + n]
        pos[0] += n + (-n % 4)
        return d

    def s():
        return raw().decode('utf-8')
    styles = []
    for _ in range(u32()):
        styles.append({'token': s(), 'name': s(), 'preset_hh': u32(), 'preset_dk': u32(), 'lines_hh': u32(),
                       'lines_dk': u32()})
    presets = []
    for _ in range(u32()):
        pr = {'path': s(), 'params': [(s(), f32()) for _ in range(u32())], 'luts': [], 'passes': []}
        for _ in range(u32()):
            l = {'name': s()}
            for k in ('w', 'h', 'linear', 'wrap', 'mipmap'):
                l[k] = u32()
            l['rgba'] = zlib.decompress(raw())
            pr['luts'].append(l)
        for _ in range(u32()):
            p = {'alias': s()}
            for k in ('vk_format', 'linear', 'wrap', 'mipmap_input', 'frame_count_mod', 'scale_valid'):
                p[k] = u32()
            p['sx'] = (u32(), f32())
            p['sy'] = (u32(), f32())
            for k in ('ubo_binding', 'ubo_size', 'push_size'):
                p[k] = u32()
            p['uniforms'] = [dict(zip(('kind', 'index', 'ubo', 'push', 'bytes'), (u32(), u32(), u32(), u32(), u32())))
                             for _ in range(u32())]
            p['textures'] = [dict(zip(('semantic', 'index', 'binding'), (u32(), u32(), u32()))) for _ in range(u32())]
            p['vert'] = raw()
            p['frag'] = raw()
            pr['passes'].append(p)
        presets.append(pr)
    return {'styles': styles, 'presets': presets}


def main(argv):
    import argparse
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--root', required=True, help='third_party/crt')
    ap.add_argument('--list-files', action='store_true', help='print every file the styles reach')
    ap.add_argument('--glslc', help='glslc or glslangValidator')
    ap.add_argument('--out', help='the pack to write')
    a = ap.parse_args(argv)
    styles = read_styles(os.path.join(a.root, 'styles.txt'))
    if a.list_files:
        for f in closure(a.root, styles):
            print(f)
        return 0
    if not a.glslc or not a.out:
        ap.error('--glslc and --out, or --list-files')
    blob = build_pack(os.path.realpath(a.root), styles, a.glslc)
    tmp = a.out + '.tmp'
    with open(tmp, 'wb') as f:
        f.write(blob)
    os.replace(tmp, a.out)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
