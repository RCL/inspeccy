"""Exercise native agent workflows; Python only creates fixtures and checks results."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile


def main():
    exe = str(Path(sys.argv[1]).resolve())
    with tempfile.TemporaryDirectory(prefix='inspeccy-native-') as temp:
        root = Path(temp)
        header = bytearray(512)
        header[:8] = b'NextV1.2'
        header[9] = 1
        header[12:16] = bytes.fromhex('00 BF 00 80')
        header[20] = 1
        bank = bytearray(16384)
        bank[:3] = bytes.fromhex('C3 00 80')
        nex = root/'test.nex'
        nex.write_bytes(header+bank)

        def go(name, steps, code=0, extra=(), resume=None, source=()):
            folder = root/name
            folder.mkdir()
            plan, report = folder/'plan.json', folder/'result.json'
            plan.write_text(json.dumps(dict(version=1, steps=steps)))
            cmd = [exe, '--batch', str(plan), '--batch-out', str(report),
                   '--no-bmp', '--no-status', '--out', str(folder/'unused')]
            if '--dump-out' not in extra:
                cmd += ['--no-dump']
            cmd += ['--resume', str(resume)] if resume else list(source) or ['--machine', 'next60', '--nex', str(nex)]
            r = subprocess.run(cmd+list(extra), capture_output=True, text=True, timeout=30)
            assert r.returncode == code, (name, r.returncode, r.stdout, r.stderr)
            result = json.loads(report.read_text())
            assert result['ok'] == (code == 0), result
            return result, folder

        def expect(left, right, compare='eq', **fields):
            return dict(op='expect', left=left, right=right, compare=compare, **fields)

        counter = dict(page=4, offset=4096, type='u8')
        call = dict(op='call', pc='$E000', return_pc='$8FFE', cycles=1000)
        r, _ = go('assertions', [
            dict(op='set', registers=dict(SP=0xbf00, IFF1=0, IFF2=0)),
            dict(op='write', page=30, offset=0, hex='21 00 90 34 C9'),
            dict(op='nextreg', index='$57', value=30),
            dict(op='repeat', count=3, steps=[
                dict(op='let', name='before', value=counter), call,
                expect(counter, dict(saved='before', add=1)),
                expect(dict(metric='last_cycles'), 64, 'le'),
                expect(dict(metric='last_cycles'), 0, 'gt')]),
            expect(dict(register='HL'), '$9000'),
            expect(dict(register='H'), '$90'),
            dict(op='set', registers={'IX':4660, 'IXL':255, "A'":42}),
            expect(dict(register='IX'), '$12FF'),
            expect(dict(register="A'"), 42),
            expect(dict(register='HL', mask=255), 0),
            expect(dict(metric='cycles'), 0, 'ne'),
            expect(dict(metric='wall_nanos'), 0, 'ge'),
            expect(dict(metric='interrupts'), 0),
            expect(dict(metric='missed_interrupts'), 0),
            dict(op='write', page=5, offset=8188, hex='FF FF FF FF'),
            expect(dict(page=5, offset=8191, type='i8'), -1),
            expect(dict(page=5, offset=8190, type='i16le'), -1),
            expect(dict(page=5, offset=8188, type='i32le'), 0, 'lt'),
            expect(dict(page=5, offset=8188, type='u32le'), 4294967295),
            dict(op='fill', page=5, offset=0, length=8192, value=0),
            expect(dict(page=5, offset=8188, type='u32le'), 0)])
        assert [o['value'] for o in r['observations']] == [0, 1, 2]
        r, _ = go('failure', [expect(1, 2, name='counter delta'), call], 9)
        assert r['completed_steps'] == 0
        assert r['failure']['actual'] == 1 and r['failure']['expected'] == 2
        assert r['failure']['comparison'] == 'eq' and r['failure']['name'] == 'counter delta'
        r, _ = go('overflow', [dict(op='let', name='max', value=9223372036854775807),
                              expect(dict(saved='max', add=1), 0)], 9)
        assert 'overflows' in r['error']

        # Malformed later operations must not produce an earlier checkpoint.
        invalid = [expect(dict(saved='missing'), 0), expect(dict(metric='last_cycles'), 0),
                   expect(dict(register='HL', metric='cycles'), 0),
                   expect(dict(metric='unknown'), 0), expect(0, 0, 'approximately'),
                   expect(dict(page=5, offset=8191, type='u16le'), 0),
                   expect(dict(register='HL', offset=1), 0),
                   dict(op='fill', page=5, offset=8191, length=2, value=0),
                   dict(op='capture', path='frame.bmp'),
                   dict(op='checkpoint', path='state-{typo}.json'),
                   dict(op='repeat', count=257, steps=[dict(op='checkpoint', path='state-{step}.json')])]
        for i, step in enumerate(invalid):
            r, folder = go('invalid'+str(i), [dict(op='checkpoint', path='early.json'), step], 4)
            assert r['completed_steps'] == 0 and not (folder/'early.json').exists()

        # Preserve checkpoints at distinct points inside one invocation, then resume.
        prefix = [dict(op='set', registers=dict(IFF1=0, IFF2=0)),
                  dict(op='write', page=4, offset=0, hex='21 00 90 34 C3 03 80'),
                  dict(op='run', cycles=100)]
        suffix = [dict(op='run', cycles=100), dict(op='checkpoint', path='end.json')]
        _, folder = go('continuous', prefix+[dict(op='checkpoint', path='nested/mid.json')]+suffix)
        _, resumed = go('resumed', suffix, resume=folder/'nested/mid.json')
        a = json.loads((folder/'end.json').read_text())
        b = json.loads((resumed/'end.json').read_text())
        for key in ('cpu', 'ram', 'memory', 'stats', 'scheduler'):
            assert a[key] == b[key], key
        assert a['nex']['sha1'] == b['nex']['sha1']
        prefix = [dict(op='nextreg', index=7, value=3), dict(op='run', cycles=55),
                  dict(op='nextreg', index=7, value=0)]
        _, folder = go('turbo', prefix+[dict(op='checkpoint', path='mid.json')]+suffix)
        _, resumed = go('turbo_resumed', suffix, resume=folder/'mid.json')
        a = json.loads((folder/'end.json').read_text())
        b = json.loads((resumed/'end.json').read_text())
        assert a['cpu'] == b['cpu'] and a['scheduler'] == b['scheduler']

        # Still images reflect stopped state; completed frames retain beam history.
        _, folder = go('captures', [
            dict(op='fill', page=10, offset=0, length=6144, value=0),
            dict(op='fill', page=10, offset=6144, length=768, value=8),
            dict(op='run', cycles=140000),
            dict(op='checkpoint', path='before.json'),
            dict(op='capture', path='blue.bmp'),
            dict(op='capture', mode='current', path='blue-still.bmp'),
            dict(op='checkpoint', path='after.json'),
            dict(op='fill', page=10, offset=6144, length=768, value=16),
            dict(op='capture', path='previous.bmp'),
            dict(op='capture', mode='current', path='red-still.bmp'),
            dict(op='capture', mode='layers', path='layer.bmp'),
            dict(op='run', cycles=140000),
            dict(op='capture', path='red.bmp'),
            dict(op='repeat', count=2, steps=[dict(op='run', cycles=100),
                                            dict(op='capture', path='frames/frame-{step}.bmp'),
                                            dict(op='checkpoint', path='states/state-{step}.json')])],
            extra=['--pixel-accurate'])
        assert (folder/'blue.bmp').read_bytes() == (folder/'previous.bmp').read_bytes()
        assert (folder/'blue.bmp').read_bytes() != (folder/'red.bmp').read_bytes()
        assert (folder/'blue-still.bmp').read_bytes() != (folder/'red-still.bmp').read_bytes()
        assert (folder/'layer.bmp').read_bytes()[:2] == b'BM'
        assert json.loads((folder/'before.json').read_text()) == json.loads((folder/'after.json').read_text())
        assert sorted(p.name for p in (folder/'frames').iterdir()) == ['frame-14.bmp', 'frame-17.bmp']
        assert sorted(p.name for p in (folder/'states').iterdir()) == ['state-15.json', 'state-18.json']
        r, _ = go('no_frame', [dict(op='capture', path='empty.bmp')], 3, extra=['--pixel-accurate'])
        assert 'no completed display frame' in r['error']
        r, _ = go('resume_no_frame', [dict(op='capture', path='empty.bmp')], 3,
                  resume=folder/'before.json')
        assert 'no completed display frame' in r['error']

        # Classic history is reconstructed from writes rather than a beam buffer.
        # A zero ROM is a synthetic fixture; execution stays in RAM throughout.
        rom = root/'stub.rom'; rom.write_bytes(bytes(32768))
        sna_header = bytearray(27); sna_header[23:25] = bytes.fromhex('00 BF')
        sna = root/'classic.sna'
        sna.write_bytes(sna_header+bytes(16384)+bank+bytes(16384)+bytes.fromhex('00 80 10 00')+bytes(5*16384))
        _, classic = go('classic', [
            dict(op='fill', page=10, offset=6144, length=768, value=8),
            dict(op='run', cycles=150000),
            dict(op='capture', path='blue.bmp'),
            dict(op='checkpoint', path='mid.json'),
            dict(op='fill', page=10, offset=6144, length=768, value=16),
            dict(op='capture', path='previous.bmp'),
            dict(op='capture', mode='current', path='red-still.bmp'),
            dict(op='run', cycles=150000),
            dict(op='capture', path='red.bmp')], extra=['--pixel-accurate'],
            source=['--sna', str(sna), '--rom48128', str(rom)])
        assert (classic/'blue.bmp').read_bytes() == (classic/'previous.bmp').read_bytes()
        assert (classic/'blue.bmp').read_bytes() != (classic/'red.bmp').read_bytes()
        assert (classic/'blue.bmp').read_bytes() != (classic/'red-still.bmp').read_bytes()
        go('classic_resume_no_frame', [dict(op='capture', path='empty.bmp')], 3, resume=classic/'mid.json')
        go('classic_resume_partial_frame', [dict(op='run', cycles=71000), dict(op='capture', path='empty.bmp')],
           3, resume=classic/'mid.json')
        go('classic_resume_frame', [dict(op='run', cycles=150000), dict(op='capture', path='frame.bmp')],
           resume=classic/'mid.json')

        # Reject aliases against all CLI inputs/outputs and repeated artifact paths.
        for i, path in enumerate(['plan.json', 'result.json', str(nex), 'early.json']):
            r, folder = go('collision'+str(i), [dict(op='checkpoint', path='early.json'),
                                               dict(op='capture', mode='current', path=path)], 4)
            assert r['completed_steps'] == 0 and not (folder/'early.json').exists()
        assert nex.read_bytes() == header+bank
        go('final_collision', [dict(op='checkpoint', path='final.json')], 4,
           extra=['--dump-out', str(root/'final_collision/final.json')])
        go('video_collision', [dict(op='capture', mode='current', path='frame-000000.bmp')], 4,
           extra=['--video-out', str(root/'video_collision/frame-%06d.bmp')])
        r, _ = go('io_failure', [dict(op='checkpoint', path='plan.json/state.json')], 3)
        assert r['completed_steps'] == 0 and 'state' in r['failure']
        print('PASS: native scalar assertions, baselines, fills, checkpoint resume, capture history and path validation')


if __name__ == '__main__':
    main()
