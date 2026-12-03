# NVFP4 model kernels

Imported from `wilsjo2/OptiScaler-DLSSNR-PreSR-Multipass`, prerelease `v0.9.0`,
commit `4016cd4b08903cd4d658840620ba52c1580a98ec` (2026-11-17).
Original source: `standalone/NrCapture/nvfp4/{NrFfnV2,NrSwin4,NrNet4}.{cpp,h}`.
The upstream repository's GPL-3.0 license is retained by this GPL-3.0 project.

F6 keeps the three self-contained kernel layers together under the NR module.
An unused `NrPassBorrowTables.h` include was removed from NrFfnV2.cpp; the
NrSwin4.h command-queue forward declaration makes the header self-contained.
No pass-borrowing implementation or standalone application is imported.

`../NrNvfp4.{cpp,h}` adapts the upstream orchestrator. Model identity constants
are in `../NrModelSelection.h`, shared by the UI, profiles and NGX creation.
Requested model IDs remain in F6's feature and history keys; only NGX receives
preset 1. Each F6 outer layer performs one evaluation of the chosen model;
the 2x/3xPass-in-one weights do not change the configured outer layer count.
The existing FFN-only `[DlssNr] Precision=4` option remains separate.

Deliberate F6 adaptations:

- `NOMINMAX` and self-contained declarations allow the imported sources to
  compile without the standalone application's precompiled header.
- The standard release contains only trained/numbered records, without the
  untrained `*.bin` files expected by the source loaders. `NrAssetLayout.h`
  uses the trained record to validate the shared manifest layout when the
  untrained record is absent. Exact selected-set presence is still required.
- Typed execution snapshots replace parsing display text. Split and ViT
  families must both run; fallback, sequence mismatch, missing weights and
  partial FFN failures prevent the entire requested result from being shown.
  Diagnostic pool/probe notices do not count as model failures.
- F6's existing submission registry owns model-resource retirement. Each
  private upload additionally retains its own fence. Neither release nor
  reconfiguration may discard an unfinished upload based on the host queue.
- Native Vulkan rejects only these D3D12 models; its ordinary NR path is
  preserved. Inputs processed through Vulkan-w-DX12 use the common DX12 path.

The CUDA source used to build the supplied cubins is available at the same
fixed commit under `standalone/NrCapture/nvfp4/kernels/`. Model weights and
compiled kernels are obtained with `tools/runtime/Install-F6Nvfp4Assets.ps1`.
The installer verifies the complete standard release archive and extracts only
its NVFP4 directory. It does not install the upstream OptiScaler DLL or ASI.

`tools/tests/Test-Nvfp4Assets.ps1` compiles the real three-layer loaders and
validates the pinned package's trained set 1 and fused sets 12/13. This is
manifest/weight validation, not NVIDIA GPU execution. See the dated F6
integration report for the exact build and runtime acceptance boundary.
