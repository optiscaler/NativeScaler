#include "menu/menu_post.hpp"
#include "core/config.hpp"
#include "menu/menu_theme.hpp"
#include "menu/menu_widgets.hpp"

#include <algorithm>
#include <string>
#include <type_traits>
#include <vector>

namespace ns::menu
{
namespace
{
template <typename T> struct MenuOption
{
    T value;
    std::string label;
    std::string tooltip;
    bool disabled = false;
    bool hidden = false;

    MenuOption& set_disabled(bool condition, const std::string& reason = "")
    {
        if (condition)
        {
            disabled = true;
            if (!reason.empty())
                tooltip = reason;
        }
        return *this;
    }
};

template <typename T>
void PopulateCombo(const std::string& name, T& currentValue, const std::vector<MenuOption<T>>& options)
{
    // Find the label for the currently selected item
    std::string preview = "Unknown";
    for (const auto& opt : options)
    {
        if (opt.value == currentValue)
        {
            preview = opt.label;
            break;
        }
    }

    if (ImGui::BeginCombo(name.c_str(), preview.c_str()))
    {
        for (const auto& opt : options)
        {
            if (opt.hidden)
                continue;

            if (opt.disabled)
                ImGui::BeginDisabled();

            const bool isSelected = currentValue == opt.value;
            if (ImGui::Selectable(opt.label.c_str(), isSelected))
                currentValue = opt.value;

            // Show tooltip for the individual item if it exists
            if (!opt.tooltip.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", opt.tooltip.c_str());

            if (opt.disabled)
                ImGui::EndDisabled();
        }
        ImGui::EndCombo();
    }
}

// Output scaling is only changed by its button
float _ssRatio = 0.0f;
bool _ssEnabled = false;
Scaler _ssDownsampler = Scaler::FSR1;
} // namespace

void RenderActiveImageSettings(const upscaler::Status& currentFeature)
{
    auto config = &ns::config();

    // SHARPNESS -----------------------------
    SectionTitle("Sharpness");

    if (bool overrideSharpness = config->OverrideSharpness.value_or_default();
        ImGui::Checkbox("Override", &overrideSharpness))
        config->OverrideSharpness = overrideSharpness;
    ShowTooltip("Ignores the value sent by the game\n"
                "and uses the value set below");

    ImGui::SameLine(0.0f, 16.0f * theme::Scale());

    if (currentFeature.sharpness > 0.0f)
        ImGui::TextDisabled("(Current: %.3f)", currentFeature.sharpness);
    else
        ImGui::TextDisabled("(Current: disabled)");

    ImGui::BeginDisabled(!config->OverrideSharpness.value_or_default());

    float sharpness = config->Sharpness.value_or_default();

    if (ImGui::SliderFloat("Strength", &sharpness, 0.0f, 1.0f))
        config->Sharpness = sharpness;

    ImGui::EndDisabled();

    // RCAS
    const bool currentRcasEnabled = config->RcasEnabled.value_or_default();
    const auto currentShader = config->SharpnessShader.value_or_default();

    int selectedMode = 0; // 0 = Upscaler's Default
    if (currentRcasEnabled)
    {
        if (currentShader == SharpenShader::RCAS)
            selectedMode = 1;
        else if (currentShader == SharpenShader::DepthAware)
            selectedMode = 2;
        else if (currentShader == SharpenShader::DepthAwareDAS)
            selectedMode = 3;
        else if (currentShader == SharpenShader::BabaNeural)
            selectedMode = 4;
        else if (currentShader == SharpenShader::OptiSharpen)
            selectedMode = 5;
    }

    const char* sharpenModes[] = { "Upscaler's default", "RCAS",          "Depth Aware (RCAS)",
                                   "Depth Aware (DAS)",  "Neural (BaBa)", "OptiSharpen" };

    if (ImGui::Combo("Method", &selectedMode, sharpenModes, IM_ARRAYSIZE(sharpenModes)))
    {
        if (selectedMode == 0)
        {
            config->RcasEnabled = false;
        }
        else
        {
            config->RcasEnabled = true;
            if (selectedMode == 1)
                config->SharpnessShader = SharpenShader::RCAS;
            else if (selectedMode == 2)
                config->SharpnessShader = SharpenShader::DepthAware;
            else if (selectedMode == 3)
                config->SharpnessShader = SharpenShader::DepthAwareDAS;
            else if (selectedMode == 4)
                config->SharpnessShader = SharpenShader::BabaNeural;
            else if (selectedMode == 5)
                config->SharpnessShader = SharpenShader::OptiSharpen;
        }
    }

    ShowTooltip("Select the sharpening filter to apply.\n\n"
                "Upscaler's default: Uses the sharpening provided by the upscaler.\n"
                "RCAS: AMD's RCAS, modified for Contrast and MAS.\n"
                "Depth Aware: Smarter sharpening with fewer artifacts (heavier).\n"
                "Neural (BaBa): Small neural network from the BaBa ReShade shaders. Only changes the luma and\n"
                "skips aliased edges and fireflies. 0.5 strength is the default intensity of the ReShade shader.\n"
                "OptiSharpen: Small neural network trained for OptiScaler. Only changes the luma, works the same\n"
                "for SDR and HDR. 0.5 strength is the trained strength.\n"
                "Neural shaders use RCAS when their shader isn't available for the current API.\n\n"
                "By default uses a sharpening value provided by the game.\n"
                "Select 'Override' under 'Sharpness' and adjust the slider to change it.");

    // Only show MAS and Advanced parameters if a custom sharpness mode is active
    if (selectedMode != 0)
    {
        ImGui::Spacing();

        if (bool overrideMotionSharpness = config->MotionSharpnessEnabled.value_or_default();
            ImGui::Checkbox("Enable Motion Adaptive Sharpness", &overrideMotionSharpness))
            config->MotionSharpnessEnabled = overrideMotionSharpness;
        ShowTooltip("Enables sharpness adjustments according to the motion");

        // Shared by the DA and Neural shaders
        auto ClampOutputCheckbox = [config]()
        {
            if (bool clamp = config->DAClampOutput.value_or_default(); ImGui::Checkbox("Clamp Output", &clamp))
            {
                if (clamp)
                    config->DAClampOutput = true;
                else
                    config->DAClampOutput.reset();
            }

            ShowTooltip("Clamps the final image to the [0, 1] range.\n\n"
                        "Prevents overshoot artifacts such as bright halos or negative colors.\n"
                        "Recommended for LDR pipelines; optional for HDR depending on tone-mapping.\n\n"
                        "Off when not set, games that report SDR can still send HDR color");
        };

        if (config->SharpnessShader.value_or_default() == SharpenShader::BabaNeural)
        {
            if (bool overrideMSDebug = config->MotionSharpnessDebug.value_or_default();
                ImGui::Checkbox("MAS Debug", &overrideMSDebug))
                config->MotionSharpnessDebug = overrideMSDebug;

            ShowTooltip("Areas that are more red will have more sharpness applied\n"
                        "Green areas will get reduced sharpness");

            if (auto ch = ScopedCollapsingHeader("Neural Sharpening Parameters"); ch.IsHeaderOpen())
            {
                ScopedIndent indent {};
                ImGui::Spacing();

                const char* babaModels[] = { "Model A (standard)", "Model B (edge-enhanced)" };
                int babaModel = std::clamp(config->BabaNeuralModel.value_or_default(), 0, 1);

                if (ImGui::Combo("Neural Model", &babaModel, babaModels, IM_ARRAYSIZE(babaModels)))
                    config->BabaNeuralModel = babaModel;

                ShowTooltip("Model A: Standard sharpening.\n"
                            "Model B: Edge-enhanced.");

                float edgeResponse = config->BabaNeuralEdgeResponse.value_or_default();
                if (ImGui::SliderFloat("Edge Response", &edgeResponse, -1.0f, 1.0f, "%.2f",
                                       ImGuiSliderFlags_AlwaysClamp))
                    config->BabaNeuralEdgeResponse = edgeResponse;

                ShowTooltip("Controls how the sharpening adapts to the detected edges.\n\n"
                            "Negative values smooth the edges.\n"
                            "Positive values enhance the edges.\n"
                            "0 is uniform.");

                const char* babaViews[] = { "Normal", "Sharpening map", "Residual map" };
                int babaView = std::clamp(config->BabaNeuralDebugView.value_or_default(), 0, 2);

                if (ImGui::Combo("Debug View", &babaView, babaViews, IM_ARRAYSIZE(babaViews)))
                    config->BabaNeuralDebugView = babaView;

                ShowTooltip("Normal: The final image.\n"
                            "Sharpening map: The sharpening that gets applied, plain gray means no change.\n"
                            "Residual map: Where the network wants to change the image.");

                ClampOutputCheckbox();

                if (ImGui::Button("Reset Neural Values"))
                {
                    config->BabaNeuralModel.reset();
                    config->BabaNeuralEdgeResponse.reset();
                    config->BabaNeuralDebugView.reset();
                }
            }
        }
        else if (config->SharpnessShader.value_or_default() == SharpenShader::OptiSharpen)
        {
            if (bool overrideMSDebug = config->MotionSharpnessDebug.value_or_default();
                ImGui::Checkbox("MAS Debug", &overrideMSDebug))
                config->MotionSharpnessDebug = overrideMSDebug;

            ShowTooltip("Areas that are more red will have more sharpness applied\n"
                        "Green areas will get reduced sharpness");

            const char* optiModels[] = { "Natural D10", "B50-E1", "Crisp D10 p50" };
            int optiModel = std::clamp(config->OptiSharpenModel.value_or_default(), 0, IM_ARRAYSIZE(optiModels) - 1);

            if (ImGui::Combo("Model", &optiModel, optiModels, IM_ARRAYSIZE(optiModels)))
                config->OptiSharpenModel = optiModel;

            ShowTooltip("Natural D10\n"
                        "Balanced sharpening with a natural look.\n"
                        "Trained on HDR photos and synthetic scenes with simulated TAA.\n\n"
                        "B50-E1\n"
                        "Fewer dark outlines and a higher strength range.\n"
                        "Trained using a blend of Natural-V4p2 and a DLSS M teacher.\n\n"
                        "Crisp D10 p50\n"
                        "Stronger sharpening for a crisper image.\n"
                        "Trained on the same data as Natural, with sharper targets.");

            const auto& style = ImGui::GetStyle();
            const float spacing = style.ItemInnerSpacing.x;
            const float buttonsWidth = ImGui::CalcTextSize("Light").x + ImGui::CalcTextSize("Strong").x +
                                       style.FramePadding.x * 4.0f + spacing * 2.0f;
            float texture = config->OptiSharpenTexture.value_or_default();

            // The preset buttons take part of the row, the label stays in line with the other ones
            ImGui::BeginGroup();
            ImGui::SetNextItemWidth(ImGui::CalcItemWidth() - buttonsWidth);
            if (ImGui::SliderFloat("##TextureStrength", &texture, 0.0f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp))
                config->OptiSharpenTexture = texture;

            ImGui::SameLine(0.0f, spacing);
            if (ImGui::Button("Light"))
                config->OptiSharpenTexture = 1.5f;

            ImGui::SameLine(0.0f, spacing);
            if (ImGui::Button("Strong"))
                config->OptiSharpenTexture = 2.9f;

            ImGui::SameLine(0.0f, spacing);
            ImGui::TextUnformatted("Texture Strength");
            ImGui::EndGroup();

            ShowTooltip("Brings out fine texture on top of the sharpening.\n"
                        "Doesn't depend on Strength, it also works when that's 0.\n\n"
                        "0 is off, 1.5 is light, 2.9 is strong.");

            if (auto ch = ScopedCollapsingHeader("OptiSharpen Parameters"); ch.IsHeaderOpen())
            {
                ScopedIndent indent {};
                ImGui::Spacing();

                const char* optiViews[] = { "Normal", "Sharpening map", "Change magnitude" };
                int optiView = std::clamp(config->OptiSharpenDebugView.value_or_default(), 0, 2);

                if (ImGui::Combo("Debug View", &optiView, optiViews, IM_ARRAYSIZE(optiViews)))
                    config->OptiSharpenDebugView = optiView;

                ShowTooltip("Normal: The final image.\n"
                            "Sharpening map: The relative luma change, plain gray means no change.\n"
                            "Change magnitude: How much each pixel changes, black means no change.");

                ClampOutputCheckbox();

                if (ImGui::Button("Reset OptiSharpen Values"))
                {
                    config->OptiSharpenModel.reset();
                    config->OptiSharpenDebugView.reset();
                    config->OptiSharpenTexture.reset();
                }
            }
        }
        else if (config->SharpnessShader.value_or_default() != SharpenShader::RCAS)
        {
            if (bool overrideMSDebug = config->MotionSharpnessDebug.value_or_default();
                ImGui::Checkbox("DA + MAS Debug", &overrideMSDebug))
                config->MotionSharpnessDebug = overrideMSDebug;

            ShowTooltip("Enable DA + MAS debug views\n"
                        "Blue tint for DA detected edges\n\n"
                        "More red areas will have more sharpness applied\n"
                        "Green areas will get reduced sharpness");

            if (auto ch = ScopedCollapsingHeader("Advanced DA Parameters"); ch.IsHeaderOpen())
            {
                ScopedIndent indent {};
                ImGui::Spacing();

                ClampOutputCheckbox();

                // No input has linear depth, that would have other limits
                float depthBias = config->DADepthBias.value_or_default();
                if (ImGui::SliderFloat("Depth Bias", &depthBias, 0.0001f, 0.003f, "%.4f"))
                    config->DADepthBias = depthBias;

                ShowTooltip("Ignores small depth differences before edge detection.\n\n"
                            "Higher values reduce flickering and noise from minor depth changes, but may "
                            "soften real geometry edges.\n"
                            "Lower values preserve fine detail but can cause unstable or noisy edge "
                            "detection.");

                float depthScale = config->DADepthScale.value_or_default();
                if (ImGui::SliderFloat("Depth Scale", &depthScale, 25.0f, 400.0f, "%.1f"))
                    config->DADepthScale = depthScale;

                ShowTooltip("Controls how strongly sharpening is reduced across depth edges.\n\n"
                            "Higher values more aggressively prevent sharpening across object boundaries "
                            "(reduces halos).\n"
                            "Lower values allow more sharpening to pass across edges (sharper but "
                            "riskier).");

                if (ImGui::Button("Reset Depth Values"))
                {
                    config->DADepthBias.reset();
                    config->DADepthScale.reset();
                }
            }
        }
        else
        {
            if (bool contrastEnabled = config->ContrastEnabled.value_or_default();
                ImGui::Checkbox("Contrast Enabled", &contrastEnabled))
                config->ContrastEnabled = contrastEnabled;

            ShowTooltip("Controls sharpness at high contrast areas.");

            ImGui::BeginDisabled(!config->ContrastEnabled.value_or_default());

            float contrast = config->Contrast.value_or_default();
            if (ImGui::SliderFloat("Contrast", &contrast, 0.0f, 2.0f, "%.2f"))
                config->Contrast = contrast;

            ShowTooltip("Lowers sharpness at high contrast areas.");

            ImGui::EndDisabled();
        }

        ImGui::Spacing();

        if (auto ch = ScopedCollapsingHeader("Motion Adaptive Sharpness##2"); ch.IsHeaderOpen())
        {
            ScopedIndent indent {};
            ImGui::Spacing();

            ImGui::BeginDisabled(!config->MotionSharpnessEnabled.value_or_default());

            if (config->SharpnessShader.value_or_default() == SharpenShader::RCAS)
            {
                if (bool overrideMSDebug = config->MotionSharpnessDebug.value_or_default();
                    ImGui::Checkbox("MAS Debug", &overrideMSDebug))
                    config->MotionSharpnessDebug = overrideMSDebug;
                ShowTooltip("Areas that are more red will have more sharpness applied\n"
                            "Green areas will get reduced sharpness");
            }

            float motionSharpness = config->MotionSharpness.value_or_default();
            if (ImGui::SliderFloat("MotionSharpness", &motionSharpness, -1.0f, 1.0f, "%.3f"))
                config->MotionSharpness = motionSharpness;

            ShowTooltip("Maximum amount of sharpness that motion can add or remove.\n\n"
                        "Negative values reduce sharpening in motion (recommended).\n"
                        "Positive values increase sharpening in motion.\n\n"
                        "The final adjustment scales with motion and is capped at this value.");

            float motionThreshod = config->MotionThreshold.value_or_default();
            if (ImGui::SliderFloat("MotionThreshod", &motionThreshod, 0.0f, 100.0f, "%.2f"))
                config->MotionThreshold = motionThreshod;

            ShowTooltip("Minimum motion required before motion-based sharpening adjustment begins.\n\n"
                        "Higher values ignore small movements (more stable).\n"
                        "Lower values react to subtle motion (more sensitive).");

            float motionScale = config->MotionScaleLimit.value_or_default();
            if (ImGui::SliderFloat("MotionRange", &motionScale, 0.01f, 100.0f, "%.2f"))
                config->MotionScaleLimit = motionScale;

            ShowTooltip("Defines the motion range over which the effect ramps from zero to full strength.\n\n"
                        "Values above the threshold are mapped into this range.\n"
                        "Larger values make the response smoother and more gradual.\n"
                        "Smaller values make the effect react more quickly and aggressively.");

            ImGui::EndDisabled();

            ImGui::Spacing();
            ImGui::Spacing();
        }
    }
}

void RenderOutputScalingSettings(const upscaler::Status& currentFeature)
{
    auto config = &ns::config();

    // OUTPUT SCALING -----------------------------
    // if motion vectors are not display size
    ImGui::BeginDisabled(!currentFeature.low_res_motion && currentFeature.render.width != currentFeature.display.width);

    SectionTitle("Output Scaling");

    if (_ssRatio == 0.0f)
    {
        _ssRatio = config->OutputScalingMultiplier.value_or_default();
        _ssEnabled = config->OutputScalingEnabled.value_or_default();
        _ssDownsampler = config->OutputScalingDownscaler.value_or_default();
    }

    ImGui::Checkbox("Enable", &_ssEnabled);

    ShowTooltip("Upscales the image internally to a higher output resolution\n"
                "then downscales it back to your display resolution\n\n"
                "Values <1.0 make the upscaler cheaper\n"
                "Values >1.0 make image sharper at the cost of performance\n\n"
                "If greyed out, please check Git Wiki - Unreal Engine tweaks\n\n"
                "Target res and total ratio at the bottom (max. total 3.0!)");

    ImGui::SameLine(0.0f, 6.0f);

    ImGui::BeginDisabled(!_ssEnabled);
    {
        ImGui::PushItemWidth(105.0f * theme::Scale());

        // clang-format off
                std::vector<MenuOption<Scaler>> ds_options = {
                    { Scaler::FSR1, "FSR1",
                        "Default option.\nThe fastest one, good enough up to a ratio of 2.0.\nBicubic is used above that." },
                    { Scaler::Bicubic, "Bicubic",
                        "Smooth, without halos around edges.\nSofter than Lanczos3, but cheaper." },
                    { Scaler::Lanczos3, "Lanczos3",
                        "The sharpest image, but also the heaviest on the GPU.\nCan have slight halos around edges." },
                    { Scaler::Magic, "MAGIC",
                        "The softest image, but with the least moire.\nCheaper than Bicubic." }
                };
        // clang-format on

        const bool isUpsampleRatio = _ssRatio < 1.0f;
        const std::string disabledReason = "Only FSR1 and Bicubic are supported when Ratio is below 1.0.";

        for (auto& opt : ds_options)
        {
            if (isUpsampleRatio && opt.value > Scaler::Bicubic)
                opt.set_disabled(true, opt.tooltip + "\n\n" + disabledReason);
        }

        if (isUpsampleRatio && _ssDownsampler > Scaler::Bicubic)
            _ssDownsampler = Scaler::FSR1;

        PopulateCombo("Downscaler", _ssDownsampler, ds_options);

        ImGui::PopItemWidth();
    }
    ImGui::EndDisabled();

    bool applyEnabled = _ssEnabled != config->OutputScalingEnabled.value_or_default() ||
                        _ssRatio != config->OutputScalingMultiplier.value_or_default() ||
                        _ssDownsampler != config->OutputScalingDownscaler.value_or_default();

    ImGui::BeginDisabled(!applyEnabled);
    if (ImGui::Button("Apply Change"))
    {
        config->OutputScalingEnabled = _ssEnabled;
        config->OutputScalingMultiplier = _ssRatio;

        if (_ssRatio < 1.0f && _ssDownsampler > Scaler::Bicubic)
            _ssDownsampler = Scaler::FSR1;

        config->OutputScalingDownscaler = _ssDownsampler;
    }
    ImGui::EndDisabled();

    ImGui::BeginDisabled(!_ssEnabled || currentFeature.render.width > currentFeature.display.width);
    ImGui::SliderFloat("Ratio", &_ssRatio, 0.5f, 3.0f, "%.2f");
    ImGui::EndDisabled();

    ImGui::Text("Output Scaling is %s, Target Res: %ux%u (%.2f)\nJitter Count: %zu",
                config->OutputScalingEnabled.value_or_default() ? "ENABLED" : "DISABLED",
                (uint32_t) ((float) currentFeature.display.width * _ssRatio),
                (uint32_t) ((float) currentFeature.display.height * _ssRatio),
                (float) currentFeature.display.width * _ssRatio / (float) currentFeature.render.width,
                currentFeature.jitter_count);

    if (!currentFeature.notice.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, StatusWarn());
        ImGui::TextWrapped("%s", currentFeature.notice.c_str());
        ImGui::PopStyleColor();
    }

    ImGui::EndDisabled();
}

void DisableOutputScaling()
{
    config().OutputScalingEnabled = false;
    _ssEnabled = false;
}

void RenderShaderTimes(const upscaler::Status& currentFeature)
{
    if (currentFeature.shader_times.empty())
        return;

    SectionTitle("Per shader GPU times");

    if (ImGui::BeginTable("ShaderTimes", 2, ImGuiTableFlags_SizingFixedSame))
    {
        bool hasExtra = false;
        uint32_t lastInstance = 0;

        for (const auto& [name, time, extra, instance] : currentFeature.shader_times)
        {
            if (extra)
            {
                hasExtra = true;
                continue;
            }

            // Only set with multiple upscalers
            if (instance != lastInstance)
            {
                lastInstance = instance;
                const auto& upscaler = currentFeature.instances[instance - 1];
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextDisabled("Upscaler #%u, %ux%u", instance, upscaler.output.width, upscaler.output.height);
                ImGui::TableNextColumn();
            }

            ImGui::TableNextColumn();
            ImGui::Text("%s", name.c_str());

            ImGui::TableNextColumn();
            ImGui::Text("%7.2f ms", time);
        }

        if (hasExtra)
        {
            ImGui::TableNextRow();
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextDisabled("Extra shaders:");
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", "");
            for (const auto& [name, time, extra, instance] : currentFeature.shader_times)
            {
                if (!extra)
                    continue;

                ImGui::TableNextColumn();
                ImGui::Text("%s", name.c_str());

                ImGui::TableNextColumn();
                ImGui::Text("%7.2f ms", time);
            }
        }

        ImGui::EndTable();
    }
}

void RenderMagnifierSettings(const upscaler::Status&)
{
    auto config = &ns::config();

    // Magnifier -----------------------------
    ImGui::Spacing();
    if (auto ch = ScopedCollapsingHeader("Magnifier"); ch.IsHeaderOpen())
    {
        ScopedIndent indent {};
        ImGui::Spacing();

        bool magnifierEnabled = config->MagnifierEnabled.value_or_default();
        if (ImGui::Checkbox("Enable Magnifier", &magnifierEnabled))
            config->MagnifierEnabled = magnifierEnabled;

        ImGui::BeginDisabled(!magnifierEnabled);

        float magnifierSize = config->MagnifierSize.value_or_default();
        if (ImGui::SliderFloat("Size", &magnifierSize, 5.0f, 50.0f, "%.1f%% of screen"))
            config->MagnifierSize = magnifierSize;

        int zoomFactor = config->MagnifierZoomFactor.value_or_default();
        if (ImGui::SliderInt("Zoom Factor", &zoomFactor, 2, 20, "%dx"))
            config->MagnifierZoomFactor = zoomFactor;

        float borderSize = config->MagnifierBorderSize.value_or_default();
        if (ImGui::SliderFloat("Border Size", &borderSize, 0.0f, 2.0f, "%.2f%% of screen"))
            config->MagnifierBorderSize = borderSize;

        ImGui::Separator();
        ImGui::Text("Positioning");

        bool staticMode = config->MagnifierStaticPosX.has_value() && config->MagnifierStaticPosY.has_value();
        if (staticMode)
        {
            float staticX = config->MagnifierStaticPosX.value();
            if (ImGui::SliderFloat("Static Pos X", &staticX, 0.0f, 100.0f, "%.1f%%"))
                config->MagnifierStaticPosX = staticX;

            float staticY = config->MagnifierStaticPosY.value();
            if (ImGui::SliderFloat("Static Pos Y", &staticY, 0.0f, 100.0f, "%.1f%%"))
                config->MagnifierStaticPosY = staticY;

            if (ImGui::Button("Reset Static Position (Follow Cursor)"))
            {
                config->MagnifierStaticPosX.reset();
                config->MagnifierStaticPosY.reset();
            }
        }
        else
        {
            // Button to initialize static position mode
            if (ImGui::Button("Set Static Position"))
            {
                config->MagnifierStaticPosX = 50.0f;
                config->MagnifierStaticPosY = 50.0f;
            }
            ImGui::SameLine();
            ImGui::TextDisabled("(Currently following cursor)");

            float offsetX = config->MagnifierCursorOffsetX.value_or_default();
            if (ImGui::SliderFloat("Cursor Offset X", &offsetX, -300.0f, 300.0f, "%.0f px"))
                config->MagnifierCursorOffsetX = offsetX;

            float offsetY = config->MagnifierCursorOffsetY.value_or_default();
            if (ImGui::SliderFloat("Cursor Offset Y", &offsetY, -300.0f, 300.0f, "%.0f px"))
                config->MagnifierCursorOffsetY = offsetY;
        }

        ImGui::EndDisabled();
        ImGui::Spacing();
    }
}} // namespace ns::menu
