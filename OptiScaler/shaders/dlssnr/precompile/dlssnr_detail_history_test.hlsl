// Exercise the production functions with small FXC entrypoints. The full combined
// DXIL entrypoint is covered by the physical-GPU runtime and DLL host suites.
#define NR_TURN_SUPPRESSION
#include "dlssnr_detail_reuse.hlsl"
[numthreads(8, 8, 1)]
void HistoryTestMain(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= workWidth || tid.y >= workHeight) return;
    if (mode == 24) DetailHistoryResolve(tid.xy);
    else if (mode == 25) DetailHistoryInspect(tid.xy);
    else if (mode == 16) PrepareSceneGuides(tid.xy);
}
[numthreads(8, 8, 1)]
void ReconstructionTestMain(uint3 tid : SV_DispatchThreadID, uint3 thread : SV_GroupThreadID)
{
    ReconstructionMain(tid, thread);
}
