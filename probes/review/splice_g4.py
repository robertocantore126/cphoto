# Writes obj/review/probe_g4_full.c: probe_g4.c with the blend helpers of plat_gpu_win32.c's
# HLSL_COMPOSE (color_burn .. blend_rgb3) spliced in for @@HELPERS@@, so the spike blends exactly
# like the GPU compositor it would replace.
import os, sys
root = sys.argv[1]
src = open(os.path.join(root, 'src', 'plat_gpu_win32.c'), encoding='utf-8').read().split('\n')
start = next(i for i, l in enumerate(src) if l.startswith('"float color_burn'))
end = next(i for i, l in enumerate(src) if l.startswith('"[numthreads(64, 1, 1)]'))
helpers = '\n'.join(src[start:end])
probe = open(os.path.join(root, 'probes', 'review', 'probe_g4.c'), encoding='utf-8').read()
os.makedirs(os.path.join(root, 'obj', 'review'), exist_ok=True)
out = os.path.join(root, 'obj', 'review', 'probe_g4_full.c')
with open(out, 'w', encoding='utf-8', newline='') as f:
    f.write(probe.replace('@@HELPERS@@', helpers))
print(out, end - start, 'helper lines')
