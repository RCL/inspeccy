"""--tap-mode pulse: the ROM loader reads the tape off the EAR bit at real speed.

Two things are checked on the generated boot tape, 48K ROM (and the 128K ROM
when present, whose editor hands the load to the same LD-BYTES in ROM 1):
  * mid-way through the header's pilot tone, a pixel-accurate frame shows the
    loader's red/cyan border stripes - the thing the trap mode cannot show;
  * the load completes and the program runs (RAM signature, screen fill, AY
    loop), taking its real time rather than being served instantly.
Exit 77 without ROMs.
"""
import struct
import subprocess
import tempfile
from pathlib import Path
from boot_fixture import check_run, write_tap
from test_support import locate_test_binary, test_rom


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


def border_colours(path: Path):
    rows = bmp_pixels(path)
    return {row[4] for row in rows}


def is_red(c):
    return c[0] > 128 and c[1] < 96 and c[2] < 96


def is_cyan(c):
    return c[0] < 96 and c[1] > 128 and c[2] > 128


def run_machine(binary, tape, folder, machine, rom_args, frame_cycles, pilot_frame, done_frame):
    pilot = folder / f'pilot_{machine}.bmp'
    result = subprocess.run([str(binary), '--tap', str(tape), '--machine', machine, *rom_args,
                             '--tap-mode', 'pulse', '--until-frame', str(pilot_frame),
                             '--pixel-accurate', '--bmp-out', str(pilot), '--no-dump', '--no-status'],
                            capture_output=True, text=True)
    assert result.returncode == 0, f'{machine}: pilot run failed ({result.returncode}): {result.stderr}'
    colours = border_colours(pilot)
    assert any(is_red(c) for c in colours) and any(is_cyan(c) for c in colours), \
        f'{machine}: expected red and cyan pilot stripes in the border at frame {pilot_frame}, got {sorted(colours)}'

    snapshot = folder / f'boot_{machine}.sna'
    result = subprocess.run([str(binary), '--tap', str(tape), '--machine', machine, *rom_args,
                             '--tap-mode', 'pulse', '--cycles', str(done_frame * frame_cycles),
                             '--no-bmp', '--no-dump', '--no-status', '--out', str(snapshot)],
                            capture_output=True, text=True)
    check_run(result, snapshot)

    # Half-way through the load the program must NOT have run yet: the trap
    # would have served it instantly, the pulses take their time.
    early = folder / f'early_{machine}.sna'
    result = subprocess.run([str(binary), '--tap', str(tape), '--machine', machine, *rom_args,
                             '--tap-mode', 'pulse', '--cycles', str(pilot_frame * frame_cycles),
                             '--no-bmp', '--no-dump', '--no-status', '--out', str(early)],
                            capture_output=True, text=True)
    assert result.returncode == 0, f'{machine}: early run failed: {result.stderr}'
    data = early.read_bytes()
    assert data[27 + 0x5000:27 + 0x5002] != b'\xaa\x55', f'{machine}: program ran before the tape could have loaded it'


def main():
    rom48, rom128 = test_rom('48.rom'), test_rom('128.rom')
    if not rom48.is_file() and not rom128.is_file():
        print('tap_pulse: SKIP (provide 48.rom or 128.rom through INSPECCY_ROM_DIR)')
        return 77
    binary = locate_test_binary()
    done = []
    with tempfile.TemporaryDirectory(prefix='inspeccy-tap-pulse-') as temporary:
        folder = Path(temporary)
        tape = folder / 'boot.tap'
        write_tap(tape)
        # Typing starts at frame 96 and so does the tape; the header's pilot
        # tone lasts 250 frames. Header + gap + data block + run: ~550 frames.
        if rom48.is_file():
            run_machine(binary, tape, folder, '48k', ['--rom48', str(rom48)], 69888, 230, 1100)
            done.append('48k')
        if rom128.is_file():
            run_machine(binary, tape, folder, '128k', ['--rom48128', str(rom128)], 70908, 230, 1100)
            done.append('128k')
    print(f'tap_pulse: PASS ({", ".join(done)}: pilot stripes in the border, real-time load, program ran)')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
