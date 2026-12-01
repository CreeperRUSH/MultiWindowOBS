"""Read-only source/binary audit. Never loads the DLL or executes audio tests."""
from pathlib import Path
import argparse, hashlib, json, re, subprocess
from datetime import datetime
root=Path(__file__).resolve().parents[1]
parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('--dll',type=Path,default=root/'build/windows/Release/app-multiwindow-capture.dll')
parser.add_argument('--output-dir',type=Path,default=root/'validation/runs'/('static-'+datetime.now().strftime('%Y%m%d-%H%M%S-%f')))
parser.add_argument('--objdump',type=Path,default=Path('objdump'))
parser.add_argument('--dumpbin',type=Path,help='MSVC dumpbin alternative; reads this plugin imports only')
args=parser.parse_args()
args.output_dir.mkdir(parents=True,exist_ok=True)
lock=json.loads((root/'dependency-lock.json').read_text(encoding='utf-8-sig'))
upstream=root/'.deps/obs'/('obs-studio-'+lock['obs']['tag']+'-sources')
if not (upstream/'libobs/obs.h').exists():
    raise SystemExit('Pinned OBS sources missing; run tools/prepare-sdk.ps1 first')
def read_upstream(p): return (upstream/p).read_text(encoding='utf-8-sig').replace('\r\n','\n')
def read(p): return (root/p).read_text(encoding='utf-8-sig').replace('\r\n','\n')
plugin=read('src/plugin.cpp')
router=read('src/audio/audio.cpp'); tracker=read('src/windows-tracker.cpp'); cmake=read('CMakeLists.txt')
backend=router # No local audio capture implementation; OBS owns the backend.
checks={}
upstream_gate=read_upstream('plugins/win-wasapi/plugin-main.cpp')
def check(name,condition):
 checks[name]=bool(condition)
 if not condition: raise SystemExit('Static audit failed: '+name)
check('public SDK linkage only', 'find_package(libobs ${AMWC_OBS_TAG} EXACT CONFIG REQUIRED)' in cmake and 'OBS::libobs' in cmake and '/EXPORTS' not in cmake and not (root/'cmake/InstalledLibobs.cmake').exists())
def gate_tuple(code):
 return tuple(int(re.search(r'minimum\.'+field+r'\s*=\s*(\d+)\s*;',code).group(1)) for field in ('major','minor','build','revis'))
check('documented audio gate matches pinned OBS',gate_tuple(upstream_gate)==tuple(lock['windows']['audioMinimum']))
check('generated policy matches canonical audio gate','audio_minimum={'+','.join(map(str,lock['windows']['audioMinimum']))+'}' in read('build/windows/generated/amwc-version.hpp'))
check('audio support and initialization owned by host', 'obs_get_source_output_flags(audio_source_id)' in router and 'win_version_compare' not in router)
check('audio implementation copy removed',not (root/'vendor/obs/process-audio.cpp').exists() and not (root/'vendor/obs/process-audio.patch').exists() and 'process-audio.cpp' not in cmake)
video_adapter=read('src/video-backend.cpp')
policy=read('src/core/compatibility.hpp')
check('runtime capture does not hash DLL contents',not re.search(r'BCrypt|sha256|reviewed_capture_binary|reviewed_winrt_sha256',video_adapter+policy+read('src/amwc-version.hpp.in')) and 'sha256' not in lock['capture'] and 'bcrypt' not in cmake.lower())
check('known incompatible capture rejected before loading',video_adapter.index('if (!incompatibility.empty())')<video_adapter.index('LoadLibraryExW('))
check('version-only differences do not warn or add a host gate','compatible_public_api' not in plugin+video_adapter+policy and 'tested_capture_versions' not in plugin+video_adapter+policy and 'MessageBoxW(' not in plugin)
check('coverage is metadata and only confirmed incompatibilities enter runtime policy',
 lock['obs']['tag'] in lock['capture']['testedObsVersions'] and
 'AMWC_INCOMPATIBLE_VERSIONS' in read('cmake/version.cmake') and 'testedObsVersions' not in read('cmake/version.cmake'))
check('capture module constrained to host directory','GetModuleHandleW(L"obs.dll")' in video_adapter and 'LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS' in video_adapter and '_wcsicmp(module_path(p.module).c_str(),path.c_str())' in video_adapter)
check('complete export set required before capture',video_adapter.count('require(p.')==9 and 'if(!missing.empty()) {' in video_adapter and 'if(!available()) return nullptr;' in video_adapter)
check('no WGC cursor property calls or per-window cursor enable', 'winrt_capture_show_cursor' not in video_adapter and 'c->api->open(c->hwnd,false,c->force_sdr)' in plugin)
check('DWM and cursor hit testing stay off video path', 'DwmGetWindowAttribute(' not in plugin and 'WindowFromPoint(' not in plugin and 'MonitorFromWindow(' not in plugin)
check('private capture signatures come from official declaration','#include <winrt-capture.h>' in video_adapter and 'decltype(&winrt_capture_init_window)' in video_adapter and '<winrt-capture.h>' not in plugin)
sdk_loader=read('src/sdk-function.hpp')
capture_header=read_upstream('libobs-winrt/winrt-capture.h')
capture_functions={
 'winrt_capture_supported','winrt_capture_cursor_toggle_supported','winrt_capture_init_window',
 'winrt_capture_free','winrt_capture_active','winrt_capture_render',
 'winrt_capture_width','winrt_capture_height','winrt_capture_get_color_space',
}
capture_bindings=re.findall(r'AMWC_SDK_FUNCTION\(p\.module,\s*(\w+)\)',video_adapter)
check('all nine capture bindings use official identifiers',len(capture_bindings)==len(capture_functions) and set(capture_bindings)==capture_functions)
check('all capture types exist in reviewed official header',
 hashlib.sha256(capture_header.encode()).hexdigest()==lock['capture']['headerNormalizedSha256'] and
 all(re.search(r'\b'+name+r'\s*\(',capture_header) and 'decltype(&'+name+')' in video_adapter for name in capture_functions))
check('no direct audio activation or private WASAPI ABI',not re.search(r'ActivateAudioInterface|IAudioClient|IAudioCaptureClient|GetProcAddress|LoadLibrary',router))
check('dynamic symbol names cannot differ from SDK type identifiers',
 'sdk_function<decltype(&function)>((module),#function)' in sdk_loader and
 'std::is_function_v<std::remove_pointer_t<Function>>' in sdk_loader)
maintained=[]
for directory in ('src','tests','cmake','tools'):
 maintained.extend(path for path in (root/directory).rglob('*') if path.is_file())
cpp_files=[path for path in maintained if path.suffix in ('.h','.hpp','.c','.cpp')]
check('all dynamic API binding is centralized',
 [path.relative_to(root).as_posix() for path in cpp_files if re.search(r'\bGetProcAddress\s*\(',path.read_text(encoding='utf-8-sig'))]==['src/sdk-function.hpp'])
check('no reconstructed API declarations or import definitions',
 not any(path.suffix=='.def' or path.name in ('obsconfig.h','InstalledLibobs.cmake','activation-params.hpp') for path in maintained) and
 not re.search(r'\b(?:extern|EXPORT)\b[^;{}]*\b(?:winrt_capture_\w+|ActivateAudioInterfaceAsync)\s*\(',video_adapter+backend))
build_scripts=cmake+read('tools/prepare-sdk.ps1')+read('tools/package.ps1')+''.join(read(str(path.relative_to(root))) for path in (root/'cmake').glob('*.cmake'))
check('build never reconstructs imports from DLL exports',not re.search(r'/EXPORTS|--output-def|\bdlltool\b|\bInstalledLibobs\b',build_scripts,re.IGNORECASE))
check('shared OBS dispatcher not owned by plugin','winrt_capture_thread_start(' not in plugin+video_adapter and 'winrt_capture_thread_stop(' not in plugin+video_adapter)
check('build SDK still pinned independently of runtime versions','static_assert(LIBOBS_API_VER==sdk_version' in plugin and 'host>>24' not in policy)
check('private OBS structures not included',not re.search(r'#include.*obs-internal|#include.*win-wasapi',plugin+router+backend+video_adapter))
upstream_audio=read_upstream('plugins/win-wasapi/win-wasapi.cpp')
check('native source contract exists in reviewed OBS',all(s in upstream_audio for s in ['"wasapi_process_output_capture"','"priority"','OPT_WINDOW']))
check('native priorities come from official SDK enum','#include <util/windows/window-helpers.h>' in router and all(s in router for s in ['WINDOW_PRIORITY_TITLE','WINDOW_PRIORITY_CLASS','WINDOW_PRIORITY_EXE']))
check('standard AV source, no composite/audio conflict','info.output_flags=OBS_SOURCE_VIDEO|OBS_SOURCE_AUDIO|OBS_SOURCE_CUSTOM_DRAW|OBS_SOURCE_DO_NOT_DUPLICATE|OBS_SOURCE_SRGB;' in plugin and 'info.audio_render=' not in plugin)
check('OBS child activation enumeration','p->audio->scene_source(),param' in plugin and 'obs_source_add_active_child' in router)
check('public SDK audio forwarding replaces mutable native routing', all(s in router for s in ['obs_source_add_audio_capture_callback','obs_source_remove_audio_capture_callback','obs_source_output_audio(destination,&audio)']) and 'proc_handler_call' not in router and 'obs_source_update(candidate' not in router)
check('single converted packet forwarded unchanged', 'audio.timestamp=packet->timestamp' in router and 'audio.frames=packet->frames' in router and 'audio.data[i]=packet->data[i]' in router and 'AUDIO_FORMAT_FLOAT_PLANAR' in router and not re.search(r'GetBuffer|ReleaseBuffer|memcpy|audio_resampler|std::vector<float>',router))
check('only built-in process capture source', '"wasapi_process_output_capture"' in read('src/audio/audio.hpp') and 'obs_source_create_private(audio_source_id' in router and not re.search(r'wasapi_output_capture|wasapi_input_capture',router))
check('no invented PID or HWND audio settings',not re.search(r'obs_data_set_\w+\([^\n]*"(?:pid|hwnd)"',router))
check('revocable root window lifetime','self->live_audio->valid=false' in tracker and 'published->audio_lease->valid=false' in tracker)
check('audio tree explicitly authorized','audio_scope' in plugin and '!controls.include_tree' in router)
check('single audio tree independent of window/display count','if(child) return;' in router and not re.search(r'HMONITOR|MonitorFromWindow|DwmGetWindowAttribute|IsIconic',router))
check('creation retries bounded, backend retry owned by OBS','creation_failures>=5' in router and 'GetTickCount64()+3000' in router and 'CreateThread' not in router)
check('source contract checked before connecting',router.index('if(!fields)')<router.index('obs_source_add_audio_capture_callback'))
check('audio enabled with explicit tree confirmation', 'obs_data_set_default_bool(s,"audio_enabled",true)' in plugin and 'obs_data_set_default_int(s,"audio_scope",0)' in plugin)
check('parent audio controls remain owned by OBS',not re.search(r'obs_source_set_(?:muted|volume|audio_mixers|sync_offset|monitoring_type)\s*\(',plugin) and not re.search(r'info\.load\s*=',plugin))
check('capture tests require explicit invocation','add_test(NAME audio-integration' not in cmake and 'add_test(NAME rules COMMAND amwc-rules-tests --audio-rules)' in cmake)
check('no product resampler/encoder/desktop fallback',not re.search(r'waveOut|audio_resampler_create|obs_reset_audio|obs_reset_video|obs_encoder_create|BitBlt|CreateProcess|ShellExecute',plugin+router+backend))
check('bounded SDK runtime item, no independent capture backend','GraphicsCaptureItem runtime_item{nullptr}' in video_adapter and 'if(runtime_item) return true;' in video_adapter and 'CreateForWindow(' in video_adapter and not re.search(r'CreateCaptureSession|StartCapture|Direct3D11CaptureFramePool|CreateThread|std::thread',video_adapter))
check('SDK item released before module ownership',video_adapter.index('runtime_item=nullptr;')<video_adapter.index('if(module) FreeLibrary(module);'))
check('no global RPC/COM cleanup workaround',not re.search(r'RpcMgmt|CoFreeUnusedLibraries|capture_thread_stop',video_adapter))
check('child cannot form a duplicate audio route','obs_source_set_audio_mixers(candidate,0);' in router and 'obs_source_set_muted(candidate,true)' in router and 'obs_source_set_audio_active(candidate,false)' in router)
check('no custom audio mix forwarding',not re.search(r'obs_source_get_audio_mix|memcpy|audio_render',router))
check('native mixer visibility', 'obs_source_set_audio_active(parent,true);' in router and 'obs_source_set_audio_active(parent,false);' in router)
check('old callback drains off video thread before replacement', all(s in router for s in ['forwarding->gate.close()','OBS_TASK_DESTROY','retiring->detached.load()','retiring->gate.idle()','obs_weak_source_get_source(self.parent)']))
check('window selection avoids global enumeration on video update', 'enumerate_windows()' not in plugin[plugin.index('void update('):plugin.index('void save(')])
check('tracker uses bounded batches and immutable published snapshots', all(s in tracker for s in ['self->destroyed.size()<4096','self->changed.size()<4096','n<128','GetTickCount64()-pump_start<4','snapshot_shared()','published.swap(ready)']))
check('capture dimensions status reads graphics-thread cache', 'c->backend_width' in plugin[plugin.index('void child_status('):plugin.index('void child_geometry(')] and 'c->api->width(' not in plugin[plugin.index('void child_status('):plugin.index('void child_geometry(')])
check('output enumeration callback takes references only', 'obs_output_get_ref' in plugin and 'obs_output_get_total_bytes' not in plugin[plugin.index('obs_enum_outputs('):plugin.index('},&context);')])
check('audio signal callouts are outside settings lock', 'lock.unlock();\n    if(identity_changed) p->audio->clear();' in plugin and 'auto snap=p->tracker.snapshot_shared();\n    { MeasuredCall audio_timing' in plugin)
check('property path read cannot wait on diagnostic drain control lock', 'last_path() const { std::lock_guard lock(snapshot_mutex)' in plugin)
check('video layout creates sources outside scene atomic lock', 'layout_batch(&batch,p->scene)' in plugin and 'obs_scene_atomic_update(p->scene,layout_batch' not in plugin)
check('audio creation and properties deferred outside reconciliation',
 'OBS_TASK_DESTROY,AudioCreation::run' in router and
 all(s not in router[router.index('void AudioRouter::reconcile'):router.index('std::string AudioRouter::status')] for s in ['obs_source_create_private','obs_source_properties(','obs_get_source_properties(']) and
 all(s in router for s in ['pending->done.load(std::memory_order_acquire)','pending->cancelled=true','self.connected.load()','CoInitializeEx','CoUninitialize']))
check('detailed log formatting outside video tick', '[amwc-video]' not in plugin[plugin.index('void tick('):plugin.index('struct Presentation')] and 'self->last_logged' in plugin)
check('audio contract query cannot mutate an active native instance',
 'obs_get_source_properties(audio_source_id)' in router and not re.search(r'\bobs_source_properties\s*\(candidate',router) and
 router.index('obs_get_source_properties(audio_source_id)')<router.index('obs_source_create_private(audio_source_id'))
check('product leaves all OBS encoder and output settings to host',
 not re.search(r'\b(?:obs_reset_video|obs_reset_audio|obs_set_video_levels|obs_video_encoder_create|obs_output_start|obs_output_set_video_encoder)\s*\(', plugin+video_adapter+router))
check('HDR capture and targets use official SDK capabilities',
 'force_sdr?TRUE:FALSE' in video_adapter and 'GS_RGBA16F' in plugin and
 all(name in plugin for name in ['child.video_get_color_space=child_color_space','info.video_get_color_space=parent_color_space','gs_texrender_begin_with_color_space','gs_get_format_from_space']))

dll=args.dll
objdump=args.objdump
command=[str(args.dumpbin),'/imports',str(dll)] if args.dumpbin else [str(objdump),'-p',str(dll)]
imports=subprocess.check_output(command,text=True,errors='replace')
check('product has no modal message box import', not re.search(r'\bMessageBox(?:Ex|Indirect)?[AW]\b', imports))
check('standard OBS source/mixer imports',all(x in imports for x in ['obs_source_create_private','obs_source_set_audio_active','proc_handler_call','obs_source_set_muted','obs_source_set_audio_mixers']))
check('product uses host default monitoring without deprecated imports', 'obs_source_set_monitoring_type' not in imports and 'obs_source_get_monitoring_type' not in imports)
check('public callback audio imports and no custom activation', all(s in imports for s in ['obs_source_output_audio','obs_source_add_audio_capture_callback','obs_source_remove_audio_capture_callback']) and 'ActivateAudioInterfaceAsync' not in imports)
check('no private OBS mixing imports','obs_source_audio_render' not in imports and 'scene_audio_render' not in imports)
check('optional SDK APIs did not become mandatory DLL imports',not re.search(r'\b(?:libobs-winrt\.dll|ActivateAudioInterfaceAsync)\b',imports,re.IGNORECASE))
result={'kind':'static source and PE import checks; not runtime tests','checks':checks,
 'dynamic_api_declarations':{'OBS libobs-winrt/winrt-capture.h':sorted(capture_bindings)},
 'audio_source_contract':{'id':'wasapi_process_output_capture','settings':['window','priority'],'procedures':[],'publicSdkAudio':['obs_source_add_audio_capture_callback','obs_source_remove_audio_capture_callback','obs_source_output_audio'],'stability':'window/priority remain a built-in source settings contract; forwarding uses public libobs SDK'},
 'passed':len(checks),'dll_sha256':hashlib.sha256(dll.read_bytes()).hexdigest(),
 'runtime_audio_tests':'Not performed by this static audit; see separate recording analysis','plugin_load_by_this_static_audit':'NOT EXECUTED; see separate video validation record',
 'limitations':'Text invariants and import inspection cannot prove audio delivery, thread races, quality, mute, monitoring or track routing.'}
(args.output_dir/'static-audit.json').write_text(json.dumps(result,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
(args.output_dir/'dll-imports.txt').write_text(imports,encoding='utf-8')
print(json.dumps({'static_checks':len(checks),'dll_sha256':result['dll_sha256'],'audio_runtime':'not executed'},ensure_ascii=False))
