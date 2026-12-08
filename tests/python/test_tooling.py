"""Native symbols, snapshot edits, identity and assembly queries through the CLI."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile



def main():
    exe = Path(sys.argv[1]).resolve()

    def asm(*command, expect=0):
        """One static-analysis command, as parsed JSON."""
        r = subprocess.run([str(exe), *map(str, command), '--json'],
                           capture_output=True, text=True)
        assert r.returncode == expect, (r.returncode, r.stdout, r.stderr)
        return json.loads(r.stdout) if r.returncode != 2 else None
    with tempfile.TemporaryDirectory(prefix='inspeccy-tools-') as tmp:
        root = Path(tmp)
        # An 8K-page routine increments a resident counter and returns.
        header = bytearray(512)
        header[:8] = b'NextV1.2'
        header[9] = 1
        header[12:16] = bytes.fromhex('00 BF 00 80')
        header[20] = 1
        bank = bytearray(16384)
        bank[:5] = bytes.fromhex('21 00 90 34 C9')
        nex = root/'fixture.nex'; nex.write_bytes(header+bank)
        sld = root/'fixture.sld'
        sld.write_text('fixture.asm|1||0|-1|-1|Z|pages.size:8192\n'
                       'fixture.asm|1||0|4|32768|F|Increment\n'
                       'fixture.asm|1||0|4|36864|F|Counter\n'
                       'fixture.asm|1||0|4|36864|F|Alias\n'
                       'fixture.asm|1||0|-1|42|D|Answer\n'
                       'fixture.asm|1||0|-1|36864|F|UnbankedCounter\n'
                       'fixture.asm|1||0|-1|32768|F|UnbankedIncrement\n')
        build = root/'build.json'
        subprocess.check_call([str(exe),'--write-manifest',str(build),
                               '--image',str(nex),'--sld',str(sld)],stdout=subprocess.DEVNULL)
        def go(name, steps, resume=None, code=0, extra=(), **plan_fields):
            folder = root/name
            folder.mkdir()
            plan, report, dump = (folder/p for p in ('batch.json', 'result.json', 'state.json'))
            plan.write_text(json.dumps(dict(version=1, steps=steps, **plan_fields)))
            command = [str(exe), '--batch', str(plan), '--batch-out', str(report),
                       '--dump-out', str(dump), '--build-manifest', str(build), '--no-bmp', '--no-status']
            command += ['--resume', str(resume)] if resume else ['--nex', str(nex)]
            result = subprocess.run(command+list(extra), capture_output=True, text=True, timeout=30)
            assert result.returncode == code, (name, result.returncode, result.stdout, result.stderr)
            return (json.loads(report.read_text()) if report.exists() else dict(stderr=result.stderr)), dump

        def digest(path): return hashlib.sha1(path.read_bytes()).hexdigest()
        def read_dump(path): return json.loads(path.read_text())
        setup = [dict(op='set',registers={'SP':0xbf00,'IFF1':0,'IFF2':0,'HALTED':0,'EI_PENDING':0}),
                 dict(op='write_value',symbol='Counter',type='u32le',value={'symbol':'Answer'})]
        r, dump = go('named',setup+[
            dict(op='call',symbol='Increment',return_pc=0x8fff,cycles=1000),
            dict(op='expect_value',symbol='Alias',type='u32le',value=43),
            dict(op='read_value',name='count',symbol='Counter',type='u32le')])
        assert r['observations'][0]['value'] == 43
        original = read_dump(dump)
        assert original['nex']['sha1'] == digest(nex)
        failure, _ = go('unmapped', [dict(op='read_value', symbol='UnbankedCounter', type='u8')], code=4)
        assert 'symbol_slots' in failure['error']
        go('unbanked', [dict(op='call', symbol='UnbankedIncrement', return_pc=0x8fff, cycles=1000),
                       dict(op='expect', left=dict(symbol='UnbankedCounter', type='u8'),
                            right=dict(symbol='Answer', add=2))], resume=dump, symbol_slots={'4':4})
        # Edit and relocate without decoding dump banks in the test client.
        moved = root/'moved'
        r, edited = go('edit', [dict(op='write_value', symbol='Counter', type='u32le', value=99),
                               dict(op='checkpoint', path='../moved/edited.json')], resume=dump)
        edited = moved/'edited.json'
        assert edited.is_file()
        changed = read_dump(edited)
        assert all(v == changed['ram'][k] for k,v in original['ram'].items() if k != 'bank_2')
        go('relocated', [dict(op='expect_value', symbol='Counter', type='u32le', value=99)], resume=edited)
        _, cleared = go('clear', [dict(op='fill', page=4, offset=0, length=8192, value=0),
                                 dict(op='fill', page=5, offset=0, length=8192, value=0),
                                 dict(op='expect_value', symbol='Counter', type='u32le', value=0)], resume=edited)
        go('cleared_resume', [dict(op='expect_memory', page=4, offset=0, hex='00000000')], resume=cleared)
        failure,_ = go('failure',[dict(op='repeat',count=2,steps=[
            dict(op='expect_value',name='counter assertion',symbol='Counter',type='u32le',value=100)])],resume=dump,code=9)
        f=failure['failure']
        assert f['name']=='counter assertion' and 'repeat[0]' in f['path']
        assert f['expected_hex']=='64000000' and f['actual_hex']=='2B000000'
        assert len(f['mmu'])==8 and f['symbol']=='Counter'
        failure,_ = go('mapping',[dict(op='nextreg',index=0x54,value=6),
                                 dict(op='call',symbol='Increment',return_pc=0x8fff,cycles=1000)],code=9)
        assert 'not mapped' in failure['error']
        old_hash=digest(nex)
        nex.write_bytes(nex.read_bytes()+b'new build')
        failure,_ = go('stale',[dict(op='read_regs')],resume=dump,code=4)
        assert 'differs' in failure['stderr']
        _, patched = go('patch',[dict(op='read_regs')],resume=dump,extra=['--allow-build-mismatch','test patch'])
        assert read_dump(patched)['nex']['sha1']==old_hash
        assert read_dump(patched)['nex']['identity_override']=='test patch'
        sld.write_text(sld.read_text()+'\n')
        failure,_ = go('stale_symbols',[dict(op='read_regs')],resume=dump,code=4,extra=['--allow-build-mismatch','test patch'])
        assert 'symbol file differs' in failure['stderr']

        # Mapping checks cover macro-expanded code, control flow and direct data.
        source=root/'gate.asm'
        source.write_text('Gate:\nnextreg $57, 30\ncall Target\nnextreg $57, 31\nret\n'
                          'Target:\nld a,(Data)\nret\nData: db 0\n')
        records=['gate.asm|1||0|-1|-1|Z|pages.size:8192']
        for line,page,address,name in [(1,4,32768,'Gate'),(6,30,57344,'Target'),(9,31,57350,'Data')]:
            records.append(f'gate.asm|{line}||0|{page}|{address}|F|{name}')
        for line,page,address in [(2,4,32768),(3,4,32772),(4,4,32775),(5,4,32779),(7,30,57344),(8,30,57347)]:
            records.append(f'gate.asm|{line}||0|{page}|{address}|T|')
        sld.write_text('\n'.join(records))
        cfg=root/'assembly.json'
        def banks(config,expect=0):
            cfg.write_text(json.dumps(dict(version=1,**config)))
            return asm('--asm-banks','--sld',sld,'--source-root',root,'--asm-config',cfg,expect=expect)
        config=dict(fixed={'4':4},routines={
            'Gate':dict(end=32780,requires={'7':31},returns={'7':31}),
            'Target':dict(external=True,requires={'7':30},returns={'7':30})})
        assert not banks(config)['errors']
        config['routines']['Gate']['returns']['7']=30
        assert any('return' in e['message'] for e in banks(config,expect=1)['errors'])
        config['routines']['Target']=dict(end=57348,requires={'7':30},returns={'7':30})
        assert any('data Data' in e['message'] for e in banks(config,expect=1)['errors'])
        assert asm('--asm-query','Target','--sld',sld,'--source-root',root)['callers'][0]['target']=='Target'
        cfg.write_text(json.dumps(dict(version=1,regions=[
            dict(name='gate',page=4,start='Gate',end=32780,limit=40960)])))
        assert asm('--asm-layout','--sld',sld,'--source-root',root,'--asm-config',cfg)[0]['free']==8180
        # An unreadable symbol or a bad configuration is a usage error, not a pass.
        assert asm('--asm-query','Nowhere','--sld',sld,'--source-root',root,expect=2) is None
        # 16K SLD geometry is converted before physical lookup.
        sld.write_text('x|1||0|-1|-1|Z|pages.size:16384\nx|1||0|3|57344|F|High\n')
        assert asm('--asm-query','High','--sld',sld,'--source-root',root)['page']==7
    print('PASS: native snapshot edits, symbols, typed batches, identity, diagnostics, layout and bank contracts')


if __name__=='__main__': main()
