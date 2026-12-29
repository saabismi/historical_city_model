#!/usr/bin/env python3
"""Convert the tiles of wallroofer, roader and landcoverer for Historyviewer.

The three programs write glTF tiles for the Godot viewer tapio-ota-viewer. This
script reads them as they are and writes one data folder for Historyviewer:

    python convert_wallroofer_tiles.py C:\\path\\to\\tapio-ota-viewer

It makes
- terrain: the exact ground mesh for the nearest tiles and four height grids
  for the tiles farther away,
- the ground texture map of landcoverer,
- buildings, roads, water and other built things. Small parts, such as
  drainpipes and window frames, are kept apart so that the viewer can leave
  them out far away,
- billboards: pictures of every tree and plant model from four directions,
- all textures as TGA files whose sizes are powers of two.

Tile size, positions and names are read from the manifest.json files.

Needs numpy, scipy and pillow.
"""

import argparse
import json
import math
import struct
import sys
from pathlib import Path
from urllib.parse import unquote

import numpy as np
from PIL import Image
from scipy.ndimage import distance_transform_edt, maximum_filter
from scipy.sparse import coo_matrix
from scipy.sparse.csgraph import connected_components

# Classes of the three programs, and the layer of the viewer they go to.
ROAD_CLASSES = ("paved", "unpaved", "structures")
LANDCOVER_CLASSES = ("landcover", "water")
PLANT_CLASSES = ("trees", "forest", "undergrowth")
ALWAYS_SHOWN = ("paved", "unpaved", "water")

# Group categories in the building and road files. The viewer draws items
# whose groups are all details only near the camera.
CATEGORY_MAIN = 0
CATEGORY_DETAIL = 100

GRID_STEP = 2.5              # Metres between points in the finest height grid.
GRID_LEVELS = (1, 2, 4, 10)  # Multiples of GRID_STEP.
ROAD_CLEARANCE = 0.15        # Height grids stay this far below roads and water.

# Ground textures of the Godot viewer that landcoverer does not bring itself.
VIEWER_GROUND = {
    1: "textures/lehtimetsapohja_aarnis.png",
    2: "textures/havumetsanpohja_aarnis.png",
    3: "textures/soranurmi_aarnis.png",
    4: "textures/nurmikko_aarnis.png",
}
GROUND_TEXTURE_METRES = 3.0
DEFAULT_GROUND = 4           # Lawn, used where the map has no class.

PLANT_VIEWS = 4
PLANT_LEVELS = 3
PLANT_BANDS = 8
PLANT_OVERSAMPLING = 2       # Pictures are drawn larger and then averaged.
PLANT_CELL = 25.0

# The drivable car, with the same size as in the Godot viewer.
CAR_MODEL = "models/VasaPB3_SF.glb"
CAR_FILE = "car/vasa.car"
CAR_SCALE = 0.54
CAR_WHEEL = "St\u00e5l"      # Part of the names of the wheels.
CAR_DETAIL = 0.003           # Metres. Smaller shapes are simplified.
CAR_WINDOW_COLOUR = (0.72, 0.76, 0.82)

COMPONENTS = {5120: "i1", 5121: "u1", 5122: "<i2", 5123: "<u2",
              5125: "<u4", 5126: "<f4"}
WIDTHS = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}


class ConversionError(Exception):
    pass


# ---------------------------------------------------------------------------
# glTF
# ---------------------------------------------------------------------------

class Part:
    """Triangles of one material. The arrays hold three corners per triangle."""

    def __init__(self, positions, normals, uvs, material, node=""):
        self.node = node
        self.positions = positions
        self.normals = normals
        self.uvs = uvs
        self.material = material


class Material:
    """Picture file or None, colour multiplier, and use of the alpha channel."""

    def __init__(self, name, image, colour, cutout, glow=None):
        self.name = name
        self.image = image
        self.colour = colour
        self.cutout = cutout
        self.glow = glow     # Colour of a lamp, or None.

    def key(self):
        return (str(self.image), self.colour, self.cutout)


def srgb(value):
    """Linear glTF colour factor to the brightness of a picture."""
    value = min(1.0, max(0.0, float(value)))
    if value <= 0.0031308:
        return value * 12.92
    return 1.055 * value ** (1 / 2.4) - 0.055


def read_gltf(path, use_nodes=True):
    """Read a .gltf or .glb file. Returns a list of Parts.

    The Godot viewer places plants by their bare meshes, so for them the
    transforms of the nodes must not be used.
    """
    path = Path(path)
    binary = None
    if path.suffix.lower() == ".glb":
        data = path.read_bytes()
        length = struct.unpack_from("<I", data, 12)[0]
        document = json.loads(data[20:20 + length])
        if len(data) > 20 + length:
            binary = data[28 + length:]
    else:
        document = json.loads(path.read_text(encoding="utf-8"))

    buffers = []
    for buffer in document.get("buffers", []):
        uri = buffer.get("uri")
        buffers.append(binary if uri is None else (path.parent / unquote(uri)).read_bytes())

    def accessor(index):
        info = document["accessors"][index]
        view = document["bufferViews"][info["bufferView"]]
        kind = np.dtype(COMPONENTS[info["componentType"]])
        width = WIDTHS[info["type"]]
        start = view.get("byteOffset", 0) + info.get("byteOffset", 0)
        stride = view.get("byteStride", 0) or kind.itemsize * width
        rows = np.ndarray(
            (info["count"], width), kind, buffers[view["buffer"]], start,
            (stride, kind.itemsize))
        if info.get("normalized"):
            return rows / float(np.iinfo(kind).max)
        return rows

    def material(index):
        if index is None:
            return Material("plain", None, (0.6, 0.6, 0.6), False)
        info = document["materials"][index]
        surface = info.get("pbrMetallicRoughness", {})
        colour = tuple(
            round(srgb(v), 4)
            for v in surface.get("baseColorFactor", (1, 1, 1, 1))[:3])
        image = None
        texture = surface.get("baseColorTexture")
        if texture is not None:
            source = document["textures"][texture["index"]]["source"]
            uri = document["images"][source].get("uri")
            if uri is None:
                raise ConversionError(
                    f"{path}: pictures inside the file are not supported")
            image = (path.parent / unquote(uri)).resolve()
        return Material(
            info.get("name", "material"), image, colour,
            info.get("alphaMode", "OPAQUE") != "OPAQUE",
            tuple(srgb(v) for v in info["emissiveFactor"])
            if any(info.get("emissiveFactor", ())) else None)

    def matrix(node):
        if "matrix" in node:
            return np.array(node["matrix"], float).reshape(4, 4).T
        result = np.eye(4)
        x, y, z, w = node.get("rotation", (0, 0, 0, 1))
        result[:3, :3] = np.array([
            [1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
            [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
            [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)],
        ]) * np.array(node.get("scale", (1, 1, 1)), float)
        result[:3, 3] = node.get("translation", (0, 0, 0))
        return result

    placed = []
    if use_nodes and document.get("nodes"):
        scene = document["scenes"][document.get("scene", 0)]
        waiting = [(i, np.eye(4)) for i in scene["nodes"]]
        while waiting:
            index, parent = waiting.pop()
            node = document["nodes"][index]
            transform = parent @ matrix(node)
            if "mesh" in node:
                placed.append((node["mesh"], transform, node.get("name", "")))
            waiting += [(i, transform) for i in node.get("children", [])]
    elif document.get("meshes"):
        placed.append((0, np.eye(4), ""))

    parts = []
    for mesh, transform, name in placed:
        for primitive in document["meshes"][mesh]["primitives"]:
            if primitive.get("mode", 4) != 4:
                continue
            attributes = primitive["attributes"]
            positions = accessor(attributes["POSITION"]).astype("f8")
            if "indices" in primitive:
                corners = accessor(primitive["indices"]).ravel()
            else:
                corners = np.arange(len(positions))
            corners = corners[:len(corners) // 3 * 3].astype("i8")
            if len(corners) == 0:
                continue

            positions = positions @ transform[:3, :3].T + transform[:3, 3]
            points = positions[corners]
            if "NORMAL" in attributes:
                turn = np.linalg.inv(transform[:3, :3])
                normals = (accessor(attributes["NORMAL"]).astype("f8") @ turn)[corners]
            else:
                faces = points.reshape(-1, 3, 3)
                normals = np.repeat(np.cross(
                    faces[:, 1] - faces[:, 0], faces[:, 2] - faces[:, 0]), 3, axis=0)
            lengths = np.linalg.norm(normals, axis=1, keepdims=True)
            normals = np.where(
                lengths > 1e-9, normals / np.maximum(lengths, 1e-9), (0.0, 1.0, 0.0))

            if "TEXCOORD_0" in attributes:
                uvs = accessor(attributes["TEXCOORD_0"]).astype("f8")[corners]
            else:
                uvs = np.zeros((len(corners), 2))

            good = (np.isfinite(points).all(1) & np.isfinite(uvs).all(1)
                    ).reshape(-1, 3).all(1).repeat(3)
            parts.append(Part(points[good], normals[good], uvs[good],
                              material(primitive.get("material")), name))
    return parts


# ---------------------------------------------------------------------------
# Pictures
# ---------------------------------------------------------------------------

def write_tga(path, pixels):
    """Write RGBA rows, top row first, in the form Historyviewer reads."""
    path.parent.mkdir(parents=True, exist_ok=True)
    height, width = pixels.shape[:2]
    header = struct.pack("<BBBHHBHHHHBB", 0, 0, 2, 0, 0, 0, 0, 0,
                         width, height, 32, 8)
    path.write_bytes(header + pixels[::-1, :, (2, 1, 0, 3)].tobytes())


def power_of_two(size, limit):
    return min(limit, 2 ** max(3, round(math.log2(max(1, size)))))


def texture_pixels(material, limit):
    """Picture of a material as RGBA, with sizes that are powers of two."""
    if material.image is None:
        pixels = np.full((8, 8, 4), 255.0)
    else:
        image = Image.open(material.image).convert("RGBA")
        size = (power_of_two(image.width, limit), power_of_two(image.height, limit))
        if image.size != size:
            image = image.resize(size, Image.Resampling.LANCZOS)
        pixels = np.asarray(image, float).copy()
    pixels[:, :, :3] *= material.colour
    if not material.cutout:
        pixels[:, :, 3] = 255
    return np.clip(np.rint(pixels), 0, 255).astype("u1")


class TextureSet:
    """Textures of one layer. Each material gets a number when first used."""

    def __init__(self, output, folder, title, limit):
        self.output = output
        self.folder = folder
        self.title = title
        self.limit = limit
        self.numbers = {}
        self.lines = []

    def number(self, material):
        key = material.key()
        if key not in self.numbers:
            index = len(self.lines)
            safe = "".join(c if c.isalnum() else "_" for c in material.name)
            relative = f"{self.folder}/{index:03d}_{safe}.tga"
            write_tga(self.output / relative, texture_pixels(material, self.limit))
            self.numbers[key] = index
            self.lines.append(f"{index}\n{safe}\n{relative}\n")
        return self.numbers[key]

    def write(self, filename):
        if not self.lines:   # The viewer needs at least one.
            self.number(Material("plain", None, (0.6, 0.6, 0.6), False))
        write_text(self.output / filename,
                   f"{self.title}_MATERIALS_V1\n{len(self.lines)}\n"
                   + "".join(self.lines))


def write_text(path, text):
    path.write_bytes(text.encode("ascii"))


def rasterize(corners, width, height):
    """Find the pixel centres inside triangles.

    corners: (triangles, 3, 2) in pixels, where pixel i has its centre at i.
    Yields blocks of triangle numbers, columns, rows and corner weights.
    """
    low = np.ceil(corners.min(1) - 1e-6).astype("i8")
    high = np.floor(corners.max(1) + 1e-6).astype("i8")
    low = np.maximum(low, 0)
    high = np.minimum(high, (width - 1, height - 1))
    spans = np.maximum(high - low + 1, 0)
    counts = spans[:, 0] * spans[:, 1]

    edge1 = corners[:, 1] - corners[:, 0]
    edge2 = corners[:, 2] - corners[:, 0]
    area = edge1[:, 0] * edge2[:, 1] - edge1[:, 1] * edge2[:, 0]
    counts[np.abs(area) < 1e-12] = 0

    used = np.flatnonzero(counts)
    if len(used) == 0:
        return
    # Work in blocks to keep the memory use small.
    blocks = np.cumsum(counts[used]) // 4000000
    for block in np.unique(blocks):
        triangles = used[blocks == block]
        number = np.repeat(triangles, counts[triangles])
        first = np.repeat(
            np.cumsum(counts[triangles]) - counts[triangles], counts[triangles])
        place = np.arange(len(number)) - first
        column = low[number, 0] + place % spans[number, 0]
        row = low[number, 1] + place // spans[number, 0]

        x = column - corners[number, 0, 0]
        y = row - corners[number, 0, 1]
        b = (x * edge2[number, 1] - y * edge2[number, 0]) / area[number]
        c = (y * edge1[number, 0] - x * edge1[number, 1]) / area[number]
        inside = (b >= -1e-6) & (c >= -1e-6) & (b + c <= 1 + 1e-6)
        b, c = b[inside], c[inside]
        yield (number[inside], column[inside], row[inside],
               np.stack((1 - b - c, b, c), axis=1))


# ---------------------------------------------------------------------------
# Billboards
# ---------------------------------------------------------------------------

def shrink(pixels, factor):
    """Average blocks of RGBA pixels, weighting colours by opacity."""
    height, width = pixels.shape[0] // factor, pixels.shape[1] // factor
    blocks = pixels.reshape(height, factor, width, factor, 4)
    alpha = blocks[..., 3:]
    total = alpha.sum((1, 3))
    colour = (blocks[..., :3] * alpha).sum((1, 3)) / np.maximum(total, 1e-9)
    return np.concatenate((colour, total / factor ** 2), axis=2)


def finish_picture(pixels, coverage):
    """Make an averaged picture ready for the viewer.

    The viewer draws pixels that are more than half opaque. Alpha is scaled so
    that as large a part of the picture is drawn as in the original, because
    plants would otherwise get thinner with distance. Transparent pixels get
    the colour of the nearest leaf, so that leaves have no dark edges.
    """
    alpha = pixels[:, :, 3].copy()
    bands = len(coverage)
    size = len(alpha) // bands
    # Done in horizontal bands, so that the trunk keeps its width as well.
    for i, part in enumerate(coverage):
        band = alpha[i * size:(i + 1) * size]
        if part > 0:
            limit = max(np.quantile(band, 1 - min(part, 0.999)), 0.02)
            band[:] = np.clip(band * 0.502 / limit, 0, 1)
    colour = pixels[:, :, :3]
    empty = pixels[:, :, 3] < 0.02
    if empty.any() and not empty.all():
        rows, columns = distance_transform_edt(
            empty, return_distances=False, return_indices=True)
        colour = colour[rows, columns]
    result = np.concatenate((colour, alpha[:, :, None] * 255), axis=2)
    return np.clip(np.rint(result), 0, 255).astype("u1")


class Billboards:
    """Pictures of the plant models, made when a plant is first used."""

    def __init__(self, output, species, size):
        self.output = output
        self.species = species   # Name -> path of the model.
        self.size = size
        self.numbers = {}
        self.lines = []
        self.pictures = {}
        self.missing = set()

    def number(self, name):
        if name in self.numbers:
            return self.numbers[name]
        path = self.species.get(name)
        if path is None or not path.is_file():
            if name not in self.missing:
                print(f"  Plant model missing, left out: {name} ({path})")
                self.missing.add(name)
            return None
        print(f"  Billboards of {name}")
        index = len(self.numbers)
        self.lines.append(self.make(index, name, path))
        self.numbers[name] = index
        return index

    def picture(self, material):
        key = material.key()
        if key not in self.pictures:
            self.pictures[key] = texture_pixels(material, 512).astype("f4")
        return self.pictures[key]

    def make(self, index, name, path):
        parts = read_gltf(path, use_nodes=False)
        points = np.concatenate([p.positions for p in parts])
        bottom = min(0.0, points[:, 1].min())
        height = max(points[:, 1].max() - bottom, 0.05)
        half = max(np.hypot(points[:, 0], points[:, 2]).max(), 0.05)

        # Small plants fill only a small part of the screen.
        large = self.size if height > 2.5 else self.size // 2
        rows = large
        columns = large // 2 if height > 3.2 * half else large

        line = (f"{index} {half * 2:.4f} {height:.4f} 0.5 "
                f"{min(1.0, -bottom / height):.5f}\n")
        files = [[None] * PLANT_VIEWS for _ in range(PLANT_LEVELS)]

        for view in range(PLANT_VIEWS):
            sharp = self.render(parts, view, bottom, height, half,
                                columns * PLANT_OVERSAMPLING,
                                rows * PLANT_OVERSAMPLING)
            coverage = (sharp[:, :, 3] > 0.5).reshape(PLANT_BANDS, -1).mean(1)
            for level in range(PLANT_LEVELS):
                relative = f"plants/{name}_{level}_{view}.tga"
                write_tga(self.output / relative, finish_picture(
                    shrink(sharp, PLANT_OVERSAMPLING * 2 ** level), coverage))
                files[level][view] = relative

        return line + "".join(f + "\n" for level in files for f in level)

    def render(self, parts, view, bottom, height, half, columns, rows):
        """Draw the model straight from one side, without perspective."""
        angle = view * math.pi / PLANT_VIEWS
        right = np.array((math.cos(angle), 0, math.sin(angle)))
        towards = np.array((-math.sin(angle), 0, math.cos(angle)))
        nearest = np.full(rows * columns, -np.inf)
        result = np.zeros((rows * columns, 4), "f4")

        for part in parts:
            texture = self.picture(part.material)
            across = (part.positions @ right + half) / (2 * half) * columns - 0.5
            down = (1 - (part.positions[:, 1] - bottom) / height) * rows - 0.5
            corners = np.stack((across, down), axis=1).reshape(-1, 3, 2)
            depths = (part.positions @ towards).reshape(-1, 3)
            uvs = part.uvs.reshape(-1, 3, 2)
            ups = np.abs(part.normals[:, 1]).reshape(-1, 3)

            for number, column, row, weights in rasterize(corners, columns, rows):
                uv = (uvs[number] * weights[:, :, None]).sum(1)
                x = (uv[:, 0] * texture.shape[1]).astype("i8") % texture.shape[1]
                y = (uv[:, 1] * texture.shape[0]).astype("i8") % texture.shape[0]
                colour = texture[y, x]
                solid = colour[:, 3] > 127
                pixel = (row * columns + column)[solid]
                depth = (depths[number] * weights).sum(1)[solid]
                shade = 0.78 + 0.22 * (ups[number] * weights).sum(1)[solid]
                # Inner branches get less light than the outside of the crown.
                shade *= 0.72 + 0.28 * np.clip(depth / half + 0.5, 0, 1)
                colour = colour[solid, :3] * shade[:, None]

                # The nearest point of each pixel comes last.
                order = np.lexsort((depth, pixel))
                order = order[np.append(np.diff(pixel[order]) != 0, True)[
                    :len(order)]]
                pixel, depth, colour = pixel[order], depth[order], colour[order]

                closer = depth > nearest[pixel]
                pixel = pixel[closer]
                nearest[pixel] = depth[closer]
                result[pixel, :3] = colour[closer]
                result[pixel, 3] = 1

        return result.reshape(rows, columns, 4)

    def write(self):
        if not self.lines:   # The viewer needs at least one plant.
            blank = np.zeros((8, 8, 4), "u1")
            write_tga(self.output / "plants/none.tga", blank)
            self.lines.append("0 1 1 0.5 0\n" + "plants/none.tga\n" * 12)
        write_text(self.output / "assets.txt",
                   f"VEGETATION_ASSETS_V4\n{len(self.lines)}\n" + "".join(self.lines))


# ---------------------------------------------------------------------------
# Tiles
# ---------------------------------------------------------------------------

class Source:
    """Tile folder of one program, or an empty stand-in if there is none."""

    def __init__(self, folder):
        self.folder = folder
        self.manifest = {"tiles": {}}
        if folder is not None:
            path = folder / "manifest.json"
            if not path.is_file():
                raise ConversionError(f"There is no manifest.json in {folder}")
            self.manifest = json.loads(path.read_text(encoding="utf-8"))
        self.tiles = self.manifest["tiles"]

    def file(self, key, name):
        entry = self.tiles.get(key, {}).get("files", {}).get(name)
        return None if entry is None else self.folder / entry


class Tile:
    def __init__(self, key, name, position, size):
        self.key = key
        self.name = name
        self.x = position[0]     # Centre in the Godot scene: x east, z south.
        self.z = position[2]
        self.half = size / 2
        self.extra_models = []   # Buildings that stand in for scanned models.
        self.extra_plants = []


def split_details(part):
    """Tell which triangles belong to small or thin separate pieces."""
    corners = np.round(part.positions, 3)
    _, vertices = np.unique(corners, axis=0, return_inverse=True)
    vertices = vertices.reshape(-1, 3)
    count = vertices.max() + 1
    links = coo_matrix(
        (np.ones(len(vertices) * 2),
         (np.r_[vertices[:, 0], vertices[:, 1]],
          np.r_[vertices[:, 1], vertices[:, 2]])), (count, count))
    _, piece_of_vertex = connected_components(links, directed=False)
    piece = piece_of_vertex[vertices[:, 0]]
    pieces = piece.max() + 1

    low = np.full((pieces, 3), np.inf)
    high = np.full((pieces, 3), -np.inf)
    triangles = part.positions.reshape(-1, 3, 3)
    np.minimum.at(low, piece, triangles.min(1))
    np.maximum.at(high, piece, triangles.max(1))
    sizes = np.sort(high - low, axis=1)
    sides = np.cross(triangles[:, 1] - triangles[:, 0],
                     triangles[:, 2] - triangles[:, 0])
    area = np.bincount(piece, np.linalg.norm(sides, axis=1) / 2, pieces)
    faces = np.bincount(piece, minlength=pieces)

    thin = sizes[:, 1] < 0.3                              # Pipes and trims.
    frame = ((sizes[:, 2] < 3.5)                          # Window frames.
             & (area < 0.45 * sizes[:, 1] * sizes[:, 2]))
    complex_piece = (sizes[:, 2] < 4.5) & (faces >= 24)   # Doorsteps.
    detail = (sizes[:, 2] < 0.9) | thin | frame | complex_piece
    return detail[piece]


def write_models(path, signature, tile, origin, parts, textures, is_road):
    """Write a BLD2 or ROAD1 file. Returns the triangle counts."""
    collected = {CATEGORY_MAIN: {}, CATEGORY_DETAIL: {}}
    for part, always in parts:
        number = textures.number(part.material)
        detail = (np.zeros(len(part.positions) // 3, bool)
                  if always else split_details(part))
        u, v = part.uvs[:, 0], 1 - part.uvs[:, 1]
        # Whole repeats are taken off, because large numbers are inexact.
        u = u - np.floor(u.reshape(-1, 3).min(1)).repeat(3)
        v = v - np.floor(v.reshape(-1, 3).min(1)).repeat(3)
        # The road file format has the texture axes the other way round.
        axes = (v, u) if is_road else (u, v)
        vertices = np.column_stack(
            (part.positions, part.normals) + axes).astype("<f4")
        for category, chosen in ((CATEGORY_MAIN, ~detail), (CATEGORY_DETAIL, detail)):
            rows = vertices[chosen.repeat(3)]
            if len(rows):
                collected[category].setdefault(number, []).append(rows)

    items = [(c, groups) for c, groups in collected.items() if groups]
    if not items:
        return None

    counts = [0, 0]
    data = [signature, struct.pack("<I", len(items))]
    for category, groups in items:
        blocks = [(n, np.concatenate(groups[n])) for n in sorted(groups)]
        positions = np.concatenate([b[:, :3] for _, b in blocks])
        identifier = tile.name.encode("ascii", "replace")
        data.append(struct.pack("<H", len(identifier)) + identifier)
        data.append(struct.pack("<3d", origin[0], origin[1], 0.0))
        data.append(positions.min(0).tobytes() + positions.max(0).tobytes())
        if is_road:
            data.append(struct.pack("<2i", 0, 0))
        data.append(struct.pack("<I", len(blocks)))
        for number, rows in blocks:
            data.append(struct.pack("<3I", category, number, len(rows)))
            data.append(rows.tobytes())
        counts[category == CATEGORY_DETAIL] += len(positions) // 3

    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(b"".join(data))
    return counts


# ---------------------------------------------------------------------------
# The car
# ---------------------------------------------------------------------------

def join_corners(parts, step):
    """Indexed vertices of a model. Points closer than step become one, and
    triangles that vanish or repeat are left out."""
    points = np.concatenate([p.positions for p in parts])
    normals = np.concatenate([p.normals for p in parts])
    colours = np.zeros((len(points), 4), "u1")
    start = 0
    for part in parts:
        material = part.material
        colour = material.glow or material.colour
        if material.cutout and not material.glow:
            colour = CAR_WINDOW_COLOUR
        end = start + len(part.positions)
        colours[start:end, :3] = np.round(np.clip(colour, 0, 1) * 255)
        colours[start:end, 3] = 255
        start = end

    cells = np.round(points / step).astype("i8")
    # Corners with clearly different normals stay apart, so edges stay sharp.
    keys = np.concatenate(
        [cells, np.round(normals * 3).astype("i8"), colours.astype("i8")], axis=1)
    _, vertex, counts = np.unique(
        keys, axis=0, return_inverse=True, return_counts=True)
    vertex = vertex.ravel()

    def average(values):
        return np.stack([np.bincount(vertex, values[:, k]) / counts
                         for k in range(3)], axis=1)

    _, place = np.unique(cells, axis=0, return_inverse=True)
    corners = np.sort(place.ravel().reshape(-1, 3), axis=1)
    whole = ((corners[:, 0] != corners[:, 1]) & (corners[:, 1] != corners[:, 2]))
    _, first = np.unique(corners, axis=0, return_index=True)
    single = np.zeros(len(corners), bool)
    single[first] = True

    triangles = vertex.reshape(-1, 3)[whole & single]
    used, triangles = np.unique(triangles, return_inverse=True)

    result = np.zeros(len(used), [("position", "<f4", 3), ("normal", "<f4", 3),
                                  ("colour", "u1", 4)])
    result["position"] = average(points)[used]
    normal = average(normals)[used]
    result["normal"] = normal / np.maximum(
        np.linalg.norm(normal, axis=1, keepdims=True), 1e-9)
    result["colour"][triangles.ravel()] = colours[
        np.flatnonzero((whole & single).repeat(3))]
    return result, triangles.ravel()


def write_car(model, output):
    """The car of the Godot viewer: a body and four wheels that can turn.
    The origin is on the ground in the middle of the rear axle, front at -z,
    as in drivable_car.gd."""
    parts = read_gltf(model)
    for part in parts:
        part.positions *= (-CAR_SCALE, CAR_SCALE, -CAR_SCALE)
        part.normals *= (-1, 1, -1)

    wheels = {}
    for part in parts:
        if CAR_WHEEL in part.node:
            wheels.setdefault(part.node, []).append(part)
    if len(wheels) != 4:
        raise ConversionError(f"{model}: found {len(wheels)} wheels, expected 4")

    placed = []
    for wheel in wheels.values():
        low = np.min([p.positions.min(0) for p in wheel], axis=0)
        high = np.max([p.positions.max(0) for p in wheel], axis=0)
        placed.append(((low + high) / 2, (high[1] - low[1]) / 2, wheel))
    centres = np.array([w[0] for w in placed])
    low, high = centres.min(0), centres.max(0)
    ground = min(w[0][1] - w[1] for w in placed)
    shift = np.array([-(low[0] + high[0]) / 2, -ground, -high[2]])

    # Front left, front right, rear left, rear right.
    middle = (low + high) / 2
    placed.sort(key=lambda w: (w[0][2] > middle[2], w[0][0] > middle[0]))

    body = [p for p in parts if CAR_WHEEL not in p.node]
    groups = [(-shift, 0.0, body)] + placed
    data = [struct.pack("<4s2f", b"CAR1", high[2] - low[2], high[0] - low[0])]
    count = 0
    for centre, radius, group in groups:
        for part in group:
            part.positions -= centre
        vertices, indices = join_corners(group, CAR_DETAIL)
        if len(vertices) > 65536:
            raise ConversionError(f"{model}: the model has too many points")
        at = centre + shift
        data.append(struct.pack("<4f2I", *at, radius, len(vertices), len(indices)))
        data += [vertices.tobytes(), indices.astype("<u2").tobytes()]
        count += len(indices) // 3

    path = output / CAR_FILE
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(b"".join(data))
    print(f"Car: {count} triangles, {path}")


class Converter:
    def __init__(self, options):
        self.options = options
        viewer = options.viewer
        self.viewer = viewer

        def folder(given, usual):
            if given is not None:
                return given
            path = viewer / usual
            return path if (path / "manifest.json").is_file() else None

        self.roader = Source(folder(options.roader, "tiles_roader"))
        self.landcoverer = Source(folder(options.landcoverer, "tiles_landcoverer"))
        self.wallroofer = Source(folder(options.wallroofer, "tiles_wallroofer"))
        if not self.roader.tiles:
            raise ConversionError(
                f"No roader tiles found. Looked in {viewer / 'tiles_roader'}. "
                "The terrain comes from them, so they are needed.")

        manifest = self.roader.manifest
        self.size = float(manifest["tile_size"])
        self.map_origin = manifest["map_origin"]
        self.world_origin = manifest.get("world_origin", (0, 0))
        for source in (self.landcoverer, self.wallroofer):
            if source.folder is None:
                continue
            for key in ("tile_size", "world_origin", "grid_origin", "map_origin"):
                if key in manifest and not np.allclose(
                        source.manifest.get(key, manifest[key]), manifest[key],
                        atol=0.001):
                    raise ConversionError(
                        f"{source.folder} was made for another tile grid than "
                        f"{self.roader.folder} ({key} differs)")

        self.output = options.output
        self.tiles = []
        for key, entry in manifest["tiles"].items():
            if options.tiles and key not in options.tiles:
                continue
            if "terrain" not in entry["files"]:
                continue
            name = Path(entry["files"]["terrain"]).stem.replace("_terrain", "")
            self.tiles.append(Tile(key, name, entry["pos"], self.size))
        if not self.tiles:
            raise ConversionError("None of the chosen tiles is in roader's manifest")
        self.place_swaps()

    # Coordinates -----------------------------------------------------------

    def easting(self, x):
        return self.map_origin[0] + self.world_origin[0] + x

    def northing(self, z):
        return self.map_origin[1] + self.world_origin[1] - z

    def place_swaps(self):
        """Give the stand-ins of scanned models to the tiles they are in."""
        for source in (self.landcoverer, self.wallroofer):
            for groups in source.manifest.get("swaps", {}).values():
                for name, group in groups.items():
                    x, z = group["pos"][0], group["pos"][2]
                    for tile in self.tiles:
                        if (abs(tile.x - x) <= tile.half
                                and abs(tile.z - z) <= tile.half):
                            entry = (source.folder / group["file"], x, z)
                            if name in PLANT_CLASSES:
                                tile.extra_plants.append(entry)
                            else:
                                tile.extra_models.append(entry)
                            break

    # Whole conversion ------------------------------------------------------

    def run(self):
        self.output.mkdir(parents=True, exist_ok=True)
        limit = self.options.texture_size
        buildings = TextureSet(self.output, "textures/buildings", "BUILDING", limit)
        roads = TextureSet(self.output, "textures/roads", "ROAD", limit)
        species = {}
        for name, path in self.landcoverer.manifest.get("species", {}).items():
            species[name] = (self.viewer / path[6:] if path.startswith("res://")
                             else self.landcoverer.folder / path)
        car = self.viewer / CAR_MODEL
        if car.is_file():
            write_car(car, self.output)
        else:
            print(f"No car: {car} is missing")
        plants = Billboards(self.output, species, self.options.plant_size)

        print(f"Height grids of {len(self.tiles)} tiles")
        self.make_grid()
        self.load_ground()

        indexes = {name: [] for name in
                   ("terrain", "building", "road", "ground", "vegetation")}
        totals = np.zeros(5, "i8")
        for i, tile in enumerate(self.tiles):
            print(f"[{i + 1}/{len(self.tiles)}] {tile.name}", flush=True)
            terrain = f"terrain/{tile.name}.trn"
            origin = (self.easting(tile.x), self.northing(tile.z))
            line, count = self.write_terrain(terrain, tile)
            totals[0] += count
            indexes["terrain"].append(line)

            relative = f"ground/{tile.name}.lcm"
            if self.write_ground_map(self.output / relative, tile):
                indexes["ground"].append(f"{terrain} {relative}\n")

            parts = self.model_parts(self.wallroofer, tile, ("buildings",))
            for path, x, z in tile.extra_models:
                for part in self.read(path):
                    part.positions += (x - tile.x, 0, z - tile.z)
                    parts.append((part, False))
            relative = f"buildings/{tile.name}.bld"
            count = write_models(self.output / relative, b"BLD2", tile, origin,
                                 parts, buildings, False)
            if count:
                totals[1:3] += count
                indexes["building"].append(f"{terrain}\n{relative}\n")

            parts = (self.model_parts(self.roader, tile, ROAD_CLASSES)
                     + self.model_parts(self.landcoverer, tile, LANDCOVER_CLASSES))
            relative = f"roads/{tile.name}.rod"
            count = write_models(self.output / relative, b"ROAD1", tile, origin,
                                 parts, roads, True)
            if count:
                totals[3] += sum(count)
                indexes["road"].append(f"{terrain}\n{relative}\n")

            relative = f"plants/{tile.name}.veg"
            count = self.write_plants(self.output / relative, tile, plants)
            if count:
                totals[4] += count
                indexes["vegetation"].append(f"{terrain}\n{relative}\n")

        buildings.write("building_materials.txt")
        roads.write("road_materials.txt")
        plants.write()
        self.write_ground_materials()

        centre = (np.mean([self.easting(t.x) for t in self.tiles]),
                  np.mean([self.northing(t.z) for t in self.tiles]))
        lines = indexes.pop("terrain")
        for name, entries in indexes.items():
            write_text(self.output / f"{name}_index.txt",
                       f"{name.upper()}_INDEX_V1\n{len(entries)}\n" + "".join(entries))
        # Written last: the viewer starts only when this file is there.
        write_text(self.output / "terrain_index.txt",
                   f"TERRAIN_INDEX_V2\n{centre[0]:.3f} {centre[1]:.3f} 0 "
                   f"{len(lines)}\n" + "".join(lines))

        bytes_used = sum(p.stat().st_size for p in self.output.rglob("*") if p.is_file())
        print(f"\nReady: {self.output}\n"
              f"  {totals[0]} terrain triangles, {totals[1]} building triangles and "
              f"{totals[2]} in small parts,\n  {totals[3]} road and water triangles, "
              f"{totals[4]} plants, {bytes_used / 1e6:.0f} MB")

    def read(self, path):
        try:
            return read_gltf(path)
        except (OSError, ValueError, KeyError, IndexError, TypeError) as error:
            raise ConversionError(f"Cannot read {path}: {error}") from error

    def model_parts(self, source, tile, classes):
        parts = []
        for name in classes:
            path = source.file(tile.key, name)
            if path is not None:
                parts += [(p, name in ALWAYS_SHOWN) for p in self.read(path)]
        return parts

    # Terrain ---------------------------------------------------------------

    def make_grid(self):
        """Heights of the whole area on one grid, without holes.

        roader cuts the terrain along the roads. The grids go under the roads
        instead, so that they can be made coarser.
        """
        self.steps = max(1, round(self.size / GRID_STEP))
        self.steps = max(20, round(self.steps / 20) * 20)
        self.step = self.size / self.steps
        self.left = min(t.x for t in self.tiles) - self.size / 2
        self.top = min(t.z for t in self.tiles) - self.size / 2
        columns = round((max(t.x for t in self.tiles) + self.size / 2 - self.left)
                        / self.step) + 1
        rows = round((max(t.z for t in self.tiles) + self.size / 2 - self.top)
                     / self.step) + 1
        shape = (rows, columns)
        ground = self.lowest_heights(shape, self.roader, ("terrain",))
        road = self.lowest_heights(shape, self.roader, ("paved", "unpaved"))
        water = self.lowest_heights(shape, self.landcoverer, ("water",))
        surface = self.lowest_heights(shape, self.landcoverer, ("landcover",))

        filled = np.where(np.isnan(ground), road, ground)
        inside = np.zeros((rows, columns), bool)
        for tile in self.tiles:
            column, row = self.corner(tile)
            inside[row:row + self.steps + 1, column:column + self.steps + 1] = True
        empty = np.isnan(filled)
        if empty.all():
            raise ConversionError("The terrain tiles are empty")
        nearest = distance_transform_edt(
            empty, return_distances=False, return_indices=True)
        filled = filled[tuple(nearest)]
        # Bridges, fences and poles must not press the ground down.
        road[~np.isnan(ground)] = np.nan
        surface[~(surface - ground < 0.5)] = np.nan
        cover = np.fmin(np.fmin(road, water), surface)

        self.grids = {}
        for level in GRID_LEVELS:
            self.grids[level] = self.coarser_grid(filled, cover, inside, level)

    def lowest_heights(self, shape, source, classes):
        """Heights of surfaces at the grid points, NaN where there are none."""
        heights = np.full(shape, np.inf)
        for tile in self.tiles:
            for name in classes:
                path = source.file(tile.key, name)
                for part in self.read(path) if path is not None else ():
                    points = part.positions.reshape(-1, 3, 3)
                    corners = np.stack((
                        (points[:, :, 0] + tile.x - self.left) / self.step,
                        (points[:, :, 2] + tile.z - self.top) / self.step), axis=2)
                    for number, column, row, weights in rasterize(
                            corners, shape[1], shape[0]):
                        np.minimum.at(heights, (row, column),
                                      (points[number, :, 1] * weights).sum(1))
        heights[np.isinf(heights)] = np.nan
        return heights

    def coarser_grid(self, heights, cover, inside, level):
        """Every level-th point, lowered where it would come through a road,
        water or a sports field."""
        rows = np.arange(0, heights.shape[0], level)
        columns = np.arange(0, heights.shape[1], level)
        coarse = heights[np.ix_(rows, columns)]

        r = np.arange(heights.shape[0]) / level
        c = np.arange(heights.shape[1]) / level
        r0 = np.minimum(r.astype("i8"), max(0, coarse.shape[0] - 2))
        c0 = np.minimum(c.astype("i8"), max(0, coarse.shape[1] - 2))
        fr, fc = (r - r0)[:, None], (c - c0)[None, :]
        between = ((coarse[np.ix_(r0, c0)] * (1 - fc)
                    + coarse[np.ix_(r0, c0 + 1)] * fc) * (1 - fr)
                   + (coarse[np.ix_(r0 + 1, c0)] * (1 - fc)
                      + coarse[np.ix_(r0 + 1, c0 + 1)] * fc) * fr)
        above = np.nan_to_num(between - (cover - ROAD_CLEARANCE), nan=0.0)
        worst = maximum_filter(np.maximum(above, 0), size=2 * level + 1)
        result = coarse - worst[np.ix_(rows, columns)]
        result[~inside[np.ix_(rows, columns)]] = np.nan
        return result

    def corner(self, tile):
        """Column and row of a tile's north-west corner in the finest grid."""
        return (round((tile.x - tile.half - self.left) / self.step),
                round((tile.z - tile.half - self.top) / self.step))

    def write_terrain(self, relative, tile):
        """Write a TRN2 file: the exact mesh, then the grids as in TRN1."""
        parts = self.read(self.roader.file(tile.key, "terrain"))
        points = np.concatenate([p.positions for p in parts])
        normals = np.concatenate([p.normals for p in parts])
        points = points + (tile.half, 0, tile.half)
        rows = np.column_stack((points, normals)).astype("<f4")
        vertices, indices = np.unique(rows, axis=0, return_inverse=True)
        # Keep the vertices in the order of the triangles, which is faster.
        indices = indices.ravel()
        _, first = np.unique(indices, return_index=True)
        order = np.argsort(first)
        rank = np.empty(len(order), "<u4")
        rank[order] = np.arange(len(order))
        vertices, indices = vertices[order], rank[indices]

        west, south = self.easting(tile.x - tile.half), self.northing(tile.z + tile.half)
        east, north = west + self.size, south + self.size
        low, high = float(points[:, 1].min()), float(points[:, 1].max())

        column, row = self.corner(tile)
        grids = []
        for level in GRID_LEVELS:
            grid = np.pad(self.grids[level], 1, constant_values=np.nan)
            count = self.steps // level
            c, r = column // level, row // level
            heights = grid[r:r + count + 3, c:c + count + 3]
            # A point outside the area continues the slope of the edge.
            if np.isnan(heights).any():
                heights = heights[tuple(distance_transform_edt(
                    np.isnan(heights), return_distances=False, return_indices=True))]
            along = np.arange(count + 1) * self.step * level
            grids.append((along, heights))
            low, high = min(low, heights.min()), max(high, heights.max())

        data = [b"TRN2", struct.pack("<I4d2f", len(GRID_LEVELS) + 1,
                                     west, south, east, north, low, high),
                struct.pack("<2I", len(vertices), len(indices)),
                vertices.tobytes(), indices.astype("<u4").tobytes()]
        for along, heights in grids:
            data.append(struct.pack("<2I", len(along), len(along)))
            data += [along.astype("<f4").tobytes()] * 2
            data.append(heights.astype("<f4").tobytes())
        path = self.output / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(b"".join(data))
        return (f"{relative} {west:.4f} {south:.4f} {east:.4f} {north:.4f} "
                f"{low:.3f} {high:.3f}\n"), len(indices) // 3

    # Ground textures -------------------------------------------------------

    def load_ground(self):
        self.ground = None
        info = self.landcoverer.manifest.get("ground")
        if not info:
            return
        Image.MAX_IMAGE_PIXELS = None
        self.ground = np.asarray(Image.open(self.landcoverer.folder / info["map"]))
        self.ground_info = info
        self.ground_files = {}
        for slot, path in VIEWER_GROUND.items():
            self.ground_files[slot] = self.viewer / path
        for slot, path in info.get("textures", {}).items():
            self.ground_files[int(slot)] = self.landcoverer.folder / path
        self.ground_slots = sorted(
            s for s, p in self.ground_files.items() if p.is_file())
        if DEFAULT_GROUND not in self.ground_slots:
            raise ConversionError(
                f"Ground texture missing: {self.ground_files[DEFAULT_GROUND]}")

    def write_ground_map(self, path, tile):
        if self.ground is None:
            return False
        count = max(1, round(self.size))
        resolution = self.size / count
        x = tile.x - tile.half + (np.arange(count) + 0.5) * resolution
        z = tile.z + tile.half - (np.arange(count) + 0.5) * resolution
        origin, size = self.ground_info["origin"], self.ground_info["size"]
        rows, columns = self.ground.shape
        column = np.floor((x - origin[0]) / size[0] * columns).astype("i8")
        row = np.floor((z - origin[1]) / size[1] * rows).astype("i8")
        classes = self.ground[np.ix_(row.clip(0, rows - 1), column.clip(0, columns - 1))]
        lookup = np.full(256, self.ground_slots.index(DEFAULT_GROUND), "<u2")
        for i, slot in enumerate(self.ground_slots):
            lookup[slot] = i
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(b"LCM1" + struct.pack("<2If", count, count, resolution)
                         + lookup[classes].tobytes())
        return True

    def write_ground_materials(self):
        if self.ground is None:
            return
        lines = []
        for slot in self.ground_slots:
            source = self.ground_files[slot]
            relative = f"textures/ground/{source.stem}.tga"
            write_tga(self.output / relative, texture_pixels(
                Material(source.stem, source, (1, 1, 1), False),
                self.options.texture_size))
            lines.append(f"{source.stem} {relative} {GROUND_TEXTURE_METRES:g}\n")
        write_text(self.output / "ground_materials.txt",
                   f"GROUND_MATERIALS_V2\n{len(lines)}\n" + "".join(lines))

    # Plants ----------------------------------------------------------------

    def write_plants(self, path, tile, billboards):
        files = [(self.landcoverer.file(tile.key, name), tile.x, tile.z)
                 for name in PLANT_CLASSES]
        rows = []
        for file, x, z in files + tile.extra_plants:
            if file is None:
                continue
            for name, numbers in json.loads(
                    file.read_text(encoding="utf-8"))["species"].items():
                places = np.array(numbers, float).reshape(-1, 12)
                asset = billboards.number(name) if len(places) else None
                if asset is None:
                    continue
                # Each place is a turned and scaled x, y and z axis and a point.
                width = np.hypot(places[:, 0], places[:, 2])
                block = np.zeros((len(places), 9))
                block[:, 0] = asset
                block[:, 1] = places[:, 9] + x - tile.x + tile.half
                block[:, 2] = places[:, 11] + z - tile.z + tile.half
                block[:, 3] = places[:, 10]
                block[:, 4] = np.linalg.norm(places[:, 3:6], axis=1)
                block[:, 5] = width
                block[:, 6] = np.arctan2(places[:, 2], places[:, 0])
                block[:, 7] = 1
                rows.append(block)
        if not rows:
            return 0

        rows = np.concatenate(rows)
        rows[:, 8] = np.random.default_rng(1).random(len(rows))
        cells = max(1, round(self.size / PLANT_CELL))
        column = (rows[:, 1] / self.size * cells).astype("i8").clip(0, cells - 1)
        row = (rows[:, 2] / self.size * cells).astype("i8").clip(0, cells - 1)
        cell = row * cells + column
        used = np.unique(cell)
        layout = np.dtype([("asset", "<u4"), ("values", "<f4", 8)])

        data = [b"VEG1", struct.pack(
            "<2df2I", self.easting(tile.x - tile.half),
            self.northing(tile.z - tile.half), self.size / cells, len(used), len(rows))]
        for number in used:
            chosen = rows[cell == number]
            plants = np.zeros(len(chosen), layout)
            plants["asset"] = chosen[:, 0]
            plants["values"] = chosen[:, 1:]
            data.append(struct.pack("<3I", number % cells, number // cells, len(plants)))
            data.append(plants.tobytes())
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(b"".join(data))
        return len(rows)


def main():
    parser = argparse.ArgumentParser(
        description="Convert the tiles of wallroofer, roader and landcoverer "
                    "for Historyviewer.")
    parser.add_argument(
        "viewer", type=Path,
        help="folder of tapio-ota-viewer, with tiles_roader, tiles_landcoverer, "
             "tiles_wallroofer, tiles/species and textures")
    parser.add_argument(
        "output", type=Path, nargs="?",
        default=Path(__file__).resolve().parent / "Historyviewer" / "tapiola2000",
        help="data folder to make (default: Historyviewer/tapiola2000)")
    for name in ("roader", "landcoverer", "wallroofer"):
        parser.add_argument(
            f"--{name}", type=Path, metavar="FOLDER",
            help=f"tiles of {name}, if not in tiles_{name}")
    parser.add_argument(
        "--tiles", type=lambda text: set(text.split(",")), metavar="KEYS",
        help="only these tiles, for example --tiles=-8_8,-8_9")
    parser.add_argument(
        "--texture-size", type=int, default=512, choices=(128, 256, 512, 1024),
        help="largest width and height of textures (default 512)")
    parser.add_argument(
        "--plant-size", type=int, default=256, choices=(128, 256, 512),
        help="height of the tree pictures (default 256)")
    parser.add_argument(
        "--car-only", action="store_true",
        help="only add the car to a data folder made earlier")
    options = parser.parse_args()

    try:
        if options.car_only:
            write_car(options.viewer / CAR_MODEL, options.output)
            return
        Converter(options).run()
    except (ConversionError, OSError) as error:
        sys.exit(f"Error: {error}")


if __name__ == "__main__":
    main()
