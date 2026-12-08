"""The release number has one source: the VERSION file at the source root.

CMake generates version.h from it, so the binaries and their JSON reports
follow automatically. Two things cannot be generated and are checked here
instead: the plugin manifests (Claude Code and Codex read them straight from
the tree, so they must be literal) and the documentation, which must not
carry a hand-written copy of the number at all.
"""
import json
import re
import subprocess
from test_support import ROOT, locate_test_binary


def main():
    version = (ROOT / 'VERSION').read_text(encoding='utf-8').splitlines()[0].strip()
    assert re.fullmatch(r'\d+\.\d+\.\d+', version), f'VERSION holds {version!r}, not major.minor.patch'

    for manifest in (ROOT / 'plugins' / 'inspeccy-skills' / '.claude-plugin' / 'plugin.json',
                     ROOT / 'plugins' / 'inspeccy-skills' / '.codex-plugin' / 'plugin.json'):
        found = json.loads(manifest.read_text(encoding='utf-8'))['version']
        assert found == version, f'{manifest.relative_to(ROOT)} says {found}, VERSION says {version}'

    # No copy of the number in the prose: the README used to carry it in its
    # heading and went stale with the first patch release.
    stale = re.compile(r'\bInspeccy\s+\d+\.\d+\.\d+\b')
    for document in [ROOT / 'README.md', *sorted((ROOT / 'docs').glob('*.md')),
                     ROOT / 'plugins' / 'inspeccy-skills' / 'README.md']:
        for number, line in enumerate(document.read_text(encoding='utf-8').splitlines(), 1):
            assert not stale.search(line), \
                f'{document.relative_to(ROOT)}:{number} carries a release number; VERSION is the only source'

    result = subprocess.run([str(locate_test_binary()), '--version'], capture_output=True, text=True)
    assert result.returncode == 0, f'--version failed: {result.stderr}'
    reported = result.stdout.strip()
    assert reported == f'inspeccy {version}', f'--version printed {reported!r}, VERSION says {version}'

    print(f'version_single_source: PASS ({version}: binary, plugin manifests, docs)')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
