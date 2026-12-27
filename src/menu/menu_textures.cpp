#include "menu/menu_textures.hpp"
#include "core/config.hpp"
#include "layer/sampler_overrides.hpp"
#include "menu/menu_theme.hpp"
#include "menu/menu_widgets.hpp"

#include <imgui_modern_theme.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <string>

namespace ns::menu
{
namespace
{
// Only set by their buttons
bool _showMipmapCalcWindow = false;
float _mipBias = 0.0f;
float _mipBiasCalculated = 0.0f;
int _mipmapUpscalerQuality = 0;
float _mipmapUpscalerRatio = 0.0f;
uint32_t _displayWidth = 0;
uint32_t _renderWidth = 0;
} // namespace

void RenderApiAndTextureSettings(bool upscalerActive)
{
    auto config = &ns::config();

    // MIPMAP BIAS & Anisotropy -----------------------------
    if (ScopedCard::Shows("mipmap"))
    {
        ScopedCard card { "Mipmap Bias" };
        ScopedID sectionId { "Mipmap Bias" };
        if (config->MipmapBiasOverride.has_value() && _mipBias == 0.0f)
            _mipBias = config->MipmapBiasOverride.value();

        ImGui::SliderFloat("Mipmap Bias##2", &_mipBias, -15.0f, 15.0f, "%.6f");
        ShowTooltip("Can help with blurry textures in broken games\n"
                    "Negative values will make textures sharper\n"
                    "Positive values will make textures more blurry\n\n"
                    "Has a small performance impact");

        ImGui::BeginDisabled(!config->MipmapBiasOverride.has_value());
        {
            ImGui::BeginDisabled(config->MipmapBiasScaleOverride.has_value() &&
                                 config->MipmapBiasScaleOverride.value());
            {
                bool mbFixed = config->MipmapBiasFixedOverride.value_or_default();
                if (ImGui::Checkbox("MB Fixed Override", &mbFixed))
                {
                    config->MipmapBiasScaleOverride.reset();
                    config->MipmapBiasFixedOverride = mbFixed;
                }

                ShowTooltip("Apply same override value to all textures");
            }
            ImGui::EndDisabled();

            ImGui::SameLine(0.0f, 6.0f);

            ImGui::BeginDisabled(config->MipmapBiasFixedOverride.has_value() &&
                                 config->MipmapBiasFixedOverride.value());
            {
                bool mbScale = config->MipmapBiasScaleOverride.value_or_default();
                if (ImGui::Checkbox("MB Scale Override", &mbScale))
                {
                    config->MipmapBiasFixedOverride.reset();
                    config->MipmapBiasScaleOverride = mbScale;
                }

                ShowTooltip("Apply override value as scale multiplier\n"
                            "When using scale mode, please use positive\n"
                            "override values to increase sharpness!");
            }
            ImGui::EndDisabled();

            bool mbAll = config->MipmapBiasOverrideAll.value_or_default();
            if (ImGui::Checkbox("MB Override All Textures", &mbAll))
                config->MipmapBiasOverrideAll = mbAll;

            ShowTooltip("Override all textures mipmap values\n"
                        "Normally NativeScaler only overrides\n"
                        "below zero mipmap values!");
        }
        ImGui::EndDisabled();

        ImGui::BeginDisabled(config->MipmapBiasOverride.has_value() &&
                             config->MipmapBiasOverride.value() == _mipBias);
        {
            if (ImGui::Button("Set"))
            {
                config->MipmapBiasOverride = _mipBias;
                sampler_overrides::reset_last_mip_bias();
            }
        }
        ImGui::EndDisabled();

        ImGui::SameLine(0.0f, 6.0f);

        ImGui::BeginDisabled(!config->MipmapBiasOverride.has_value());
        {
            if (ImGui::Button("Reset"))
            {
                config->MipmapBiasOverride.reset();
                _mipBias = 0.0f;
                sampler_overrides::reset_last_mip_bias();
            }
        }
        ImGui::EndDisabled();

        if (upscalerActive)
        {
            ImGui::SameLine(0.0f, 6.0f);

            if (ImGui::Button("Calculate Mipmap Bias"))
                _showMipmapCalcWindow = true;
        }

        const auto last = sampler_overrides::last_mip_bias();
        if (config->MipmapBiasOverride.has_value())
        {
            if (config->MipmapBiasFixedOverride.value_or_default())
            {
                ImGui::Text("Current : %.3f / %.3f, Target: %.3f", last.lowest, last.highest,
                            config->MipmapBiasOverride.value());
            }
            else if (config->MipmapBiasScaleOverride.value_or_default())
            {
                ImGui::Text("Current : %.3f / %.3f, Target: Base * %.3f", last.lowest, last.highest,
                            config->MipmapBiasOverride.value());
            }
            else
            {
                ImGui::Text("Current : %.3f / %.3f, Target: Base + %.3f", last.lowest, last.highest,
                            config->MipmapBiasOverride.value());
            }
        }
        else
        {
            ImGui::Text("Current : %.3f / %.3f", last.lowest, last.highest);
        }

        ImGui::Text("Will be applied after RESOLUTION/PRESET change !!!");
    }

    if (ScopedCard::Shows("anisotropy"))
    {
        ScopedCard card { "Anisotropic Filtering" };
        ScopedID sectionId { "Anisotropic Filtering" };
        ImGui::PushItemWidth(65.0f * theme::Scale());

        auto selectedAF =
            config->AnisotropyOverride.has_value() ? std::to_string(config->AnisotropyOverride.value()) : "Auto";
        if (ModernTheme::IsActive())
        {
            // Auto, 1, 2, 4, 8, 16
            const int value = config->AnisotropyOverride.value_or(0);
            const int step = value <= 0 ? 0 : (int) std::bit_width((unsigned int) value);
            const int newStep =
                std::clamp(step + ModernTheme::SpinBox("Force Anisotropic Filtering", selectedAF.c_str()), 0, 5);

            if (newStep != step)
            {
                if (newStep == 0)
                    config->AnisotropyOverride.reset();
                else
                    config->AnisotropyOverride = 1 << (newStep - 1);
            }
        }
        else if (ImGui::BeginCombo("Force Anisotropic Filtering", selectedAF.c_str()))
        {
            if (ImGui::Selectable("Auto", !config->AnisotropyOverride.has_value()))
                config->AnisotropyOverride.reset();

            if (ImGui::Selectable("1", config->AnisotropyOverride.value_or(0) == 1))
                config->AnisotropyOverride = 1;

            if (ImGui::Selectable("2", config->AnisotropyOverride.value_or(0) == 2))
                config->AnisotropyOverride = 2;

            if (ImGui::Selectable("4", config->AnisotropyOverride.value_or(0) == 4))
                config->AnisotropyOverride = 4;

            if (ImGui::Selectable("8", config->AnisotropyOverride.value_or(0) == 8))
                config->AnisotropyOverride = 8;

            if (ImGui::Selectable("16", config->AnisotropyOverride.value_or(0) == 16))
                config->AnisotropyOverride = 16;

            ImGui::EndCombo();
        }

        ImGui::PopItemWidth();

        bool afComp = config->AnisotropyModifyComp.value_or_default();
        if (ImGui::Checkbox("Modify Compare", &afComp))
            config->AnisotropyModifyComp = afComp;

        ShowTooltip("Update comparison filters");

        ImGui::SameLine(0.0f, 6.0f);

        bool afMinMax = config->AnisotropyModifyMinMax.value_or_default();
        if (ImGui::Checkbox("Modify Min/Max", &afMinMax))
            config->AnisotropyModifyMinMax = afMinMax;

        ShowTooltip("Update min/max filters");

        bool afSkipPoint = config->AnisotropySkipPointFilter.value_or_default();
        if (ImGui::Checkbox("Skip Point Filters", &afSkipPoint))
            config->AnisotropySkipPointFilter = afSkipPoint;

        ShowTooltip("Skip updating of point filters");

        ImGui::Text("Will might be applied after RESOLUTION/PRESET change !!!");
    }
}

void CloseMipmapBiasWindow() { _showMipmapCalcWindow = false; }

void RenderMipmapBiasWindow(const upscaler::Status& currentFeature, bool upscalerActive, ImGuiWindowFlags flags)
{
    auto config = &ns::config();
    const auto& io = ImGui::GetIO();

    // What the upscaler and output scaling make together
    const auto displayWidth = [&]() {
        const float ratio =
            config->OutputScalingEnabled.value_or_default() ? config->OutputScalingMultiplier.value_or_default() : 1.0f;
        return static_cast<uint32_t>((float) currentFeature.display.width * ratio);
    };

    if (_showMipmapCalcWindow && upscalerActive)
    {
        auto posX = (io.DisplaySize.x - 450.0f) / 2.0f;
        auto posY = (io.DisplaySize.y - 200.0f) / 2.0f;

        ImGui::SetNextWindowPos(ImVec2 { posX, posY }, ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2 { 450.0f, 200.0f }, ImGuiCond_FirstUseEver);

        if (_displayWidth == 0)
        {
            _displayWidth = displayWidth();

            _renderWidth = static_cast<uint32_t>(_displayWidth / 3.0f);
            _mipmapUpscalerQuality = 0;
            _mipmapUpscalerRatio = 3.0f;
            _mipBiasCalculated = std::log2((float) _renderWidth / (float) _displayWidth);
        }

        if (ImGui::Begin("Mipmap Bias", nullptr, flags))
        {
            if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_AnyWindow))
                ImGui::SetWindowFocus();

            if (ImGui::InputScalar("Display Width", ImGuiDataType_U32, &_displayWidth, NULL, NULL, "%u"))
            {
                if (_displayWidth == 0)
                    _displayWidth = displayWidth();

                _renderWidth = static_cast<uint32_t>(_displayWidth / _mipmapUpscalerRatio);
                _mipBiasCalculated = std::log2((float) _renderWidth / (float) _displayWidth);
            }

            const char* q[] = { "Ultra Performance", "Performance", "Balanced", "Quality", "Ultra Quality", "DLAA" };
            float fr[] = { 3.0f, 2.0f, 1.7f, 1.5f, 1.3f, 1.0f };
            auto configQ = _mipmapUpscalerQuality;

            const char* selectedQ = q[configQ];

            ImGui::BeginDisabled(config->UpscaleRatioOverrideEnabled.value_or_default());

            if (ImGui::BeginCombo("Upscaler Quality", selectedQ))
            {
                for (int n = 0; n < 6; n++)
                {
                    if (ImGui::Selectable(q[n], (_mipmapUpscalerQuality == n)))
                    {
                        _mipmapUpscalerQuality = n;

                        float ov = -1.0f;

                        if (config->QualityRatioOverrideEnabled.value_or_default())
                        {
                            switch (n)
                            {
                            case 0:
                                ov = config->QualityRatio_UltraPerformance.value_or(-1.0f);
                                break;

                            case 1:
                                ov = config->QualityRatio_Performance.value_or(-1.0f);
                                break;

                            case 2:
                                ov = config->QualityRatio_Balanced.value_or(-1.0f);
                                break;

                            case 3:
                                ov = config->QualityRatio_Quality.value_or(-1.0f);
                                break;

                            case 4:
                                ov = config->QualityRatio_UltraQuality.value_or(-1.0f);
                                break;
                            }
                        }

                        if (ov > 0.0f)
                            _mipmapUpscalerRatio = ov;
                        else
                            _mipmapUpscalerRatio = fr[n];

                        _renderWidth = static_cast<uint32_t>(_displayWidth / _mipmapUpscalerRatio);
                        _mipBiasCalculated = std::log2((float) _renderWidth / (float) _displayWidth);
                    }
                }

                ImGui::EndCombo();
            }

            ImGui::EndDisabled();

            auto minLimit = config->ExtendedLimits.value_or_default() ? 0.1f : 1.0f;
            auto maxLimit = config->ExtendedLimits.value_or_default() ? 6.0f : 3.0f;
            if (ImGui::SliderFloat("Upscaler Ratio", &_mipmapUpscalerRatio, minLimit, maxLimit, "%.2f"))
            {
                _renderWidth = static_cast<uint32_t>(_displayWidth / _mipmapUpscalerRatio);
                _mipBiasCalculated = std::log2((float) _renderWidth / (float) _displayWidth);
            }

            if (ImGui::InputScalar("Render Width", ImGuiDataType_U32, &_renderWidth, NULL, NULL, "%u"))
                _mipBiasCalculated = std::log2((float) _renderWidth / (float) _displayWidth);

            ImGui::SliderFloat("Mipmap Bias", &_mipBiasCalculated, -15.0f, 0.0f, "%.6f");

            // BOTTOM LINE
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::SameLine();
            ImGui::Spacing();

            constexpr float spacing = 6.0f;
            const float buttonsWidth = ImGui::CalcTextSize("Use Value").x + ImGui::CalcTextSize("Close").x +
                                       ImGui::GetStyle().FramePadding.x * 5.0f + spacing; // 2 sides * 2 buttons + 1

            float avail = ImGui::GetContentRegionAvail().x;
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - buttonsWidth);

            if (ImGui::Button("Use Value"))
            {
                _mipBias = _mipBiasCalculated;
                _showMipmapCalcWindow = false;
            }

            ImGui::SameLine(0.0f, spacing);

            if (ImGui::Button("Close"))
                _showMipmapCalcWindow = false;

            ImGui::Spacing();
            ImGui::Separator();
        }
        ImGui::End();
    }
}
} // namespace ns::menu
