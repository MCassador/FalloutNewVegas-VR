#!/bin/sh
# 01/12: MODWVR 1.2's frame generator, compiled from his HLSL with glslang's HLSL front end (run in the fnvvr-build container)
set -e
cd "$(dirname "$0")"
S="--hlsl-iomap --shift-cbuffer-binding 0 --shift-texture-binding 10 --shift-UAV-binding 20 --shift-sampler-binding 30"
glslang -D -V -S comp -e main --source-entrypoint csKey  $S --vn fg_cskey  -o fg_cskey.h  fg_key.hlsl
glslang -D -V -S comp -e main --source-entrypoint csDisp $S --vn fg_csdisp -o fg_csdisp.h fg_key.hlsl
glslang -D -V -S comp -e main --source-entrypoint csGen  $S --vn fg_csgen  -o fg_csgen.h  fg_gen.hlsl
glslang -D -V -S comp -e main --source-entrypoint csBlit $S --vn fg_csblit -o fg_csblit.h fg_blit.hlsl
glslang -D -V -S comp -e main --source-entrypoint csDepth $S --vn fg_csdepth -o fg_csdepth.h fg_depth.hlsl
glslang -D -V -S comp -e main --source-entrypoint csDepth -DMULTISAMPLED $S --vn fg_csdepthms -o fg_csdepthms.h fg_depth.hlsl
glslang -D -V -S comp -e main --source-entrypoint csDepth -DHALF $S --vn fg_csdepthhalf -o fg_csdepthhalf.h fg_depth.hlsl
glslang -D -V -S comp -e main --source-entrypoint csDepth -DHALF -DMULTISAMPLED $S --vn fg_csdepthhalfms -o fg_csdepthhalfms.h fg_depth.hlsl
# 08/12 (hostasync0812): the fill thread's compose of the external upscaler's output with the overlay set (FNVVR, not MODWVR's)
glslang -D -V -S comp -e main --source-entrypoint csCompose $S --vn fg_cshostcompose -o fg_cshostcompose.h fg_hostcompose.hlsl
# 08/12 (fgmarks0812): the object-motion picture reduced for csKey's velIn (FNVVR, not MODWVR's text)
glslang -D -V -S comp -e main --source-entrypoint csVel $S --vn fg_csvel -o fg_csvel.h fg_vel.hlsl
# 08/12 (fullgrid0812, d3d9.vrFrameGenFullGrid): the object-motion picture at the drawn size (csKey at MODWVR's grid: no 2x2 reduce)
glslang -D -V -S comp -e main --source-entrypoint csVel -DFULL $S --vn fg_csvelfull -o fg_csvelfull.h fg_vel.hlsl
# 10/12 (npcfg1012, d3d9.vrObjectMotionFsr1): the same two with the game's MSAA depth (FSR 1 + MSAA)
glslang -D -V -S comp -e main --source-entrypoint csVel -DMULTISAMPLED $S --vn fg_csvelms -o fg_csvelms.h fg_vel.hlsl
glslang -D -V -S comp -e main --source-entrypoint csVel -DFULL -DMULTISAMPLED $S --vn fg_csvelfullms -o fg_csvelfullms.h fg_vel.hlsl
