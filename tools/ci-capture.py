"""Manual lab acceptance using real OBS capture and optional local recordings."""
from pathlib import Path
import argparse
import ctypes
import csv
from ctypes import wintypes
import hashlib
import json
import os
import shutil
import subprocess
import sys
import uuid

from obs_test_runtime import select_runtime

ROOT = Path(__file__).resolve().parents[1]


def preflight(runtime, version):
    if sys.platform != 'win32' or sys.getwindowsversion().build < 22000:
        raise RuntimeError('This lab workflow requires Windows 11 x64')
    if ctypes.sizeof(ctypes.c_void_p) != 8:
        raise RuntimeError('Use x64 Python on the lab machine')
    user = ctypes.WinDLL('user32', use_last_error=True)
    user.OpenInputDesktop.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    user.OpenInputDesktop.restype = wintypes.HANDLE
    user.GetUserObjectInformationW.argtypes = [wintypes.HANDLE, ctypes.c_int, wintypes.LPVOID, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD)]
    user.CloseDesktop.argtypes = [wintypes.HANDLE]
    desktop = user.OpenInputDesktop(0, False, 1)  # DESKTOP_READOBJECTS
    if not desktop:
        raise RuntimeError('No accessible input desktop; run the agent in the signed-in desktop, not as a service')
    try:
        name, needed = ctypes.create_unicode_buffer(256), wintypes.DWORD()
        if not user.GetUserObjectInformationW(desktop, 2, name, ctypes.sizeof(name), ctypes.byref(needed)) or name.value != 'Default':
            raise RuntimeError('The lab desktop is locked or unavailable')
    finally:
        user.CloseDesktop(desktop)
    monitors = user.GetSystemMetrics(80)  # SM_CMONITORS
    if monitors < 2:
        raise RuntimeError('Full cross-monitor acceptance requires two active displays; not reported as a pass on one display')
    for relative in ('bin/64bit/obs.dll','bin/64bit/obs64.exe','bin/64bit/libobs-winrt.dll',
                     'core/win-wasapi/win-wasapi.dll', 'core/obs-ffmpeg/obs-ffmpeg.dll',
                     'core/win-capture/win-capture.dll', 'core/obs-x264/obs-x264.dll', 'data/libobs'):
        if not (runtime / relative).exists():
            raise RuntimeError('Incomplete isolated OBS input: ' + relative)
    shell = shutil.which('pwsh')
    if not shell:
        raise RuntimeError('PowerShell 7 is required by the manual lab workflow')
    script = ("$ErrorActionPreference='Stop'; [ordered]@{"
              "obs=@(Get-Process obs64 -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Id);"
              "gpu=@(Get-CimInstance Win32_VideoController | Select-Object Name,DriverVersion)} | ConvertTo-Json -Depth 5")
    info = json.loads(subprocess.check_output([shell,'-NoProfile','-Command',script],
                    encoding='utf-8',timeout=30,creationflags=subprocess.CREATE_NO_WINDOW))
    if info['obs']:
        raise RuntimeError('Close other OBS processes before starting the dedicated lab test')
    return dict(windows=str(sys.getwindowsversion()),displays=monitors,obs=version,gpu=info['gpu'])


def acquire_lab():
    kernel = ctypes.WinDLL('kernel32',use_last_error=True)
    kernel.CreateMutexW.argtypes = [wintypes.LPVOID,wintypes.BOOL,wintypes.LPCWSTR]
    kernel.CreateMutexW.restype = wintypes.HANDLE
    kernel.CloseHandle.argtypes = [wintypes.HANDLE]
    handle = kernel.CreateMutexW(None,False,'Local\\AMWC.ManualCaptureLab')
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    if ctypes.get_last_error() == 183:
        kernel.CloseHandle(handle)
        raise RuntimeError('Another AMWC lab run is active in this desktop session')
    return kernel,handle


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--runtime', type=Path, help='Existing latest stable OBS directory; defaults to the official ZIP')
    parser.add_argument('--output-dir',type=Path)
    parser.add_argument('--seconds',type=int,default=180)
    parser.add_argument('--cycles',type=int,default=5)
    parser.add_argument('--audio',action='store_true',help='Play fixture tones and analyze actual multi-track recordings')
    parser.add_argument('--preflight-only',action='store_true')
    args = parser.parse_args()
    if not 30 <= args.seconds <= 600 or not 1 <= args.cycles <= 30:
        parser.error('seconds must be 30..600 and cycles 1..30')
    supplied = args.runtime or os.environ.get('AMWC_TEST_OBS_ROOT') or None
    runtime, version = select_runtime(supplied, require_latest=True)
    host = preflight(runtime, version)
    if args.preflight_only:
        print(json.dumps(host,ensure_ascii=False)); return
    if not args.output_dir:
        parser.error('--output-dir is required for a capture run')
    output = args.output_dir.resolve()
    output.mkdir(parents=True,exist_ok=False)
    kernel,guard = acquire_lab()
    report = dict(status='failed',environment=host,audioRequested=args.audio,commands=[],
                  productSha256=hashlib.sha256((ROOT/'build/windows/Release/app-multiwindow-capture.dll').read_bytes()).hexdigest(),
                  build=json.loads((ROOT/'build/windows/generated/build-info.json').read_text(encoding='utf-8')),
                  limitations='Real libobs capture/recording hosts, not OBS frontend UI acceptance. No network streaming, hour-long soak, device loss or HDR-display acceptance claim.')
    failures = []
    def run(label,command,timeout):
        with (output/(label+'.txt')).open('w',encoding='utf-8') as log:
            try:
                completed = subprocess.run([str(x) for x in command],cwd=ROOT,stdout=log,stderr=subprocess.STDOUT,
                    timeout=timeout,creationflags=subprocess.CREATE_NO_WINDOW)
                item = dict(label=label,exitCode=completed.returncode)
            except (subprocess.TimeoutExpired,OSError) as error:
                item = dict(label=label,exitCode=None,error=str(error))
        report['commands'].append(item)
        if item['exitCode'] != 0:
            failures.append(label)
        print(label + ': ' + ('passed' if item['exitCode']==0 else 'FAILED'),flush=True)
        return item['exitCode'] == 0
    try:
        # Tests may place their own encoder/muxer host beside OBS binaries.
        # Always use a new workspace copy; never modify the supplied installation.
        isolated = ROOT/'build/ci-runtime'/uuid.uuid4().hex
        isolated.mkdir(parents=True)
        for name in ('bin', 'data', 'core'):
            shutil.copytree(runtime/name,isolated/name)
        report['isolatedRuntime'] = str(isolated)
        for mode in ('wgc','forced'):
            run('pixels-'+mode,[sys.executable,ROOT/'tools/validate-window-compatibility.py','--runtime',isolated,
                '--mode',mode,'--cycles',args.cycles,'--output-dir',output/('pixels-'+mode)],900)
        timing_ok = run('video-timing',[sys.executable,ROOT/'tools/validate-video-performance.py','--runtime',isolated,
            '--seconds',args.seconds,'--host-name','obs64.exe','--diagnostics','--dump-on-stall',
            '--output-dir',output/'video-timing'],args.seconds+210)
        if timing_ok:
            detailed = []
            for file in (output/'video-timing/module-config').rglob('*.csv'):
                with file.open(newline='',encoding='utf-8') as stream:
                    detailed.extend(csv.DictReader(stream))
            report['realWgcDrawObserved'] = any(float(row['wgc_draw_calls']) > 0 and
                int(row['ready']) > int(row['compatible']) for row in detailed)
            if not report['realWgcDrawObserved']:
                failures.append('real-wgc-not-observed')
            # Pixels, not just encoded packets, must exercise the second screen.
        for mode in ('wgc','forced'):
            log = output/('pixels-'+mode)/(mode+'.txt')
            if not log.exists() or 'PASS cross-monitor exclusion and return' not in log.read_text(encoding='utf-8',errors='replace'):
                failures.append('cross-monitor-'+mode+'-not-observed')
        if args.audio:
            for mode in ('full','scope'):
                run('audio-'+mode,[shutil.which('pwsh'),'-NoProfile','-ExecutionPolicy','Bypass','-File',
                    ROOT/'tools/validate-audio.ps1','-RuntimeDirectory',isolated,
                    '-EvidenceDirectory',output/'audio','-Mode',mode],660)
            run('audio-analysis',[sys.executable,ROOT/'tools/analyze-audio.py',output/'audio'],240)
        report['status'] = 'failed' if failures else 'passed'
    except Exception as error:
        report['error'] = str(error)
        failures.append('setup-or-orchestration')
    finally:
        report['failed'] = failures
        (output/'acceptance.json').write_text(json.dumps(report,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
        kernel.CloseHandle(guard)
    if failures:
        raise SystemExit(1)


if __name__ == '__main__':
    main()
