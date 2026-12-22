"""Run: python -B tests/mumu_core_test.py --exe <isolated-build>/AutoHub.exe."""
import json
import shutil
import subprocess
from pathlib import Path

from emulator_manager_test import ROOT, artifact, isolated_directory


def run(exe, *args, rc=0):
    result = subprocess.run([exe, *args], cwd=exe.parent, capture_output=True, timeout=30,
                            creationflags=subprocess.CREATE_NO_WINDOW)
    assert result.returncode == rc, (args, result.returncode, result.stdout, result.stderr)
    return result.stdout


def main():
    source = artifact(__doc__)
    for path in (ROOT / 'src').rglob('*'):
        if path.suffix not in ('.cpp', '.hpp'):
            continue
        text = path.read_text(encoding='utf-8-sig').lower()
        for keyword in ('show_window', 'mumumanager.exe', 'mumunxmain.exe', 'mumunxdevice.exe',
                        'find_mumu_manager_path', 'mumu-shell', '--show-mumu', 'mumu-setup-',
                        'draw_mumu_overlay', 'run_setup_action', 'control --vmindex'):
            assert keyword not in text, (keyword, path)
    with isolated_directory() as tmp:
        exe = Path(tmp) / 'AutoHub.exe'
        shutil.copy2(source, exe)
        prefix = ('--cli', 'mumu')
        # Invalid private helper arguments must never enter GUI mode.
        vm_id = 'af3272ca-94c8-449e-9bb2-b10ef891226a'
        run(exe, '--mumu-display', rc=2)
        run(exe, '--mumu-display', 'ginstance12', '0', '1', rc=2)
        # Valid arguments reach the missing parent/event check, rather than usage rejection.
        run(exe, '--mumu-display', 'ginstance12', '0', '1', vm_id, rc=3)
        run(exe, '--mumu-display', 'ginstance12', '0', '1', vm_id.replace('a-9', '-a9'), rc=2)
        for instance, index in [('bad', '0'), ('ginstance12', '256'), ('ginstance12', '-1'),
                                ('ginstance', '0'), ('ginstance1/other', '0')]:
            run(exe, '--mumu-display', instance, index, '1', vm_id, rc=2)
        for invalid in ('', 'missing', '0' * 36, '00000000-0000-0000-0000-000000000000', vm_id[:-1] + 'x'):
            run(exe, '--mumu-display', 'ginstance12', '0', '1', invalid, rc=2)
        run(exe, '--mumu-display', 'ginstance12', '0', '0', vm_id, rc=2)
        status = json.loads(run(exe, *prefix, 'status', '--json', rc=1))
        assert status['mode'] == 'core-only' and not status['installed']
        assert Path(status['root']) == exe.parent / 'AutoHubData' / 'emulators' / 'mumu-core'
        assert Path(status['adb']) == exe.parent / 'AutoHubData' / 'emulators' / 'sdk' / 'platform-tools' / 'adb.exe'
        assert json.loads(run(exe, *prefix, 'list', rc=1))['instances'] == []
        for sub in ('install', 'plan', 'catalog', 'create', 'delete', 'rename', 'shell'):
            run(exe, *prefix, sub, 'shell', rc=2)
        for sub in ('start', 'adb', 'stop'):
            run(exe, *prefix, sub, '0', rc=1)
            run(exe, *prefix, sub, '-1', rc=2)
        run(exe, *prefix, 'start', '0', '--wait', '0', rc=2)
        assert list(Path(tmp).rglob('*.exe')) == [exe]
        assert not Path(status['root']).exists()
        assert json.loads(run(exe, '--cli', 'emulators', 'status', '--json'))['instances'] == []
        image = Path(tmp) / 'emu.png'
        run(exe, '--dump-render', str(image), 'emulators')
        assert image.stat().st_size > 1024
    print('PASS: no vendor UI routes; isolated CLI, AVD and offscreen emulator page')


if __name__ == '__main__':
    main()
