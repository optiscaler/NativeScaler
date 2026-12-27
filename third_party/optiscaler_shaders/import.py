#!/usr/bin/env python3
# Copies OptiScaler's Vulkan shaders (SPIR-V) here and makes the ones valid that Vulkan doesn't allow as they are, see README.md.
# Usage: import.py /path/to/OptiScaler/OptiScaler/shaders, needs spirv-tools. Nothing is compiled.

import pathlib
import re
import subprocess
import sys

SHADERS = [
    "rcas/precompile/RCAS_Shader_Vk", "rcas/precompile/da_rcas_sharpen_Shader_Vk",
    "rcas/precompile/da_das_sharpen_Shader_Vk", "rcas/precompile/baba_neural_sharpen_Shader_Vk",
    "rcas/precompile/opti_sharpen_fp16p_natural_Shader_Vk", "rcas/precompile/opti_sharpen_fp16p_b50_Shader_Vk",
    "rcas/precompile/opti_sharpen_fp16p_crisp_Shader_Vk",
    "output_scaling/fsr1/FSR_EASU_Shader_Vk", "output_scaling/precompile/bcus_Shader_Vk",
    "output_scaling/precompile/bcds_catmull_Shader_Vk", "output_scaling/precompile/bcds_lanczos3_Shader_Vk",
    "output_scaling/precompile/bcds_magc_Shader_Vk",
    "magnifier/precompile/Magnifier_Shader_Vk", "menu_blur/precompile/MenuBlur_Shader_Vk",
]


def replace(text, old, new):
    if text.count(old) != 1:
        sys.exit(f"expected once: {old}")
    return text.replace(old, new)


def check_output_format(name, text):
    """Writing to a view of another format than the declared one is undefined, and the output has the game's."""
    if " 2D 2 0 0 2 Unknown" not in text or "OpCapability StorageImageWriteWithoutFormat" not in text:
        sys.exit(f"{name} declares the format of its output, needs [[vk::image_format(\"unknown\")]] in OptiScaler")


def output_alpha(text):
    """RWTexture2D<float3> writes three components, RGBA formats need four. Alpha is 1 like in the other shaders."""
    vectors = set(re.findall(r"(%\S+) = \S+ %v3float ", text))
    writes = [m for m in re.finditer(r"OpImageWrite (%\S+) (%\S+) (%\S+) None", text) if m[3] in vectors]
    if not writes:
        return text
    for i, write in reversed(list(enumerate(writes))):
        text = (text[:write.start()] + f"%rgba{i} = OpCompositeConstruct %v4float {write[3]} %one_alpha\n"
                f"OpImageWrite {write[1]} {write[2]} %rgba{i} None" + text[write.end():])
    return replace(text, "%void = OpTypeVoid\n", "%void = OpTypeVoid\n%one_alpha = OpConstant %float 1\n")


def main():
    source, target = pathlib.Path(sys.argv[1]), pathlib.Path(__file__).parent
    for shader in SHADERS:
        spv = (source / (shader + ".spv")).read_bytes()
        original = subprocess.run(["spirv-dis", "--no-color", "--no-header", "-"], input=spv, stdout=subprocess.PIPE,
                                  check=True).stdout.decode()
        if "MenuBlur" not in shader: # writes to images of its own, with the format it declares
            check_output_format(shader, original)
        text = output_alpha(original)
        name = shader.split("/")[-1].removesuffix("_Shader_Vk").lower() + ".spv"
        if text == original:
            (target / name).write_bytes(spv)
        else:
            subprocess.run(["spirv-as", "--target-env", "spv1.0", "-o", target / name, "-"], input=text.encode(), check=True)
        subprocess.run(["spirv-val", "--target-env", "vulkan1.1", target / name], check=True)
        print(name, "copied" if text == original else "repaired")


main()
