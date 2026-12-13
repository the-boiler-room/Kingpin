"""kp_overlay_rules: the placement and size rules of the map overlay in ONE place (pure python, no bpy, no numpy), imported by kp_maptools (the toolkit that
builds and checks pieces against the OLD SECTION) and by kp_overlay_check (the validator that checks an exported file against the BSP), so the two cannot
disagree about a number. Contract: moddocs/docs/environment.md ("Where a piece may sit"); design section 25 of docs/model-renderer-design.md.

The rules (every number is the rule unless marked INFERRED):
  floors        exactly on the 1999 plane (|offset| <= FLOOR_TOL). A FLOOR is a face whose normal.z > FLOOR_NZ (0.95): flat floors only. A chamfer (45 degrees)
                or a cove (a curved floor edge) is a WALL for this rule.
  walls         within reach: on the old plane or up to MAX_BEHIND (8) units behind it; never in front (more than FRONT_TOL in front is an error).
                A cove (a curved floor edge in place of the straight chamfer) may bow up to COVE_BOW (7.99) units behind the chamfer line: inside the 8 u rule.
  out of reach  free. Reach = what a player box (32 x 32 x 72, standing, eye 64) can touch. Above PLAYER_H + JUMP + REACH_MARGIN over the floor nothing can be touched.
  jump zone     between PLAYER_H + REACH_MARGIN and PLAYER_H + JUMP + REACH_MARGIN over the floor only a JUMPING player touches the old surface: a surface that
                breaks the wall rule there is a WARNING (the author decides), not an error.
  dressing      a piece without a hide list (and not `free`, not water): within reach every point of it lies at most DRESSING_MAX (8) units from the nearest BSP
                surface that is not a floor (walls, chamfers, ceilings, caps; corner saddles up to CORNER_MAX, 12, where two walls meet). The placement check
                (planes of hidden faces) skips it; the dressing check measures it. Jump zone: a warning; out of reach: free.
  flat films    EXCEPTION (the rule): silt, sludge, scum, paper lying FLAT on the floor or the water
                are walked over, not through, so they may reach any width. Judged per CONNECTED PART (triangles sharing a vertex position, welded at 1/64 u),
                never per face, so a tall piece cannot pass on its flat top: a part is a film when EVERY triangle faces up (normal.z > FILM_NZ, 0.95) and
                EVERY vertex lies at most FILM_LIFT (1) unit above (and at most FILM_TOL below) the surface it rests on. That surface is the highest flat
                floor or water surface under the part (BSP floor faces, BSP water / translucent faces, the overlay's water pieces) that lies under at least
                one vertex (footprint test on x, y: the surface's bounding box grown by FILM_GROW, 16) and no higher than the part's lowest vertex + FILM_TOL: one plane for the whole part, so the edge of a
                film tucked under a cove counts too. Anything thicker, tilted or standing stays under the 8 u rule.
  names         a path in the file (lightmap, texture, image uri) is at most MAX_QPATH (63) characters: the engine's MAX_QPATH buffer.
"""

PLAYER_W, PLAYER_H, PLAYER_EYE = 32.0, 72.0, 64.0
JUMP = 46.0                      # INFERRED: Quake II jump rise is about 45.6 units; Kingpin's value not verified
REACH_MARGIN = 8.0               # a surface within this distance of a reachable player box counts as "within reach"
ON_PLANE = 0.5                   # |behind| <= this: on the old plane
FRONT_TOL = 0.5                  # more than this in front of the old plane within reach: refused
MAX_BEHIND = 8.0                 # walls within reach may sit up to this far behind the old plane
COVE_BOW = 7.99                  # a cove bows at most this far behind the chamfer line (stays inside MAX_BEHIND)
FLOOR_NZ = 0.95                  # a flat floor: normal.z above this. Chamfers (0.707) and coves are walls
FLOOR_TOL = 0.05                 # floors sit exactly on the plane (float tolerance)
DRESSING_MAX = 8.0               # dressing within reach: at most this far from the nearest non-floor BSP surface
CORNER_MAX = 12.0                # ... where two walls meet (an inside corner: a hose saddle)
CORNER_DOT = 0.9                 # two wall faces are "two walls" (a corner) when their normals differ by more than ~26 degrees (dot below this)
CORNER_ZONE = 20.0               # INFERRED: a point is in an inside corner when two such walls both lie within this distance (a saddle 10 u off one wall is
                                 # 12.4 u off the other at pv_h's N1 bend)
FILM_NZ = 0.95                   # flat film : every triangle of the part faces up, normal.z above this
FILM_LIFT = 1.0                  # ... and every vertex is at most this far above the floor / water surface the part rests on
FILM_TOL = 0.05                  # float tolerance: a film vertex may dip this far below that surface, and the surface may be this far above the lowest vertex
FILM_GROW = 16.0                 # the footprint of a floor / water surface is grown by this for the film test (= ASSOC_BEHIND): the overlay's coves and their water
                                 # edge lie up to 8 u (and more along a bowed cove) behind the old chamfer where the BSP water face ends
FILM_WELD = 1.0 / 64.0           # vertex positions within this grid are one vertex when parts are found (glTF splits vertices at UV seams)
DRESS_SAMPLE = 4.0               # the dressing check samples each non-film triangle at its vertices, centroid and a barycentric grid of this spacing (units)
MAX_QPATH = 63                   # the loader's MAX_QPATH (64) buffer: a path of 64 characters or more is refused
MAX_PAGES = 128                  # lightmap pages of the map and the overlay together (engine limit)
LM_MAX_VALUE = 255.0             # a .hdr value above this is refused by the loader
ACCEPTED_REQUIRED = {"KHR_lights_punctual"}   # extensionsRequired the engine accepts (its lights are read and counted, not applied yet); any other required extension refuses the file

# the checker's association of a new surface with a hidden old face (INFERRED; the toolkit knows the old section, the checker only the faces)
ASSOC_BEHIND = 16.0              # a new surface up to this far behind an old face's plane (and over its polygon) belongs to that face
ASSOC_FRONT = 12.0               # ... and up to this far in front of it (the largest legitimate stand-off is a corner saddle: CORNER_MAX). Beyond it the
                                 # surface is a different thing seen from the same side (an end cap 16 u in front of a recessed panel was a false error)

REACH_Z = PLAYER_H + REACH_MARGIN                       # up to here over the floor: standing reach
JUMP_Z = PLAYER_H + JUMP + REACH_MARGIN                 # up to here: only a jumping player; above: free


def is_floor_normal(nz):
    return nz > FLOOR_NZ


def reach_zone(z_above_floor):
    """'reach' | 'jump' | 'free' for a point at this height over the floor (None = the floor is unknown: counts as reach, the strict side)"""
    if z_above_floor is None:
        return "reach"
    if z_above_floor <= REACH_Z:
        return "reach"
    if z_above_floor <= JUMP_Z:
        return "jump"
    return "free"


def wall_ok(offset):
    """offset = signed distance of the new surface from the old plane, positive = in FRONT (the room side). True when the wall rule holds"""
    return -MAX_BEHIND - 1e-6 <= offset <= FRONT_TOL + 1e-6


def is_film(normal_zs, heights):
    """the flat-film exemption for ONE connected part: normal_zs = the unit normal.z of each of its triangles (front face, glTF winding), heights = each vertex's
    height over the surface the part rests on (None when no floor or water surface lies under the part: not a film). True: the part is exempt from the
    dressing stand-off rule"""
    if heights is None or not len(normal_zs) or not len(heights):
        return False
    return min(normal_zs) > FILM_NZ and min(heights) >= -FILM_TOL - 1e-9 and max(heights) <= FILM_LIFT + FILM_TOL + 1e-9


def dressing_ok(standoff, corner=False):
    """standoff = distance of a dressing point from the nearest non-floor BSP surface; corner = two non-parallel walls lie within CORNER_ZONE of it"""
    return standoff <= (CORNER_MAX if corner else DRESSING_MAX) + 0.05


def short_name(base, limit, salt=None):
    """a name of at most `limit` characters that keeps the start of `base` readable: when `base` is longer, it is cut and a 6 hex digit hash of the WHOLE
    name is appended (stable, so a rebuild gives the same file name). `salt` is mixed into the hash (used to keep two cut names apart)"""
    import hashlib
    if len(base) <= limit:
        return base
    h = hashlib.sha1((base + (salt or "")).encode()).hexdigest()[:6]
    return base[:max(1, limit - 7)].rstrip("_") + "_" + h
