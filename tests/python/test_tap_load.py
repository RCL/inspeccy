"""Cold-boot generated TAPs and check both ROM load entries and their error paths."""
import struct
import subprocess
import tempfile
from pathlib import Path
from boot_fixture import check_run, write_tap
from test_support import locate_test_binary, test_rom


def load_request(*, entry=0x055e, verify=False, expect_success=True,
                 length=3, flag=0xa7, flag_as_data=False):
    # IX = $9100, DE = length. Carry selects LOAD or VERIFY.
    setup = bytes.fromhex('dd 21 00 91 11') + struct.pack('<H', length)
    if flag_as_data:
        assert entry == 0x055e
        setup += b'\xaf'  # XOR A: Z selects the first tape byte as data.
    else:
        setup += b'\x3e' + bytes((flag,)) + b'\xb7'  # LD A,flag / OR A
    if not verify:
        setup += b'\x37'  # SCF
    if entry == 0x055e:
        # Preserve the request in AF', with opposite carry in primary AF.
        # Flag-checked requests also have a different A in primary AF.
        if not flag_as_data:
            setup += b'\x14'  # INC D: clear Z without changing carry.
        setup += b'\x08'  # EX AF,AF'
        if not flag_as_data:
            setup += b'\x15'  # DEC D
        setup += b'\xaf'  # XOR A
        if verify:
            setup += b'\x37'  # SCF
    call = b'\xcd' + struct.pack('<H', entry)
    # Only continue to the signature-writing payload on the expected carry.
    return setup + call + bytes((0x38 if expect_success else 0x30, 2, 0x18, 0xfe))


def run_case(binary, rom, folder, name, prefix, blocks, expected, *, bad_checksum=False):
    tape, snapshot = folder / f'{name}.tap', folder / f'{name}.sna'
    # Fill four destination bytes with $5A so failed loads and extra writes
    # are observable, independently of the machine's initial RAM contents.
    initialize = bytes.fromhex('21 00 91 11 01 91 01 03 00 36 5a ed b0')
    write_tap(tape, initialize + prefix, blocks)
    if bad_checksum:
        # Damage only the last extra block, leaving the BASIC boot intact.
        assert blocks
        contents = bytearray(tape.read_bytes())
        contents[-1] ^= 1
        tape.write_bytes(contents)
    result = subprocess.run([str(binary), '--tap', str(tape), '--machine', '128k',
                             '--rom48128', str(rom), '--cycles', str(700 * 70908),
                             '--no-bmp', '--no-dump', '--no-status', '--out', str(snapshot)],
                            capture_output=True, text=True, timeout=30)
    try:
        check_run(result, snapshot)
        memory = snapshot.read_bytes()[27 + 0x5100:27 + 0x5100 + len(expected)]
        assert memory == expected, f'RAM at $9100: {memory.hex()} != {expected.hex()}'
    except AssertionError as error:
        raise AssertionError(f'{name}: {error}') from error
    print(f'tap_load: {name}: PASS')


def main():
    rom = test_rom('128.rom')
    if not rom.is_file():
        print('tap_load: SKIP (provide 128.rom through INSPECCY_ROM_DIR)')
        return 77
    binary = locate_test_binary()
    with tempfile.TemporaryDirectory(prefix='inspeccy-tap-') as temporary:
        folder = Path(temporary)
        data = b'abc'
        for label, entry in (('direct', 0x0556), ('alternate', 0x055e)):
            prefix = (load_request(entry=entry) + load_request(entry=entry, verify=True)
                      + load_request(entry=entry, verify=True, expect_success=False)
                      + load_request(entry=entry, verify=True))
            run_case(binary, rom, folder, f'{label}_load_verify', prefix,
                     [(0xa7, value) for value in (data, data, b'axc', data)], data + b'Z')
            run_case(binary, rom, folder, f'{label}_bad_checksum',
                     load_request(entry=entry, expect_success=False),
                     [(0xa7, data)], data + b'Z', bad_checksum=True)
            run_case(binary, rom, folder, f'{label}_short_block',
                     load_request(entry=entry, length=4, expect_success=False),
                     [(0xa7, data)], data)
            run_case(binary, rom, folder, f'{label}_flag_mismatch',
                     load_request(entry=entry, flag=0xa8, expect_success=False),
                     [(0xa7, data)], b'ZZZZ')
            run_case(binary, rom, folder, f'{label}_exhausted',
                     load_request(entry=entry, expect_success=False), [], b'ZZZZ')
        prefix = (load_request(flag_as_data=True, length=4)
                  + load_request(flag_as_data=True, length=4, verify=True)
                  + load_request(flag_as_data=True, length=4, verify=True, expect_success=False)
                  + load_request(flag_as_data=True, length=4, verify=True))
        run_case(binary, rom, folder, 'flag_as_data_load_verify', prefix,
                 [(flag, data) for flag in (0xa7, 0xa7, 0xa8, 0xa7)], b'\xa7' + data)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
