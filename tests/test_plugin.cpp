// A plugin that does what the sample doesn't: an upscaler that works, settings from another thread, and exceptions.

#include "../plugin_sdk/optiscaler_plugin.h"

#include <cstdlib>
#include <dlfcn.h>
#include <stdexcept>
#include <string>
#include <thread>

namespace
{
const OptiPluginApi* api;
OptiPlugin* self;

void* get_proc(void* library, const char* name) { return dlsym(library, name); }

void draw(void*)
{
    api->Section("Test");
    if (api->Button("Re-init"))
        api->ReInitUpscalers(self);
    api->Text("drawn");
}
void draw_broken(void*)
{
    api->Section("Broken");
    api->Disabled(true);
    throw std::runtime_error("on purpose");
}
} // namespace

extern "C" __attribute__((visibility("default"))) bool OptiPluginInit(const OptiPluginApi* a, OptiPlugin* plugin)
{
    api = a;
    self = plugin;
    // $TEST_PLUGIN_FFX: a library with an FFX API upscaler
    if (const char* path = std::getenv("TEST_PLUGIN_FFX"))
        if (void* library = dlopen(path, RTLD_NOW | RTLD_LOCAL))
            api->RegisterProvider(self, "Plugin FSR", OptiProvider_FfxVk, get_proc, library);
    // $TEST_PLUGIN_DLSSG: one that generates frames
    if (const char* path = std::getenv("TEST_PLUGIN_DLSSG"))
        if (void* library = dlopen(path, RTLD_NOW | RTLD_LOCAL))
            api->RegisterProvider(self, "Plugin FG", OptiProvider_Dlssg, get_proc, library);
    api->RegisterTab(self, "Test", nullptr, draw, nullptr);
    api->RegisterTab(self, "Broken", "throws", draw_broken, nullptr);

    api->SetInt(self, "Starts", api->GetInt(self, "Starts", 0) + 1);
    std::thread([] {
        for (int i = 0; i <= 1000; i++)
        {
            api->SetFloat(self, "FromThread", float(i) * 0.5f);
            api->SetString(self, "Text", "two\nlines = [one]");
            api->ResetValue(self, "Removed");
        }
    }).join();
    char text[64];
    api->GetString(self, "Text", text, sizeof(text), "");
    api->Log(self, OptiLog_Info, (std::string("text '") + text + "', saved " + (api->SaveSettings(self) ? "yes" : "no")).c_str());
    return true;
}
