"""Offline verification of actual OBS Matroska recordings; test-only dependencies: NumPy, PyAV.
No capture, playback, system configuration or product DSP runs here.
"""
from pathlib import Path
import sys, argparse, json, hashlib
root=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(root/'.deps/tooling/audio-analysis'))
import av
import numpy as np
parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('directory',type=Path)
parser.add_argument('--partial',action='store_true',help='Inspect finished files without a complete-suite verdict')
parser.add_argument('--matching',action='store_true',help='Validate targeted window-matching/cursor/mixer recordings; not the full audio suite')
parser.add_argument('--sync',action='store_true',help='Measure live zero-to-300ms offset and after capture reconnection, including direct native OBS comparison')
parser.add_argument('--levels',action='store_true',help='Compare simultaneous plugin/native capture on distinct tracks; keep original full-suite failures')
parser.add_argument('--drift', action='store_true', help='Measure one minute of flash offsets on tracks 1 and 6 and compare the two tracks at each flash')
args=parser.parse_args()
if args.drift and any((args.partial, args.levels, args.sync, args.matching)):
    parser.error('--drift is a separate recording analysis')
freqs=(440,880,1511)
def inspect(path):
    with av.open(str(path)) as c:
        streams=list(c.streams.audio); indices=[s.index for s in streams]; chunks={i:[] for i in indices}; first={}; rates={}
        for packet in c.demux(streams):
            for f in packet.decode():
                x=f.to_ndarray(); channels=len(f.layout.channels)
                if f.format.is_planar: x=x.T
                else: x=x.reshape(-1,channels)
                if x.dtype.kind=='i': x=x.astype(np.float32)/32768
                else: x=x.astype(np.float32)
                first.setdefault(packet.stream.index,float(f.pts*f.time_base)); rates[packet.stream.index]=f.sample_rate
                chunks[packet.stream.index].append(x.mean(axis=1))
    tracks=[]
    for index in indices:
        x=np.concatenate(chunks[index]) if chunks[index] else np.zeros(0,np.float32)
        rate=rates.get(index,48000); trim=x[rate//2:len(x)-rate//2]
        count=len(trim)//2048; blocks=trim[:count*2048].reshape(count,2048)
        win=np.hanning(2048); t=np.arange(2048)/rate
        amplitudes={str(hz):float(np.max(np.abs(blocks@(win*np.exp(-2j*np.pi*hz*t))))*2/win.sum()) if count else 0 for hz in freqs}
        # A restart click is broadband, not evidence of a foreign sine. Require
        # a narrow peak 12 dB above both adjacent (100Hz) sidebands. Keep raw
        # maxima too. The separate silent-target/playing-foreign controls prove
        # exclusion without relying on this spectral classification.
        center=1511
        adjacent=[np.abs(blocks@(win*np.exp(-2j*np.pi*hz*t)))*2/win.sum() for hz in (center-100,center,center+100)] if count else [np.zeros(1)]*3
        tonal=float(np.max(np.where(adjacent[1]>4*np.maximum(adjacent[0],adjacent[2]),adjacent[1],0)))
        tracks.append(dict(tonal_foreign_amplitude=tonal,rate=rate,samples=len(x),start=first.get(index),rms=float(np.sqrt(np.mean(trim**2))) if len(trim) else 0,peak=float(np.max(np.abs(trim))) if len(trim) else 0,amplitude=amplitudes))
    return dict(file=path.name,sha256=hashlib.sha256(path.read_bytes()).hexdigest(),tracks=tracks)
def sync(path,track=0):
    audio=[]; audio_start=None; video=[]; times=[]
    with av.open(str(path)) as c:
        a=c.streams.audio[track]; v=c.streams.video[0]
        for packet in c.demux([a,v]):
            for f in packet.decode():
                timestamp=float(f.pts*f.time_base)
                if packet.stream.index==a.index:
                    if audio_start is None: audio_start=timestamp
                    audio.append(f.to_ndarray().reshape(-1,2).astype(np.float32).mean(axis=1)/32768)
                else:
                    rgb=f.to_ndarray(format='rgb24'); white=np.mean(np.all(rgb>235,axis=2))
                    times.append(timestamp); video.append(white)
    x=np.concatenate(audio); block=240; energy=np.sqrt(np.mean(x[:len(x)//block*block].reshape(-1,block)**2,axis=1))
    on=energy>max(float(energy.max())*0.15,0.0001)
    apos=np.flatnonzero(on & ~np.r_[False,on[:-1]])*.005+audio_start
    visible=np.array(video)>0.08
    vpos=np.array(times)[np.flatnonzero(visible & ~np.r_[False,visible[:-1]])]
    pairs=[]
    for t in vpos:
        if t<1 or not len(apos): continue
        nearest=apos[np.argmin(np.abs(apos-t))]; delta=float(nearest-t)
        if -.2<=delta<=.6: pairs.append((float(t),delta*1000))
    values=[d for _,d in pairs]
    half=len(pairs)//2
    return dict(flashes=len(vpos),audio_pulses=len(apos),paired=len(pairs),median_offset_ms=float(np.median(values)) if values else None,
                min_offset_ms=min(values) if values else None,max_offset_ms=max(values) if values else None,
                late_minus_early_median_ms=float(np.median(values[half:])-np.median(values[:half])) if half else None,
                white_fraction_max=max(video) if video else None,pairs=pairs)
files={}
pattern = '16-sync-zero.mkv' if args.drift else '*.mkv'
for p in sorted(args.directory.glob(pattern)):
    try:
        # A running output has no complete Matroska footer and must not be judged.
        if p.stat().st_size<1000: continue
        files[p.stem]=inspect(p)
    except Exception as e:
        if not args.partial: raise
        print('SKIP',p.name,str(e),file=sys.stderr)
checks={}
reference_file=args.directory/'reference-tracks.json'
reference_tracks=json.loads(reference_file.read_text(encoding='utf-8-sig')) if reference_file.exists() else {}
def check(name,ok): checks[name]=bool(ok)
def amp(name,hz,track=0): return files[name]['tracks'][track]['amplitude'][str(hz)]
def silent(name): return all(t['peak']<=2/32768 for t in files[name]['tracks'])
def gain_ok(name,fallback,low=.9,high=1.1):
    # Absolute fixture/device gain can drift across recordings. Compare the
    # same time interval when the test host supplied an isolated native track.
    reference=amp(name,440,5) if reference_tracks.get(name)==6 else fallback
    if reference_tracks.get(name)==6:
        check(name+' simultaneous reference audible',reference>.0005)
        files[name]['simultaneous_plugin_native_ratio']=amp(name,440)/reference if reference else None
    return reference>0 and low<amp(name,440)/reference<high

def measure_sync(name):
    measured=sync(args.directory/(name+'.mkv'))
    measured['offset_basis']='flash'
    measured['effective_offset_ms']=measured['median_offset_ms']
    if reference_tracks.get(name)==6:
        ref=sync(args.directory/(name+'.mkv'),5)
        measured['reference']=ref
        check(name+' simultaneous reference pulses measured',ref['paired']>=8)
        measured['offset_basis']='simultaneous native zero-offset track'
        a,b=measured['median_offset_ms'],ref['median_offset_ms']
        measured['effective_offset_ms']=a-b if a is not None and b is not None else None
    files[name]['sync']=measured
    return measured

if args.drift:
    name = '16-sync-zero'
    check('minute recording exists', name in files)
    complete = name in files and len(files[name]['tracks']) == 6 and reference_tracks.get(name) == 6
    check('simultaneous native reference on track 6', complete)
    if complete:
        measured = measure_sync(name)
        ref_by_flash = dict(measured['reference']['pairs'])
        differences = [delta - ref_by_flash[pts] for pts, delta in measured['pairs'] if pts in ref_by_flash]
        half = len(differences) // 2
        drift = float(np.median(differences[half:]) - np.median(differences[:half])) if half else None
        measured['plugin_minus_native'] = dict(
            common_flashes=len(differences), median_ms=float(np.median(differences)) if differences else None,
            min_ms=min(differences, default=None), max_ms=max(differences, default=None),
            late_minus_early_median_ms=drift)
        check('at least forty common flashes', len(differences) >= 40)
        absolute = measured['late_minus_early_median_ms']
        check('one minute drift stays within one 30fps frame', absolute is not None and abs(absolute) < 34)
        check('one minute plugin-to-native drift stays within one 30fps frame', drift is not None and abs(drift) < 34)
elif not args.partial and args.levels:
    required=['levels-01-baseline','levels-02-minimized','levels-03-other-monitor','levels-04-two-references','levels-05-scene-switch','levels-06-half','levels-07-muted']
    for name in required: check('recording exists: '+name,name in files)
    for name in required:
        if name not in files: continue
        f=files[name]
        check(name+' six separate tracks',len(f['tracks'])==6)
        if len(f['tracks'])!=6: continue
        reference=amp(name,440,5); actual=amp(name,440,0)
        f['simultaneous_plugin_native_ratio']=actual/reference if reference else None
        check(name+' native reference audible',reference>.0005)
        if name.endswith('muted'): check(name+' plugin digitally silent',f['tracks'][0]['peak']<=2/32768)
        else:
            expected=.5 if name.endswith('half') else 1
            check(name+' correct simultaneous gain',reference>0 and expected*.95<actual/reference<expected*1.05)
        check(name+' unused tracks silent',all(t['peak']<=2/32768 for t in f['tracks'][1:5]))
        check(name+' unrelated process excluded',all(f['tracks'][i]['tonal_foreign_amplitude']<reference*.01 for i in [0,5]))
elif not args.partial and args.sync:
    required=['sync-01-zero','sync-02-live300','sync-03-restarted300']
    for name in required: check('recording exists: '+name,name in files)
    if all(n in files for n in required):
        for name in required:
            measure_sync(name)
            check(name+' measured',files[name]['sync']['paired']>=8)
        offsets=[files[n]['sync']['effective_offset_ms'] for n in required]
        measured=all(v is not None for v in offsets)
        check('live zero-to-300ms offset applied',measured and 260<offsets[1]-offsets[0]<340)
        check('300ms offset applied after capture reconnection',measured and 260<offsets[2]-offsets[0]<340)
        extra={'sync-04-live-zero':0,'sync-05-live-minus100':-100,'sync-06-live-plus150':150}
        if any(name in reference_tracks for name in extra):
            for name,expected in extra.items():
                check('recording exists: '+name,name in files)
                if name not in files: continue
                result=measure_sync(name)
                check(name+' measured',result['paired']>=8)
                actual=result['effective_offset_ms']
                check(name+' requested offset applied',actual is not None and offsets[0] is not None and abs(actual-offsets[0]-expected)<40)

elif not args.partial and args.matching:
    required=['match-01-root','match-02-cursor','match-03-renamed','match-04-ambiguous','match-05-switched','match-06-muted','match-07-stale-selection']
    for name in required: check('recording exists: '+name,name in files)
    if all(n in files for n in required):
        check('six recorded tracks',all(len(files[n]['tracks'])==6 for n in required))
        baseline=amp('match-01-root',440)
        check('rule-selected process audible',baseline>0.0005)
        check('cursor toggle preserves undoubled audio',baseline>0 and .90<amp('match-02-cursor',440)/baseline<1.10)
        check('title change keeps bound process',baseline>0 and .90<amp('match-03-renamed',440)/baseline<1.10)
        for name in required[:3]: check(name+' excludes independent instance',files[name]['tracks'][0]['tonal_foreign_amplitude']<baseline*.01)
        check('ambiguous rule exactly silent',silent('match-04-ambiguous'))
        check('explicit rule switch captures new instance',amp('match-05-switched',1511)>baseline*.6 and amp('match-05-switched',440)<baseline*.01)
        check('standard mixer mute exactly silent',silent('match-06-muted'))
        check('stale direct selection cannot revive old audio',silent('match-07-stale-selection'))
        check('other five tracks silent',all(t['peak']<=2/32768 for n in required for t in files[n]['tracks'][1:]))
elif not args.partial:
    required=['01-root-and-unrelated','02-multiple-windows','03-late-child','03b-hidden-child','04-muted','05-half-volume',*[f'06-track-{i}' for i in range(1,7)],'07-minimized','08-other-monitor','09-two-scene-references','10-two-references-muted','11-scene-switch','12-hidden-source','13-reactivated','14-monitor-only','15-monitor-and-output','16-sync-zero','17-sync-plus300','18-switched-instance','19-root-closed','20-deleted']
    for name in required: check('recording exists: '+name,name in files)
    if all(n in files for n in required):
        check('six recorded tracks',all(len(f['tracks'])==6 for f in files.values()))
        baseline=amp('01-root-and-unrelated',440)
        check('target process audible',baseline>0.0005)
        check('distinct-title independent instance excluded',files['01-root-and-unrelated']['tracks'][0]['tonal_foreign_amplitude']<baseline*.01)
        check('no child before creation',amp('01-root-and-unrelated',880)<baseline*.01)
        check('multiple windows do not multiply amplitude',gain_ok('02-multiple-windows',baseline))
        check('new child captured automatically',amp('03-late-child',880)>baseline*.6)
        check('root not doubled when child appears',gain_ok('03-late-child',baseline))
        check('hidden child remains audible',amp('03b-hidden-child',880)>baseline*.6)
        check('standard mixer mute reaches file',silent('04-muted'))
        check('standard mixer half volume',gain_ok('05-half-volume',amp('03-late-child',440),.45,.55))
        for i in range(1,7):
            name=f'06-track-{i}'
            check(f'track {i} contains target',amp(name,440,i-1)>baseline*.8)
            check(f'track {i} excludes other five',all(t['peak']<=2/32768 for j,t in enumerate(files[name]['tracks']) if j!=i-1))
        for name in ['07-minimized','08-other-monitor','09-two-scene-references','11-scene-switch','13-reactivated','15-monitor-and-output']:
            check(name+' retains undoubled audio',gain_ok(name,baseline))
            check(name+' excludes unrelated process',files[name]['tracks'][0]['tonal_foreign_amplitude']<baseline*.01)
        for name in ['10-two-references-muted','12-hidden-source','14-monitor-only','19-root-closed','20-deleted']:
            check(name+' is silent in file',silent(name))
        check('switch to distinct-title instance changes native audio target',amp('18-switched-instance',1511)>baseline*.6 and amp('18-switched-instance',440)<baseline*.01 and amp('18-switched-instance',880)<baseline*.01)
        for name in ['21-unrelated-only','22-unrelated-only-minimized','23-unrelated-only-cross-monitor']:
            check(name+' recorded with active target capture',name in files)
            if name in files: check(name+' exactly silent',silent(name))
        check('unrelated positive control present','24-unrelated-positive-control' in files)
        if '24-unrelated-positive-control' in files: check('negative control tone really playing',amp('24-unrelated-positive-control',1511)>baseline*.6)
        for name in ['16-sync-zero','17-sync-plus300']: measure_sync(name)
        z=files['16-sync-zero']['sync']; d=files['17-sync-plus300']['sync']
        check('synchronized flashes and pulses measured',z['paired']>=40 and d['paired']>=8)
        measured=z['effective_offset_ms'] is not None and d['effective_offset_ms'] is not None
        check('standard sync offset moves recorded audio by 300ms',measured and 260<d['effective_offset_ms']-z['effective_offset_ms']<340)
        check('one minute drift stays within one 30fps frame',z['late_minus_early_median_ms'] is not None and abs(z['late_minus_early_median_ms'])<34)
result=dict(kind='analysis of actual OBS Matroska recordings',suite='drift' if args.drift else 'levels' if args.levels else 'sync' if args.sync else 'matching' if args.matching else 'full',partial=args.partial,passed=sum(checks.values()),failed=[k for k,v in checks.items() if not v],checks=checks,files=files,reference_tracks=reference_tracks,
 limitations='Native audio matching is not immutable PID binding; scope controls use distinct fixture titles. No claim of subjective monitoring-device playback quality, Windows 10 coverage, hour-long drift, GPU reset, or hot-unplug recovery. Positive sync offset intentionally delays audio. Fixture playback-position/flash scheduling and 30fps quantize absolute A/V offset. When reference-tracks.json declares track 6, gain and offset changes use the simultaneous native reference; absolute flash offsets are still retained. Historical files without a reference retain their original cross-file comparisons.')
name='analysis-drift.json' if args.drift else 'analysis-partial.json' if args.partial else 'analysis.json'
(args.directory/name).write_text(json.dumps(result,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
print(json.dumps(dict(files=len(files),checks=len(checks),passed=result['passed'],failed=result['failed']),ensure_ascii=False))
for name,f in files.items():
    if name.startswith(('sync-','levels-')) or name in ['01-root-and-unrelated','03-late-child','04-muted','05-half-volume','09-two-scene-references','16-sync-zero','17-sync-plus300','18-switched-instance']:
        print(name, f['tracks'][0]['amplitude'],f.get('sync',{}).get('median_offset_ms'),f.get('sync',{}).get('effective_offset_ms'))
if result['failed']: raise SystemExit(1)
