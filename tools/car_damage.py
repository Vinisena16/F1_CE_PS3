"""The crash damage of a car model made from its close-up one (car_lods.generate, season_pack.py genlods).

A 2006 car's CarParts.sg has, next to lod0-2, a branch carparts.damage: when a part breaks the game hides the node of
that name (nose, fwing, rwing, suspensionfull_fl/fr) in every detail level, shows its replacement
(replacementpieces.nose_replacement, suspensionfl/fr_smashed) and lets the debris fly (fwing_damaged1-5,
nose_damaged1-6, rwing_damaged1-5, suspension..._damaged1-6). Models/<Car>/Collision.col says which piece belongs to
which part and holds the boxes the debris falls with: each is centred on its node.

Made here: the debris of the wings and the nose, and the nose stump. The new car's parts are shared out like the
original ones were: a point goes to the original piece whose surface is nearest, once the two parts are laid over each
other; triangles across a border are split until the border is JAG fine (a jagged break). Each piece of debris is moved
so that its middle is where its box is. The broken inside of the stump is the game's, fitted to the new nose. The
suspension pieces stay the game's: plain carbon. The nodes keep their places, so Collision.col fits as it is.
"""
import functools
import math

import car_lods
import sg

PARTS = ('fwing', 'rwing', 'nose')
STUMP = 'nose_replacement'
# the nodes a damage file replaces (what it lacks of them is empty in the game)
SCOPE = {f'{part}_damaged{n}' for part in PARTS for n in range(1, 10)} | {STUMP}
TRIS = 600              # triangles of a part before it is cut (or the original debris' number, when higher)
JAG = 0.03              # metres: how fine the borders between two pieces are cut
SAMPLE = 0.03           # metres between the points standing for the original pieces
THIN = 0.012            # metres: closer ones of the same piece are one
TURNED = 0.03           # metres a surface facing the other way counts as further away
STRAY = 0.3             # metres outside the part's own box: a stray triangle or object, left out
LINING = 0.003          # metres between the nose's skin and its carbon inside
UNDER = 0.005           # metres the broken inside of the nose stays under its skin
SLICES = 12             # cross-sections of the nose, to fit the broken inside
MIN_PIECE = 8           # triangles of a piece no part of the new car falls to


def _mid(a, b):
    return tuple((x + y) / 2 for x, y in zip(a, b))


def _dist2(a, b):
    return (a[0] - b[0]) ** 2 + (a[1] - b[1]) ** 2 + (a[2] - b[2]) ** 2


def _split(tri):
    """The two halves of a triangle ((position, ...) corners, every value a tuple) across its longest edge."""
    k = max(range(3), key=lambda i: _dist2(tri[i][0], tri[(i + 1) % 3][0]))
    a, b, c = tri[k], tri[(k + 1) % 3], tri[(k + 2) % 3]
    m = tuple(x and _mid(x, y) for x, y in zip(a, b))
    return (a, m, c), (m, b, c)


def _longest2(tri):
    return max(_dist2(tri[i][0], tri[(i + 1) % 3][0]) for i in range(3))


def _corners(obj):
    """The triangles of an object as 3 corners (position, normal, uv0, uv1 or None) each, with its materials."""
    pos, uv0, uv1, nrm, tris, mats = obj
    out = []
    for t, m in zip(tris, mats):
        p = [tuple(pos[i][:3]) for i in t]
        face = car_lods._cross(car_lods._sub(p[1], p[0]), car_lods._sub(p[2], p[0]))
        if car_lods._dot(face, face) < 1e-20:
            continue
        flat = car_lods._unit(face)
        out.append((tuple((p[k], tuple(nrm[i][:3]) if nrm else flat, tuple(uv0[i][:2]),
                           tuple(uv1[i][:2]) if uv1 else None) for k, i in enumerate(t)), m))
    return out


def _samples(tris, step=SAMPLE):
    """[(point, normal, area)] spread over the triangles."""
    out, todo = [], [t for t, _ in tris]
    while todo:
        t = todo.pop()
        if _longest2(t) > step * step:
            todo += _split(t)
            continue
        n = car_lods._cross(car_lods._sub(t[1][0], t[0][0]), car_lods._sub(t[2][0], t[0][0]))
        out.append((tuple(sum(c[0][k] for c in t) / 3 for k in range(3)), car_lods._unit(n),
                    math.sqrt(car_lods._dot(n, n)) / 2))
    return out


def _span(values, cut):
    """(low, high) of [(value, weight)] with the share `cut` of the weight left out at each end."""
    values = sorted(values)
    total = sum(w for _, w in values)
    ends = []
    for order in (values, reversed(values)):
        left = cut * total
        for v, w in order:
            left -= w
            if left <= 0:
                break
        ends.append(v)
    return ends


class _Shape:
    """Where a part is: its box, and for the nose its height and width along the car (SLICES cross-sections)."""

    def __init__(self, samples, sliced):
        self.box = [_span([(p[k], a) for p, _, a in samples], 0.002) for k in range(3)]
        self.slices = None
        if sliced:
            lo, hi = self.box[2]
            rows = [[] for _ in range(SLICES)]
            for p, _, a in samples:
                k = int((p[2] - lo) / max(hi - lo, 1e-6) * SLICES)
                if 0 <= k < SLICES:
                    rows[k].append((p, a))
            spans = [[_span([(p[k], a) for p, a in r], 0.02) for k in range(2)] if len(r) > 4 else None for r in rows]
            have = [i for i, s in enumerate(spans) if s]
            self.slices = [spans[min(have, key=lambda j: abs(i - j))] for i in range(SLICES)] if have else None

    def frame(self, t):
        """[(low, high) in x, y] at t (0 = back, 1 = front)."""
        if not self.slices:
            return self.box[:2]
        x = min(max(t * SLICES - 0.5, 0.0), SLICES - 1.0)
        i = min(int(x), SLICES - 2)
        f = x - i
        return [[a + (b - a) * f for a, b in zip(self.slices[i][k], self.slices[i + 1][k])] for k in range(2)]

    def to(self, other, p):
        """The point p of this part's shape at the same place of the other's."""
        lo, hi = self.box[2]
        t = (p[2] - lo) / max(hi - lo, 1e-6)
        z0, z1 = other.box[2]
        out = []
        for k, (a, b) in enumerate(zip(self.frame(t), other.frame(t))):
            half = max(a[1] - a[0], 0.02) / 2
            out.append((b[0] + b[1]) / 2 + (p[k] - (a[0] + a[1]) / 2) / half * max(b[1] - b[0], 0.02) / 2)
        return (*out, z0 + t * (z1 - z0))


class _Pieces:
    """Which piece a point of the new part belongs to: the one with the nearest sample."""
    CELL = 0.04

    def __init__(self, samples):
        """samples: [(point, normal, piece)]; one per THIN of space, direction and piece is enough."""
        thin = {}
        for p, n, piece in samples:
            thin.setdefault((*(round(c / THIN) for c in p), *(round(c) for c in n), piece), (*p, *n, piece))
        self.samples = list(thin.values())
        self.grid = {}
        for s in self.samples:
            self.grid.setdefault(self._key(s), []).append(s)
        self.near, self.found = {}, {}

    def _key(self, p):
        return int(p[0] // self.CELL), int(p[1] // self.CELL), int(p[2] // self.CELL)

    @staticmethod
    def _best(samples, p, n):
        """(cost, piece) of the nearest one."""
        px, py, pz = p
        nx, ny, nz = (c * TURNED * TURNED / 2 for c in n)
        cost, piece = math.inf, None
        for x, y, z, u, v, w, name in samples:
            c = (px - x) ** 2 + (py - y) ** 2 + (pz - z) ** 2 - nx * u - ny * v - nz * w
            if c < cost:
                cost, piece = c, name
        return cost + TURNED * TURNED / 2, piece

    def __call__(self, p, n):
        key = (tuple(round(c, 5) for c in p), tuple(round(c, 1) for c in n))
        if key not in self.found:
            k = self._key(p)
            if k not in self.near:
                self.near[k] = [s for dx in (-1, 0, 1) for dy in (-1, 0, 1) for dz in (-1, 0, 1)
                                for s in self.grid.get((k[0] + dx, k[1] + dy, k[2] + dz), ())]
            cost, piece = self._best(self.near[k], p, n)
            if cost > self.CELL * self.CELL:        # one past the next cell can still be nearer
                piece = self._best(self.samples, p, n)[1]
            self.found[key] = piece
        return self.found[key]


def _under(skin):
    """A function that moves a point of the broken inside under the nose's skin where it would stick out."""
    near = {}
    cell = 0.04
    for p, n, _ in _samples(skin, 0.012):
        near.setdefault(tuple(int(c // cell) for c in p), []).append((p, n))

    def move(p):
        for _ in range(3):
            k = tuple(int(c // cell) for c in p)
            hit = min((s for dx in (-1, 0, 1) for dy in (-1, 0, 1) for dz in (-1, 0, 1)
                       for s in near.get((k[0] + dx, k[1] + dy, k[2] + dz), ())),
                      key=lambda s: _dist2(p, s[0]), default=None)
            out = UNDER + car_lods._dot(car_lods._sub(p, hit[0]), hit[1]) if hit else 0.0
            if out <= 1e-4:
                break
            p = tuple(a - out * b for a, b in zip(p, hit[1]))
        return p
    return functools.lru_cache(maxsize=None)(move)


def _object(tris):
    """An object (positions, uv0, uv1, normals, triangles, materials) of [(corners, material)]."""
    index, corners, faces, mats = {}, [], [], []
    for t, m in tris:
        face = []
        for c in t:
            key = tuple(x and tuple(round(v, 6) for v in x) for x in c)
            if key not in index:
                index[key] = len(corners)
                corners.append(c)
            face.append(index[key])
        if len(set(face)) == 3:
            faces.append(tuple(face))
            mats.append(m)
    uv1 = [c[3] or (0.0, 0.0) for c in corners] if any(c[3] for c in corners) else None
    return [c[0] for c in corners], [c[2] for c in corners], uv1, [c[1] for c in corners], faces, mats


def _box(tris):
    pts = [c[0] for t, _ in tris for c in t]
    return pts and [(min(p[k] for p in pts), max(p[k] for p in pts)) for k in range(3)]


def _mesh_tris(node, world):
    m = node.mesh
    a = m.attrs
    return _corners(([sg.xform(p, world) for p in a['position']], a.get('uv0') or [(0.0, 0.0)] * m.nverts, None,
                     [sg.xform_dir(n, world) for n in a['normal']] if a.get('normal') else None, m.tris,
                     [sg.safe(m.material)] * m.ntris))


def _uv_scale(tris):
    """Texture repeats per metre."""
    area = uv = 0.0
    for t, _ in tris:
        n = car_lods._cross(car_lods._sub(t[1][0], t[0][0]), car_lods._sub(t[2][0], t[0][0]))
        area += math.sqrt(car_lods._dot(n, n))
        a, b, c = (x[2] for x in t)
        uv += abs((b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1]))
    return math.sqrt(uv / area) if area and uv else 4.0


def _lining(tris, material, scale):
    """The inside of a skin: the same triangles seen from behind, just under them, in the broken parts' carbon."""
    out = []
    for t, _ in tris:
        n = car_lods._cross(car_lods._sub(t[1][0], t[0][0]), car_lods._sub(t[2][0], t[0][0]))
        k = max(range(3), key=lambda i: abs(n[i]))
        u, v = [i for i in range(3) if i != k]
        inner = [(tuple(a - LINING * b for a, b in zip(p, nn)), tuple(-c for c in nn),
                  (p[u] * scale, p[v] * scale), None) for p, nn, _, _ in t]
        out.append(((inner[0], inner[2], inner[1]), material))
    return out


def part_of(path):
    names = path.split('.')
    return next((p for p in PARTS if p in names), None)


def _source_parts(scene, objects):
    """{part: [objects]} of the close-up model: by the node each of its objects goes to."""
    placed = sg.simple_car_parts(scene.data, objects, 'lod0', log=lambda m: None)
    if placed is None:
        by_path, by_name = sg.mesh_paths(scene)
        inside = {}         # node name -> its path in lod0
        for p in by_path:
            if p.startswith('carparts.lod0.'):
                inside.setdefault(p.rsplit('.', 1)[1], p)
        placed = {(n if n in by_path else inside.get(n.split('.')[-1], n)): o for n, o in objects.items()}
    out = {p: [] for p in PARTS}
    for path, obj in placed.items():
        part = part_of(path)
        if part and obj[4]:
            out[part].append(obj)
    return out


def make(data, objects, flipped=(), parts=PARTS):
    """{mesh node name: object} for the damage branch of a car (data: the game's CarParts.sg) from its close-up
    objects (sg.obj_meshes, sg.gltf_meshes), and [lines about it]. flipped: the game's materials whose v the import
    keeps as the file has it (upright pictures): the game's own geometry is given turned for them. parts: only these
    (they do not depend on each other)."""
    scene = sg.SceneGraph(data)
    layered = {m.name for m in scene.materials if 'BaseColour2' in m.samplers}
    originals = {p: [] for p in PARTS}      # the game's close-up parts
    debris, stump, skin = {p: {} for p in PARTS}, [], set()
    carbon = None
    names = {}
    for node, world, _, path in scene.walk():
        if not node.mesh:
            continue
        names[node.name] = names.get(node.name, 0) + 1
        part = part_of('.'.join(path))
        if 'damage' in path:
            piece = next((n for n in path if n in SCOPE), None)
            if piece == STUMP:
                stump.append((node, world, '.'.join(path + (node.name,))))
            elif piece:
                debris[piece.split('_')[0]].setdefault(piece, []).append((node, world))
            elif carbon is None and '_damaged' in node.name:
                carbon = _mesh_tris(node, world)        # a broken suspension arm
        elif part and 'lod0' in path:
            originals[part] += _mesh_tris(node, world)
        if part == 'nose' and ('lod0' in path or 'lod1' in path):
            skin |= {tuple(round(c, 3) for c in sg.xform(p, world)) for p in node.mesh.attrs['position']}
    if not stump or not all(debris.values()) or carbon is None:
        raise ValueError('this car has no damage model in the game')
    scale, carbon = _uv_scale(carbon), carbon[0][1]
    name_of = lambda node, path: node.name if names[node.name] == 1 else path  # noqa: E731
    out, log = {}, []

    for part, sources in _source_parts(scene, objects).items():
        if part not in parts:
            continue
        pieces = {name: [t for n, w in meshes for t in _mesh_tris(n, w)] for name, meshes in debris[part].items()}
        # placeholders (a small plane at the car's origin) would make the part's box a wrong one
        old = _Shape(_samples(originals[part]), part == 'nose')
        sources = [o for o in sources if all(old.box[k][0] - STRAY < (a + b) / 2 < old.box[k][1] + STRAY
                                             for k, (a, b) in enumerate(_box(_corners(o)) or old.box))]
        if not sources:
            log.append(f'{part}: not in the model, its damage is empty')
            continue
        count = sum(len(o[4]) for o in sources)
        budget = max(TRIS, sum(map(len, pieces.values())))
        tris = []
        for obj in sources:
            keep = max(car_lods.MIN_TRIS, len(obj[4]) * budget // count)
            if len(obj[4]) > keep:
                mesh = car_lods._Mesh(obj)
                if mesh.alive > keep:
                    mesh.run(keep)
                obj = mesh.result(obj[2] is not None, obj[3] is not None) if mesh.alive else obj
            tris += _corners(obj)
        new = _Shape(_samples(tris), part == 'nose')
        tris = [(t, m) for t, m in tris if all(new.box[k][0] - STRAY < c[0][k] < new.box[k][1] + STRAY
                                               for c in t for k in range(3))]
        inside = []
        if part == 'nose':
            # the stump: its skin and what lay on the nose's own surface is remade, the broken inside is kept
            shell = []
            for node, world, path in stump:
                pts = [tuple(round(c, 3) for c in sg.xform(p, world)) for p in node.mesh.attrs['position']]
                if node.mesh.material in layered or sum(p in skin for p in pts) > len(pts) / 2:
                    shell.append((node, path))
                    pieces.setdefault(STUMP, []).extend(_mesh_tris(node, world))
                else:
                    inside.append((node, world, path))
            if not shell:
                raise ValueError('the nose stump of the game has no painted part')
        where = _Pieces([(old.to(new, p), n, name) for name, t in pieces.items() for p, n, _ in _samples(t)])
        cut = {name: [] for name in pieces}
        todo = list(tris)
        while todo:
            t, m = todo.pop()
            face = car_lods._unit(car_lods._cross(car_lods._sub(t[1][0], t[0][0]), car_lods._sub(t[2][0], t[0][0])))
            centre = tuple(sum(c[0][k] for c in t) / 3 for k in range(3))
            home = where(centre, face)
            if _longest2(t) > JAG * JAG and any(where(c[0], face) != home for c in t):
                todo += [(half, m) for half in _split(t)]
            else:
                cut[home].append((t, m))
        for name, got in cut.items():
            box = _box(pieces[name])
            middle = tuple((a + b) / 2 for a, b in box)
            if len(got) < MIN_PIECE:
                # nothing of the new car is there: the bit of the part nearest to it
                at = old.to(new, middle)
                got += sorted(tris, key=lambda t: _dist2(tuple(sum(c[0][k] for c in t[0]) / 3 for k in range(3)),
                                                         at))[:MIN_PIECE - len(got)]
            if part == 'nose':
                got = got + _lining(got, carbon, scale)
            if name == STUMP:
                node, path = max(shell, key=lambda s: (s[0].mesh.material in layered, s[0].mesh.ntris))
            else:
                node, path = max(((n, name) for n, _ in debris[part][name]), key=lambda s: s[0].mesh.ntris)
                # the debris lies on the ground as its box does: its middle at the box's
                now = [(a + b) / 2 for a, b in _box(got)]
                move = [a - b for a, b in zip(middle, now)]
                got = [(tuple((tuple(a + b for a, b in zip(c[0], move)), *c[1:]) for c in t), m) for t, m in got]
                path = f'carparts.damage.{name}.{node.name}'
            out[name_of(node, path)] = _object(got)
        under = _under(tris) if inside else None
        for node, world, path in inside:
            turn = sg.safe(node.mesh.material) in flipped
            out[name_of(node, path)] = _object([
                (tuple((under(old.to(new, p)), n, (u[0], 1.0 - u[1]) if turn else u, None) for p, n, u, _ in t), m)
                for t, m in _mesh_tris(node, world)])
        log.append(f'{part}: {count} triangles cut into ' + ', '.join(f'{n} {len(t)}' for n, t in sorted(cut.items())))
    return out, log
