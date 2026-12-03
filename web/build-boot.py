"""Build a diagnostic boot probe. This is not the browser product target."""
import concurrent.futures
import os
from pathlib import Path
import shutil
import subprocess
root = Path(__file__).resolve().parent.parent
optimization = os.environ.get('BLACK_WEB_OPT', '2')
if optimization not in {'0', '1', '2', '3'}:
    raise SystemExit('BLACK_WEB_OPT must be 0, 1, 2 or 3; fast-math is not enabled.')
opt_flag = '-O' + optimization
simd = os.environ.get('BLACK_WEB_SIMD', '0')
if simd not in {'0', '1'}:
    raise SystemExit('BLACK_WEB_SIMD must be 0 or 1.')
simd_flags = ['-msimd128'] if simd == '1' else []
target = os.environ.get('BLACK_WEB_TARGET', 'legacy')
if target not in {'legacy', 'wasm64'}:
    raise SystemExit('BLACK_WEB_TARGET must be legacy or wasm64.')
raw_vertices = os.environ.get('BLACK_WEB_RAW_VERTICES', '1' if target == 'wasm64' else '0')
if raw_vertices not in {'0', '1'} or (target == 'legacy' and raw_vertices == '1'):
    raise SystemExit('Raw vertices require the wasm64 WebGPU target; BLACK_WEB_RAW_VERTICES must be 0 or 1.')
target_flags = ['-DBLACK_WASM_TARGET=1', '-I' + str(root / 'src/web')] if target == 'wasm64' else []
exceptions = os.environ.get('BLACK_WEB_EXCEPTIONS', 'wasm' if target == 'wasm64' else 'js')
if exceptions not in {'js', 'wasm'}:
    raise SystemExit('BLACK_WEB_EXCEPTIONS must be js or wasm; compile and link every archive with the same mode.')
exception_flag = '-fwasm-exceptions' if exceptions == 'wasm' else '-fexceptions'
profile = os.environ.get('BLACK_WEB_PROFILE', '0')
if profile not in {'0', '1'}:
    raise SystemExit('BLACK_WEB_PROFILE must be 0 or 1.')
profile_flags = ['-DBLACK_WEB_PROFILE=1'] if profile == '1' else []
memory_profile = os.environ.get('BLACK_WEB_MEMORY_PROFILE', '0')
if memory_profile not in {'0', '1'}:
    raise SystemExit('BLACK_WEB_MEMORY_PROFILE must be 0 or 1.')
if memory_profile == '1': profile_flags.append('-DBLACK_WEB_MEMORY_PROFILE=1')
symbols = os.environ.get('BLACK_WEB_SYMBOLS', '0')
if symbols not in {'0', '1'}:
    raise SystemExit('BLACK_WEB_SYMBOLS must be 0 or 1.')
symbol_flags = ['--profiling-funcs', '--emit-symbol-map'] if symbols == '1' else []
native_flags = []
native_exports = ['_black_get_audio_ring', '_black_web_resize', '_black_web_render_quality', '_black_native_gpu_init', '_black_native_gpu_draws', '_black_native_gpu_presents', '_black_native_gpu_fail', '_black_web_vblank_count', '_black_web_frame_shown', '_black_web_mouse', '_black_web_reset_mouse', '_black_web_keyboard_active', '_black_web_input_mode'] if target == 'wasm64' else []
boot_dir = root / os.environ.get('BLACK_WEB_BOOT_OUT', 'out/web64-boot')
generated = root / os.environ.get('BLACK_WEB_RECOMP_SOURCE', 'out/web-boot/generated')
archive = root / os.environ.get('BLACK_WEB_RECOMP_ARCHIVE', 'out/web64-boot/recomp/libblack-recomp.a')
out = boot_dir / 'host'
out.mkdir(parents=True, exist_ok=True)
compiler = shutil.which(os.environ.get('EMXX', 'em++'))
if not compiler:
    raise SystemExit('Activate Emscripten or set EMXX.')
if target == 'wasm64':
    import importlib.util
    spec = importlib.util.spec_from_file_location('prepare_emdawn', root / 'web/prepare-emdawn.py')
    port = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(port)
    native_flags = ['--use-port=' + str(port.prepare(compiler, root)), '-DBLACK_WASM_WEBGPU_NATIVE=1']
units = [root / 'sdk/runtime/cpu/dispatch.cpp']
units += list((root / 'sdk/runtime/xdk').glob('*.cpp'))
units += [root / 'sdk/runtime/gpu/texture.cpp', root / 'sdk/runtime/gpu/vertex.cpp', root / 'sdk/runtime/gpu/shaders.cpp']
units += [root / 'tests/web_boot_probe_host.cpp', root / 'src/web/webgpu.cpp', root / 'src/web/draw.cpp', root / 'src/web/disc_bridge.cpp', root / 'src/web/settings.cpp', root / 'src/web/film_input.cpp', root / 'src/web/timing.cpp', root / 'src/web/mouse_input.cpp', root / 'src/game/engine/language.cpp', root / 'src/game/engine/prompts.cpp', root / 'src/web/prompts_web.cpp', root / 'src/common/translations.cpp']

if target == 'wasm64':
    units.remove(root / 'src/web/webgpu.cpp')
    units += [root / 'src/web/native_gpu.cpp', root / 'src/web/native_backend.cpp']

multiplayer = os.environ.get('BLACK_WEB_MULTIPLAYER', '0')
if multiplayer not in {'0','1'}: raise SystemExit('BLACK_WEB_MULTIPLAYER must be 0 or 1')
mp_includes=[]
if multiplayer=='1':
    if target!='wasm64': raise SystemExit('Multiplayer requires native Wasm64 target')
    native_flags += ['-DBLACK_WEB_MULTIPLAYER=1','-DBLACK_DEV_HOOKS=0']
    deps=root/'out/web-tools/native-deps'
    for directory in [deps/'imgui-src',deps/'tomlplusplus-src/include']:
        if not directory.exists(): raise SystemExit(f'Missing native headers: {directory}; run python3 web/prepare-native-deps.py')
        mp_includes += ['-I'+str(directory)]
    for directory in [root/'src/game/engine',root/'src/game/legacy/campaign',*list((root/'src/game/mp').glob('*'))]:
        if directory.is_dir():mp_includes += ['-I'+str(directory)]
    units += list((root/'src/game/mp').rglob('*.cpp')) + list((root/'src/game/legacy/campaign').glob('*.cpp'))
    units += list((root/'src/game/seamless').glob('*.cpp'))  # the campaign co-op (black-seamless-coop)
    # the co-op's peers must run the same image: the sha1 of the xbe recompiled here (as CMake writes it natively)
    import hashlib
    image=root/os.environ.get('BLACK_WEB_XBE','out/web-private/default.xbe')
    if not image.exists(): raise SystemExit(f'Missing {image}: the co-op needs the recompiled xbe to name it')
    image_unit=boot_dir/'image_sha1.cpp'; boot_dir.mkdir(parents=True,exist_ok=True)
    image_unit.write_text('extern const char kImageSha1[] = "%s";\n' % hashlib.sha1(image.read_bytes()).hexdigest())
    units += [image_unit]
    units += [root/'src/game/engine/hud.cpp']
    units += [root/'src/net'/name for name in ['network.cpp','coop_protocol.cpp','coop_session.cpp','coop_replication_wire.cpp']]
    units += [root/'src/net/tdm/discovery.cpp',root/'src/web/network_transport.cpp',root/'src/web/browser_multiplayer.cpp',root/'src/web/native_ui.cpp',root/'src/common/menu.cpp',root/'src/web/browser_bindings.cpp',root/'src/sound/mixer.cpp']
    units += [deps/'imgui-src'/name for name in ['imgui.cpp','imgui_draw.cpp','imgui_tables.cpp','imgui_widgets.cpp']]
    native_exports += ['_black_web_ui_language','_black_web_server_info','_black_web_binding','_black_web_options','_black_web_music_options','_black_web_ui_image','_black_web_mp_preferences','_black_web_ui_event','_black_web_ui_text','_black_web_host_actions','_black_web_network_configure','_black_web_net_receive','_black_web_mp_join','_black_web_mp_leave','_black_web_mp_tick','_black_web_mp_status','_black_web_mp_loadout','_black_web_mp_chat','_black_web_mp_chat_open','_black_web_mp_chat_close','_black_web_mp_panel','_black_web_mp_armory','_black_web_mp_rematch','_black_web_coop_receive','_black_web_coop_event']

def compile_unit(unit):
    obj = out / (unit.stem + '.o')
    with (out / (unit.stem + '.log')).open('w') as log:
        result = subprocess.run([compiler, '-sMEMORY64=1', '-std=c++20', opt_flag, *simd_flags, *target_flags, *native_flags, *profile_flags, exception_flag, '-pthread',
            '-DBLACK_WEB_MEMORY=1', '-DBLACK_WEB_GAME_RENDERER=1', '-DXBE_RAW_VERTICES=' + raw_vertices, '-DXBE_RENDER_THREAD=0', '-I' + str(root / 'sdk/runtime'),
            '-I' + str(root / 'src/web'), '-I' + str(root / 'src'), '-I' + str(generated),
            *mp_includes, '-c', str(unit), '-o', str(obj)], stdout=log, stderr=subprocess.STDOUT)
    if result.returncode:
        raise RuntimeError(f'{unit.name}: see {out / (unit.stem + ".log")}')
    return obj

if len({u.stem for u in units})!=len(units): raise SystemExit('Duplicate host object names; use unique module names.')
workers = int(os.environ.get('BLACK_BUILD_WORKERS', str(min(8, os.cpu_count() or 4))))
with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
    objects = list(pool.map(compile_unit, units))
with (boot_dir / 'link.log').open('w') as log:
    result = subprocess.run([compiler, '-sMEMORY64=1', opt_flag, *simd_flags, *target_flags, *native_flags, *symbol_flags, exception_flag, '-pthread', *map(str, objects),
        '-Wl,--whole-archive', str(root / os.environ.get('BLACK_WEB_KERNEL_ARCHIVE', 'out/web64-kernel/libblack-kernel.a')), '-Wl,--no-whole-archive',
        str(archive), '-Wl,--error-limit=0',
        '-lworkerfs.js', '-lnodefs.js', '-sINITIAL_MEMORY=536870912', '-sFORCE_FILESYSTEM=1', '-sALLOW_MEMORY_GROWTH=1', '-sMAXIMUM_MEMORY=8589934592',
        '-sSTACK_SIZE=16777216', '-sDEFAULT_PTHREAD_STACK_SIZE=16777216', '-sPTHREAD_POOL_SIZE=8',
        '-sMODULARIZE=1', '-sEXPORT_ES6=1', '-sENVIRONMENT=web,worker,node',
        '-sEXPORTED_FUNCTIONS=' + __import__('json').dumps(['_black_boot','_black_set_pad','_black_update_pad','_malloc','_free','_black_disc_open','_black_disc_error'] + native_exports),
        '-sSIGNATURE_CONVERSIONS=' + __import__('json').dumps(['black_boot:_p_','black_disc_open:_p','black_disc_error:p','black_get_audio_ring:p'] + (['black_web_ui_image:_pp__','black_web_mp_preferences:_pp','black_web_server_info:__pp____','black_web_ui_text:_p','black_web_net_receive:_p_','black_web_mp_join:_ppp','black_web_mp_status:p','black_web_mp_chat:_p_','black_web_coop_receive:_p_','black_web_coop_event:___p'] if multiplayer=='1' else [])),
        '-sEXPORTED_RUNTIME_METHODS=["FS","WORKERFS","NODEFS","ccall","HEAPU8","UTF8ToString","wasmMemory"]',
        '-o', str(boot_dir / 'black-boot-probe.mjs')], stdout=log, stderr=subprocess.STDOUT)
if result.returncode:
    raise SystemExit(f'Boot link failed. See {boot_dir / "link.log"}; no undefined imports suppressed.')
if multiplayer=='1':
    import json
    marks=boot_dir/'assets/mark'
    marks.mkdir(parents=True,exist_ok=True)
    manifest=[]
    for image in sorted((root/'assets/mark').iterdir()):
        if not image.is_file() or image.suffix.lower() not in {'.png','.tga'}:continue
        shutil.copy2(image,marks/image.name)
        manifest.append({'name':image.stem.lower(),'url':'assets/mark/'+image.name})
    (marks/'index.json').write_text(json.dumps(manifest))
print('Diagnostic boot probe linked. This is not a playable browser build.')
