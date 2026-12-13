"""mkskel_test.py: generated skeletal glTF test models for the replacement loader (design doc section 11.10).

    python tools/models/mkskel_test.py OUTDIR [--scale S] [--frames N]

Writes, under OUTDIR/models/test/:
    bar.glb, bar.frames        two joints under a rotated, translated armature node, two clips ("bend" with five keys, "idle"), a frame mapping
                               with two ranges and one uncovered frame
    chain.glb, chain.frames    150 joints in a chain (more than one palette allows), one clip that curls it
    bad_*.glb (+ .frames)      malformed variants: each must be rejected with a message, never crash
and OUTDIR/expect.txt: for every good model the posed positions and normals of every vertex for a list of (frame, oldframe, backlerp, same)
poses, computed here with plain-Python matrix code that shares nothing with the loader, plus the per-frame path of one vertex for the
emitter check. OUTDIR/ref/models/test/bar.glb and chain.glb are the same models baked as morph targets (one per game frame, positions and
normals from the same expected values): the in-game pictures of the skeletal and the morph version are compared.

Only the standard library is used. S scales every length (the in-game tiles show a model about 40 units wide).
"""
import json, math, os, struct, sys

# ---------------------------------------------------------------- matrices (row-major lists of lists, column vectors)

def mm(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(4)) for j in range(4)] for i in range(4)]

def ident():
    return [[1.0 if i == j else 0.0 for j in range(4)] for i in range(4)]

def trans(x, y, z):
    m = ident(); m[0][3], m[1][3], m[2][3] = x, y, z
    return m

def rot_axis(axis, ang):
    c, s = math.cos(ang), math.sin(ang)
    m = ident()
    if axis == 'x':
        m[1][1], m[1][2], m[2][1], m[2][2] = c, -s, s, c
    elif axis == 'y':
        m[0][0], m[0][2], m[2][0], m[2][2] = c, s, -s, c
    else:
        m[0][0], m[0][1], m[1][0], m[1][1] = c, -s, s, c
    return m

def quat_axis(axis, ang):
    h = ang / 2
    v = {'x': (1, 0, 0), 'y': (0, 1, 0), 'z': (0, 0, 1)}[axis]
    return [v[0] * math.sin(h), v[1] * math.sin(h), v[2] * math.sin(h), math.cos(h)]

def mat_from_quat(q):
    x, y, z, w = q
    m = ident()
    m[0][0], m[0][1], m[0][2] = 1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)
    m[1][0], m[1][1], m[1][2] = 2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)
    m[2][0], m[2][1], m[2][2] = 2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)
    return m

def rigid_inverse(m):
    r = [[m[j][i] for j in range(3)] for i in range(3)]
    t = [-sum(r[i][k] * m[k][3] for k in range(3)) for i in range(3)]
    o = ident()
    for i in range(3):
        for j in range(3):
            o[i][j] = r[i][j]
        o[i][3] = t[i]
    return o

def apply(m, p):
    return [sum(m[i][k] * p[k] for k in range(3)) + m[i][3] for i in range(3)]

def apply3(m, n):
    return [sum(m[i][k] * n[k] for k in range(3)) for i in range(3)]

def to_quake(g):            # glTF (x, y, z) -> Quake (x, -z, y)
    return [g[0], -g[2], g[1]]

def colmajor(m):
    return [m[i][j] for j in range(4) for i in range(4)]

def norm(v):
    l = math.sqrt(sum(c * c for c in v))
    return [c / l for c in v] if l > 1e-12 else v

# ---------------------------------------------------------------- glb writer

class Glb:
    def __init__(self):
        self.bin = bytearray()
        self.views = []
        self.accs = []

    def add(self, data, ctype, atype, count, minmax=None, target=None):
        while len(self.bin) % 4:
            self.bin.append(0)
        self.views.append({"buffer": 0, "byteOffset": len(self.bin), "byteLength": len(data)})
        if target:
            self.views[-1]["target"] = target
        self.bin += data
        a = {"bufferView": len(self.views) - 1, "componentType": ctype, "count": count, "type": atype}
        if minmax:
            a["min"], a["max"] = minmax
        self.accs.append(a)
        return len(self.accs) - 1

    def f32(self, vals, atype, count, minmax=None, target=None):
        return self.add(struct.pack("<%df" % len(vals), *vals), 5126, atype, count, minmax, target)

    def write(self, path, doc):
        doc["asset"] = {"version": "2.0", "generator": "mkskel_test.py"}
        doc["bufferViews"] = self.views
        doc["accessors"] = self.accs
        doc["buffers"] = [{"byteLength": len(self.bin)}]
        js = json.dumps(doc, separators=(",", ":")).encode()
        while len(js) % 4:
            js += b" "
        b = bytes(self.bin)
        while len(b) % 4:
            b += b"\0"
        total = 12 + 8 + len(js) + 8 + len(b)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(struct.pack("<III", 0x46546C67, 2, total))
            f.write(struct.pack("<II", len(js), 0x4E4F534A) + js)
            f.write(struct.pack("<II", len(b), 0x004E4942) + b)

# ---------------------------------------------------------------- a skinned model description

class Model:
    """joints: list of dict(name, parent (index or -1), t (rest translation), anim: {path: [(time, value)]})
    armature: matrix of the plain node above the root joint (or identity), clips: {name: dur}"""
    def __init__(self):
        self.armature_t = (0, 0, 0)
        self.armature_q = [0, 0, 0, 1]
        self.joints = []
        self.clips = {}          # name -> {joint: {"t": [(time,(x,y,z))], "r": [(time,(axis,angle))], "s": [...]}}
        self.verts = []          # (world bind pos, normal, st, [(joint, w255)])
        self.tris = []

    def arm_matrix(self):
        # armature rotation is a single axis rotation (only x is used): rebuild the matrix from the quaternion
        q = self.armature_q
        ang = 2 * math.atan2(math.sqrt(q[0] ** 2 + q[1] ** 2 + q[2] ** 2), q[3])
        m = rot_axis('x', ang) if abs(q[0]) > 0 else ident()
        return mm(trans(*self.armature_t), m)

    def bind_global(self, j):
        jt = self.joints[j]
        loc = trans(*jt["t"])
        if jt["parent"] < 0:
            return mm(self.arm_matrix(), loc)
        return mm(self.bind_global(jt["parent"]), loc)

    def ibm(self, j):
        return rigid_inverse(self.bind_global(j))

    def local_at(self, j, clip, t):
        jt = self.joints[j]
        tr = jt["t"]
        rot = ident()
        tracks = self.clips.get(clip, {}).get(j, {}) if clip else {}
        if "t" in tracks:
            tr = interp(tracks["t"], t, jt["t"])
        if "r" in tracks:
            keys = tracks["r"]
            axis = keys[0][1][0]
            ang = interp([(k[0], (k[1][1],)) for k in keys], t, (0,))[0]
            rot = rot_axis(axis, ang)
        return mm(trans(*tr), rot)

    def local_trq(self, j, clip, t):
        """translation and rotation quaternion (xyzw) of joint j at time t of a clip: the local transform before it is made a matrix"""
        jt = self.joints[j]
        tr = jt["t"]
        q = [0.0, 0.0, 0.0, 1.0]
        tracks = self.clips.get(clip, {}).get(j, {}) if clip else {}
        if "t" in tracks:
            tr = interp(tracks["t"], t, jt["t"])
        if "r" in tracks:
            keys = tracks["r"]
            axis = keys[0][1][0]
            ang = interp([(k[0], (k[1][1],)) for k in keys], t, (0,))[0]
            q = quat_axis(axis, ang)
        return list(tr), q

    def skin_matrices_local(self, locs):
        """skin matrices from local transforms locs[j] = (translation, quaternion): the hierarchy is concatenated once"""
        gl = {}
        def glob(j):
            if j in gl:
                return gl[j]
            tr, q = locs[j]
            loc = mm(trans(*tr), mat_from_quat(q))
            p = self.joints[j]["parent"]
            gl[j] = mm(self.arm_matrix(), loc) if p < 0 else mm(glob(p), loc)
            return gl[j]
        return [mm(glob(j), self.ibm(j)) for j in range(len(self.joints))]

    def global_at(self, j, clip, t):
        jt = self.joints[j]
        loc = self.local_at(j, clip, t)
        if jt["parent"] < 0:
            return mm(self.arm_matrix(), loc)
        return mm(self.global_at(jt["parent"], clip, t), loc)

    def skin_matrices(self, clip, t):
        return [mm(self.global_at(j, clip, t), self.ibm(j)) for j in range(len(self.joints))]

def interp(keys, t, rest):
    """piecewise-linear value at t (clamped); keys [(time, tuple)]"""
    if not keys:
        return rest
    if t <= keys[0][0]:
        return list(keys[0][1])
    if t >= keys[-1][0]:
        return list(keys[-1][1])
    for (t0, v0), (t1, v1) in zip(keys, keys[1:]):
        if t0 <= t <= t1:
            u = (t - t0) / (t1 - t0) if t1 > t0 else 0
            return [a + (b - a) * u for a, b in zip(v0, v1)]
    return list(keys[-1][1])

def posed(model, mats, v):
    """posed position and (normalised) normal in glTF axes of vertex v under the skin matrices"""
    pos, nrm, st, infl = v
    acc = [[0.0] * 4 for _ in range(3)]
    for j, w in infl:
        for r in range(3):
            for c in range(4):
                acc[r][c] += mats[j][r][c] * (w / 255.0)
    p = [sum(acc[r][c] * pos[c] for c in range(3)) + acc[r][3] for r in range(3)]
    n = [sum(acc[r][c] * nrm[c] for c in range(3)) for r in range(3)]
    return p, norm(n)

# ---------------------------------------------------------------- the frame mapping and the poses

def frame_time(mapping, f):
    """mapping: list of (first, count, clip, t0, t1); returns (rangeindex, clip, t) or (-1, first clip, 0)"""
    for i, (first, count, clip, t0, t1) in enumerate(mapping):
        if first <= f < first + count:
            return i, clip, (t0 + (t1 - t0) * (f - first) / (count - 1) if count > 1 else t0)
    return -1, None, 0.0

def pose_matrices(model, mapping, default_clip, frame, old, back, same):
    """list of 3x4 skin matrices (as 4x4 lists) per the loader's rule, plus how it was done"""
    rf, cf, tf = frame_time(mapping, frame)
    ro, co, to = frame_time(mapping, old)
    cf = cf or default_clip
    co = co or default_clip
    if same or frame == old or back <= 0:
        return model.skin_matrices(cf, tf), "frame"
    if back >= 1:
        return model.skin_matrices(co, to), "old"
    if rf >= 0 and rf == ro and abs(frame - old) == 1:
        return model.skin_matrices(cf, tf * (1 - back) + to * back), "continuous"
    a = model.skin_matrices(cf, tf)
    b = model.skin_matrices(co, to)
    out = [[[a[j][r][c] * (1 - back) + b[j][r][c] * back for c in range(4)] for r in range(4)] for j in range(len(a))]
    return out, "blend"

# ---------------------------------------------------------------- model 1: the bar

def make_bar(S, nf=10):
    m = Model()
    m.armature_t = (0.5 * S, 0.0, 0.25 * S)
    m.armature_q = quat_axis('x', math.radians(90))
    m.joints = [
        {"name": "root", "parent": -1, "t": (0, 0, 0)},
        {"name": "tip", "parent": 0, "t": (1.0 * S, 0, 0)},
    ]
    d = math.radians
    m.clips["bend"] = {
        0: {"t": [(0.0, (0, 0, 0)), (1.0, (0, 0.5 * S, 0))], "r": [(0.0, ('x', 0.0)), (1.0, ('x', d(60)))]},
        1: {"r": [(0.0, ('z', 0.0)), (0.25, ('z', d(10))), (0.5, ('z', d(35))), (0.75, ('z', d(60))), (1.0, ('z', d(90)))]},
    }
    m.clips["idle"] = {
        1: {"r": [(0.0, ('z', 0.0)), (0.25, ('z', d(-30))), (0.5, ('z', 0.0))]},
    }
    wsets = [(0, 255, 0), (0, 204, 1), (0, 153, 1), (0, 51, 1), (0, 0, 1)]
    wsets = [[(0, 255)], [(0, 204), (1, 51)], [(0, 153), (1, 102)], [(0, 51), (1, 204)], [(1, 255)]]
    xs = [0.0, 0.5, 1.0, 1.5, 2.0]
    corners = [(1, 1), (-1, 1), (-1, -1), (1, -1)]
    A = m.arm_matrix()
    for ri, x in enumerate(xs):
        for ci, (cy, cz) in enumerate(corners):
            loc = (x * S, 0.1 * S * cy, 0.1 * S * cz)
            nl = norm([0.0, cy, cz])
            m.verts.append((apply(A, loc), norm(apply3(A, nl)), (x / 2.0, ci / 4.0), wsets[ri]))
    for ri in range(len(xs) - 1):
        for ci in range(4):
            a, b = ri * 4 + ci, ri * 4 + (ci + 1) % 4
            c, d_ = (ri + 1) * 4 + ci, (ri + 1) * 4 + (ci + 1) % 4
            m.tris += [(a, b, c), (b, d_, c)]
    # frame mapping: bend over frames 0..4 (0 .. 1.0 s), idle over 5..8 (0 .. 0.5 s), frame 9 uncovered
    mapping = [(0, nf // 2, "bend", 0.0, 1.0), (nf // 2, nf - 1 - nf // 2, "idle", 0.0, 0.5)]
    return m, mapping

# ---------------------------------------------------------------- model 2: the chain

def make_chain(S, nj=150, nf=10):
    m = Model()
    seg = 0.1 * S
    for j in range(nj):
        m.joints.append({"name": "j%d" % j, "parent": j - 1, "t": (0 if j == 0 else seg, 0, 0)})
    ang = math.radians(2.0)
    m.clips["curl"] = {j: {"r": [(0.0, ('z', 0.0)), (0.9, ('z', ang)) ]} for j in range(nj)}
    for i in range(nj):
        for side in (1, -1):
            inf = [(i, 153), (i - 1, 102)] if i > 0 else [(i, 255)]
            m.verts.append(((i * seg, 0.05 * S * side, 0.0), (0.0, 0.0, 1.0), (i / float(nj), 0.0 if side > 0 else 1.0), inf))
    for i in range(nj - 1):
        a, b, c, d_ = i * 2, i * 2 + 1, (i + 1) * 2, (i + 1) * 2 + 1
        m.tris += [(a, b, c), (b, d_, c)]
    mapping = [(0, nf, "curl", 0.0, 0.9)]
    return m, mapping

# ---------------------------------------------------------------- model 3: the gun (animation layer, design section 13)

def make_gun(S, kick=None, org=(0.0, 0.0, 0.0)):
    """a three-station bar with a 0.1 s fire clip (the root slides forward by S) and a 1.1 s idle clip that ends on its first pose (the loop point),
    mapped as the Tommy gun's fire (frames 4, 5) and idle (30..40) ranges"""
    kick = S if kick is None else kick
    ox, oy, oz = org
    m = Model()
    m.joints = [
        {"name": "root", "parent": -1, "t": (ox, oy, oz)},
        {"name": "slide", "parent": 0, "t": (1.0 * S, 0, 0)},
    ]
    d = math.radians
    m.clips["fire"] = {0: {"t": [(0.0, (ox, oy, oz)), (0.1, (ox + kick, oy, oz))]}}
    m.clips["idle"] = {1: {"r": [(0.0, ('z', 0.0)), (0.55, ('z', d(20))), (1.0, ('z', d(5))), (1.05, ('z', d(10))), (1.1, ('z', 0.0))]}}   # motion across the loop point
    # a clip whose rotation is the quaternion with a negative w (350 degrees about z): blending it with the idle needs the sign alignment of local-space blending
    m.clips["spin"] = {1: {"r": [(0.0, ('z', d(350))), (0.2, ('z', d(350)))]}}
    wsets = [[(0, 255)], [(0, 128), (1, 127)], [(1, 255)]]
    xs = [0.0, 1.0, 2.0]
    corners = [(1, 1), (-1, 1), (-1, -1), (1, -1)]
    for ri, x in enumerate(xs):
        for ci, (cy, cz) in enumerate(corners):
            m.verts.append(((ox + x * S, oy + 0.1 * S * cy, oz + 0.1 * S * cz), norm([0.0, cy, cz]), (x / 2.0, ci / 4.0), wsets[ri]))
    for ri in range(len(xs) - 1):
        for ci in range(4):
            a, b_ = ri * 4 + ci, ri * 4 + (ci + 1) % 4
            c, d_ = (ri + 1) * 4 + ci, (ri + 1) * 4 + (ci + 1) % 4
            m.tris += [(a, b_, c), (b_, d_, c)]
    mapping = [(4, 2, "fire", 0.0, 0.1), (20, 3, "spin", 0.0, 0.2), (30, 11, "idle", 0.0, 1.0)]
    return m, mapping

def sample_pieces(m, mapping, nf, pos, first, count, loop):
    """the poses (clip, time, weight) one sample of an animation request stands for, by the rules of the design (13.4): inside one range the clip at the
    continuous time (a loop runs on through the loop point), across ranges the two neighbouring frames' poses"""
    f0 = int(math.floor(pos))
    fr = pos - f0
    r0, c0, t0 = frame_time(mapping, f0)
    c0 = c0 or next(iter(m.clips))
    if fr < 1e-6:
        return [(c0, t0, 1.0)]
    f1 = f0 + 1
    if loop and first <= f0 < first + count:
        f1 = first + (f0 - first + 1) % count
    r1, c1, t1 = frame_time(mapping, f1)
    c1 = c1 or next(iter(m.clips))
    if r0 >= 0 and r0 == r1:
        first_r, count_r, _c, ta, tb = mapping[r0]
        step = (tb - ta) / (count_r - 1) if count_r > 1 else 0.1
        return [(c0, t0 + step * fr, 1.0)]
    return [(c0, t0, 1.0 - fr), (c1, t1, fr)]

def request_matrices(m, mapping, nf, samples):
    """samples: [(pos, first, count, loop, weight)]: the blended 3x4 skin matrices"""
    acc = None
    for pos, first, count, loop, w in samples:
        for clip, t, pw in sample_pieces(m, mapping, nf, pos, first, count, loop):
            mats = m.skin_matrices(clip, t)
            if acc is None:
                acc = [[[0.0] * 4 for _ in range(4)] for _ in mats]
            for j in range(len(mats)):
                for r in range(4):
                    for c in range(4):
                        acc[j][r][c] += mats[j][r][c] * w * pw
    return acc

def request_matrices_local(m, mapping, nf, samples):
    """RANIM_BLEND_LOCAL (design 13.3.2): all pieces of all samples are blended in local joint space (translation: weighted sum; rotation: the normalised
    weighted sum of quaternions with their signs aligned to the newest piece's; weights renormalised), then the hierarchy is concatenated once"""
    pieces = []
    for pos, first, count, loop, w in samples:
        if not w > 1e-6:
            continue
        for clip, t, pw in sample_pieces(m, mapping, nf, pos, first, count, loop):
            pieces.append((clip, t, w * pw))
    total = sum(p[2] for p in pieces)
    nj = len(m.joints)
    ref = [m.local_trq(j, pieces[-1][0], pieces[-1][1]) for j in range(nj)]
    tr_acc = [[0.0, 0.0, 0.0] for _ in range(nj)]
    q_acc = [[0.0, 0.0, 0.0, 0.0] for _ in range(nj)]
    for clip, t, w in pieces:
        w /= total
        for j in range(nj):
            tr, q = m.local_trq(j, clip, t)
            sg = -1.0 if sum(a * b for a, b in zip(q, ref[j][1])) < 0 else 1.0
            for c in range(3):
                tr_acc[j][c] += w * tr[c]
            for c in range(4):
                q_acc[j][c] += w * sg * q[c]
    locs = []
    for j in range(nj):
        l = math.sqrt(sum(c * c for c in q_acc[j]))
        locs.append((tr_acc[j], [c / l for c in q_acc[j]]))
    return m.skin_matrices_local(locs)

def write_anim_expect(f, name, m, mapping, nf, requests):
    f.write("model %s %d\n" % (name, nf))
    for samples, mode in requests:
        mats = request_matrices(m, mapping, nf, samples) if mode == "linear" else request_matrices_local(m, mapping, nf, samples)
        f.write("req %d %s\n" % (len(samples), mode))
        for pos, first, count, loop, w in samples:
            f.write("sample %.9g %d %d %d %.9g\n" % (pos, first, count, loop, w))
        for v in m.verts:
            p, n = posed(m, mats, v)
            f.write("v %s %s %s\n" % (fmt(to_quake(v[0])), fmt(to_quake(p)), fmt(to_quake(n))))

# ---------------------------------------------------------------- glb of a skinned model (with optional damage)

def make_png(w=16, h=16):
    """a small RGB test image that cannot be mistaken for a Kingpin skin: a magenta / green checker with a cyan top row (plain zlib + struct)"""
    import zlib
    rows = b""
    for y in range(h):
        row = b"\0"
        for x in range(w):
            if y == 0:
                c = (0, 255, 255)
            else:
                c = (255, 0, 255) if ((x // 4) + (y // 4)) % 2 == 0 else (0, 200, 0)
            row += bytes(c)
        rows += row
    def chunk(t, b):
        return struct.pack(">I", len(b)) + t + b + struct.pack(">I", zlib.crc32(t + b) & 0xFFFFFFFF)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b"")

def build_skinned(path, m, S, opts=None):
    opts = opts or {}
    g = Glb()
    nj = len(m.joints)
    pos = [c for v in m.verts for c in v[0]]
    nrm = [c for v in m.verts for c in v[1]]
    st = [c for v in m.verts for c in v[2]]
    jidx = []
    wts = []
    for v in m.verts:
        inf = list(v[3]) + [(0, 0)] * (4 - len(v[3]))
        for j, w in inf[:4]:
            jidx.append(j)
        for j, w in inf[:4]:
            wts.append(w / 255.0)
    if "bad_joint" in opts:
        jidx[0] = opts["bad_joint"]
    if "bad_weight_sum" in opts:
        wts[0] *= 0.5
    if "neg_weight" in opts:
        wts[1] = -0.25
    mn = [min(pos[i::3]) for i in range(3)]
    mx = [max(pos[i::3]) for i in range(3)]
    aP = g.f32(pos, "VEC3", len(m.verts), [mn, mx], 34962)
    aN = g.f32(nrm, "VEC3", len(m.verts), None, 34962)
    aT = g.f32(st, "VEC2", len(m.verts), None, 34962)
    if max(jidx) > 255:
        aJ = g.add(struct.pack("<%dH" % len(jidx), *jidx), 5123, "VEC4", len(m.verts), None, 34962)
    else:
        aJ = g.add(bytes(jidx), 5121, "VEC4", len(m.verts), None, 34962)
    aW = g.f32(wts, "VEC4", len(m.verts), None, 34962)
    idx = [i for t in m.tris for i in t]
    aI = g.add(struct.pack("<%dH" % len(idx), *idx), 5123, "SCALAR", len(idx), None, 34963)
    ibm = []
    for j in range(nj):
        ibm += colmajor(m.ibm(j))
    aB = g.f32(ibm, "MAT4", nj)
    attrs = {"POSITION": aP, "NORMAL": aN, "TEXCOORD_0": aT, "JOINTS_0": aJ, "WEIGHTS_0": aW}
    if "joints1" in opts:
        attrs["JOINTS_1"] = g.add(bytes(jidx), 5121, "VEC4", len(m.verts), None, 34962)
    nodes = []
    # node 0: armature; nodes 1..nj: joints; node nj+1: mesh
    arm = {"name": "Armature", "translation": list(m.armature_t), "rotation": m.armature_q, "children": []}
    nodes.append(arm)
    for j, jt in enumerate(m.joints):
        n = {"name": jt["name"], "translation": list(jt["t"])}
        if opts.get("joint_matrix") and j == 1:
            n = {"name": jt["name"], "matrix": colmajor(trans(*jt["t"]))}
        nodes.append(n)
    for j, jt in enumerate(m.joints):
        if jt["parent"] < 0:
            arm["children"].append(1 + j)
        else:
            nodes[1 + jt["parent"]].setdefault("children", []).append(1 + j)
    meshnode = {"name": "mesh", "mesh": 0, "skin": 0}
    if opts.get("extras_map"):
        meshnode["extras"] = {"kingpin": {"frames": opts["extras_map"]}}
    nodes.append(meshnode)
    skin = {"joints": [1 + j for j in range(nj)], "skeleton": 1}
    if not opts.get("no_ibm"):
        skin["inverseBindMatrices"] = aB
    prim = {"attributes": attrs, "indices": aI, "mode": 4}
    anims = []
    if not opts.get("no_anim"):
        for cname, tracks in m.clips.items():
            samplers, channels = [], []
            for j, tr in tracks.items():
                for path_, keys in (("translation", tr.get("t")), ("rotation", tr.get("r"))):
                    if not keys:
                        continue
                    times = [k[0] for k in keys]
                    if path_ == "translation":
                        vals = [c for k in keys for c in k[1]]
                        at = "VEC3"
                    else:
                        vals = [c for k in keys for c in quat_axis(k[1][0], k[1][1])]
                        at = "VEC4"
                    ain = g.f32(times, "SCALAR", len(times), [[min(times)], [max(times)]])
                    nout = len(times) + (1 if opts.get("anim_count_mismatch") else 0)
                    if opts.get("anim_count_mismatch"):
                        vals = vals + vals[:(3 if at == "VEC3" else 4)]
                    aout = g.f32(vals, at, nout)
                    samplers.append({"input": ain, "output": aout, "interpolation": "LINEAR"})
                    channels.append({"sampler": len(samplers) - 1, "target": {"node": 1 + j, "path": path_}})
            anims.append({"name": cname, "samplers": samplers, "channels": channels})
    doc = {"scene": 0, "scenes": [{"nodes": [0, nj + 1]}], "nodes": nodes, "meshes": [{"name": "mesh", "primitives": [prim]}],
           "skins": [skin], "animations": anims}
    if opts.get("png"):
        # a material with an embedded base-colour image (the model's own texture, design 13.14)
        png = opts["png"]
        while len(g.bin) % 4:
            g.bin.append(0)
        g.views.append({"buffer": 0, "byteOffset": len(g.bin), "byteLength": len(png)})
        g.bin += png
        doc["images"] = [{"bufferView": len(g.views) - 1, "mimeType": "image/png"}]
        doc["textures"] = [{"source": 0}]
        doc["materials"] = [{"name": "own", "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0.0, "roughnessFactor": 1.0}}]
        prim["material"] = 0
    g.write(path, doc)

# ---------------------------------------------------------------- the reference: the same model baked as morph targets

def build_morph(path, m, mapping, nf, default_clip, S):
    g = Glb()
    n = len(m.verts)
    base = None
    tpos, tnrm = [], []
    for f in range(nf):
        mats, _ = pose_matrices(m, mapping, default_clip, f, f, 0.0, 1)
        P = [posed(m, mats, v) for v in m.verts]
        if base is None:
            base = P
        tpos.append([c for (p, nn) in P for c in p])
        tnrm.append([c for (p, nn) in P for c in nn])
    pos0, nrm0 = tpos[0], tnrm[0]
    st = [c for v in m.verts for c in v[2]]
    mn = [min(pos0[i::3]) for i in range(3)]
    mx = [max(pos0[i::3]) for i in range(3)]
    aP = g.f32(pos0, "VEC3", n, [mn, mx], 34962)
    aN = g.f32(nrm0, "VEC3", n, None, 34962)
    aT = g.f32(st, "VEC2", n, None, 34962)
    idx = [i for t in m.tris for i in t]
    aI = g.add(struct.pack("<%dH" % len(idx), *idx), 5123, "SCALAR", len(idx), None, 34963)
    targets = []
    for f in range(nf):
        dp = [a - b for a, b in zip(tpos[f], pos0)]
        dn = [a - b for a, b in zip(tnrm[f], nrm0)]
        targets.append({"POSITION": g.f32(dp, "VEC3", n), "NORMAL": g.f32(dn, "VEC3", n)})
    prim = {"attributes": {"POSITION": aP, "NORMAL": aN, "TEXCOORD_0": aT}, "indices": aI, "mode": 4, "targets": targets}
    doc = {"scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"name": "mesh", "mesh": 0}],
           "meshes": [{"name": "mesh", "primitives": [prim], "extras": {"targetNames": ["f%d" % f for f in range(nf)]}}]}
    g.write(path, doc)

# ---------------------------------------------------------------- the expected values

def fmt(vs):
    return " ".join("%.9g" % v for v in vs)

def write_expect(f, name, m, mapping, nf, poses, emit_vertex, default_clip):
    f.write("good %s %d %d\n" % (name, nf, len(poses)))
    for (frame, old, back, same) in poses:
        mats, how = pose_matrices(m, mapping, default_clip, frame, old, back, same)
        f.write("pose %d %d %.9g %d %s\n" % (frame, old, back, same, how))
        for v in m.verts:
            p, n = posed(m, mats, v)
            f.write("v %s %s %s\n" % (fmt(to_quake(v[0])), fmt(to_quake(p)), fmt(to_quake(n))))
    if emit_vertex is not None:
        v = m.verts[emit_vertex]
        f.write("emitter %s\n" % fmt(to_quake(v[0])))
        for fr in range(nf):
            mats, _ = pose_matrices(m, mapping, default_clip, fr, fr, 0.0, 1)
            p, _n = posed(m, mats, v)
            f.write("emitpos %d %s\n" % (fr, fmt(to_quake(p))))

def write_mapping(path, mapping):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write("# frame mapping: range FIRST COUNT CLIP START END (seconds)\n")
        for (first, count, clip, t0, t1) in mapping:
            f.write("range %d %d %s %g %g\n" % (first, count, clip, t0, t1))

def main():
    out = sys.argv[1]
    S = 1.0
    nf = 10
    if "--scale" in sys.argv:
        S = float(sys.argv[sys.argv.index("--scale") + 1])
    if "--frames" in sys.argv:
        nf = int(sys.argv[sys.argv.index("--frames") + 1])
    def opt(name, default=None):
        return sys.argv[sys.argv.index(name) + 1] if name in sys.argv else default
    host_bar, host_chain = opt("--bar-as"), opt("--chain-as")        # e.g. models/props/fan/tris: where the models go for the game
    nf_bar, nf_chain = int(opt("--frames-bar", nf)), int(opt("--frames-chain", nf))
    S_chain = float(opt("--chain-scale", S))
    d = os.path.join(out, "models", "test")
    os.makedirs(out, exist_ok=True)
    ex = open(os.path.join(out, "expect.txt"), "w")
    ex.write("# generated by mkskel_test.py scale %g\n" % S)

    bar, bmap = make_bar(S)
    # the bar's mapping needs frames 0..8: the original has at least 10 frames
    nfb = max(nf, 10)
    build_skinned(os.path.join(d, "bar.glb"), bar, S)
    write_mapping(os.path.join(d, "bar.frames"), bmap)
    poses = [(2, 1, 0.5, 0), (4, 3, 0.25, 0), (6, 5, 0.6, 0), (5, 4, 0.5, 0), (9, 2, 0.3, 0), (3, 2, 0.7, 1), (3, 2, 0.0, 0), (0, 0, 0.0, 0),
             (1, 2, 0.5, 0), (8, 7, 0.9, 0)]
    write_expect(ex, "models/test/bar.mdx", bar, bmap, nfb, poses, 9, "bend")
    build_morph(os.path.join(out, "ref", "models", "test", "bar.glb"), bar, bmap, nfb, "bend", S)

    # an opted-in skeletal gun for the game itself (OUTDIR/skel/<host>.glb + .frames with ranges, states and the Tommy layers; the hands use the same table):
    # a reference model for the animation layer's pictures. --gun-as models/weapons/v_tomgun/tomgun [--gun-scale S] [--gun-kick K] [--gun-org x,y,z]
    host_gun = opt("--gun-as")
    if host_gun:
        gs = float(opt("--gun-scale", 6.0))
        gk = float(opt("--gun-kick", 2.0))
        go = tuple(float(v) for v in opt("--gun-org", "6,-7,-6").split(","))
        g2, gm2 = make_gun(gs, gk, go)
        own = "--gun-own" in sys.argv                # the gun carries an embedded image (the skin = embedded property in its X.mdx.props then picks it up)
        gopts = {"png": make_png()} if own else None
        build_skinned(os.path.join(out, "skel", host_gun + ".glb"), g2, gs, gopts)
        write_mapping(os.path.join(out, "skel", host_gun + ".frames"), gm2)
        with open(os.path.join(out, "skel", host_gun + ".frames"), "a") as gf:
            gf.write("state draw 0 4" + chr(10) + "state fire 4 2 free 0.1" + chr(10) + "state reload 6 24" + chr(10) + "state idle 30 11 loop" + chr(10) + "state putaway 41 6" + chr(10))
            gf.write("layer settle rigid offset -1 0 0 hold fire in 0.08 out 0.30 smooth" + chr(10))
            gf.write("layer judder rigid offset -0.12 0 0.03 angles -0.35 0 0 shot frame 4 5 in 0.015 out 0.085 jitter 0.35 while fire" + chr(10))
        hostdir = os.path.dirname(host_gun)
        for hand in ("lhand", "rhand"):
            with open(os.path.join(out, "skel", hostdir, hand + ".frames"), "w") as hf:
                hf.write("use " + os.path.basename(host_gun) + ".frames" + chr(10))

    # the gun of the animation layer (design section 13): the model, its sidecar with states, and the expected poses of requests
    gun, gmap = make_gun(S)
    build_skinned(os.path.join(d, "gun.glb"), gun, S)
    write_mapping(os.path.join(d, "gun.frames"), gmap)
    with open(os.path.join(d, "gun.frames"), "a") as gf:
        gf.write("state fire 4 2 free 0.1\nstate idle 30 11 loop\n")
    nfg = 47
    base = [
        [(4.5, 4, 2, 0, 1.0)],
        [(5.0, 4, 2, 0, 1.0)],
        [(4.0, 4, 2, 0, 1.0)],
        [(33.0, 30, 11, 1, 1.0)],
        [(40.5, 30, 11, 1, 1.0)],         # through the loop point: the idle clip at 1.05 s
        [(40.9, 30, 11, 1, 1.0)],
        [(30.0, 30, 11, 1, 1.0)],
        [(39.25, 30, 11, 1, 1.0)],
        [(33.0, 30, 11, 1, 0.4), (4.5, 4, 2, 0, 0.6)],      # a transition: idle fading into fire
        [(4.75, 4, 2, 0, 0.25), (35.5, 30, 11, 1, 0.75)],
        [(29.5, 29, 1, 0, 1.0)],          # a frame in no range next to one in a range: the two poses blended
        [(10.0, 10, 1, 0, 1.0)],          # frames in no range at all: the first clip at time 0
        # fades (A2): three and four samples, a fractional frozen pose among them, a pose with a negative-w rotation (the spin clip) in the mix
        [(4.37, 4, 2, 0, 0.2), (33.0, 30, 11, 1, 0.3), (35.5, 30, 11, 1, 0.1), (5.0, 4, 2, 0, 0.4)],
        [(21.0, 20, 3, 0, 0.35), (36.5, 30, 11, 1, 0.65)],
        [(40.5, 30, 11, 1, 0.25), (20.5, 20, 3, 0, 0.5), (4.25, 4, 2, 0, 0.25)],
        [(29.5, 29, 1, 0, 0.5), (31.0, 30, 11, 1, 0.5)],
    ]
    reqs = [(r, mode) for r in base for mode in ("local", "linear")]
    with open(os.path.join(out, "expect_anim.txt"), "w") as af:
        write_anim_expect(af, "models/test/gun.mdx", gun, gmap, nfg, reqs)

    chain, cmap = make_chain(S)
    build_skinned(os.path.join(d, "chain.glb"), chain, S)
    write_mapping(os.path.join(d, "chain.frames"), cmap)
    cposes = [(3, 2, 0.5, 0), (9, 8, 0.2, 0), (9, 0, 0.5, 0), (5, 5, 0.0, 0)]
    write_expect(ex, "models/test/chain.mdx", chain, cmap, nfb, cposes, 150, "curl")
    build_morph(os.path.join(out, "ref", "models", "test", "chain.glb"), chain, cmap, nfb, "curl", S)

    # the same two models as replacements of real originals (in-game pictures): OUTDIR/skel/<host>.glb + .frames, OUTDIR/ref/<host>.glb (morph baked)
    if host_bar:
        b2, m2 = make_bar(S, nf_bar)
        build_skinned(os.path.join(out, "skel", host_bar + ".glb"), b2, S)
        write_mapping(os.path.join(out, "skel", host_bar + ".frames"), m2)
        build_morph(os.path.join(out, "ref", host_bar + ".glb"), b2, m2, nf_bar, "bend", S)
    if host_chain:
        c2, cm2 = make_chain(S_chain, 150, nf_chain)
        build_skinned(os.path.join(out, "skel", host_chain + ".glb"), c2, S_chain)
        write_mapping(os.path.join(out, "skel", host_chain + ".frames"), cm2)
        build_morph(os.path.join(out, "ref", host_chain + ".glb"), c2, cm2, nf_chain, "curl", S_chain)

    # the same bar with its mapping in the mesh node's extras (a string property, lines separated by newline and ';') and no sidecar file
    text = "# frame mapping in the extras" + chr(10) + "range 0 %d bend 0 1.0; range %d %d idle 0 0.5" % (nfb // 2, nfb // 2, nfb - 1 - nfb // 2)
    build_skinned(os.path.join(d, "bar_extras.glb"), bar, S, {"extras_map": text})
    write_expect(ex, "models/test/bar_extras.mdx", bar, bmap, nfb, poses, 9, "bend")

    # malformed variants (of the bar); the mapping file of each is the bar's unless noted
    bad = [
        ("bad_joint_index", {"bad_joint": 7}, None, "joint index"),
        ("bad_weight_sum", {"bad_weight_sum": 1}, None, "weights sum"),
        ("bad_negative_weight", {"neg_weight": 1}, None, "weight"),
        ("bad_no_ibm", {"no_ibm": 1}, None, "inverse bind"),
        ("bad_joints1", {"joints1": 1}, None, "JOINTS_1"),
        ("bad_joint_matrix", {"joint_matrix": 1}, None, "matrix"),
        ("bad_anim_counts", {"anim_count_mismatch": 1}, None, "invalid glTF"),
        ("bad_map_clip", {}, [(0, 5, "nosuchclip", 0.0, 1.0)], "nosuchclip"),
        ("bad_map_frames", {}, [(0, 50, "bend", 0.0, 1.0)], "frames"),
        ("bad_map_overlap", {}, [(0, 5, "bend", 0.0, 1.0), (3, 4, "idle", 0.0, 0.5)], "two ranges"),
        ("bad_map_time", {}, [(0, 5, "bend", 0.0, 7.0)], "long"),
    ]
    for name, opts, mp, msg in bad:
        build_skinned(os.path.join(d, name + ".glb"), bar, S, opts)
        write_mapping(os.path.join(d, name + ".frames"), mp or bmap)
        ex.write("bad models/test/%s.mdx %d %s\n" % (name, nfb, msg))
    # too many joints
    big, bigmap = make_chain(S, 300)
    build_skinned(os.path.join(d, "bad_300_joints.glb"), big, S)
    write_mapping(os.path.join(d, "bad_300_joints.frames"), bigmap)
    ex.write("bad models/test/bad_300_joints.mdx %d joints\n" % nfb)
    # truncated: half of the good file
    data = open(os.path.join(d, "bar.glb"), "rb").read()
    open(os.path.join(d, "bad_truncated.glb"), "wb").write(data[:len(data) // 2])
    write_mapping(os.path.join(d, "bad_truncated.frames"), bmap)
    ex.write("bad models/test/bad_truncated.mdx %d \n" % nfb)
    ex.close()
    print("wrote", out)

if __name__ == "__main__":
    main()
