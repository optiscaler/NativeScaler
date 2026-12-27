// Stand-in for an amd_fidelityfx_upscaler_vk.so a program ships or links. It refuses everything, so a test that upscales
// got to NativeScaler. Only version queries get an answer, to see who was asked.

#include "../src/upscalers/ffx_provider_api.hpp"

#define API extern "C" __attribute__((visibility("default")))

API ffxReturnCode_t ffxCreateContext(ffxContext*, ffxCreateContextDescHeader* desc, const ffxAllocationCallbacks*)
{
    // Something that isn't an upscaler, to see that it gets forwarded here
    return desc && desc->type == 0x7f0000u ? FFX_API_RETURN_ERROR_MEMORY : FFX_API_RETURN_NO_PROVIDER;
}
API ffxReturnCode_t ffxDestroyContext(ffxContext*, const ffxAllocationCallbacks*) { return FFX_API_RETURN_ERROR_PARAMETER; }
API ffxReturnCode_t ffxConfigure(ffxContext*, const ffxConfigureDescHeader*) { return FFX_API_RETURN_ERROR_PARAMETER; }
API ffxReturnCode_t ffxDispatch(ffxContext*, const ffxDispatchDescHeader*) { return FFX_API_RETURN_ERROR_PARAMETER; }
API ffxReturnCode_t ffxQuery(ffxContext*, ffxQueryDescHeader* desc)
{
    if (!desc || desc->type != FFX_API_QUERY_DESC_TYPE_GET_VERSIONS)
        return FFX_API_RETURN_ERROR_PARAMETER;
    auto& q = *reinterpret_cast<ffxQueryDescGetVersions*>(desc);
    if (*q.outputCount && q.versionNames)
        q.versionNames[0] = "fake";
    if (*q.outputCount && q.versionIds)
        q.versionIds[0] = 1;
    *q.outputCount = 1;
    return FFX_API_RETURN_OK;
}
