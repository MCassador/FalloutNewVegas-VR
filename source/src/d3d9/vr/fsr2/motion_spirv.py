"""Recompiles only vr_fsr2_motion.comp and replaces g_vrFsr2MotionSpirv in vr_fsr2_shaders.h (run in fnvvr-build)."""
import re, subprocess, sys

here = sys.argv[1]
source = sys.argv[2] if len(sys.argv) > 2 else 'vr_fsr2_motion.comp'
array = sys.argv[3] if len(sys.argv) > 3 else 'g_vrFsr2MotionSpirv'
defines = sys.argv[4:]
spv = '/tmp/m.spv'
r = subprocess.run(['glslangValidator', '-V', '--target-env', 'vulkan1.1', '-Os'] + ['-D' + d for d in defines] + ['-o', spv, here + '/' + source],
                   capture_output=True, text=True)
if r.returncode != 0:
    sys.exit('failed:\n' + r.stdout + r.stderr)
blob = open(spv, 'rb').read()
words = [int.from_bytes(blob[i:i + 4], 'little') for i in range(0, len(blob), 4)]
body = ['static const uint32_t %s[] = {' % array]
for i in range(0, len(words), 12):
    body.append('  ' + ', '.join('0x%08x' % w for w in words[i:i + 12]) + ',')
body.append('};')
path = here + '/vr_fsr2_shaders.h'
text = open(path).read()
new, n = re.subn(r'static const uint32_t ' + array + r'\[\] = \{.*?\n\};', lambda m: '\n'.join(body), text, flags=re.S)
if n != 1:
    new = text.rstrip('\n') + '\n\n' + '\n'.join(body) + '\n'   # a new array: added at the end

open(path, 'w').write(new)
print('ok', len(words), 'words')
