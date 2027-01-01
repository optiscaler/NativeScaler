#!/usr/bin/env python3
"""Compiles the HLSL of FSR 3.1, its frame generation and FSR 2 to SPIR-V and writes the permutation headers ffx_*_shaderblobs.cpp include.

Stands in for AMD's FidelityFX_SC, which only runs on Windows. Needs dxc with SPIR-V support, for example from
https://github.com/microsoft/DirectXShaderCompiler/releases. Only needed after changing a shader, the headers are in the
repository:

    third_party/fidelityfx-fsr3/generate_shaders.py --dxc /path/to/bin/dxc

A header has every permutation of a pass, with equal ones stored once: a key (one bit for each option), a table from the
key to the blob, and what is bound in each.
"""

import argparse
import concurrent.futures
import itertools
import os
import pathlib
import struct
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent
FOLDERS = {"fsr3upscaler": ROOT / "upscalers/fsr3", "fsr2": ROOT / "upscalers/fsr3",
           "frameinterpolation": ROOT / "framegeneration/fsr3", "opticalflow": ROOT / "framegeneration/fsr3"}

# By the name in the shaders' files. The second list are the passes ffx_*_shaderblobs.cpp has 16 bit versions of
PASSES = {
    "fsr3upscaler": (["accumulate", "autogen_reactive", "debug_view", "luma_instability", "luma_pyramid", "prepare_inputs",
                      "prepare_reactivity", "rcas", "shading_change", "shading_change_pyramid"],
                     ["accumulate", "autogen_reactive", "prepare_reactivity", "shading_change"]),
    "fsr2": (["accumulate", "autogen_reactive", "compute_luminance_pyramid", "depth_clip", "lock", "rcas",
              "reconstruct_previous_depth", "tcr_autogen"],
             ["accumulate", "autogen_reactive", "tcr_autogen"]), # the others would be the same as without
    "frameinterpolation": (["reconstruct_and_dilate", "setup", "reconstruct_previous_depth", "game_motion_vector_field",
                            "compute_game_vector_field_inpainting_pyramid", "optical_flow_vector_field", "disocclusion_mask", "",
                            "compute_inpainting_pyramid", "inpainting", "debug_view"], []),
    "opticalflow": (["prepare_luma", "compute_luminance_pyramid", "generate_scd_histogram", "compute_scd_divergence",
                     "compute_optical_flow_advanced_v5", "filter_optical_flow_v5", "scale_optical_flow_advanced_v5"], []),
}


def file_name(effect, name):
    """ffx_<effect>_<name>_pass, but the version goes to the end"""
    base, version = (name[:-3], "_v5") if name.endswith("_v5") else (name, "")
    return "_".join(filter(None, ["ffx", effect, base, "pass"])) + version


# In the order of Fs3UpscalerShaderPermutationOptions and Fs2ShaderPermutationOptions, after FFX_<name>_
UPSCALER_OPTIONS = ["OPTION_REPROJECT_USE_LANCZOS_TYPE", "OPTION_HDR_COLOR_INPUT", "OPTION_LOW_RESOLUTION_MOTION_VECTORS",
                    "OPTION_JITTERED_MOTION_VECTORS", "OPTION_INVERTED_DEPTH", "OPTION_APPLY_SHARPENING"]
OPTIONS = {"fsr3upscaler": UPSCALER_OPTIONS, "fsr2": UPSCALER_OPTIONS,
           # AMD's build files call the second one JITTER_, which no shader knows
           "frameinterpolation": ["OPTION_LOW_RES_MOTION_VECTORS", "OPTION_JITTERED_MOTION_VECTORS", "OPTION_INVERTED_DEPTH"],
           "opticalflow": ["OPTION_HDR_COLOR_INPUT"]}

# From CMakeCompileFSR3UpscalerShaders.txt and CMakeCompileFSR2Shaders.txt of SDK 1.1.4, the newer ones come without their
# build files. All have the same, the optical flow uses none of them
EFFECT_DEFINES = ["OPTION_UPSAMPLE_SAMPLERS_USE_DATA_HALF=0", "OPTION_ACCUMULATE_SAMPLERS_USE_DATA_HALF=0",
                  "OPTION_REPROJECT_SAMPLERS_USE_DATA_HALF=1", "OPTION_POSTPROCESSLOCKSTATUS_SAMPLERS_USE_DATA_HALF=0",
                  "OPTION_UPSAMPLE_USE_LANCZOS_TYPE=2"]
DEFINES = ["FFX_GPU=1", "FFX_HLSL=1", "FFX_HLSL_SM=62",
           # Quad operations in a compute shader make dxc require computeDerivativeGroupLinear from the device. Shared memory
           # does the same for the two pyramid passes
           "FFX_SPD_NO_WAVE_OPERATIONS=1",
           # Ours, see ffx_opticalflow_compute_optical_flow_v5.h
           "FFX_OPTICALFLOW_NO_WAVE_OPERATIONS=1"]

# SAMPLER_BINDING_SHIFT in ffx_vk.cpp has to be the first one. The others only have to be apart
ARGUMENTS = ["-spirv", "-fspv-target-env=vulkan1.1", "-fspv-use-unknown-image-format", "-fvk-use-dx-layout",
             "-fvk-s-shift", "320", "0", "-fvk-t-shift", "0", "0", "-fvk-u-shift", "64", "0", "-fvk-b-shift", "128", "0",
             "-E", "CS", "-T", "cs_6_2", "-O3", "-Wno-for-redefinition", "-Wno-ambig-lit-shift"]


def instructions(words):
    i = 5
    while i < len(words):
        yield words[i] & 0xFFFF, words[i + 1:i + (words[i] >> 16)], i, words[i] >> 16
        i += words[i] >> 16


def text(words):
    return struct.pack("<%dI" % len(words), *words).split(b"\0")[0].decode()


def reflect(words):
    """What is bound: kind -> [(binding, name, count, set)], and the capabilities."""
    names, decorations, types, constants, variables, capabilities = {}, {}, {}, {}, [], []
    for op, args, _, _ in instructions(words):
        if op == 17:  # OpCapability
            capabilities.append(args[0])
        elif op == 5:  # OpName
            names[args[0]] = text(args[1:])
        elif op == 71:  # OpDecorate
            decorations.setdefault(args[0], {})[args[1]] = args[2] if len(args) > 2 else None
        elif op in (25, 26, 28, 30, 32):  # image, sampler, array, struct, pointer
            types[args[0]] = (op, args[1:])
        elif op == 43:  # OpConstant
            constants[args[1]] = args[2]
        elif op == 59:  # OpVariable
            variables.append((args[0], args[1], args[2]))

    bound = {"constantBuffer": [], "srvTexture": [], "uavTexture": [], "srvBuffer": [], "uavBuffer": [], "sampler": []}
    for pointer, variable, storage in variables:
        if 33 not in decorations.get(variable, {}):  # Binding
            continue
        op, args = types[types[pointer][1][1]]
        count = 1
        if op == 28:
            count = constants[args[1]]
            op, args = types[args[0]]
        if op == 25:
            kind = "uavTexture" if args[5] == 2 else "srvTexture"  # Sampled
        elif op == 26:
            kind = "sampler"
        elif op == 30 and names[variable].startswith(("r_", "rw_")):  # a structured buffer, AMD's shaders name them like this
            kind = "uavBuffer" if names[variable].startswith("rw_") else "srvBuffer"
        elif op == 30 and storage == 2:  # Uniform
            kind = "constantBuffer"
        else:
            sys.exit("unknown resource " + names[variable])
        bound[kind].append((decorations[variable][33], names[variable], count, decorations[variable].get(34, 0)))
    return {kind: sorted(resources) for kind, resources in bound.items()}, capabilities


def strip(words):
    """Without names and other debug information."""
    kept = list(words[:5])
    for op, _, start, length in instructions(words):
        if op not in (3, 4, 5, 6, 7, 8, 317, 330):
            kept += words[start:start + length]
    return tuple(kept)


def prefixed(effect, names):
    return ["FFX_%s_%s" % (effect.upper(), n) for n in names]


def compile_shader(dxc, effect, name, options, half):
    defines = DEFINES + prefixed(effect, EFFECT_DEFINES) + ["FFX_HALF=%d" % half]
    defines += ["%s=%d" % (o, v) for o, v in zip(prefixed(effect, OPTIONS[effect]), options)]
    # AMD's shaders include each other relative to these folders, too
    command = [dxc, *ARGUMENTS, *(["-enable-16bit-types"] if half else []), *("-D" + d for d in defines),
               "-I", str(FOLDERS[effect] / "include/gpu"), "-I", str(FOLDERS[effect] / "include/gpu" / effect),
               str(FOLDERS[effect] / "internal/shaders" / (file_name(effect, name) + ".hlsl")), "-Fo", "/dev/stdout"]
    environment = dict(os.environ)
    environment["LD_LIBRARY_PATH"] = str(pathlib.Path(dxc).resolve().parent.parent / "lib")
    result = subprocess.run(command, capture_output=True, env=environment)
    if result.returncode or not result.stdout:
        sys.exit("%s %s %s: %s" % (effect, name, options, result.stderr.decode()))
    words = struct.unpack("<%dI" % (len(result.stdout) // 4), result.stdout)
    return strip(words), reflect(words)


def write_header(path, effect, name, permutations):
    blobs, table = {}, []
    for blob in permutations:
        table.append(blobs.setdefault(blob[0], (len(blobs), blob[1]))[0])

    out = ["// Generated by generate_shaders.py from ffx_%s_*_pass.hlsl, Copyright (C) 2026 Advanced Micro Devices, Inc." % effect,
           "// (MIT, see LICENSE.md). Don't edit.", "",
           "#pragma once", "", "#include <stdint.h>", ""]
    fields = ["numConstantBuffers", "numSRVTextures", "numUAVTextures", "numSRVBuffers", "numUAVBuffers", "numSamplers",
              "numRTAccelerationStructures"]
    kinds = ["constantBuffer", "srvTexture", "uavTexture", "srvBuffer", "uavBuffer", "sampler", "rtAccelerationStructure"]

    # The key is the same for all variants of a pass
    base = name.removesuffix("_16bit")
    out += ["#ifndef %s_KEY" % base.upper(), "#define %s_KEY" % base.upper(), "typedef union %s_PermutationKey {" % base,
            "    struct {", *("        uint32_t %s : 1;" % o for o in prefixed(effect, OPTIONS[effect])), "    };", "    uint32_t index;",
            "} %s_PermutationKey;" % base, "", "typedef struct %s_PermutationInfo {" % base, "    uint32_t       blobSize;",
            "    const uint8_t* blobData;", "    const char*    entryName;", *("    uint32_t       %s;" % f for f in fields)]
    for kind in kinds:
        out += ["    const char**    %sNames;" % kind, "    const uint32_t* %sBindings;" % kind,
                "    const uint32_t* %sCounts;" % kind, "    const uint32_t* %sSpaces;" % kind]
    out += ["} %s_PermutationInfo;" % base, "#endif", ""]

    infos = []
    for words, (index, (bound, _)) in blobs.items():
        blob = "g_%s_%d" % (name, index)
        out.append("static const uint32_t %s[] = {" % blob)
        for i in range(0, len(words), 16):
            out.append(",".join("0x%x" % w for w in words[i:i + 16]) + ",")
        out.append("};")
        pointers = []
        for kind in kinds:
            resources = bound.get(kind, [])
            if not resources:
                pointers.append("0, 0, 0, 0")
                continue
            array = "%s_%s" % (blob, kind)
            out.append("static const char* %sNames[] = { %s };" % (array, ", ".join('"%s"' % r[1] for r in resources)))
            for suffix, column in (("Bindings", 0), ("Counts", 2), ("Spaces", 3)):
                out.append("static const uint32_t %s%s[] = { %s };" % (array, suffix, ", ".join(str(r[column]) for r in resources)))
            pointers.append("{0}Names, {0}Bindings, {0}Counts, {0}Spaces".format(array))
        out.append("")
        counts = ", ".join(str(len(bound.get(kind, []))) for kind in kinds)
        infos.append('    { sizeof(%s), reinterpret_cast<const uint8_t*>(%s), "CS", %s,\n        %s },' %
                     (blob, blob, counts, ",\n        ".join(pointers)))
    out += ["static const uint32_t g_%s_IndirectionTable[] = {" % name]
    out += ["    " + ", ".join(map(str, table[i:i + 16])) + "," for i in range(0, len(table), 16)] + ["};", ""]
    out += ["static const %s_PermutationInfo g_%s_PermutationInfo[] = {" % (base, name), *infos, "};", ""]
    path.write_text("\n".join(out))
    return len(blobs), sum(len(words) * 4 for words in blobs)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--dxc", default="dxc")
    parser.add_argument("--output", type=pathlib.Path, help="instead of internal/shaders/spirv of each effect")
    parser.add_argument("--effects", nargs="+", choices=PASSES, default=list(PASSES))
    parser.add_argument("--spv", type=pathlib.Path, help="also write the modules here, for spirv-val and spirv-dis")
    parser.add_argument("--jobs", type=int, default=os.cpu_count())
    arguments = parser.parse_args()
    # The first option is the lowest bit of the key
    keys = {e: [tuple(reversed(k)) for k in itertools.product((0, 1), repeat=len(o))] for e, o in OPTIONS.items()}
    variants = [(effect, p, half) for effect in arguments.effects for half in (0, 1) for p in PASSES[effect][half]]
    capabilities = {0: set(), 1: set()}
    with concurrent.futures.ThreadPoolExecutor(arguments.jobs) as pool:
        jobs = {v: [pool.submit(compile_shader, arguments.dxc, v[0], v[1], k, v[2]) for k in keys[v[0]]] for v in variants}
        for (effect, name, half), futures in jobs.items():
            permutations = [f.result() for f in futures]
            full = file_name(effect, name) + ("_16bit" if half else "")
            output = arguments.output or FOLDERS[effect] / "internal/shaders/spirv"
            output.mkdir(parents=True, exist_ok=True)
            for _, (_, used) in permutations:
                capabilities[half].update(used)
            count, size = write_header(output / (full + "_permutations.h"), effect, full, permutations)
            print("%-55s %2d blobs, %7d bytes" % (full, count, size))
            if arguments.spv:
                arguments.spv.mkdir(parents=True, exist_ok=True)
                for i, words in enumerate(dict.fromkeys(p[0] for p in permutations)):
                    (arguments.spv / ("%s_%d.spv" % (full, i))).write_bytes(struct.pack("<%dI" % len(words), *words))
    print("capabilities:", sorted(capabilities[0]), "with 16 bit types also:", sorted(capabilities[1] - capabilities[0]))


if __name__ == "__main__":
    main()
