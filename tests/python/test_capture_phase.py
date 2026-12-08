"""Completed-frame screenshots and non-invasive timing diagnostics."""
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def main():
    exe = str(Path(sys.argv[1]).resolve())
    with tempfile.TemporaryDirectory(prefix='inspeccy-capture-phase-') as temp:
        root = Path(temp)
        header = bytearray(512)
        header[:8] = b'NextV1.2'
        header[9] = 1
        header[12:16] = bytes.fromhex('00 BF 00 80')
        header[20] = 1
        bank = bytearray(16384)
        bank[:7] = bytes.fromhex('21 00 90 34 C3 03 80')
        nex = root/'test.nex'
        nex.write_bytes(header+bank)

        def run(name, steps, extra=(), resume=None):
            plan = root/(name+'.json')
            plan.write_text(json.dumps(dict(version=1, steps=steps)))
            dump = root/(name+'.dump.json')
            cmd = [exe, '--batch', str(plan), '--batch-out', str(root/(name+'.result.json')),
                   '--dump-out', str(dump), '--no-status']
            cmd += ['--resume', str(resume)] if resume else ['--machine', 'next50', '--nex', str(nex)]
            result = subprocess.run(cmd+list(extra), capture_output=True, text=True, timeout=30)
            assert result.returncode == 0, (name, result.stdout, result.stderr)
            return json.loads(dump.read_text()), dump

        def nr(reg, value): return dict(op='nextreg', index=reg, value=value)
        # A new live colour in the top border must not repaint the last
        # completed frame when --pixel-accurate captures at this instant.
        bmp = root/'completed.bmp'
        run('capture', [nr(0x68, 0x80), nr(0x4a, 0xe0), dict(op='run', cycles=141000), nr(0x4a, 0x1c)],
            ['--pixel-accurate', '--bmp-out', str(bmp)])
        data = bmp.read_bytes()
        offset = struct.unpack_from('<I', data, 10)[0]
        width, height = struct.unpack_from('<ii', data, 18)
        assert (width, height) == (320, 256)
        pitch = (width*3+3)&~3
        pixel = data[offset+(height-1-128)*pitch+160*3:offset+(height-1-128)*pitch+160*3+3]
        assert pixel == bytes([0, 0, 255]), ('invented an unfinished frame', pixel)

        # Reading disassembly for a watchpoint must not add memory wait states.
        steps = [nr(7, 3), dict(op='run', cycles=1000)]
        a, _ = run('plain', steps, ['--no-bmp'])
        b, _ = run('watched', steps, ['--no-bmp', '--watch-phys', '2:1000'])
        assert a['cpu'] == b['cpu'] and a['stats']['cycles_total'] == b['stats']['cycles_total']

        # A fractional turbo deadline must survive dump/resume without
        # rounding or resetting its phase.
        prefix = [nr(7, 3), dict(op='run', cycles=55), nr(7, 0)]
        seed, saved = run('fraction', prefix, ['--no-bmp'])
        assert seed['scheduler']['frame_int_subcycle'] != 0
        a, _ = run('continuous', prefix+[dict(op='run', cycles=1000)], ['--no-bmp'])
        b, _ = run('resumed', [dict(op='run', cycles=1000)], ['--no-bmp'], saved)
        assert a['cpu'] == b['cpu']
        for field in ['next_frame_int_cycle', 'frame_int_period', 'frame_int_subcycle']:
            assert a['scheduler'][field] == b['scheduler'][field], field
    print('PASS: completed capture, observational watchpoints, fractional-clock resume')


if __name__ == '__main__':
    main()
