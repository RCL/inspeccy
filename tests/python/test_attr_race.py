"""Classic machines paint the paper in beam order under --pixel-accurate.

A 48K program races the beam: every frame it fills the attributes with red
paper during the top border, waits until the beam is about half-way down the
paper, then fills them with green paper. The end-of-frame still is all green;
the beam saw red paper above the switch and green below it. Checked on the
frame-exact screenshot (--bmp-out, the replay path) and on a --video-out
frame (the live path); the plain still is checked too, so the test cannot
pass by accident. Exit 77 without the 48K ROM.
"""
import struct
import subprocess
import tempfile
from pathlib import Path
from test_support import locate_test_binary, test_rom

FRAME_T = 69888


def bmp_pixels(path: Path):
    """Decode a 4/8-bit palettised or 24/32-bit BMP into rows of (r, g, b)."""
    data = path.read_bytes()
    offset = struct.unpack_from('<I', data, 10)[0]
    width, height = struct.unpack_from('<ii', data, 18)
    bpp = struct.unpack_from('<H', data, 28)[0]
    palette = []
    if bpp <= 8:
        count = struct.unpack_from('<I', data, 46)[0] or (1 << bpp)
        for i in range(count):
            b, g, r, _ = data[54 + 4 * i:58 + 4 * i]
            palette.append((r, g, b))
    stride = ((width * bpp + 31) // 32) * 4
    rows = []
    for y in range(abs(height)):
        src = offset + y * stride
        row = []
        for x in range(width):
            if bpp == 4:
                v = data[src + x // 2]
                row.append(palette[(v >> 4) if x % 2 == 0 else (v & 15)])
            elif bpp == 8:
                row.append(palette[data[src + x]])
            else:
                b, g, r = data[src + x * (bpp // 8):src + x * (bpp // 8) + 3]
                row.append((r, g, b))
        rows.append(row)
    if height > 0:
        rows.reverse()
    return rows


def classify(c):
    r, g, b = c
    if r > 128 and g < 96 and b < 96:
        return 'red'
    if g > 128 and r < 96 and b < 96:
        return 'green'
    return f'rgb{c}'


def build_program() -> bytes:
    """See the module docstring. Timings for the 48K ROM's IM 1 handler
    (~1000 T): the red fill ends near T 5300, well inside the 14336 T of top
    border; the delay brings the green fill to about T 35000 (paper row 11),
    and its 384 pushes run top row last, so rows 0-10 were already shown red
    and rows 14-23 are green before the beam reaches them."""
    fill = b'\xE5' * 384  # push hl x384 covers $5800-$5AFF downwards from $5B00
    code = bytearray()
    code += b'\x31\xF0\x7F'          # ld sp,$7FF0
    code += b'\xED\x56'              # im 1
    code += b'\x3E\x01\xD3\xFE'      # ld a,1 : out ($FE),a   blue border
    code += b'\xFB'                  # ei
    loop = len(code)
    code += b'\x76'                  # halt
    code += b'\x31\x00\x5B'          # ld sp,$5B00
    code += b'\x21\x10\x10'          # ld hl,$1010            red paper
    code += fill
    code += b'\x31\xF0\x7F'          # ld sp,$7FF0
    code += b'\x01\x7E\x04'          # ld bc,1150             26 T a turn
    code += b'\x0B\x78\xB1\x20\xFB'  # dec bc : ld a,b : or c : jr nz,-5
    code += b'\x31\x00\x5B'          # ld sp,$5B00
    code += b'\x21\x20\x20'          # ld hl,$2020            green paper
    code += fill
    code += b'\x31\xF0\x7F'          # ld sp,$7FF0
    code += b'\xC3' + struct.pack('<H', 0x8000 + loop)  # jp loop
    return bytes(code)


def build_sna_48k(path: Path) -> None:
    header = bytearray(27)
    header[25] = 0x01                        # IM 1
    header[23:25] = struct.pack('<H', 0x7FFE)  # SP: PC is popped from here
    ram = bytearray(0xC000)                  # $4000-$FFFF
    ram[0x3FFE:0x4000] = struct.pack('<H', 0x8000)
    prog = build_program()
    ram[0x4000:0x4000 + len(prog)] = prog
    path.write_bytes(bytes(header) + bytes(ram))


def paper_rows(bmp: Path):
    rows = bmp_pixels(bmp)
    border = 48
    top = classify(rows[border + 2 * 8 + 4][border + 128])    # paper row 2
    bottom = classify(rows[border + 20 * 8 + 4][border + 128])  # paper row 20
    edge = classify(rows[border + 100][4])                      # border
    return top, bottom, edge


def main():
    rom = test_rom('48.rom')
    if not rom.is_file():
        print('attr_race: SKIP (provide 48.rom through INSPECCY_ROM_DIR)')
        return 77
    binary = locate_test_binary()
    with tempfile.TemporaryDirectory(prefix='inspeccy-attr-race-') as temporary:
        folder = Path(temporary)
        sna = folder / 'race.sna'
        build_sna_48k(sna)
        base = [str(binary), '--sna', str(sna), '--machine', '48k', '--rom48', str(rom),
                '--no-dump', '--no-status']

        still = folder / 'still.bmp'
        result = subprocess.run([*base, '--until-frame', '10', '--bmp-out', str(still)],
                                capture_output=True, text=True)
        assert result.returncode == 0, f'plain run failed ({result.returncode}): {result.stderr}'
        assert paper_rows(still)[:2] == ('green', 'green'), \
            f'the end-of-frame still should be all green, got {paper_rows(still)}'

        exact = folder / 'exact.bmp'
        result = subprocess.run([*base, '--pixel-accurate', '--until-frame', '10', '--bmp-out', str(exact)],
                                capture_output=True, text=True)
        assert result.returncode == 0, f'pixel-accurate run failed ({result.returncode}): {result.stderr}'
        assert paper_rows(exact) == ('red', 'green', 'rgb(0, 0, 192)') or paper_rows(exact)[:2] == ('red', 'green'), \
            f'--bmp-out: expected red paper above the switch and green below, got {paper_rows(exact)}'

        result = subprocess.run([*base, '--until-frame', '10', '--no-bmp', '--video-out', str(folder / 'f%03d.bmp')],
                                capture_output=True, text=True)
        assert result.returncode == 0, f'video run failed ({result.returncode}): {result.stderr}'
        frames = sorted(folder.glob('f*.bmp'))
        assert len(frames) >= 8, f'expected at least 8 video frames, got {len(frames)}'
        for frame in frames[3:]:
            assert paper_rows(frame)[:2] == ('red', 'green'), \
                f'--video-out {frame.name}: expected red above the switch and green below, got {paper_rows(frame)}'
    print('attr_race: PASS (48k: beam-ordered paper on --bmp-out and --video-out, still unchanged)')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
