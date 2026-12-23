#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# gen_ffx_fsr3_shaders.py <glslangValidator> <FidelityFX SDK v1.1.x root> <output dir>
#
# The FSR 3 upscaler's shader permutation headers for the FidelityFX SDK's Vulkan backend, without the SDK's Windows-only
# FidelityFX_SC.exe. Same inputs as sdk/include/FidelityFX/gpu/fsr3upscaler/CMakeCompileFSR3UpscalerShaders.txt (base defines,
# the 6 permutation options, glslang -Os --target-env vulkan1.2), same output names and layout as the blob accessor
# (sdk/src/backends/shared/blob_accessors/ffx_fsr3upscaler_shaderblobs.cpp) expects: per pass <name>_permutations.h,
# _wave64_ (GLSL has no wave size option: the same SPIR-V, the backend asks for subgroup size 64), _16bit_ and _wave64_16bit_
# (FFX_HALF=1). The resource tables come from the SPIR-V itself (names, bindings, sets, array sizes).
import hashlib
import itertools
import os
import shlex
import struct
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

BASE = ['-DFFX_GPU=1', '-DFFX_GLSL=1',
        '-DFFX_FSR3UPSCALER_OPTION_UPSAMPLE_SAMPLERS_USE_DATA_HALF=0',
        '-DFFX_FSR3UPSCALER_OPTION_ACCUMULATE_SAMPLERS_USE_DATA_HALF=0',
        '-DFFX_FSR3UPSCALER_OPTION_REPROJECT_SAMPLERS_USE_DATA_HALF=1',
        '-DFFX_FSR3UPSCALER_OPTION_POSTPROCESSLOCKSTATUS_SAMPLERS_USE_DATA_HALF=0',
        '-DFFX_FSR3UPSCALER_OPTION_UPSAMPLE_USE_LANCZOS_TYPE=2']
OPTIONS = ['FFX_FSR3UPSCALER_OPTION_REPROJECT_USE_LANCZOS_TYPE', 'FFX_FSR3UPSCALER_OPTION_HDR_COLOR_INPUT',
           'FFX_FSR3UPSCALER_OPTION_LOW_RESOLUTION_MOTION_VECTORS', 'FFX_FSR3UPSCALER_OPTION_JITTERED_MOTION_VECTORS',
           'FFX_FSR3UPSCALER_OPTION_INVERTED_DEPTH', 'FFX_FSR3UPSCALER_OPTION_APPLY_SHARPENING']
KINDS = ['constantBuffer', 'srvTexture', 'uavTexture', 'srvBuffer', 'uavBuffer', 'sampler', 'rtAccelerationStructure']
COUNT_FIELD = dict(zip(KINDS, ['ConstantBuffers', 'SRVTextures', 'UAVTextures', 'SRVBuffers', 'UAVBuffers', 'Samplers', 'RTAccelerationStructures']))   # POPULATE_SHADER_BLOB_FFX's names


# SPIR-V numbers (Khronos specification): opcodes, storage classes, decorations, the image dimension Buffer
SPIRV_MAGIC = 0x07230203
OP_NAME, OP_TYPE_IMAGE, OP_TYPE_SAMPLER, OP_TYPE_ARRAY, OP_TYPE_RUNTIME_ARRAY, OP_TYPE_STRUCT, OP_TYPE_POINTER = 5, 25, 26, 28, 29, 30, 32
OP_CONSTANT, OP_SPEC_CONSTANT, OP_FUNCTION, OP_VARIABLE, OP_DECORATE, OP_MEMBER_DECORATE = 43, 50, 54, 59, 71, 72
UNIFORM_CONSTANT, UNIFORM, STORAGE_BUFFER = 0, 2, 12
BLOCK, NON_WRITABLE, BINDING, DESCRIPTOR_SET = 2, 24, 33, 34
DIM_BUFFER = 5


def declarations(spv):
    """(opcode, operand words) of each instruction in front of the first function: every declaration is there."""
    words = struct.unpack(f'<{len(spv) // 4}I', spv)
    if words[0] != SPIRV_MAGIC:
        sys.exit('not a SPIR-V module')
    at = 5
    while at < len(words):
        op, length = words[at] & 0xffff, words[at] >> 16
        if op == OP_FUNCTION:
            return
        yield op, words[at + 1:at + length]
        at += length


def reflect(spv):
    """What the shader binds: each of KINDS -> [(name, binding, count, set)], ordered by binding."""
    names, types, constants, variables = {}, {}, {}, []
    decorations, read_only = {}, set()             # (id, decoration) -> its first operand; (structure, member) decorated NonWritable
    for op, args in declarations(spv):
        if op == OP_NAME:
            names[args[0]] = struct.pack(f'<{len(args) - 1}I', *args[1:]).split(b'\0', 1)[0].decode()
        elif op == OP_DECORATE:
            decorations[args[0], args[1]] = args[2] if len(args) > 2 else None
        elif op == OP_MEMBER_DECORATE:
            if args[2] == NON_WRITABLE:
                read_only.add(args[:2])
        elif op in (OP_CONSTANT, OP_SPEC_CONSTANT):
            constants[args[1]] = args[2]
        elif op == OP_VARIABLE:
            if args[2] in (UNIFORM_CONSTANT, UNIFORM, STORAGE_BUFFER):
                variables.append(args[:3])
        elif OP_TYPE_IMAGE <= op <= OP_TYPE_POINTER:
            types[args[0]] = op, args

    def kind_of(type_id, storage):
        op, args = types.get(type_id, (None, ()))
        if op == OP_TYPE_IMAGE:
            return ('uav' if args[6] == 2 else 'srv') + ('Buffer' if args[2] == DIM_BUFFER else 'Texture')
        if op == OP_TYPE_SAMPLER:
            return 'sampler'
        if op == OP_TYPE_STRUCT:
            if storage == UNIFORM and (type_id, BLOCK) in decorations:
                return 'constantBuffer'
            return 'srvBuffer' if all((type_id, m) in read_only for m in range(len(args) - 1)) else 'uavBuffer'
        return None

    bound = {kind: [] for kind in KINDS}
    for pointer, variable, storage in variables:
        type_id, count = types[pointer][1][2], 1
        op, args = types.get(type_id, (None, ()))
        if op in (OP_TYPE_ARRAY, OP_TYPE_RUNTIME_ARRAY):
            type_id, count = args[1], constants[args[2]] if op == OP_TYPE_ARRAY else 0
        kind = kind_of(type_id, storage)
        if kind:
            bound[kind].append((names.get(variable, f'_{variable}'), decorations.get((variable, BINDING), 0), count,
                                decorations.get((variable, DESCRIPTOR_SET), 0)))
    for rows in bound.values():
        rows.sort(key=lambda row: row[1])
    return bound


def compile_one(glslang, src, inc, defines):
    """The SPIR-V of one compute shader. Ends the script with the command and the compiler's output when it does not compile."""
    with tempfile.TemporaryDirectory() as folder:
        spv = os.path.join(folder, 'shader.spv')
        command = [glslang, '-V', '--target-env', 'vulkan1.2', '-S', 'comp', '-Os', *(f'-I{path}' for path in inc), *BASE, *defines, '-o', spv, src]
        done = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
        if done.returncode:
            sys.exit(f'{shlex.join(command)}\n{done.stdout}')
        with open(spv, 'rb') as f:
            return f.read()


def emit(path, name, key_name, blobs, table):
    """One header: the unique blobs, their reflection, the key -> blob table, and (once per pass) the key union."""
    L = [f'// GENERATED by scripts/gen_ffx_fsr3_shaders.py from the FidelityFX SDK (MIT): do not edit', '#pragma once', '#include <stdint.h>', '']
    guard = f'FFX_KEY_{key_name}'
    L += [f'#ifndef {guard}', f'#define {guard}', f'typedef union {key_name}_PermutationKey {{', '    struct {']
    L += [f'        uint32_t {o} : 1;' for o in OPTIONS]
    L += ['    };', '    uint32_t index;', f'}} {key_name}_PermutationKey;', '#endif', '']
    L += [f'typedef struct {name}_PermutationInfo {{', '    const uint32_t blobSize;', '    const unsigned char* blobData;']
    for k in KINDS:
        L += [f'    const uint32_t num{COUNT_FIELD[k]};']
        L += [f'    const char** {k}Names;', f'    const uint32_t* {k}Bindings;', f'    const uint32_t* {k}Counts;', f'    const uint32_t* {k}Spaces;']
    L += [f'}} {name}_PermutationInfo;', '']
    infos = []
    for bi, (spv, refl) in enumerate(blobs):
        p = f'g_{name}_{bi}'
        words = struct.unpack(f'<{len(spv) // 4}I', spv)
        L.append(f'static const uint32_t {p}_data[] = {{')
        for j in range(0, len(words), 12):
            L.append('    ' + ', '.join(f'0x{v:08x}' for v in words[j:j + 12]) + ',')
        L.append('};')
        fields = [f'{len(spv)}', f'(const unsigned char*){p}_data']
        for k in KINDS:
            rows = refl[k]
            fields.append(str(len(rows)))
            if not rows:
                fields += ['0', '0', '0', '0']
                continue
            for col, ctype in ((0, 'const char*'), (1, 'uint32_t'), (2, 'uint32_t'), (3, 'uint32_t')):
                vals = ', '.join(f'"{r[0]}"' if col == 0 else str(r[col]) for r in rows)
                L.append(f'static {"const char*" if col == 0 else "const uint32_t"} {p}_{k}_{col}[] = {{ {vals} }};')
                fields.append(f'{"(const char**)" if col == 0 else ""}{p}_{k}_{col}')
        infos.append('    { ' + ', '.join(fields) + ' },')
    L += [f'static const {name}_PermutationInfo g_{name}_PermutationInfo[] = {{'] + infos + ['};', '']
    L += [f'static const int32_t g_{name}_IndirectionTable[] = {{', '    ' + ', '.join(map(str, table)), '};', '']
    with open(path, 'w', newline='\n') as f:
        f.write('\n'.join(L))


def main():
    glslang, sdk, out = sys.argv[1:4]
    shaders = os.path.join(sdk, 'sdk/src/backends/vk/shaders/fsr3upscaler')
    gpu = os.path.join(sdk, 'sdk/include/FidelityFX/gpu')
    inc = [gpu, os.path.join(gpu, 'fsr3upscaler')]
    os.makedirs(out, exist_ok=True)
    passes = sorted(f[:-5] for f in os.listdir(shaders) if f.endswith('.glsl'))
    keys = list(itertools.product((0, 1), repeat=len(OPTIONS)))
    jobs = []
    for p in passes:
        for half in (0, 1):
            for k in keys:
                jobs.append((p, half, k))
    with ThreadPoolExecutor(os.cpu_count() or 4) as ex:
        res = list(ex.map(lambda j: compile_one(glslang, os.path.join(shaders, j[0] + '.glsl'), inc,
                                                [f'-DFFX_HALF={j[1]}'] + [f'-D{o}={v}' for o, v in zip(OPTIONS, j[2])]), jobs))
    spv = dict(zip(jobs, res))
    for p in passes:
        for half in (0, 1):
            uniq, table = {}, [0] * len(keys)
            for k in keys:
                idx = sum(v << i for i, v in enumerate(k))   # bit i = OPTIONS[i], the key union's bitfield order
                b = spv[(p, half, k)]
                h = hashlib.sha256(b).digest()
                if h not in uniq:
                    uniq[h] = (len(uniq), b)
                table[idx] = uniq[h][0]
            blobs = [(b, reflect(b)) for _, b in sorted(uniq.values())]
            for wave in ('', '_wave64'):
                name = f'{p}{wave}{"_16bit" if half else ""}'
                emit(os.path.join(out, f'{name}_permutations.h'), name, p, blobs, table)
    print(f'{len(passes)} passes, {len(jobs)} compiles -> {out}')


if __name__ == '__main__':
    main()
