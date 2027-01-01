#pragma once

// NGX's parameter object, for games with DLSS and for frame generation with DLSSG's API

#include "inputs/ngx_types.hpp"

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <string_view>

namespace ns::ngx
{
class Parameters final : public Parameter
{
  public:
    void Set(const char* name, unsigned long long value) override { store(name, { Kind::Integer, value, 0, nullptr }); }
    void Set(const char* name, float value) override { store(name, { Kind::Float, 0, double(value), nullptr }); }
    void Set(const char* name, double value) override { store(name, { Kind::Float, 0, value, nullptr }); }
    void Set(const char* name, unsigned int value) override { store(name, { Kind::Integer, value, 0, nullptr }); }
    void Set(const char* name, int value) override
    {
        store(name, { Kind::Integer, uint64_t(int64_t(value)), 0, nullptr });
    }
    void SetD3D11(const char* name, void* value) override { Set(name, value); }
    void SetD3D12(const char* name, void* value) override { Set(name, value); }
    void Set(const char* name, void* value) override { store(name, { Kind::Pointer, 0, 0, value }); }

    Result Get(const char* name, unsigned long long* value) const override { return number(name, value); }
    Result Get(const char* name, float* value) const override { return number(name, value); }
    Result Get(const char* name, double* value) const override { return number(name, value); }
    Result Get(const char* name, unsigned int* value) const override { return number(name, value); }
    Result Get(const char* name, int* value) const override { return number(name, value); }
    Result GetD3D11(const char* name, void** value) const override { return Get(name, value); }
    Result GetD3D12(const char* name, void** value) const override { return Get(name, value); }
    Result Get(const char* name, void** value) const override
    {
        std::lock_guard lock(m_mutex);
        const auto* v = find(name);
        if (!v || !value || v->kind != Kind::Pointer)
            return FailUnsupportedParameter;
        *value = v->pointer;
        return Success;
    }

    void Reset() override
    {
        std::lock_guard lock(m_mutex);
        m_values.clear();
    }

  private:
    enum class Kind { Integer, Float, Pointer };
    struct Value
    {
        Kind kind;
        uint64_t integer; // sign extended
        double real;
        void* pointer;
    };

    void store(const char* name, const Value& value)
    {
        if (!name)
            return;
        std::lock_guard lock(m_mutex);
        if (const auto it = m_values.find(std::string_view(name)); it != m_values.end())
            it->second = value;
        else
            m_values.emplace(name, value);
    }

    const Value* find(const char* name) const
    {
        const auto it = name ? m_values.find(std::string_view(name)) : m_values.end();
        return it != m_values.end() ? &it->second : nullptr;
    }

    // Numbers convert into each other, games set a float and read an int and the other way around
    template <typename T> Result number(const char* name, T* value) const
    {
        std::lock_guard lock(m_mutex);
        const auto* v = find(name);
        if (!v || !value || v->kind == Kind::Pointer)
            return FailUnsupportedParameter;
        *value = v->kind == Kind::Float ? T(v->real) : T(int64_t(v->integer));
        return Success;
    }

    mutable std::mutex m_mutex;
    std::map<std::string, Value, std::less<>> m_values;
};

template <typename T> T get(const Parameter& params, const char* name, T fallback)
{
    T value {};
    return params.Get(name, &value) == Success ? value : fallback;
}
} // namespace ns::ngx
