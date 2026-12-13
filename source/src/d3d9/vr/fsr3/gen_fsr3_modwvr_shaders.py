"""FNVVR 11/12 (fsr31shaders-1112, d3d9.vrFsr31NativeShadersModwvr): the FSR 3.1 upscaler's passes as MODWVR runs them, taken from
his MODWVR.dll (only READ as data, never loaded): AMD's own SPIR-V of the FidelityFX SDK FSR 3.1.4 (MIT, LICENSE-FidelityFX-SDK.md),
compiled by AMD from the SDK's GLSL with glslang, linked statically into his DLL with the SDK's permutation tables.

  python -I gen_fsr3_modwvr_shaders.py <MODWVR.dll> <this folder>

Writes vr_fsr3_shaders_modwvr.h: the blobs our host can ask for in the native way (context flags: LDR, motion vectors at the render
size and not jittered, depth not inverted), Lanczos LUT or not, sharpened accumulation or not, 16-bit maths or not, each with the
bindings of AMD's reflection tables (compact: t, u, b in one row; static samplers at 1000 + index, AMD's backend shift).

How his DLL picks a blob (decomp C:\\src\\modwvr-decomp, MODWVR 31625212d1d9): fsr3UpscalerGetPermutationBlobByIndex = 0x10949280
(switch over the pass, bit 6 = FORCE_WAVE64, bit 7 = ALLOW_FP16), one function per pass (0x10945e60 accumulate ... ) that turns the
permutation options into the pass's key (each pass orders its key bits its own way), reads the key's index in the pass's indirection
table (64 uint32) and returns that entry of the permutation table (37 uint32: size, data, then cb/srv/uav/srvbuf/uavbuf/smp/rtas as
count, names, bindings, counts, spaces). Wave64 tables hold the very same blobs (same SHA) as the wave32 ones."""
import hashlib, os, struct, sys

dll_path, here = sys.argv[1], sys.argv[2]
d = open(dll_path, 'rb').read()
dll_sha = hashlib.sha256(d).hexdigest()[:12]
if dll_sha != '31625212d1d9':
    sys.exit('MODWVR.dll %s: the tables below are for 31625212d1d9' % dll_sha)

pe = struct.unpack_from('<I', d, 0x3c)[0]
nsec = struct.unpack_from('<H', d, pe + 6)[0]
opt = struct.unpack_from('<H', d, pe + 20)[0]
base = struct.unpack_from('<I', d, pe + 24 + 28)[0]
secs = []
off = pe + 24 + opt
for _ in range(nsec):
    vsize, va, rsize, raw = struct.unpack_from('<IIII', d, off + 8)
    secs.append((va, vsize, raw, rsize))
    off += 40

def fo(v):
    r = v - base
    for va, vs, raw, rs in secs:
        if va <= r < va + rs:
            return raw + r - va
    raise ValueError('VA %x not in the file' % v)

def u32(v, i=0):
    return struct.unpack_from('<I', d, fo(v) + 4 * i)[0]

def cstr(v):
    f = fo(v)
    return d[f:d.index(b'\0', f)].decode()

# key of each pass from the permutation options (MODWVR 0x10945e60 ... 0x10948ec0)
def key_acc(p):  return p & 0x3f
def key_o(p):    return (p >> 3 & 3) | (p & 7) << 2 | (p & 0x20)
def key_prep(p): return (p >> 2 & 7) | (p & 3) << 3 | (p & 0x20)

# pass: key, indirection tables (A = wave32 32-bit, C = wave32 16-bit; passes without C have no 16-bit permutations)
PASSES = [
    ('FFX_FSR3UPSCALER_PASS_PREPARE_INPUTS',         key_prep, 0x10ea3ec0, None),
    ('FFX_FSR3UPSCALER_PASS_LUMA_PYRAMID',           key_o,    0x10e91840, None),
    ('FFX_FSR3UPSCALER_PASS_SHADING_CHANGE_PYRAMID', key_o,    0x10ec5958, None),
    ('FFX_FSR3UPSCALER_PASS_SHADING_CHANGE',         key_o,    0x10ea54c0, 0x110676e0),
    ('FFX_FSR3UPSCALER_PASS_PREPARE_REACTIVITY',     key_o,    0x10e94fe8, 0x11057688),
    ('FFX_FSR3UPSCALER_PASS_LUMA_INSTABILITY',       key_o,    0x10ec7808, None),
    ('FFX_FSR3UPSCALER_PASS_ACCUMULATE',             key_acc,  0x10e86260, 0x110509c8),
    ('FFX_FSR3UPSCALER_PASS_ACCUMULATE_SHARPEN',     key_acc,  0x10e86260, 0x110509c8),
    ('FFX_FSR3UPSCALER_PASS_RCAS',                   key_o,    0x10eaa0b8, None),
    ('FFX_FSR3UPSCALER_PASS_DEBUG_VIEW',             key_o,    0x10eca388, None),
    ('FFX_FSR3UPSCALER_PASS_GENERATE_REACTIVE',      key_o,    0x10de8760, 0x10fae208),
]
LOW_RES_MV, LUT, SHARPEN = 0x04, 0x01, 0x20

blobs = {}      # sha -> dict
picks = []
for pass_id, keyf, ind_a, ind_c in PASSES:
    for lut in (0, 1):
        flags = LOW_RES_MV | (LUT if lut else 0) | (SHARPEN if pass_id.endswith('ACCUMULATE_SHARPEN') else 0)
        for fp16 in (0, 1):
            table, ind = ('C', ind_c) if (fp16 and ind_c) else ('A', ind_a)
            key = keyf(flags)
            index = u32(ind, key)
            entry = ind + 0x100 + index * 0x94
            w = [u32(entry, k) for k in range(37)]
            data = d[fo(w[1]):fo(w[1]) + w[0]]
            if struct.unpack_from('<I', data, 0)[0] != 0x07230203:
                sys.exit('%s: no SPIR-V at %x' % (pass_id, w[1]))
            sha = hashlib.sha256(data).hexdigest()
            kinds = {}
            for k, name in enumerate(('cbv', 'srv', 'uav', 'srvbuf', 'uavbuf', 'smp', 'rtas')):
                n = w[2 + 5 * k]
                kinds[name] = [(cstr(u32(w[3 + 5 * k], j)), u32(w[4 + 5 * k], j), u32(w[5 + 5 * k], j), u32(w[6 + 5 * k], j)) for j in range(n)]
            if kinds['srvbuf'] or kinds['uavbuf'] or kinds['rtas']:
                sys.exit('%s: buffers / acceleration structures are not handled' % pass_id)
            if sha not in blobs:
                blobs[sha] = dict(data=data, kinds=kinds, va=w[1], n=len(blobs))
            picks.append((pass_id, fp16, flags, blobs[sha]['n'], table, key, index, w[1], sha[:12]))

set_hash = hashlib.sha256(b''.join(b['data'] for b in sorted(blobs.values(), key=lambda b: b['n']))).hexdigest()[:12]

L = ['// Generated by gen_fsr3_modwvr_shaders.py from MODWVR.dll %s (only read as data): AMD FidelityFX SDK FSR 3.1.4 SPIR-V (MIT,' % dll_sha,
     '// see LICENSE-FidelityFX-SDK.md), the permutations MODWVR\'s native FSR runs; do not edit',
     '#pragma once', '#include <stdint.h>', '',
     'static const char g_vrFsr3MwSetHash[] = "%s";   // SHA-256 (12) of the %d blobs in order' % (set_hash, len(blobs)),
     'static const char g_vrFsr3MwDllHash[] = "%s";' % dll_sha, '']

def arr(name, values, ctype):
    if not values:
        return 'static const %s %s[1] = { 0 };' % (ctype, name)
    return 'static const %s %s[] = { %s };' % (ctype, name, ', '.join(values))

for b in sorted(blobs.values(), key=lambda b: b['n']):
    t = 'mw%d' % b['n']
    for k in ('cbv', 'srv', 'uav', 'smp'):
        items = b['kinds'][k]
        L.append(arr('g_%s_%s_names' % (t, k), ['"%s"' % x[0] for x in items], 'char*'))
        L.append(arr('g_%s_%s_bindings' % (t, k), [str(x[1]) for x in items], 'uint32_t'))
        L.append(arr('g_%s_%s_counts' % (t, k), [str(x[2]) for x in items], 'uint32_t'))
        L.append(arr('g_%s_%s_spaces' % (t, k), [str(x[3]) for x in items], 'uint32_t'))
    words = [int.from_bytes(b['data'][i:i + 4], 'little') for i in range(0, len(b['data']), 4)]
    L.append('static const uint32_t g_%s_spirv[] = {   // MODWVR VA 0x%08x' % (t, b['va']))
    for i in range(0, len(words), 12):
        L.append('  ' + ', '.join('0x%08x' % x for x in words[i:i + 12]) + ',')
    L.append('};')
    L.append('')

L.append('struct VrFsr3MwBlob { const uint32_t* spirv; uint32_t size; const char* sha; uint32_t cbv, srv, uav, smp;')
L.append('  const char* const* cbvNames; const uint32_t* cbvBindings; const uint32_t* cbvCounts; const uint32_t* cbvSpaces;')
L.append('  const char* const* srvNames; const uint32_t* srvBindings; const uint32_t* srvCounts; const uint32_t* srvSpaces;')
L.append('  const char* const* uavNames; const uint32_t* uavBindings; const uint32_t* uavCounts; const uint32_t* uavSpaces; };')
L.append('static const VrFsr3MwBlob g_vrFsr3MwBlobs[] = {')
for sha, b in sorted(blobs.items(), key=lambda x: x[1]['n']):
    t = 'mw%d' % b['n']
    c = [len(b['kinds'][k]) for k in ('cbv', 'srv', 'uav', 'smp')]
    L.append(('  { g_{t}_spirv, sizeof(g_{t}_spirv), "%s", %d, %d, %d, %d, g_{t}_cbv_names, g_{t}_cbv_bindings, g_{t}_cbv_counts, g_{t}_cbv_spaces, '
              'g_{t}_srv_names, g_{t}_srv_bindings, g_{t}_srv_counts, g_{t}_srv_spaces, g_{t}_uav_names, g_{t}_uav_bindings, '
              'g_{t}_uav_counts, g_{t}_uav_spaces },') .replace('{t}', t) % (sha[:12], c[0], c[1], c[2], c[3]))
L.append('};')
L.append('')
L.append('// pass, 16-bit asked (ALLOW_FP16), permutation options & 0x3f, blob, his table (A wave32 32-bit, C wave32 16-bit), key, index')
L.append('struct VrFsr3MwPick { int pass; uint32_t fp16; uint32_t flags; uint32_t blob; char table; uint32_t key; uint32_t index; };')
L.append('static const VrFsr3MwPick g_vrFsr3MwPicks[] = {')
for p in picks:
    L.append("  { %s, %d, 0x%02x, %d, '%s', %d, %d },   // MODWVR VA 0x%08x sha %s" % p)
L.append('};')
open(os.path.join(here, 'vr_fsr3_shaders_modwvr.h'), 'w', newline='\r\n').write('\n'.join(L) + '\n')
print('blobs', len(blobs), 'picks', len(picks), 'set', set_hash)
for p in picks:
    print('  %-46s fp16=%d flags=0x%02x blob=%2d table=%s key=%2d index=%2d va=%08x sha=%s' % p)
