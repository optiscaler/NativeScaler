// Settings codes of the FPS overlay, from OptiScaler (Config.cpp). A code from there works here and the other way around.

#include "core/config.hpp"
#include "core/log.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstring>
#include <iterator>
#include <sstream>
#include <utility>
#include <vector>

namespace ns
{
namespace
{
// How a key's value is packed in a settings code
enum class OverlayValueType
{
    Bool,
    Index,
    Float,
    Color,
    Text,
};

struct OverlayIniKey
{
    const char* name;
    OverlayValueType type;
};

// The place in here is part of the code's format, new ones go to the end
constexpr OverlayIniKey overlayIniKeys[] = {
    { "OverlaysUseTheme", OverlayValueType::Bool },       { "FpsOverlayPos", OverlayValueType::Index },
    { "FpsOverlayType", OverlayValueType::Index },        { "FpsOverlayHorizontal", OverlayValueType::Bool },
    { "FpsOverlayShowRatio", OverlayValueType::Bool },    { "FpsOverlayCompactLabels", OverlayValueType::Bool },
    { "FpsOverlayRows", OverlayValueType::Text },         { "FpsOverlayFpsRow", OverlayValueType::Index },
    { "FpsOverlayRowSpacing", OverlayValueType::Float },  { "FpsOverlayUpdateInterval", OverlayValueType::Float },
    { "FpsOverlayAlpha", OverlayValueType::Float },       { "FpsScale", OverlayValueType::Float },
    { "FpsOverlayGraphHeight", OverlayValueType::Float }, { "FpsOverlayPosX", OverlayValueType::Float },
    { "FpsOverlayPosY", OverlayValueType::Float },        { "FpsOverlayFont", OverlayValueType::Text },
    { "FpsOverlayFontSize", OverlayValueType::Float },    { "FpsOverlayLetterSpacing", OverlayValueType::Float },
    { "FpsOverlayLabelScale", OverlayValueType::Float },  { "FpsOverlayValueScale", OverlayValueType::Float },
    { "FpsOverlayLabelColor", OverlayValueType::Color },  { "FpsOverlayValueColor", OverlayValueType::Color },
    { "FpsOverlayGraphColor", OverlayValueType::Color },  { "FpsOverlayBGColor", OverlayValueType::Color },
    { "FpsOverlayShadow", OverlayValueType::Index },      { "FpsOverlayShadowStrength", OverlayValueType::Float },
    { "FpsOverlayShadowColor", OverlayValueType::Color }, { "FpsOverlayRounding", OverlayValueType::Float },
    { "FpsOverlayHideAverages", OverlayValueType::Bool }, { "FpsOverlayHideApi", OverlayValueType::Bool },
    { "FpsOverlayHideUpscaler", OverlayValueType::Bool },
};

// The code: a versioned prefix and, as base64, the keys that differ from their defaults, each as its place in
// overlayIniKeys and its value packed
constexpr std::string_view overlayCodePrefix = "OptiOverlay1:";
constexpr std::string_view overlayKeyPrefix = "FpsOverlay";

std::string_view OverlayCodeKey(std::string_view key)
{
    if (key.starts_with(overlayKeyPrefix))
        key.remove_prefix(overlayKeyPrefix.size());

    return key;
}

constexpr std::string_view base64Chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string Base64Encode(std::string_view data)
{
    std::string out;
    uint32_t bits = 0;
    int count = 0;

    for (unsigned char c : data)
    {
        bits = (bits << 8) | c;
        count += 8;

        for (; count >= 6; count -= 6)
            out += base64Chars[(bits >> (count - 6)) & 0x3F];
    }

    // Without the padding, the decoder doesn't need it
    if (count > 0)
        out += base64Chars[(bits << (6 - count)) & 0x3F];

    return out;
}

// Skips whitespace, so a code a chat wrapped over lines still decodes, and the padding
std::optional<std::string> Base64Decode(std::string_view data)
{
    std::string out;
    uint32_t bits = 0;
    int count = 0;

    for (char c : data)
    {
        if (c == '=' || std::isspace((unsigned char) c))
            continue;

        const auto value = base64Chars.find(c);
        if (value == std::string_view::npos)
            return std::nullopt;

        bits = (bits << 6) | static_cast<uint32_t>(value);
        count += 6;

        if (count >= 8)
        {
            count -= 8;
            out += static_cast<char>((bits >> count) & 0xFF);
        }
    }

    return out;
}

// A value as the ini has it, packed by its type: a byte for a bool or an index, three for a color, four for a float,
// a text as its length and characters
void PackOverlayValue(std::string& data, OverlayValueType type, const std::string& value)
{
    const char* begin = value.data();
    const char* end = begin + value.size();

    switch (type)
    {
    case OverlayValueType::Bool:
        data += static_cast<char>(value == "true");
        break;

    case OverlayValueType::Index:
    {
        uint32_t index = 0;
        std::from_chars(begin, end, index);
        data += static_cast<char>(index);
        break;
    }

    case OverlayValueType::Color:
    {
        uint32_t rgb = 0;
        std::from_chars(begin + 2, end, rgb, 16); // after the 0x
        data += static_cast<char>(rgb >> 16);
        data += static_cast<char>(rgb >> 8);
        data += static_cast<char>(rgb);
        break;
    }

    case OverlayValueType::Float:
    {
        float number = 0.0f;
        std::from_chars(begin, end, number); // not strtof, the game sets the locale
        data.append(reinterpret_cast<const char*>(&number), sizeof(number));
        break;
    }

    case OverlayValueType::Text:
    {
        const size_t length = std::min<size_t>(value.size(), 255);
        data += static_cast<char>(length);
        data.append(value, 0, length);
        break;
    }
    }
}

// Packed values back as the Key=Value text, nothing for an unknown key or data that ends inside a value
std::optional<std::string> UnpackOverlayValues(std::string_view data)
{
    std::string text;

    while (!data.empty())
    {
        const auto index = static_cast<uint8_t>(data.front());
        data.remove_prefix(1);

        if (index >= std::size(overlayIniKeys))
            return std::nullopt;

        const auto& key = overlayIniKeys[index];

        size_t size = 1;
        if (key.type == OverlayValueType::Color)
            size = 3;
        else if (key.type == OverlayValueType::Float)
            size = sizeof(float);
        else if (key.type == OverlayValueType::Text && !data.empty())
            size += static_cast<uint8_t>(data.front());

        if (data.size() < size)
            return std::nullopt;

        const auto bytes = data.substr(0, size);
        data.remove_prefix(size);

        auto byte = [&](size_t i) { return static_cast<uint32_t>(static_cast<uint8_t>(bytes[i])); };

        std::string value;
        char buffer[32];

        switch (key.type)
        {
        case OverlayValueType::Bool:
            value = byte(0) != 0 ? "true" : "false";
            break;

        case OverlayValueType::Index:
            value = std::to_string(byte(0));
            break;

        case OverlayValueType::Color:
            value = "0x";
            value.append(buffer, std::to_chars(buffer, std::end(buffer), (byte(0) << 16) | (byte(1) << 8) | byte(2), 16).ptr);
            break;

        case OverlayValueType::Float:
        {
            float number;
            std::memcpy(&number, bytes.data(), sizeof(number));
            value.assign(buffer, std::to_chars(buffer, std::end(buffer), number).ptr);
            break;
        }

        case OverlayValueType::Text:
            value = bytes.substr(1);
            break;
        }

        text.append(OverlayCodeKey(key.name)).append("=").append(value).append(";");
    }

    return text;
}
} // namespace

std::string Config::ExportOverlaySettings() const
{
    std::string data;

    for (size_t i = 0; i < std::size(overlayIniKeys); i++)
    {
        const auto value = GetValue("Menu", overlayIniKeys[i].name);

        if (value == "auto")
            continue;

        data += static_cast<char>(i);
        PackOverlayValue(data, overlayIniKeys[i].type, value);
    }

    return std::string(overlayCodePrefix) + Base64Encode(data);
}

bool Config::ImportOverlaySettings(std::string_view code)
{
    while (!code.empty() && std::isspace((unsigned char) code.front()))
        code.remove_prefix(1);

    while (!code.empty() && std::isspace((unsigned char) code.back()))
        code.remove_suffix(1);

    if (!code.starts_with(overlayCodePrefix))
        return false;

    code.remove_prefix(overlayCodePrefix.size());

    auto data = Base64Decode(code);
    if (!data.has_value())
        return false;

    auto text = UnpackOverlayValues(data.value());
    if (!text.has_value())
        return false;

    return ApplyOverlaySettings(text.value());
}

bool Config::ApplyOverlaySettings(std::string_view text)
{
    // Known keys only, their values are checked as the ini's are
    std::vector<std::pair<const char*, std::string>> values;
    std::istringstream entries { std::string(text) };
    std::string entry;

    while (std::getline(entries, entry, ';'))
    {
        const auto separator = entry.find('=');
        if (separator == std::string::npos)
            continue;

        const std::string_view name = std::string_view(entry).substr(0, separator);
        std::string value = entry.substr(separator + 1);

        // A font by its file name, not a path on the computer it was copied from
        if (name == OverlayCodeKey("FpsOverlayFont") && value.find_first_of("\\/:") != std::string::npos)
            continue;

        for (const auto& key : overlayIniKeys)
        {
            if (OverlayCodeKey(key.name) == name)
            {
                values.emplace_back(key.name, std::move(value));
                break;
            }
        }
    }

    // A code with text but no known key is broken or from a later version
    if (values.empty() && !text.empty())
        return false;

    // What the code doesn't list goes back to its default
    for (const auto& key : overlayIniKeys)
        SetValue("Menu", key.name, "auto");

    for (const auto& [key, value] : values)
        SetValue("Menu", key, value);

    LimitOverlaySettings();
    LOG_INFO("config: applied %zu FPS overlay settings", values.size());

    return true;
}

void Config::LimitOverlaySettings()
{
    const auto limit = [](auto& option, auto low, auto high) {
        if (option.has_value())
            option = std::clamp(option.value(), low, high);
    };
    const auto index = [](auto& option, auto count) {
        if (option.has_value())
            option = decltype(count)(std::min<uint32_t>(option.value(), count - 1));
    };
    const auto color = [](Option<uint32_t>& option) {
        if (option.has_value())
            option = option.value() & 0xFFFFFF;
    };

    index(FpsOverlayPosition, FpsOverlayPos_COUNT);
    index(FpsOverlayType, FpsOverlay_COUNT);
    index(FpsOverlayFpsRowType, FpsOverlayFpsRow_COUNT);
    index(FpsOverlayShadowType, FpsOverlayShadow_COUNT);
    limit(FpsOverlayRowSpacing, 0.0f, 32.0f);
    limit(FpsOverlayUpdateInterval, 0.0f, 1000.0f);
    limit(FpsOverlayAlpha, 0.0f, 1.0f);
    limit(FpsScale, 0.5f, 3.0f);
    limit(FpsOverlayGraphHeight, 0.5f, 3.0f);
    limit(FpsOverlayPosX, 0.0f, 1.0f);
    limit(FpsOverlayPosY, 0.0f, 1.0f);
    limit(FpsOverlayFontSize, 8.0f, 48.0f);
    limit(FpsOverlayLetterSpacing, -2.0f, 8.0f);
    limit(FpsOverlayLabelScale, 0.5f, 2.0f);
    limit(FpsOverlayValueScale, 0.5f, 2.0f);
    limit(FpsOverlayShadowStrength, 0.0f, 1.0f);
    limit(FpsOverlayRounding, 0.0f, 16.0f);
    color(FpsOverlayLabelColor);
    color(FpsOverlayValueColor);
    color(FpsOverlayGraphColor);
    color(FpsOverlayBGColor);
    color(FpsOverlayShadowColor);
    if (FpsOverlayRows.has_value())
    {
        auto rows = FpsOverlayRows.value();
        std::transform(rows.begin(), rows.end(), rows.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        FpsOverlayRows = rows;
    }
}
} // namespace ns
