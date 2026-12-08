"""R across HALT and the interrupt acknowledge, measured against Fuse.

A Z80 in HALT executes NOPs, each an M1 cycle that bumps R, and samples INT at
the end of an M1, so the NOP that straddles the interrupt runs to completion
and the CPU wakes at the end of that 4 T slot. The acknowledge itself is one
M1 (one more R). Prefixed instructions bump R twice, DD CB and FD CB included.

The program here records R deltas as bitmap bytes: four HALTs entered at the
four possible 4 T alignments, four prefixed instructions, a HALT after a long
delay, and `ld a,r` itself. The expected bytes are what Fuse 1.6 produces for
the same snapshot on its Pentagon. The regression covers misaligned HALTs
and a single R increment per interrupt acknowledge. Exit 77 without the
128K ROM.
"""
import struct
import subprocess
import tempfile
from pathlib import Path
from test_support import locate_test_binary, test_rom

ORG = 0x9000
EXPECTED = [251, 238, 237, 234, 5, 5, 5, 5, 29, 5]   # Fuse 1.6, Pentagon, same .sna
EXIT_BUDGET = 0


def build_program() -> bytes:
    code = bytearray()

    def e(*b):
        code.extend(b)

    e(0xF3)                                  # di
    e(0x3E, 0x80, 0xED, 0x47)                # ld a,$80 : ld i,a  (table $8000..$8100 = $91 -> ISR $9191)
    e(0xED, 0x5E)                            # im 2
    e(0x21, 0x00, 0x58, 0x11, 0x01, 0x58, 0x01, 0xFF, 0x02, 0x36, 0x47, 0xED, 0xB0)   # attrs = $47
    e(0x21, 0x00, 0x40, 0x11, 0x01, 0x40, 0x01, 0xFF, 0x17, 0x36, 0x00, 0xED, 0xB0)   # bitmap = 0
    e(0xDD, 0x21, 0x00, 0x40)                # ld ix,$4000
    e(0x21, 0x00, 0x80)                      # ld hl,$8000
    e(0xFB, 0x76)                            # ei : halt   (sync to the frame)
    for k in range(4):
        for _ in range(k):
            e(0x7E)                          # ld a,(hl)   7 T: shifts the HALT by 3 T mod 4
        e(0xED, 0x5F, 0x47)                  # ld a,r : ld b,a
        e(0x76)                              # halt
        e(0xED, 0x5F, 0x90)                  # ld a,r : sub b
        e(0xDD, 0x77, 0x00, 0xDD, 0x23)      # ld (ix+0),a : inc ix

    def probe(*ins):
        e(0xED, 0x5F, 0x47)
        e(*ins)
        e(0xED, 0x5F, 0x90, 0xDD, 0x77, 0x00, 0xDD, 0x23)

    probe(0xDD, 0xCB, 0x00, 0x46)            # bit 0,(ix+0)
    probe(0xDD, 0x7D)                        # ld a,ixl
    probe(0xED, 0x44)                        # neg
    probe(0xFD, 0xCB, 0x00, 0x46)            # bit 0,(iy+0)
    e(0x76)                                  # halt (sync)
    e(0x01, 0x98, 0x08)                      # ld bc,2200
    e(0x0B, 0x78, 0xB1, 0x20, 0xFB)          # dec bc : ld a,b : or c : jr nz  (~57000 T)
    e(0xED, 0x5F, 0x47, 0x76, 0xED, 0x5F, 0x90, 0xDD, 0x77, 0x00, 0xDD, 0x23)
    probe(0xED, 0x5F)                        # ld a,r itself
    e(0x18, 0xFE)                            # jr $
    return bytes(code)


def build_sna_128k(path: Path) -> None:
    bank = {n: bytearray(0x4000) for n in range(8)}
    code = build_program()
    bank[2][0:0x101] = bytes([0x91]) * 0x101
    bank[2][ORG - 0x8000:ORG - 0x8000 + len(code)] = code
    bank[2][0x9191 - 0x8000:0x9191 - 0x8000 + 3] = bytes([0xFB, 0xED, 0x4D])   # ei : reti
    header = bytearray(27)
    header[25] = 0x02
    header[23:25] = struct.pack('<H', 0x7FF0)
    body = bytes(bank[5]) + bytes(bank[2]) + bytes(bank[0])
    ext = struct.pack('<H', ORG) + bytes([0x10, 0x00])
    rest = b''.join(bytes(bank[n]) for n in (1, 3, 4, 6, 7))
    path.write_bytes(bytes(header) + body + ext + rest)


def main():
    rom = test_rom('128.rom')
    if not rom.is_file():
        print('halt_r_count: SKIP (provide 128.rom through INSPECCY_ROM_DIR)')
        return 77
    binary = locate_test_binary()
    with tempfile.TemporaryDirectory(prefix='inspeccy-halt-r-') as temporary:
        folder = Path(temporary)
        sna = folder / 'rtest.sna'
        build_sna_128k(sna)
        out = folder / 'rtest.out.sna'
        result = subprocess.run([str(binary), '--sna', str(sna), '--machine', 'pentagon', '--rom48128', str(rom),
                                 '--until-frame', '20', '--no-bmp', '--no-dump', '--no-status', '--out', str(out)],
                                capture_output=True, text=True)
        assert result.returncode == EXIT_BUDGET, f'expected exit {EXIT_BUDGET}, got {result.returncode}: {result.stderr}'
        data = out.read_bytes()
        got = list(data[27:27 + len(EXPECTED)])          # bank 5 = $4000.. is first in a 128K .sna
        assert got == EXPECTED, f'R deltas {got}, Fuse gives {EXPECTED} ' \
            '(HALT at 4 alignments, DD CB, DD, ED, FD CB, late HALT, ld a,r)'
    print('halt_r_count: PASS (R across HALT, acknowledge and prefixes matches Fuse)')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
