"""The 128K and Pentagon paging port decodes on A15=0 and A1=0 only.

The official address is $7FFD, but the 128K/+2 ULA and the Pentagon never
look at A14, so `ld a,$10|bank : out ($FD),a` (port $1xFD) pages too. It is a
valid short form of the port address. Inspeccy used to require A14 as well
(the +2A/+3 decode), so these paging writes were dropped. This test writes
a marker into five banks through
the short form, pages back through the full address and checks the markers in
the saved 128K snapshot, on both machines. Exit 77 without the 128K ROM.
"""
import struct
import subprocess
import tempfile
from pathlib import Path
from test_support import locate_test_binary, test_rom

BANKS = (1, 3, 4, 6, 7)
EXIT_HALT_DELIBERATE = 6


def build_program() -> bytes:
    code = bytearray(b'\xF3')                       # di
    for bank in BANKS:
        code += bytes([0x3E, 0x10 | bank])          # ld a,$10|bank   (48 ROM kept)
        code += b'\xD3\xFD'                         # out ($FD),a     port $1xFD: A14 clear
        code += b'\x32\x00\xC0'                     # ld ($C000),a    marker = $10|bank
    code += b'\x01\xFD\x7F\x3E\x10\xED\x79'         # ld bc,$7FFD : ld a,$10 : out (c),a
    code += b'\xF3\x76'                             # di : halt       -> HaltedDeliberateStop
    return bytes(code)


def build_sna_128k(path: Path) -> None:
    header = bytearray(27)
    header[25] = 0x01                               # IM 1
    header[23:25] = struct.pack('<H', 0x7FFE)
    bank = {n: bytearray(0x4000) for n in range(8)}
    prog = build_program()
    bank[2][0:len(prog)] = prog                     # code at $8000
    body = bytes(bank[5]) + bytes(bank[2]) + bytes(bank[0])
    ext = struct.pack('<H', 0x8000) + bytes([0x10, 0x00])   # PC, $7FFD = bank 0 + 48 ROM, no TR-DOS
    rest = b''.join(bytes(bank[n]) for n in (1, 3, 4, 6, 7))
    path.write_bytes(bytes(header) + body + ext + rest)


def banks_of_sna_128k(path: Path) -> dict:
    data = path.read_bytes()
    assert len(data) in (131103, 147487), f'not a 128K snapshot: {len(data)} bytes'
    port = data[27 + 3 * 0x4000 + 2]
    current = port & 7
    banks = {5: data[27:27 + 0x4000], 2: data[27 + 0x4000:27 + 2 * 0x4000],
             current: data[27 + 2 * 0x4000:27 + 3 * 0x4000]}
    at = 27 + 3 * 0x4000 + 4
    for b in range(8):
        if b in (5, 2, current):
            continue
        banks[b] = data[at:at + 0x4000]
        at += 0x4000
    return banks


def main():
    rom = test_rom('128.rom')
    if not rom.is_file():
        print('paging_port_decode: SKIP (provide 128.rom through INSPECCY_ROM_DIR)')
        return 77
    binary = locate_test_binary()
    with tempfile.TemporaryDirectory(prefix='inspeccy-paging-decode-') as temporary:
        folder = Path(temporary)
        sna = folder / 'decode.sna'
        build_sna_128k(sna)
        for machine in ('128k', 'pentagon'):
            out = folder / f'{machine}.out.sna'
            result = subprocess.run([str(binary), '--sna', str(sna), '--machine', machine, '--rom48128', str(rom),
                                     '--cycles', '200000', '--no-bmp', '--no-dump', '--no-status', '--out', str(out)],
                                    capture_output=True, text=True)
            assert result.returncode == EXIT_HALT_DELIBERATE, \
                f'{machine}: expected exit {EXIT_HALT_DELIBERATE}, got {result.returncode}: {result.stderr}'
            banks = banks_of_sna_128k(out)
            for bank in BANKS:
                assert banks[bank][0] == 0x10 | bank, \
                    f'{machine}: out ($FD),a did not page bank {bank} in (byte 0 is ${banks[bank][0]:02X}, ' \
                    f'wanted ${0x10 | bank:02X})'
            assert banks[0][0] == 0, f'{machine}: bank 0 took a marker meant for another bank (${banks[0][0]:02X})'
    print('paging_port_decode: PASS (128k + pentagon: $7FFD decoded on A15/A1 only)')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
