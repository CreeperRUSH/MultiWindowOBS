"""Measure capture/render/QSV scheduling in an isolated OBS host; never streams."""
from pathlib import Path
import argparse
import csv
import hashlib
import json
import os
import statistics
import shutil
import subprocess
import sys
import time

from obs_test_runtime import select_runtime

ROOT = Path(__file__).resolve().parents[1]

def run_host(command, env, output, seconds, capture_stalls, report):
    """Watch only the child we create; never discover or dump a user's OBS."""
    with (output/'host.txt').open('w', encoding='utf-8') as log:
        process = subprocess.Popen(command, env=env, stdout=log, stderr=subprocess.STDOUT,
                                   creationflags=subprocess.CREATE_NO_WINDOW)
        report['hostPid'] = process.pid
        deadline = time.monotonic()+seconds+120
        attempted = False
        def capture(reason):
            nonlocal attempted
            attempted = True
            report['dumpCapture'] = {'reason': reason, 'hostPid': process.pid,
                                     'note': 'Dumping may pause threads; subsequent timing is perturbed.'}
            # Popen retains the process handle throughout, so its PID
            # cannot be recycled into an unrelated process here.
            with (output/'dump.txt').open('w', encoding='utf-8') as dump_log:
                try:
                    result = subprocess.run([str(ROOT/'build/windows/Release/amwc-hang-dump.exe'),
                                             str(process.pid), str(output/'thread-dumps')],
                                            stdout=dump_log, stderr=subprocess.STDOUT,
                                            timeout=30, creationflags=subprocess.CREATE_NO_WINDOW)
                    report['dumpCapture']['exitCode'] = result.returncode
                except (OSError, subprocess.TimeoutExpired) as error:
                    report['dumpCapture']['error'] = str(error)
        try:
            while process.poll() is None:
                if time.monotonic() >= deadline:
                    if capture_stalls and not attempted:
                        capture('test deadline exceeded before normal completion')
                    raise subprocess.TimeoutExpired(command, seconds+120)
                if capture_stalls and not attempted:
                    reason = None
                    if (output/'failure.txt').exists():
                        reason = 'host assertion: '+(output/'failure.txt').read_text(encoding='utf-8').strip()
                    samples = output/'samples.csv'
                    if not reason and samples.exists():
                        # Ignore an incomplete trailing row during an append.
                        lines = samples.read_text(encoding='utf-8').splitlines()
                        rows = list(csv.DictReader(lines))
                        rows = [r for r in rows if r.get('stall_finished') in ('0', '1')]
                        if rows and float(rows[-1]['encoded_packets']) == 0:
                            reason = 'zero packets in the latest one-second sample'
                        elif rows and time.time()-samples.stat().st_mtime > 3:
                            reason = 'sampling thread has not published for three seconds'
                    if reason:
                        capture(reason)
                time.sleep(0.1)
            return process.returncode
        finally:
            if process.poll() is None:
                process.kill()  # Only this runner's isolated host, on timeout/error.
                process.wait(timeout=10)
            report['dumpAttempted'] = attempted

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output-dir', required=True, type=Path)
    parser.add_argument('--fps', type=int, choices=range(1,241), default=None, help='Local test host FPS; never changes user OBS settings')
    parser.add_argument('--config', type=Path, default=ROOT/'tests/performance-defaults.json', help='Local test video and arbitrary OBS encoder settings JSON; no user OBS setting is modified')
    parser.add_argument('--seconds', type=int, default=120)
    parser.add_argument('--host-name', choices=['amwc-video-performance.exe','obs64.exe'], default='obs64.exe', help='Default matches the production OBS process name; alternate name is an explicit driver-profile control')
    parser.add_argument('--stall', choices=['none','target','graphics','output-query','diagnostic-log'], default='none', help='Local fixture UI stall or isolated OBS graphics stall negative control')
    parser.add_argument('--dump-on-stall', action='store_true', help='Explicitly capture two local thread dumps from this test host on failure/stall; timing after capture is not a benchmark')
    parser.add_argument('--diagnostics', action='store_true', help='Explicitly start the plugin detailed diagnostic session')
    parser.add_argument('--diagnostic-interval', type=int, choices=range(1,61), default=5, metavar='1..60', help='Detailed CSV sample interval in seconds')
    parser.add_argument('--fixture-profile', choices=['stress', 'static-multi', 'static-single'], default='stress', help='Dynamic window churn, fixed initial windows, or one fixed window for a same-window-count native reference')
    parser.add_argument('--mode', choices=['auto', 'compatibility', 'native-wgc'], default='auto')
    parser.add_argument('--plugin', type=Path, default=ROOT/'build/windows/Release/app-multiwindow-capture.dll')
    parser.add_argument('--runtime', type=Path, help='Explicit comparison host; default: latest official stable')
    args = parser.parse_args()
    if sys.platform != 'win32' or not 10 <= args.seconds <= 14400 or (args.stall != 'none' and args.seconds < 25):
        parser.error('Requires Windows and 10..14400 seconds; injected stalls require at least 25 seconds')
    if args.dump_on_stall and not (ROOT/'build/windows/Release/amwc-hang-dump.exe').is_file():
        parser.error('--dump-on-stall requires the amwc-hang-dump build target')
    output = args.output_dir.resolve(); output.mkdir(parents=True, exist_ok=False)
    build = ROOT/'build/windows/Release'; runtime, version = select_runtime(args.runtime); plugin = args.plugin.resolve()
    configuration = json.loads(args.config.read_text(encoding='utf-8-sig'))
    configuration['fixture_profile'] = args.fixture_profile
    if args.fps: configuration['video'].update(fps_num=args.fps, fps_den=1)
    (output/'requested-config.json').write_text(json.dumps(configuration, indent=2), encoding='utf-8')
    env = os.environ.copy(); env['PATH'] = str(runtime/'bin/64bit')+os.pathsep+env.get('PATH', '')
    if (build/'obs.dll').exists() or (build/'libobs-winrt.dll').exists():
        raise RuntimeError('Unexpected runtime DLL next to test executable')
    # OBS QSV locates its hardware probe beside the host executable.
    # Copy both test host and the unchanged official helper into this run only.
    host = output/'host'; host.mkdir()
    shutil.copy2(build/'amwc-video-performance.exe', host/args.host_name)
    shutil.copy2(runtime/'bin/64bit/obs-qsv-test.exe', host/'obs-qsv-test.exe')
    flags = subprocess.CREATE_NO_WINDOW
    fixture_exe = build/'amwc-window-fixture.exe'
    report = {'obsVersion': version, 'runtime': str(runtime), 'mode': args.mode, 'stall': args.stall, 'dumpOnStall': args.dump_on_stall, 'fixtureProfile': args.fixture_profile, 'diagnostics': args.diagnostics, 'diagnosticIntervalSeconds': args.diagnostic_interval, 'hostName': args.host_name, 'seconds': args.seconds, 'fps': configuration['video']['fps_num']/configuration['video']['fps_den'], 'configuration': configuration, 'hostWindows': str(sys.getwindowsversion()),
              'hostSha256': hashlib.sha256((host/args.host_name).read_bytes()).hexdigest(),
              'pluginSha256': None if args.mode == 'native-wgc' else hashlib.sha256(plugin.read_bytes()).hexdigest(),
              'note': 'Native reference captures ONE main window; plugin captures the eligible application windows. static-single verifies one eligible fixture window for both, but composition paths differ. Encoded packet throughput is not network bitrate.',
              'status': 'failed'}
    fixture_flag = '--ui-stress' if args.fixture_profile == 'stress' else '--stability'
    fixture = subprocess.Popen([str(fixture_exe), fixture_flag, '--no-audio', '--duration-seconds', str(args.seconds+100)], env=env, creationflags=flags)
    try:
        time.sleep(2)
        if fixture.poll() is not None: raise RuntimeError('Fixture did not start')
        command = [host/args.host_name, runtime,
                   'native-wgc' if args.mode == 'native-wgc' else plugin,
                   fixture.pid, args.seconds, args.mode, output/'samples.csv', args.stall, int(args.diagnostics), args.diagnostic_interval, args.fps or 0, (output/'requested-config.json'), 20 if args.dump_on_stall else 0]
        report['command'] = [str(x) for x in command]
        exit_code = run_host(report['command'], env, output, args.seconds, args.dump_on_stall, report)
        report['exitCode'] = exit_code
        if (output/'effective-config.json').exists(): report['effectiveConfiguration'] = json.loads((output/'effective-config.json').read_text(encoding='utf-8-sig'))
        if exit_code: raise RuntimeError('Performance host failed: '+str(output/'host.txt'))
        with (output/'samples.csv').open(newline='', encoding='utf-8') as f:
            rows = [{k: float(v) for k,v in row.items()} for row in csv.DictReader(f)]
        if len(rows) != args.seconds: raise RuntimeError('Incomplete sample window')
        for key in ['encoded_packets','encoded_kbps','max_packet_gap_ms','obs_frame_ms','handles','private_mb','scene_reorders','scene_transforms']:
            values = [row[key] for row in rows]
            report[key] = {'min': min(values), 'mean': statistics.mean(values), 'max': max(values), 'first': values[0], 'last': values[-1]}
        report['stallCompleted'] = bool(rows[-1]['stall_finished']) if args.stall != 'none' else None
        report['renderLagged'] = rows[-1]['render_lagged']; report['totalFrames'] = rows[-1]['total_frames']
        report['encoderSkipped'] = rows[-1]['encoder_skipped']
        diagnostic_files = list((output/'module-config').rglob('*.csv'))
        report['diagnosticFiles'] = [str(p.relative_to(output)) for p in diagnostic_files]
        if args.diagnostics and args.mode != 'native-wgc':
            if not 1 <= len(diagnostic_files) <= 4: raise RuntimeError('Expected one to four explicitly requested diagnostic CSV parts')
            detail = []
            for part in diagnostic_files:
                if part.stat().st_size > 1024*1024: raise RuntimeError('Unbounded diagnostic CSV part')
                with part.open(newline='', encoding='utf-8') as f:
                    detail.extend(csv.DictReader(f))
            if len(detail)<2 or any(None in row for row in detail): raise RuntimeError('Invalid or incomplete diagnostic CSV')
            if not any(int(row['renders']) > 0 and int(row['ready']) > 0 and float(row['wgc_tick_calls']) + float(row['compatibility_tick_calls']) > 0 for row in detail):
                raise RuntimeError('Diagnostic render/ready-capture samples missing')
            if not any(row['output0_type'] == 'amwc_test_counter' and int(row['output0_bytes']) > 0 for row in detail):
                raise RuntimeError('Diagnostic output counters missing')
            report['diagnosticConfigVerified'] = False
            if 'fps_num' in detail[0]:
                configured = [row for row in detail if int(row.get('fps_num', '0')) > 0]
                if not configured or any(any(int(row[key]) != configuration['video'][key] for key in ('fps_num','fps_den','base_width','base_height','output_width','output_height'))
                                         or int(row['graphics_tid']) == 0 for row in configured):
                    raise RuntimeError('Diagnostic video configuration does not match actual OBS host settings')
                report['diagnosticConfigVerified'] = True
            report['diagnosticRows'] = len(detail)
            report['diagnosticBytes'] = sum(p.stat().st_size for p in diagnostic_files)
        elif diagnostic_files:
            raise RuntimeError('Routine mode unexpectedly created diagnostic files')
        report['status'] = 'passed'
        print(json.dumps(report, ensure_ascii=False, indent=2), flush=True)
    except Exception as error:
        report['failureReason'] = str(error)
        raise
    finally:
        if fixture.poll() is None:
            subprocess.run([str(fixture_exe), '--stop', str(fixture.pid)], env=env, timeout=10, creationflags=flags, check=True)
            fixture.wait(timeout=10)
        (output/'summary.json').write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding='utf-8')

if __name__ == '__main__':
    main()
