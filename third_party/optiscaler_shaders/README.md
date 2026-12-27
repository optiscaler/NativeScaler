# OptiScaler's Vulkan shaders

SPIR-V from [OptiScaler](https://github.com/optiscaler/OptiScaler) (GPL-3.0) at commit 01821a87 (2026-12-26), folders
`OptiScaler/shaders/rcas/precompile`, `output_scaling/precompile` and `output_scaling/fsr1`. The HLSL sources are next to
them there. `import.py /path/to/OptiScaler/OptiScaler/shaders` copies them again; nothing is compiled here.

The image they make is OptiScaler's, bit for bit. One change only makes them valid for Vulkan, `import.py` does it on the
disassembly and prints which files it touched: `rcas` and `bcus` write three components, which isn't allowed for formats with
four (`VUID-vkCmdDispatch-OpImageWrite-08795`), and leaves alpha undefined. Alpha is 1 now, as in the other scalers. Checked on
RADV: red, green and blue are identical with and without it.
`magnifier` and `menublur` (folders `magnifier` and `menu_blur`) are unchanged.

OptiScaler fixed the declared image formats itself in 55a5a2f0. `import.py` stops when a shader declares one again: the output has
the game's format, and writing to a view of another one is undefined.

Which shader a scaler uses: Bicubic `bcds_catmull`, Lanczos3 `bcds_lanczos3`, MAGIC `bcds_magc`, FSR1 `fsr_easu` up to a ratio of
2.0 and `bcds_catmull` above, and below 1.0 all but FSR1 `bcus`.

Licenses of what is in them, with the notices in `LICENSES.md`: FSR 1 (AMD, MIT), `bcus` (Microsoft MiniEngine, MIT), `rcas` (based on RCAS for ReShade by
RdenBlaauwen), `baba_neural_sharpen` (Barbatos Neural Sharpening, MIT), the rest OptiScaler's own (GPL-3.0).
