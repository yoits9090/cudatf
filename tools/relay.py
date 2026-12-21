"""Generate a small, original test field and navigation graph. Standard library only."""
from pathlib import Path
from struct import pack, pack_into
import hashlib
import sys
import zlib

# Each square is a walkable area unless it contains a concrete divider.
WIDTH, HEIGHT, CELL = 15, 9, 192
X, Y = WIDTH * CELL // 2, HEIGHT * CELL // 2
BLOCKED = {(4, 2), (4, 3), (4, 5), (4, 6), (10, 2), (10, 3), (10, 5), (10, 6),
           (7, 1), (7, 4), (7, 7)}


def entity(name, **fields):
    text = ''.join(f'"{key}" "{value}"\n' for key, value in dict(classname=name, **fields).items())
    return '{\n' + text + '}\n'


def bsp():
    # The practice reader needs only collision, model bounds and entity records.
    text = entity('worldspawn')
    for team, sign, yaw in [(2, -1, 0), (3, 1, 180)]:
        home = f'{sign*384} {sign*576} 8'
        text += entity('item_teamflag', TeamNum=team, origin=home, ReturnTime=18)
        text += entity('func_capturezone', TeamNum=team, origin=home, model='*1')
        for i in range(16):
            x, y = sign * (1248 + 80 * (i // 8)), (2 * (i % 8) - 7) * 76
            text += entity('info_player_teamspawn', TeamNum=team, origin=f'{x} {y} 16',
                           angles=f'0 {yaw} 0')
        text += entity('item_healthkit_medium', origin=f'{sign*576} 576 8')
        text += entity('item_ammopack_medium', origin=f'{sign*576} -576 8')

    boxes = [((-X, -Y, -64), (X, Y, 0))]
    for k in (-1, 1):
        boxes.extend([((k*X-16, -Y, 0), (k*X+16, Y, 192)),
                      ((-X, k*Y-16, 0), (X, k*Y+16, 192))])
    for x, y in sorted(BLOCKED):
        a, b = x * CELL - X, y * CELL - Y
        boxes.append(((a, b, 0), (a+CELL, b+CELL, 152)))

    planes, sides, brushes = bytearray(), bytearray(), bytearray()
    for index, (low, high) in enumerate(boxes):
        brushes += pack('<III', index*6, 6, 1)
        for axis in range(3):
            for sign in (-1, 1):
                normal = [0, 0, 0]
                normal[axis] = sign
                distance = high[axis] if sign == 1 else -low[axis]
                sides += pack('<Hhhh', len(planes)//20, 0, -1, 0)
                planes += pack('<4fI', *normal, distance, axis)
    models = pack('<6f12xi8x', -X-16, -Y-16, -64, X+16, Y+16, 192, -1)
    models += pack('<6f12xi8x', -112, -112, -24, 112, 112, 112, -1)
    chunks = {0: text.encode('ascii') + b'\0', 1: planes, 10: pack('<24xHH4x', 0, len(boxes)),
              14: models, 17: pack(f'<{len(boxes)}H', *range(len(boxes))), 18: brushes, 19: sides}
    data = bytearray(1036)
    pack_into('<4sI', data, 0, b'VBSP', 20)
    for i, payload in chunks.items():
        pack_into('<4I', data, 8+16*i, len(data), len(payload), int(i == 10), 0)
        data += payload
    return data


def navigation(size):
    cells = [(x, y) for y in range(HEIGHT) for x in range(WIDTH) if (x, y) not in BLOCKED]
    ids = {cell: n+1 for n, cell in enumerate(cells)}
    data = bytearray(pack('<4IBHBI', 0xfeedface, 16, 2, size, 1, 0, 0, len(ids)))
    for (x, y), ident in ids.items():
        a, b = x * CELL - X, y * CELL - Y
        data += pack('<II8f', ident, 0, a, b, 0, a+CELL, b+CELL, 0, 0, 0)
        for dx, dy in ((0, -1), (1, 0), (0, 1), (-1, 0)):
            dest = ids.get((x+dx, y+dy))
            data += pack('<II', 1, dest) if dest else pack('<I', 0)
        # No hiding spots, encounters, place names, ladders or visibility lists.
        data += bytes(1 + 4 + 2 + 8 + 24 + 4 + 8)
    data += bytes(4)
    tree = b'nav\0maps\0relay\0' + pack('<IHHIIH', zlib.crc32(data), 0, 0x7fff, 0, len(data), 0xffff)
    tree += bytes(3)
    return pack('<7I', 0x55aa1234, 2, len(tree), len(data), 0, 0, 0) + tree + data


def generate(target):
    archive = target / 'tf2_misc_dir.vpk'
    arena = target / 'maps/relay.bsp'
    marker = target / '.relay-generated'
    if target.is_symlink() or arena.parent.is_symlink() or marker.is_symlink():
        raise SystemExit('Choose a dedicated build directory without symlinks.')
    previous = marker.read_text().splitlines() if marker.exists() else []
    for i, path in enumerate((archive, arena)):
        if path.is_symlink() or (path.exists() and
                (len(previous) != 2 or path.stat().st_size > 1048576 or
                 hashlib.sha256(path.read_bytes()).hexdigest() != previous[i])):
            raise SystemExit(f'Refusing to overwrite an unrecognized file: {path}')
    arena.parent.mkdir(parents=True, exist_ok=True)
    level = bsp()
    graph = navigation(len(level))
    marker.write_text(''.join(hashlib.sha256(data).hexdigest() + '\n' for data in (graph, level)))
    arena.write_bytes(level)
    archive.write_bytes(graph)


if __name__ == '__main__':
    generate(Path(sys.argv[1]))
