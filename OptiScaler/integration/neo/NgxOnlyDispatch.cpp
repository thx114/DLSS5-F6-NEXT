#include <NgxBackend.h>
#include <mutex>

namespace ffx12 {
namespace {
std::mutex lane;
thread_local bool inside = false;
struct Call { Call() { inside = true; } ~Call() { inside = false; } };
bool hdr = true, inverted = true, jittered = false, pq = false, async = true;
}

DispatchResult dispatch(const FrameInput& input, ID3D11DeviceContext* context, std::uint64_t instance)
{
    if (inside || !context || !input.color || !input.depth || !input.motion || !input.output_target ||
        !input.render_w || !input.render_h || !input.display_w || !input.display_h) return DispatchResult::failed;
    const std::lock_guard lock(lane);
    const Call scope;
    return ngx::dispatch(input, context, instance);
}

void prewarm_ngx(ID3D11DeviceContext* context)
{
    if (inside || !context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
    const std::unique_lock lock(lane, std::try_to_lock);
    if (!lock) return;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    const Call scope;
    if (device) ngx::prewarm(*device.Get());
}

BackendKind backend() { return BackendKind::Ngx; }
bool hdr_input() { return hdr; }
bool depth_inverted() { return inverted; }
bool motion_vectors_jittered() { return jittered; }
bool pq_chain() { return pq; }
bool async_upscale_enabled() { return async; }
void set_hdr_input(bool value) { hdr = value; }
void set_depth_inverted(bool value) { inverted = value; }
void set_motion_vectors_jittered(bool value) { jittered = value; }
void set_use_pq_chain(bool value) { pq = value; }
void set_async_upscale(bool value) { async = value; }
int last_ffx_dispatch_return_code() { return -2147483647; }
const char* matched_version_name() { return "unused"; }
void get_sdk_messages(std::wstring& output) { output.clear(); }
void interop_capabilities(bool& on12, bool& transport) { on12 = transport = false; }
void set_backend(BackendKind) {}
void set_decode_motion(bool) {}
void set_auto_exposure(bool) {}
void set_non_linear(bool) {}
void set_velocity_factor(float) {}
void set_gpu_interop(bool) {}
void set_instance_diag(bool) {}
void set_sdk_dll_path(const wchar_t*) {}
void set_sdk_version(const char*) {}
}
