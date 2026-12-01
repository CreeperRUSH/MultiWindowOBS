"""Explicit Windows video validation; test DLLs live only in a new evidence folder."""
from pathlib import Path
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time

from obs_test_runtime import select_runtime

ROOT = Path(__file__).resolve().parents[1]

def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--output-dir', required=True, type=Path)
    parser.add_argument('--mode', choices=['all', 'contract', 'api', 'forced', 'automatic', 'wgc', 'lifecycle', 'synthetic', 'geometry-delay', 'recovery-burst', 'layout-idle', 'render-handoff'], default='all')
    parser.add_argument('--cycles', type=int, default=20)
    parser.add_argument('--failure-dumps', action='store_true', help='On synthetic assertion failure, collect two local dumps of the test process only')
    parser.add_argument('--cursor-gate', action='store_true', help='Pause up to 120 seconds immediately before cursor pixels; create <mode>/cursor-continue after the cursor-ready marker')
    parser.add_argument('--runtime', type=Path, help='Explicit cross-version comparison; default: latest official stable')
    args = parser.parse_args()
    if sys.platform != 'win32' or not 0 <= args.cycles <= 1000:
        parser.error('Requires Windows and 0..1000 cycles')
    output = args.output_dir.resolve()
    output.mkdir(parents=True, exist_ok=False)
    runtime, version = select_runtime(args.runtime)
    binary = runtime / 'bin/64bit'
    build = ROOT / 'build/windows/Release'
    plugin = build / 'app-multiwindow-capture.dll'
    for name in ['obs.dll', 'libobs-winrt.dll']:
        if (build / name).exists():
            raise RuntimeError('Unexpected DLL next to tests overrides runtime: ' + name)
    report = {'pluginSha256': sha(plugin), 'build': json.loads((ROOT / 'build/windows/generated/build-info.json').read_text()),
              'hostWindows': str(sys.getwindowsversion()), 'runtime': str(runtime), 'obsVersion': version,
              'obsSha256': sha(binary / 'obs.dll'), 'captureSha256': sha(binary / 'libobs-winrt.dll'), 'mode': args.mode, 'commands': [], 'status': 'failed'}
    env = os.environ.copy()
    env['PATH'] = str(binary) + os.pathsep + env.get('PATH', '')
    if args.failure_dumps: env['AMWC_TEST_FAILURE_DUMPS'] = str(output)
    flags = subprocess.CREATE_NO_WINDOW
    fixture = build / 'amwc-window-fixture.exe'

    def run(label, command, process_env, timeout=600):
        with (output / (label + '.txt')).open('w', encoding='utf-8') as log:
            p = subprocess.run([str(x) for x in command], env=process_env, stdout=log, stderr=subprocess.STDOUT,
                               timeout=timeout, creationflags=flags)
        report['commands'].append({'label': label, 'command': [str(x) for x in command], 'exitCode': p.returncode})
        if p.returncode:
            raise RuntimeError(label + ' failed: see ' + str(output / (label + '.txt')))
        return (output / (label + '.txt')).read_text(encoding='utf-8', errors='replace')

    try:
        modes = ['contract', 'api', 'forced', 'automatic', 'wgc', 'lifecycle', 'synthetic'] if args.mode == 'all' else [args.mode]
        for mode in modes:
            if mode == 'contract':
                # Negative cases use a separate directory, never the host install.
                # Same-name ABI changes cannot be simulated safely by wrong casts.
                for case in ('ready', 'missing', 'missing-export'):
                    host = runtime
                    selected_env = env.copy()
                    if case != 'ready':
                        host = output / case
                        dest = host / 'bin/64bit'
                        dest.mkdir(parents=True)
                        shutil.copy2(binary / 'obs.dll', dest / 'obs.dll')
                        if case == 'missing-export':
                            stub = ROOT / 'build/windows/missing-api-stub/Release/libobs-winrt.dll'
                            shutil.copy2(stub, dest / 'libobs-winrt.dll')
                            report['missingApiStubSha256'] = sha(stub)
                        selected_env['PATH'] = str(dest) + os.pathsep + env['PATH']
                    text = run('contract-' + case, [build / 'amwc-compatibility-probe.exe', host, plugin, case], selected_env, timeout=45)
                    warnings = [line for line in text.splitlines() if line.startswith(('warning: [amwc]', 'error: [amwc]'))]
                    if case == 'ready' and warnings:
                        raise RuntimeError('Unexpected plugin warning during compatible startup: ' + warnings[0])
                    if case != 'ready' and not any(('组件缺失' if case == 'missing' else 'winrt_capture_width') in line for line in warnings):
                        raise RuntimeError('Missing diagnostic for ' + case)
                    if any(message in text for message in ('is unverified', '未经验证', '尚未经过', '兼容性提示')):
                        raise RuntimeError('Version-only warning in ' + case)
                print('PASS contract: loading, settings, deletion, missing module/API; no version-only warnings', flush=True)
                continue
            if mode in ('synthetic', 'geometry-delay', 'recovery-burst', 'layout-idle', 'render-handoff'):
                test_plugin = ROOT / 'build/windows/lifecycle-stub/Release/amwc-lifecycle-test-plugin.dll'
                report['syntheticPluginSha256'] = sha(test_plugin)
                command = [build / 'amwc-capture-lifecycle-tests.exe', runtime, test_plugin]
                if mode != 'synthetic':
                    command.append('--' + mode + '-only')
                run(mode, command, env, timeout=210)
                if mode == 'synthetic':
                    for scenario, timeout in [('recovery-burst', 60), ('layout-idle', 30), ('render-handoff', 30)]:
                        run(scenario, [*command, '--' + scenario + '-only'], env, timeout=timeout)
                    for scenario in ['storm', 'metadata-storm', 'unrelated-storm', 'idle-visible', 'idle-unconfigured',
                                     'idle-unmatched', 'idle-offdisplay-cursor', 'idle-hidden-cursor', 'revoke']:
                        run('tracker-' + scenario, [build / 'amwc-tracker-lifecycle.exe', scenario], env, timeout=30)
                print('PASS ' + mode, flush=True)
                continue
            selected_runtime, selected_env = runtime, env.copy()
            if mode in ('automatic', 'lifecycle'):
                selected_runtime = output / (mode + '-runtime')
                dest = selected_runtime / 'bin/64bit'
                dest.mkdir(parents=True)
                for name in ['obs.dll', 'libobs-d3d11.dll']:
                    shutil.copy2(binary / name, dest / name)
                shutil.copy2(binary / 'libobs-winrt.dll', dest / 'amwc_winrt_real.dll')
                stub = ROOT / 'build/windows/failure-stub/Release/libobs-winrt.dll'
                shutil.copy2(stub, dest / 'libobs-winrt.dll')
                shutil.copytree(runtime / 'data/libobs', selected_runtime / 'data/libobs')
                selected_env['PATH'] = str(dest) + os.pathsep + env['PATH']
                report['failureStubSha256'] = sha(stub)
                if mode == 'lifecycle': selected_env['AMWC_TEST_WGC_FORWARD'] = '1'
            processes = [subprocess.Popen([str(fixture), '--stability', '--no-audio'], env=env, creationflags=flags) for _ in range(2)]
            try:
                time.sleep(2)
                if any(p.poll() is not None for p in processes):
                    raise RuntimeError('Fixture exited during setup')
                if mode == 'api':
                    text = run(mode, [build / 'amwc-compatibility-capture-tests.exe', selected_runtime, processes[0].pid], selected_env)
                else:
                    evidence = output / mode
                    command = [build / 'amwc-video-integration.exe', selected_runtime, plugin, processes[0].pid,
                               args.cycles, evidence, processes[1].pid]
                    if args.cursor_gate: command.append('--cursor-gate')
                    if mode == 'forced': command.append('--compatibility')
                    if mode == 'automatic': command.append('--expect-compatibility')
                    text = run(mode, command, selected_env)
                    if mode == 'automatic' and ('injected WGC initialization failure' not in text or 'forced=0' not in text):
                        raise RuntimeError('Automatic fallback was not exercised')
                if mode == 'lifecycle' and ('CLOSE_CONTEXT_VIOLATION' in text or 'CLOSE_CONTEXT_OK' not in text or 'CURSOR_PROPERTY_UNEXPECTED' in text or 'CURSOR_ENABLED_UNEXPECTED' in text or 'CURSOR_DISABLED_OK' not in text):
                    raise RuntimeError('WGC shutdown graphics-lock contract failed')
                if 'called while not in a graphics context' in text or "Could not load function" in text:
                    raise RuntimeError(mode + ': unexpected graphics/API error in test log')
                print('PASS ' + mode, flush=True)
            finally:
                for p in processes:
                    if p.poll() is None:
                        subprocess.run([str(fixture), '--stop', str(p.pid)], env=env, timeout=10, creationflags=flags, check=True)
                        p.wait(timeout=10)
        report['status'] = 'passed'
    finally:
        (output / 'summary.json').write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding='utf-8')

if __name__ == '__main__':
    main()
