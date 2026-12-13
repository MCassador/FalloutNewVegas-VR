/*
 * fnvvr_upscaler_ipc.h - the shared-memory protocol between a 32-bit game-side client
 * (FNVVR's d3d9.dll, or the stage-0 self-test) and the 64-bit upscaler host.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 the FNVVR authors. Written from scratch; no third-party code.
 *
 * This header is MIT so that both the GPL-3 d3d9.dll and the separately licensed host
 * can include it. It contains no NVIDIA or AMD material.
 *
 * Layout rules: every field has a fixed size and the same offset in 32- and 64-bit builds
 * (no pointers, no size_t, no bool, no enums as fields; HANDLEs travel as uint64_t).
 * FUH_BLOCK_SIZE is checked at compile time on both sides and at run time by the host.
 *
 * Who owns what:
 *   - the CLIENT creates the block (file mapping in the page file) and the two events, starts
 *     the host suspended inside a kill-on-close job object, fills the config, resumes it;
 *   - the HOST creates every shared picture and fence on its own Direct3D device (NT handles),
 *     writes ITS OWN handle values here; the client duplicates them into itself with
 *     DuplicateHandle(hostProcess, value, GetCurrentProcess(), ...) (it holds the process
 *     handle from CreateProcess) and imports them into Vulkan
 *     (VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT).
 *   - per frame: the client's Vulkan queue signals fence IN = frame number after writing the
 *     inputs of ring slot (frame % ring); the client stores the frame in `posted` and sets the
 *     post event; the host waits for IN on the GPU, runs, signals OUT = frame, stores `done`.
 *     The client's queue waits OUT before reading the output. CONSUMED = frame is signalled by
 *     the client when it no longer reads the slot's output (the host waits on it before
 *     writing that slot again). No CPU thread of the game ever waits on the host.
 */
#ifndef FNVVR_UPSCALER_IPC_H
#define FNVVR_UPSCALER_IPC_H

#include <stdint.h>

#define FUH_MAGIC            0x48554E46u   /* 'FNUH' */
#define FUH_PROTOCOL_VERSION 1u

/* Names: prefix + the client's process id in decimal. */
#define FUH_BLOCK_PREFIX L"Local\\FNVVR_Upscaler_Block_"
#define FUH_POST_PREFIX  L"Local\\FNVVR_Upscaler_Post_"   /* auto-reset, client -> host */
#define FUH_STATE_PREFIX L"Local\\FNVVR_Upscaler_State_"  /* auto-reset, host -> client (state / config answered) */

#define FUH_RING  3u   /* slots in flight */
#define FUH_EYES  2u

/* host state */
#define FUH_STATE_STARTING 0u
#define FUH_STATE_READY    1u
#define FUH_STATE_FAILED   2u
#define FUH_STATE_EXITED   3u

/* upscalers */
#define FUH_UPSCALER_NONE  0u
#define FUH_UPSCALER_COPY  1u   /* stage 0: bilinear stretch, proves the shared pictures and fences */
#define FUH_UPSCALER_FSR   2u   /* stage 1: AMD FidelityFX API (FSR 4 on RDNA 4, else FSR 3.1) on Direct3D 12 */
#define FUH_UPSCALER_DLSS  3u   /* stage 2: NVIDIA DLSS Super Resolution through NGX on Direct3D 11 */

/* input flags (FuhBlock::inputFlags; fixed for the session, read at the upscaler's creation) */
#define FUH_INPUT_DEPTH_INVERTED 0x1u   /* depth 1 near .. 0 far */
#define FUH_INPUT_HDR            0x2u   /* colour is linear HDR, not LDR sRGB-encoded */
#define FUH_INPUT_PREFER_FSR3    0x200u /* FSR: the 3.1.x the loader carries, not FSR 4 */
#define FUH_INPUT_DEBUG_VIEW     0x400u /* the upscaler draws its own debug view (FSR: motion, depth, reactive, ...) */
#define FUH_INPUT_DEBUG_CHECKS   0x100u /* the upscaler's own API checks / messages on */
#define FUH_INPUT_COMPUTE_QUEUE  0x800u /* 05/12: FSR on an async COMPUTE queue (a test; same picture in the self-tests); an older host ignores it */
#define FUH_INPUT_REACTIVE_IS_TC 0x1000u /* 05/12: the reactive picture given as FSR's transparency-and-composition mask (a test) */
#define FUH_INPUT_ASYNC          0x2000u /* 08/12 (hostasync0812, MODWVR's way): the client never waits for OUT in the same frame: ONE post a frame
                                            with both eyes, CONSUMED signalled from the client's CPU at the post (it checked the slot itself: OUT of
                                            the post 'ring' ago and its presenter's read); the host answers reserved[19] = FUH_ASYNC_MAGIC and then
                                            makes its D3D12 queue DIRECT at NORMAL priority (MODWVR 0x14000bdf0) and each eye's FFX context ONCE at
                                            the full size (a window change only changes renderSize, MODWVR 0x14000e4b0 / 0x140007270). An older
                                            host ignores the bit and does not answer: the client keeps its same-frame path */

/* picture kinds (index into FuhSlot::pic) */
#define FUH_PIC_COLOUR   0u   /* render size, B8G8R8A8_UNORM (the eye as drawn, LDR, sRGB-encoded) */
#define FUH_PIC_DEPTH    1u   /* render size, R32_FLOAT (0 near .. 1 far, not inverted) */
#define FUH_PIC_MOTION   2u   /* render size, R16G16_FLOAT, previous minus current, render pixels */
#define FUH_PIC_REACTIVE 3u   /* render size, R8_UNORM (FSR reactive / DLSS bias-current-colour) */
#define FUH_PIC_OUTPUT   4u   /* output size, B8G8R8A8_UNORM, written by the host */
#define FUH_PIC_COUNT    5u

/* DXGI / Vulkan formats used (numeric, so this header needs neither SDK) */
#define FUH_DXGI_B8G8R8A8_UNORM 87u
#define FUH_DXGI_R32_FLOAT      41u
#define FUH_DXGI_R16G16_FLOAT   34u
#define FUH_DXGI_R8_UNORM       61u
#define FUH_VK_B8G8R8A8_UNORM   44u
#define FUH_VK_R32_SFLOAT       100u
#define FUH_VK_R16G16_SFLOAT    83u
#define FUH_VK_R8_UNORM         9u

#pragma pack(push, 8)

typedef struct FuhPicture {
    uint64_t hostHandle;    /* NT handle value valid in the HOST process (0 = not made) */
    uint32_t width, height;
    uint32_t dxgiFormat, vkFormat;
    uint32_t bindFlags;     /* D3D11 bind flags it was made with (information) */
    uint32_t pad;
} FuhPicture;                                   /* 32 bytes */

typedef struct FuhEyeParams {
    float    jitterX, jitterY;        /* the projection's jitter in render pixels (the upscaler's convention, see README) */
    float    mvScaleX, mvScaleY;      /* 1, 1 = render pixels */
    float    nearZ, farZ;             /* game units */
    float    fovY;                    /* radians */
    float    frameMs;
    uint32_t renderW, renderH;        /* this frame's drawn size (<= the pictures' size) */
    uint32_t outW, outH;              /* this frame's output size (<= the output picture) */
    uint32_t reset;                   /* 1 = history invalid (cut, teleport, menu) */
    float    sharpness;               /* 0..1, the host's own RCAS after the upscaler */
    uint32_t flags;                   /* 08/12 (fsr4-0812): the upscaled WINDOW's corner in render pixels, x | y << 16 (FUH_WINDOW_*); 0 with pad 0 = whole eye */
    uint32_t pad;                     /* 08/12: the window's size in render pixels, w | h << 16; 0 = whole eye (an older host ignores both) */
} FuhEyeParams;                                 /* 64 bytes */

typedef struct FuhFrame {
    uint64_t     frame;               /* frame number this slot carries (== fence IN value) */
    FuhEyeParams eye[FUH_EYES];
} FuhFrame;                                     /* 136 bytes */

typedef struct FuhBlock {
    /* header, written by the client before the host starts */
    uint32_t magic, version, size, clientPid;
    uint32_t adapterLuidLow;  int32_t adapterLuidHigh;   /* the GPU the client renders on (VkPhysicalDeviceIDProperties::deviceLUID) */
    uint32_t requestedUpscaler;                          /* FUH_UPSCALER_* */
    uint32_t quality;                                    /* 0 = native AA (DLAA / FSR native), 1 Quality, 2 Balanced, 3 Performance */
    uint32_t renderW, renderH, outW, outH;               /* the largest sizes the pictures are made at */
    uint32_t eyeCount, ringSize;
    uint32_t dlssPreset;                                 /* NGX render preset hint value, 0 = NGX default */
    uint32_t debugFlags;
    volatile uint64_t configGeneration;                  /* client bumps it after changing sizes / upscaler */

    /* host answers */
    volatile uint32_t state;                             /* FUH_STATE_* */
    volatile uint32_t activeUpscaler;                    /* what really runs */
    volatile uint64_t hostConfigGeneration;              /* = configGeneration once the pictures below match it */
    uint32_t hostPid, hostBits;
    char     status[256];                                /* last status / reason (UTF-8) */
    char     upscalerName[64];                           /* e.g. "AMD FSR 4.1.2", "NVIDIA DLSS 310.x preset K" */

    uint64_t fenceIn, fenceOut, fenceConsumed;           /* host handle values of the three shared fences */
    FuhPicture pic[FUH_RING][FUH_EYES][FUH_PIC_COUNT];   /* 3*2*5*32 = 960 bytes */

    /* per frame */
    volatile uint64_t posted;                            /* last frame the client posted */
    volatile uint64_t done;                              /* last frame the host finished (fence OUT signalled) */
    FuhFrame frames[FUH_RING];

    /* statistics the host keeps (read by the client for its 5-s log line) */
    volatile uint64_t statFrames, statSkipped, statFailed;
    volatile float    statGpuMsAvg, statGpuMsMax;        /* host GPU per frame, both eyes */
    volatile float    statWaitMsAvg;                     /* host CPU time between post and its submit */
    uint32_t inputFlags;                                 /* FUH_INPUT_* (0 = LDR sRGB colour, depth 0 near .. 1 far) */
    uint32_t reserved[63];            /* 08/12 (fsr4-0812): [0] FUH_EDGE_MAGIC when the client sends the windowed mode's edge settings,
                                         [1] the edge pass's sharpening (float bits, 0..1); host answers: [8] FUH_WINDOW_MAGIC when the host
                                         can upscale a window, [9] eyes drawn windowed so far, [10] FFX create flags, [11] FFX dispatch flags,
                                         [12] the upscaler's FFX version id, [13] history resets the host passed on so far;
                                         08/12 (hostjanela0812): client [2] FUH_EDGE2_MAGIC when [3] the edges' smoothing (float 0..2, 0 = sharpened),
                                         [4] their steadying (float 0..0.95, the past's share) and [5] the seam's feather (float, output px) are sent
                                         (else the host uses MODWVR's defaults 0.5 / 0.9 / 160); host answers [14] window context remakes so far,
                                         [15] the last window's share of the eye's output pixels x 10000, [16] FSR's GPU us per windowed eye,
                                         [17] the edge passes' GPU us per windowed eye, [18] FSR's GPU us on the WHOLE eye (measured at the start);
                                         08/12 (hostasync0812): host answers [19] FUH_ASYNC_MAGIC when it runs FUH_INPUT_ASYNC, [20] its queue's
                                         priority (D3D12_COMMAND_QUEUE_PRIORITY_*: 0 normal, 100 high), [21] window changes run with NO context
                                         remake so far, [22] posts that carried both eyes so far;
                                         08/12 (edges0812): client [23] FUH_CAM_MAGIC when the FuhCamExt below follows the block in the same
                                         mapping, [24] 1 = the edges' steady pass reprojected by DEPTH + the camera (MODWVR's psPeriA), 0 = by
                                         the motion vectors (the old way); host answers [25] the way it runs (1 depth + camera, 2 motion vectors), and of
                                         the last eye its steady pass counted: [26] history px rejected per 10000 looked up, [27] clamped per
                                         10000 used, [28] eyes counted so far;
                                         08/12 (hostslow0812, measurement + a test): client [29] FUH_QPRIO_MAGIC when [30] is the D3D12 queue
                                         priority asked (0 normal, 100 high; else the host's own: NORMAL with FUH_INPUT_ASYNC, HIGH without);
                                         client [31] FUH_TIMES_MAGIC when [32 + 4 slot .. 35 + 4 slot] carry, per ring slot, the QPC (low, high)
                                         of the post and of the first eye's inputs recorded (QPC is the same clock in every process); host
                                         answers [44] FUH_TIMES_MAGIC when it measures, then of its last 5-s window (us, averages): [45] post ->
                                         the client's IN reached (its inputs ready on the GPU), [46] IN (or our submit, the later) -> our list's
                                         first command on the GPU, [47] our list's GPU span, [48] of that span the time outside our own passes,
                                         [49] posts measured */
} FuhBlock;

#define FUH_EDGE_MAGIC   0x31474445u   /* 'EDG1' */
#define FUH_WINDOW_MAGIC 0x314E4957u   /* 'WIN1' */
#define FUH_EDGE2_MAGIC  0x32474445u   /* 'EDG2' (08/12 hostjanela0812) */
#define FUH_ASYNC_MAGIC  0x31435341u   /* 'ASC1' (08/12 hostasync0812) */
#define FUH_CAM_MAGIC    0x314D4143u   /* 'CAM1' (08/12 edges0812) */
#define FUH_QPRIO_MAGIC  0x31525051u   /* 'QPR1' (08/12 hostslow0812) */
#define FUH_TIMES_MAGIC  0x314D4954u   /* 'TIM1' (08/12 hostslow0812) */

/* 08/12 (edges0812): each eye's camera as its scene was drawn, per post, for the windowed mode's steady edges reprojected by the depth
   and the camera (MODWVR's psPeriA) instead of the motion vectors. It lives right AFTER the block in the same mapping: the client makes
   the mapping FUH_BLOCK_SIZE + sizeof(FuhCamExt) and sets reserved[23] = FUH_CAM_MAGIC; an older host maps only the block and never
   reads it, an older client never sets [23]. The host keeps the camera its history was made with and reprojects from it itself. */
typedef struct FuhEyeCam {
    uint64_t frame;                     /* = FuhFrame::frame of the post it was written for (else stale: not used) */
    float    forward[3], right[3], up[3];   /* the camera's axes in the game's world (unit vectors) */
    float    position[3];               /* the camera's place, game units */
    float    lens[4];                   /* left right top bottom tangents of the drawn picture's columns / rows, unjittered */
    float    nearZ, farZ;               /* the planes the depth picture was written with (0 near .. 1 far, not inverted) */
    uint32_t valid;                     /* 1 = filled */
    uint32_t pad[3];
} FuhEyeCam;                                    /* 96 bytes */

typedef struct FuhCamExt {
    FuhEyeCam cam[FUH_RING][FUH_EYES];  /* [slot][eye], written with the slot's FuhFrame */
} FuhCamExt;                                    /* 576 bytes */

#pragma pack(pop)

#define FUH_BLOCK_SIZE ((uint32_t)sizeof(FuhBlock))

#ifdef __cplusplus
static_assert(sizeof(FuhPicture) == 32, "FuhPicture layout");
static_assert(sizeof(FuhEyeParams) == 64, "FuhEyeParams layout");
static_assert(sizeof(FuhFrame) == 136, "FuhFrame layout");
static_assert(sizeof(FuhBlock) == 2120, "FuhBlock layout (checked equal in x86 and x64 builds, 05/12)");
static_assert(sizeof(FuhEyeCam) == 96, "FuhEyeCam layout (08/12 edges0812)");
static_assert(sizeof(FuhCamExt) == 576, "FuhCamExt layout (08/12 edges0812)");
#endif

#endif
