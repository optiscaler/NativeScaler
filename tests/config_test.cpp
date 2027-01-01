// Loading and saving of the ini, without a game or a GPU:
//   testconfig                 every case below, 0 when all are right
//   testconfig resave FILE     loads and saves a copy of yours, to compare it with what OptiScaler makes of it
// Each case runs in a process of its own, the config is only loaded once.

#include "core/config.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <sstream>
#include <sys/wait.h>
#include <unistd.h>

using ns::Config;

static bool failed = false;
#define EXPECT(x)                                                                                                    \
    do                                                                                                               \
    {                                                                                                                \
        if (!(x))                                                                                                    \
        {                                                                                                            \
            std::printf("     line %d: %s\n", __LINE__, #x);                                                         \
            failed = true;                                                                                           \
        }                                                                                                            \
    } while (0)

static std::string read(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return { std::istreambuf_iterator<char>(in), {} };
}

static int resave(const std::filesystem::path& file)
{
    setenv("NATIVESCALER_CONFIG", file.c_str(), 1);
    return ns::config().SaveIni() ? 0 : 1;
}

static int failures = 0;
static std::filesystem::path folder;

// Loads the text, runs the function and saves. Without an expected text the saved one isn't looked at
static void test(const char* name, const std::string& text, const std::function<void(Config&)>& run,
                 const char* expected = nullptr)
{
    std::fflush(stdout);
    const auto child = fork();
    if (child == 0)
    {
        const auto file = folder / "NativeScaler.ini";
        std::ofstream(file, std::ios::binary) << text;
        setenv("NATIVESCALER_CONFIG", file.c_str(), 1);
        run(ns::config());
        EXPECT(ns::config().SaveIni());
        if (const auto saved = read(file); expected && saved != expected)
        {
            std::printf("     saved:\n%s\n     expected:\n%s\n", saved.c_str(), expected);
            failed = true;
        }
        std::fflush(stdout);
        _exit(failed);
    }
    int status = 1;
    waitpid(child, &status, 0);
    std::printf("%s %s\n", status == 0 ? "ok  " : "FAIL", name);
    failures += status != 0;
}
static const auto nothing = [](Config&) {};

int main(int argc, char** argv)
{
    if (argc == 3 && std::string_view(argv[1]) == "resave")
        return resave(argv[2]);

    char name[] = "/tmp/testconfig-XXXXXX";
    if (!mkdtemp(name))
        return 2;
    folder = name;

    test("the default is saved as auto", "[CAS]\nContrast=0.0\nMotionSharpness=0.2\nEnabled=false\n[Menu]\nShortcutKey=0x2d\n",
         nothing, "[CAS]\nContrast=auto\nMotionSharpness=auto\nEnabled=auto\n[Menu]\nShortcutKey=auto\n");
    test("anything else as OptiScaler writes it", "[CAS]\nContrast=0.5\nEnabled=TRUE\n[Menu]\nShortcutKey=36\nFpsShortcutKey=-1\nTheme=Modern\n",
         nothing, "[CAS]\nContrast=0.500000\nEnabled=true\n[Menu]\nShortcutKey=0x24\nFpsShortcutKey=-1\nTheme=modern\n");
    test("options without a default are always saved",
         "[InitFlags]\nHDR=false\n[Menu]\nScale=1.0\n[CAS]\nDADepthScale=35\n[OutputScaling]\nDownscaler=0\n"
         "[Libraries]\nFfxVkSRPath=C:\\ffx\n",
         nothing,
         "[InitFlags]\nHDR=false\n[Menu]\nScale=1.000000\n[CAS]\nDADepthScale=35.000000\n[OutputScaling]\nDownscaler=0\n"
         "[Libraries]\nFfxVkSRPath=C:\\ffx\n");
    test("set back to the default in the menu", "[CAS]\nEnabled = true\n[Menu]\nFpsScale=2\n",
         [](Config& c) {
             c.RcasEnabled = false;
             c.FpsScale.reset();
             c.Sharpness = 0.4f; // isn't in the file and has no reason to be
         },
         "[CAS]\nEnabled = auto\n[Menu]\nFpsScale=auto\n");
    test("a new option goes into its section", "[Menu]\nTheme=light\n\n; about CAS\n[CAS]\nContrast=auto\n",
         [](Config& c) { c.MenuAccentColorG = 0.5f; },
         "[Menu]\nTheme=light\nAccentColorG = 0.500000\n\n; about CAS\n[CAS]\nContrast=auto\n");
    test("line endings, comments and what isn't ours stay",
         "\xEF\xBB\xBF; top\r\n[ FrameGen ] ; here too\r\nEnabled=true\r\n\r\n# note\r\n[cas] x\r\n  enabled =  true\r\nfoo\r\nbar=1;2\r\n",
         [](Config& c) {
             EXPECT(c.RcasEnabled.value_or_default());
             c.RcasEnabled = false;
         },
         "\xEF\xBB\xBF; top\r\n[ FrameGen ] ; here too\r\nEnabled=true\r\n\r\n# note\r\n[cas] x\r\n  enabled =  auto\r\nfoo\r\nbar=1;2\r\n");
    test("the last of two counts", "[CAS]\nContrast=1\n[Menu]\nBlur=false\n[CAS]\nContrast=2\n",
         [](Config& c) {
             EXPECT(c.Contrast.value_or_default() == 2.0f);
             c.Contrast = 1.5f;
         },
         "[CAS]\nContrast=1.500000\n[Menu]\nBlur=false\n[CAS]\nContrast=1.500000\n");

    test("values that aren't one are the default",
         "[CAS]\nEnabled=1\nContrast=0.5x\nBabaModel=1.5\nMotionThreshold=nan\n[OutputScaling]\nDownscaler=9\n[Sharpness]\nShader=x\n"
         "[Menu]\nTheme=x\nLightTheme=true\n[Log]\nLogLevel=99999999999\n",
         [](Config& c) {
             EXPECT(!c.RcasEnabled.has_value() && !c.Contrast.has_value() && !c.BabaNeuralModel.has_value());
             EXPECT(!c.MotionThreshold.has_value() && !c.LogLevel.has_value());
             EXPECT(c.OutputScalingDownscaler.value_or_default() == ns::Scaler::FSR1);
             EXPECT(c.SharpnessShader.value_or_default() == ns::SharpenShader::RCAS);
             EXPECT(c.Theme.value_or_default() == ns::MenuTheme::Dark);
         },
         "[CAS]\nEnabled=auto\nContrast=auto\nBabaModel=auto\nMotionThreshold=auto\n[OutputScaling]\nDownscaler=auto\n"
         "[Sharpness]\nShader=auto\n[Menu]\nTheme=auto\n[Log]\nLogLevel=auto\n");
    test("ranges", "[Menu]\nScale=9\nHeight=1\nFpsOverlayType=99\nFpsOverlayPos=-1\nFpsOverlayBGColor=0x1FFFFFF\n[Sharpness]\nSharpness=-1\n",
         [](Config& c) { EXPECT(c.FpsOverlayType.value_or_default() == ns::FpsOverlay_Custom); },
         "[Menu]\nScale=2.000000\nHeight=300.000000\nFpsOverlayType=7\nFpsOverlayPos=6\nFpsOverlayBGColor=0xffffff\n"
         "[Sharpness]\nSharpness=0.000000\n");
    test("sampler overrides out of range are off", "[Anisotropy]\nAnisotropyOverride=32\n[Mipmap]\nMipmapBiasOverride=-15.5\n", nothing,
         "[Anisotropy]\nAnisotropyOverride=auto\n[Mipmap]\nMipmapBiasOverride=auto\n");
    test("and saved when they aren't, 0 too", "[Anisotropy]\nAnisotropyOverride=16\n[Mipmap]\nMipmapBiasOverride=0\n", nothing,
         "[Anisotropy]\nAnisotropyOverride=16\n[Mipmap]\nMipmapBiasOverride=0.000000\n");
    test("an OptiSharpen model that no longer exists", "[CAS]\nOptiSharpenModel=3\nOptiSharpenTexture=9\n", nothing,
         "[CAS]\nOptiSharpenModel=2\nOptiSharpenTexture=3.000000\n");
    test("scalers that no longer exist", "[OutputScaling]\nDownscaler=6\n", nothing, "[OutputScaling]\nDownscaler=4\n");

    test("frame generation, and OptiScaler's choices that aren't here stay",
         "[FrameGen]\nEnabled=false\nFGInput=upscaler\nFGOutput=FSRFG\nFGNvngxReplacement=Nukems\n[FlipMeter]\nInterpolationCount=9\n"
         "[Menu]\nFGShortcutKey=-1\n",
         [](Config& c) { EXPECT(c.FGInput.value_or_default() == "upscaler" && c.FGFlipMeterInterpolationCount.value_or_default() == 1); },
         "[FrameGen]\nEnabled=false\nFGInput=upscaler\nFGOutput=FSRFG\nFGNvngxReplacement=Nukems\n[FlipMeter]\nInterpolationCount=auto\n"
         "[Menu]\nFGShortcutKey=-1\n");
    test("LightTheme becomes Theme", "[Menu]\nBlur=false\n\n; old\nLightTheme=true\n\n; next\n[CAS]\n",
         [](Config& c) { EXPECT(c.Theme.value_or_default() == ns::MenuTheme::Light); },
         "[Menu]\nBlur=false\n\n; dark, light or modern - Default (auto) is dark\nTheme = light\n\n; next\n[CAS]\n");
    test("but not over a Theme", "[Menu]\nTheme=modern\nLightTheme=true\n", nothing, "[Menu]\nTheme=modern\n");
    test("ToggleKey becomes ShortcutKey", "[Menu]\nToggleKey=Home\nShortcutKey=auto\n", nothing, "[Menu]\nShortcutKey=0x24\n");
    test("PQ without sRGB, and the color space stays as it was", "[FSR]\nFsrNonLinearPQ=true\nFsrNonLinearSRGB=true\nFsrNonLinearColorSpace=auto\n",
         [](Config& c) { EXPECT(c.FsrNonLinearColorSpace.value_or_default()); },
         "[FSR]\nFsrNonLinearPQ=true\nFsrNonLinearSRGB=auto\nFsrNonLinearColorSpace=auto\n");

    test("plugins write what they like", "[Plugin.A]\nx=1\n; y\ny=2\n\n[Plugin.B]\nz=1\n\n[Menu]\nBlur=auto\n",
         [](Config&) {
             EXPECT(ns::ini::get("plugin.a", "X") == "1");
             ns::ini::set("Plugin.A", "x", "false");
             ns::ini::remove("Plugin.A", "y");
             ns::ini::remove("Plugin.B", "z");
             ns::ini::set("Plugin.C", "w", "0.5");
         },
         "[Plugin.A]\nx=false\n\n[Menu]\nBlur=auto\n\n[Plugin.C]\nw = 0.5\n");
    test("the overlay's code", "[Menu]\nFpsOverlayType=5\nFpsScale=1.5\n",
         [](Config& c) {
             const auto code = c.ExportOverlaySettings();
             c.FpsScale.reset();
             c.FpsOverlayAlpha = 0.1f;
             EXPECT(c.ImportOverlaySettings(code) && c.FpsScale.value_or(0.0f) == 1.5f && !c.FpsOverlayAlpha.has_value());
             EXPECT(c.ApplyOverlaySettings("Alpha=0.9;Type=3;"));
         },
         "[Menu]\nFpsOverlayType=3\nFpsScale=auto\n\n; FPS Overlay background alpha\n; 0.0 to 1.0 - Default (auto) is 0.45\n"
         "FpsOverlayAlpha = 0.900000\n");

    std::string first;
    test("a new file", "", nothing);
    first = read(folder / "NativeScaler.ini");
    test("which stays the same", first, nothing, first.c_str());
    test("and only has auto", first, [&](Config&) {
        std::istringstream lines(first);
        int options = 0;
        for (std::string line; std::getline(lines, line);)
            if (const auto value = line.find('='); value != std::string::npos && line[0] != ';')
            {
                options++;
                EXPECT(line.substr(value) == "=auto");
            }
        EXPECT(options > 100);
    });

    std::filesystem::remove_all(folder);
    std::printf("%d failed\n", failures);
    return failures != 0;
}
