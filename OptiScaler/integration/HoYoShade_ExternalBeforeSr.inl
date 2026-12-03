// Included inside HoYoShade, next to the other owned BeforeSR adapters.
namespace
{
using NativeList = ID3D12GraphicsCommandList;
namespace api = reshade::api;
constexpr auto LaunchpadEffect = "MartysMods_LAUNCHPAD.fx";
constexpr auto MxaoEffect = "MartysMods_MXAO.fx";

bool ExternalDefinitionAllowed(api::effect_runtime *runtime, const char *effect, const char *name,
                               const char *allowed, const Selection::CallBoundary &call)
{
    char value[32]{};
    size_t size = sizeof(value);
    bool found = false;
    if (!call.Invoke([&] { found = runtime->get_preprocessor_definition_for_effect(effect, name, value, &size); }))
        return false;
    if (!found)
    {
        size = sizeof(value);
        if (!call.Invoke([&] { found = runtime->get_preprocessor_definition(name, value, &size); }))
            return false;
    }
    return !found || (allowed && size < sizeof(value) && std::memchr(value, 0, sizeof(value)) && !std::strcmp(value, allowed));
}

bool ExternalSpatialSelection(ExternalLane &lane)
{
    const auto &selection = lane.soleSelection;
    const auto events = Selection::Watch(lane.identity).Read();
    if (!selection.valid || !events.reloadObserved || !events.revision || selection.naturalRevision != events.revision)
        return false;
    if (lane.spatialRevision == events.revision)
        return lane.spatialAllowed;
    lane.spatialRevision = events.revision;
    lane.spatialAllowed = false;
    const Selection::Technique *launchpad = nullptr, *mxao = nullptr;
    for (const auto &technique : selection.techniques)
    {
        if (!technique.enabled) continue;
        if (!launchpad && !mxao && technique.name == "MartysMods_Launchpad" &&
            EffectRequirements::Effect(technique.effect, LaunchpadEffect))
            launchpad = &technique;
        else if (!mxao && technique.name == "MartysMods_MXAO" && EffectRequirements::Effect(technique.effect, MxaoEffect))
            mxao = &technique;
#ifdef HOYOSHADE_STAGE_TEST
        else if (!launchpad && !mxao && technique.name == "PreviewProbe" && EffectRequirements::Effect(technique.effect, MxaoEffect))
        {
            const auto enabledCount = std::count_if(selection.techniques.begin(), selection.techniques.end(), [](const auto &item) {
                return item.enabled;
            });
            char mode[4]{};
            size_t size = sizeof(mode);
            const Selection::CallBoundary call;
            bool found = false;
            return lane.spatialAllowed = enabledCount == 1 && call.Invoke([&] {
                found = lane.identity->get_preprocessor_definition("F6_PREVIEW_RING_COLOR", mode, &size);
            }) && found && mode[0] == '1' && !mode[1];
        }
#endif
        else return false;
    }
    if (!mxao) return false;
    const auto fullRate = std::any_of(selection.uniforms.begin(), selection.uniforms.end(), [&](const auto &uniform) {
        return uniform.effect == mxao->effect && uniform.name == "SHADING_RATE" && uniform.annotationSource.empty() &&
            uniform.count == 1 && uniform.ints.size() == 1 && uniform.ints.front() == 0;
    });
    if (!fullRate) return false;
    const auto requirements = EffectRequirements::Inspect(selection);
    if (requirements.status != EffectRequirements::Status::Ready || (launchpad &&
        (!requirements.launchpadNormals || requirements.normalsMode < 0 || requirements.normalsMode > 1)))
        return false;
    const Selection::CallBoundary call;
    return lane.spatialAllowed = ExternalDefinitionAllowed(lane.identity, mxao->effect.c_str(), "_MARTYSMODS_TAAU_SCALE", nullptr, call) &&
        (!launchpad || ExternalDefinitionAllowed(lane.identity, launchpad->effect.c_str(), "LAUNCHPAD_DEBUG_OUTPUT", "0", call));
}

bool ExternalSelectionMatches(const Selection::Source &primary, const Selection::Source &sibling,
                              const Editor::Controller *editor, std::vector<size_t> *changes)
{
    if (!primary.valid || !sibling.valid || primary.mxaoLaunchpadNormals != sibling.mxaoLaunchpadNormals ||
        primary.uniforms.size() != sibling.uniforms.size())
        return false;
    auto primaryTechnique = primary.techniques.begin();
    for (const auto &technique : sibling.techniques)
    {
        if (!technique.enabled) continue;
        primaryTechnique = std::find_if(primaryTechnique, primary.techniques.end(), [](const auto &item) { return item.enabled; });
        if (primaryTechnique == primary.techniques.end() || primaryTechnique->effect != technique.effect ||
            primaryTechnique->name != technique.name) return false;
        ++primaryTechnique;
    }
    if (std::any_of(primaryTechnique, primary.techniques.end(), [](const auto &item) { return item.enabled; }))
        return false;
    for (size_t index = 0; index < primary.uniforms.size(); ++index) {
        const auto &left = primary.uniforms[index];
        const auto right = std::find_if(sibling.uniforms.begin(), sibling.uniforms.end(), [&](const auto &item) {
            return left.effect == item.effect && left.name == item.name;
        });
        if (right == sibling.uniforms.end() || left.annotationSource != right->annotationSource || left.type != right->type ||
            left.rows != right->rows || left.columns != right->columns || left.length != right->length ||
            left.count != right->count || bool(left.bools) != bool(right->bools)) return false;
        if (!left.annotationSource.empty() || (left.floats == right->floats && left.ints == right->ints && left.uints == right->uints &&
            (!left.bools || std::equal(left.bools.get(), left.bools.get() + left.count, right->bools.get())))) continue;
        if (!changes || !editor || !editor->HasValueEdit(left)) return false;
        changes->push_back(index);
    }
    return true;
}

bool ConfirmExternalSelection(State &state, ExternalLane &lane, const OwnedRuntime::Lease &lease, Editor::DraftSnapshot draft)
{
    auto &selection = lane.soleSelection;
    auto *runtime = lease.Runtime();
    const auto current = [&] { return state.soleSelection.valid && state.spatialAllowed &&
        state.spatialRevision == Selection::Watch(state.identity).Read().revision && lane.identity == runtime &&
        lane.receipt == lease.Receipt() && state.editor.ReadSatelliteDraft().revision == draft.revision; };
    if (!current() || !selection.valid) return false;
    const auto topology = Selection::Watch(runtime).Read().topology;
    const std::array<uint64_t, 3> revisions{state.spatialRevision, selection.naturalRevision, draft.revision};
    if (lane.sameSelection && lane.comparedRevisions == revisions) return true;
    lane.sameSelection = false;
    std::vector<size_t> changes;
    if (!ExternalSelectionMatches(state.soleSelection, selection, draft ? &state.editor : nullptr, &changes)) return false;
    for (const auto index : changes) {
        if (!current() || !topology || Selection::Watch(runtime).Read().topology != topology) return false;
        const auto &value = state.soleSelection.uniforms[index];
        const auto effect = value.effect, name = value.name;
        const Selection::CallBoundary call;
        api::effect_uniform_variable handle{};
        if (!call.Invoke([&] { handle = runtime->find_uniform_variable(effect.c_str(), name.c_str()); }) || !handle.handle) return false;
        const auto set = [&](const auto *source) {
            using Scalar = std::remove_cv_t<std::remove_pointer_t<decltype(source)>>;
            auto values = std::make_unique<Scalar[]>(value.count);
            std::copy_n(source, value.count, values.get());
            Selection::SetValues(runtime, handle, values.get(), value.count);
        };
        if (value.bools) set(value.bools.get());
        else if (!value.ints.empty()) set(value.ints.data());
        else if (!value.uints.empty()) set(value.uints.data());
        else if (!value.floats.empty()) set(value.floats.data());
        else return false;
    }
    if (!changes.empty()) {
        if (!current() || Selection::Watch(runtime).Read().topology != topology) return false;
        Selection::InvalidateNatural(selection, false);
        Selection::Capture(runtime, state.api, selection, false, lease.Generation(), Selection::CaptureAccess::SoleRuntime);
        lane.spatialRevision = 0;
        if (!current() || !ExternalSelectionMatches(state.soleSelection, selection, nullptr, nullptr)) return false;
    }
    lane.comparedRevisions = {state.spatialRevision, selection.naturalRevision, draft.revision};
    return lane.sameSelection = ExternalSpatialSelection(lane);
}

bool PrepareExternalMirror(State &state, ExternalLane &lane, Editor::DraftSnapshot draft)
{
    if (lane.unavailableDraft == draft.revision) return false;
    if (lane.mirrorAttempted) return bool(lane.mirror);
    if (state.editor.workspace.files && !draft) return false;
    lane.mirrorAttempted = true;
    if (state.editor.workspace.files)
        lane.mirror = Editor::SatelliteMirror::Prepare(state.editor.workspace, draft);
    else if (state.api.getBasePath)
    {
        char base[32768]{};
        size_t size = sizeof(base);
        state.api.getBasePath(base, &size);
        if (*base && size < sizeof(base) && std::memchr(base, 0, sizeof(base)))
            lane.mirror = Editor::SatelliteMirror::Prepare(std::filesystem::u8path(state.selectionConfigPath),
                                                           std::filesystem::u8path(base));
    }
    return bool(lane.mirror);
}

struct ExternalInputs
{
    Microsoft::WRL::ComPtr<ID3D12Resource> color, depth;
};
bool ExternalRect(ID3D12Resource *resource, ID3D12Device *device, UINT x, UINT y, UINT w, UINT h)
{
    if (!resource || !w || !h)
        return false;
    const auto d = resource->GetDesc();
    Microsoft::WRL::ComPtr<ID3D12Device> owner;
    return d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && d.MipLevels == 1 && d.DepthOrArraySize == 1 &&
           d.SampleDesc.Count == 1 && !d.SampleDesc.Quality && UINT64(x) + w <= d.Width && UINT64(y) + h <= d.Height &&
           SUCCEEDED(resource->GetDevice(IID_PPV_ARGS(&owner))) && owner.Get() == device;
}
void ExternalTransition(NativeList *list, ID3D12Resource *r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
    if (from == to) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {r, 0, from, to};
    list->ResourceBarrier(1, &b);
}
void ExternalCopy(NativeList *list, ID3D12Resource *src, UINT sx, UINT sy, ID3D12Resource *dst, UINT dx, UINT dy,
                  UINT w, UINT h)
{
    D3D12_TEXTURE_COPY_LOCATION source{src, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    D3D12_TEXTURE_COPY_LOCATION dest{dst, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    const D3D12_BOX box{sx, sy, 0, sx + w, sy + h, 1};
    const auto desc = src->GetDesc();
    const bool entire = !sx && !sy && w == desc.Width && h == desc.Height;
    list->CopyTextureRegion(&dest, dx, dy, 0, &source, entire ? nullptr : &box);
}
struct ExternalEffects
{
    const ExternalSrInput &input;
    NativeList *native;
    api::effect_runtime *runtime;
    OwnedRtvBundle &target;
    Depth::Cache *depthCache;
    Selection::Source &selection;
    uint64_t generation;
    Depth::Transform transform;
    D3D12_RESOURCE_STATES colorState, depthState;
    bool depth, warmup;
    uint64_t techniques = 0;
    bool previewProbe = false;
    bool sampleTiming = false;
    static bool Record(api::command_list *list, void *data)
    {
        auto &e = *static_cast<ExternalEffects *>(data);
        const auto &f = e.input;
        if (!list || list->get_native() != Key(e.native))
            return false;
        Selection::RenderScope selected(e.selection, e.runtime, e.generation, list, e.target.linear, e.target.srgb);
        if (!selected.Ready())
            return false;
        auto *work = reinterpret_cast<ID3D12Resource *>(e.target.color.handle);
        constexpr auto src = D3D12_RESOURCE_STATE_COPY_SOURCE, dst = D3D12_RESOURCE_STATE_COPY_DEST;
        constexpr auto rtv = D3D12_RESOURCE_STATE_RENDER_TARGET;
        auto &timing = e.target.gpuTiming;
        if (e.sampleTiming) timing.Stamp(*e.native, Diagnostics::GpuTiming::Input);
        if (e.depth && e.depthCache)
        {
            auto &cache = *e.depthCache;
            auto *copy = reinterpret_cast<ID3D12Resource *>(cache.copy.handle);
            if (!(e.depthState & src)) ExternalTransition(e.native, f.depth, e.depthState, src);
            ExternalTransition(e.native, copy, Depth::ShaderRead, dst);
            ExternalCopy(e.native, f.depth, f.depthX, f.depthY, copy, 0, 0, f.width, f.height);
            ExternalTransition(e.native, copy, dst, Depth::ShaderRead);
            if (!(e.depthState & src)) ExternalTransition(e.native, f.depth, src, e.depthState);
            if (e.transform != Depth::Transform::None)
                cache.RecordTransform(list, cache.srv, e.transform);
        }
        if (!(e.colorState & src)) ExternalTransition(e.native, f.color, e.colorState, src);
        ExternalCopy(e.native, f.color, f.colorX, f.colorY, work, 0, 0, f.width, f.height);
        if (!(e.colorState & src)) ExternalTransition(e.native, f.color, src, e.colorState);
        ExternalTransition(e.native, work, dst, rtv);
        if (e.sampleTiming) timing.Stamp(*e.native, Diagnostics::GpuTiming::Effects);
        try
        {
            e.runtime->render_effects(list, e.target.linear, e.target.srgb);
        }
        catch (...)
        {
            ExternalTransition(e.native, work, rtv, dst);
            throw;
        }
        e.techniques = selected.RecordedTechniques();
        if (!e.techniques || e.warmup || e.previewProbe)
        {
            ExternalTransition(e.native, work, rtv, dst);
            return e.techniques && !e.warmup;
        }
        if (e.sampleTiming) timing.Stamp(*e.native, Diagnostics::GpuTiming::Output);
        ExternalTransition(e.native, work, rtv, src);
        ExternalTransition(e.native, f.color, e.colorState, dst);
        ExternalCopy(e.native, work, 0, 0, f.color, f.colorX, f.colorY, f.width, f.height);
        ExternalTransition(e.native, f.color, dst, e.colorState);
        ExternalTransition(e.native, work, src, dst);
        if (e.sampleTiming) {
            timing.Stamp(*e.native, Diagnostics::GpuTiming::End);
            timing.Resolve(*e.native);
        }
        return true;
    }
};
} // namespace
bool RecordExternalBeforeSr(ID3D12CommandList *source, const ExternalSrInput &f) noexcept
{
    if (!source || !f.stream || !Selected(Stage::BeforeSr))
        return false;
    auto &state = Get();
    struct WallReport
    {
        using Clock = std::chrono::steady_clock;
        struct Slice
        {
            double *total;
            const Clock::time_point begin = total ? Clock::now() : Clock::time_point{};
            void End() noexcept
            {
                if (!total) return;
                *total += std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
                total = nullptr;
            }
            ~Slice() { End(); }
        };
        const Diagnostics::Report sample;
        const uint64_t stream;
        const bool publish = sample.count % 8 == 1;
        const Clock::time_point begin = sample.emit || publish ? Clock::now() : Clock::time_point{};
        Reason reason = Reason::UnsupportedApi;
        const char *waitResult = "not-polled";
        ExternalBatch::CpuFenceWait fenceWait;
        double lockMs = 0.0, bindingMs = 0.0, collectMs = 0.0, acquireMs = 0.0;
        double beginFrameMs = 0.0, selectionMs = 0.0, siblingMs = 0.0;
        double inputsMs = 0.0, recordMs = 0.0, submitMs = 0.0, waitCallMs = 0.0;
        unsigned lane = 0, acquireCalls = 0, siblingPrepares = 0;
        bool applied = false;

        Slice Measure(double &sum) const noexcept { return {sample.emit ? &sum : nullptr}; }
        ~WallReport() noexcept
        {
            if (!sample.emit && !publish) return;
            try {
                const auto wallMs = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
                if (publish) PipelineTiming::PublishStage(PipelineTiming::Stage::BeforeSrCpu, wallMs);
                if (!sample.emit) return;
                LOG_INFO("HoYoShade external BeforeSR wall report_count={} stream={} status={} applied={} wall_ms={:.3f} retirement_wait_ms={:.3f} wait_result={} "
                         "wait_calls={} wait_call_scope_ms={:.3f} execution_lock_ms={:.3f} binding_ms={:.3f} collect_ms={:.3f} lane_acquire_ms={:.3f} "
                         "lane_acquires={} begin_frame_ms={:.3f} selection_ms={:.3f} sibling_path_inclusive_ms={:.3f} sibling_prepares={} "
                         "inputs_ms={:.3f} record_external_ms={:.3f} submit_ms={:.3f} lane={}",
                    sample.count, stream, Text(reason), applied, wallMs, fenceWait.wallMs, waitResult, fenceWait.calls, waitCallMs,
                    lockMs, bindingMs, collectMs, acquireMs, acquireCalls, beginFrameMs, selectionMs, siblingMs, siblingPrepares,
                    inputsMs, recordMs, submitMs, lane);
            } catch (...) {}
        }
    } wall{state.executionReports.Next(Diagnostics::ExecutionStream::ExternalBeforeSrWall), f.stream};
    const auto timed = [&wall](double &sum, auto &&run) -> decltype(auto) {
        const auto slice = wall.Measure(sum);
        return run();
    };
    try
    {
        const auto canonical = ExternalIdentity::Resolve<NativeList>(source);
        auto *list = canonical.Get();
        if (!list || list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT)
            return false;
        wall.reason = Reason::DeviceMismatch;
        Microsoft::WRL::ComPtr<ID3D12Device> device;
        if (FAILED(list->GetDevice(IID_PPV_ARGS(&device))) || !device)
            return false;
#ifndef HOYOSHADE_STAGE_TEST
        if (!ResTrack_Dx12::HookLateNrQueue(device.Get()))
            return false;
#endif
        wall.reason = Reason::SelectionPending;
        auto lock = timed(wall.lockMs, [&] { return std::unique_lock(state.executionMutex); });
        if (stageActive || inCallback || ownedOperation || !Selected(Stage::BeforeSr))
            return false;
        PrivateGraphics::Scope privateGraphics;
        OwnedOperation owned;
        struct StageGuard
        {
            StageGuard()
            {
                stageActive = true;
            }
            ~StageGuard()
            {
                stageActive = false;
            }
        } stage;
        auto &status = state.latestStage;
        const bool continuous = status.filterTimingTracked;
        const auto now = GetTickCount64();
        CollectExternalFilterTiming(state, now);
        state.latestExternalFilterUse.reset();
        status = {};
        status.known = true;
        status.stage = Stage::BeforeSr;
        status.stream = f.stream;
        status.observedAt = now;
        struct Report
        {
            const LatestStageStatus &status;
            const ExternalSrInput &input;
            WallReport &wall;
            unsigned blockingBindingSlot = 0;
            bool replayableOwner = false;
            unsigned laneIndex = 0;
            const char *selectionStep = "capture";
            ~Report()
            {
                wall.reason = status.reason;
                wall.lane = laneIndex;
                try
                {
                    static Diagnostics::ChangeReports<std::pair<Reason, unsigned>> changes;
                    const auto report = changes.Next({status.reason, blockingBindingSlot}, GetTickCount64());
                    if (report.emit)
                    {
                        LOG_INFO("HoYoShade external BeforeSR status={} observation={} stream={} depth_bound={} "
                                 "techniques={} color_format={} depth_format={} blocking_binding_slot={} replayable_owner={} external_lane={} selection_step={}",
                                 Text(status.reason), report.count, status.stream, status.depthBound,
                                 status.techniques, input.color ? unsigned(input.color->GetDesc().Format) : 0,
                                 input.depth ? unsigned(input.depth->GetDesc().Format) : 0, blockingBindingSlot, replayableOwner, laneIndex, selectionStep);
                        ExternalBatch::Recording::Observation ext;
                        if (status.reason == Reason::EffectBatchPending && Get().ownedBinding.generation == status.generation &&
                            OwnedRuntime::TryObserveExternal(Get().ownedBinding, ext))
                        {
                            const auto &prep = ext.preparation;
                            LOG_INFO("BeforeSR pending list={:X} generation={} closed={} submitting={} lost={} private_queue={:X} prepare_fence={:X} target={} completed={}",
                                     ext.list, status.generation, ext.closed, ext.submitting, ext.lost, prep.queue, prep.fence, prep.target, prep.completed);
                            for (const auto &tail : ext.tails)
                                if (tail.fence) LOG_INFO("BeforeSR retirement list={:X} queue={:X} fence={:X} target={} completed={}", ext.list, tail.queue, tail.fence, tail.target, tail.completed);
                        }
                    }
                }
                catch (...)
                {
                }
            }
        } report{status, f, wall};
        if (!state.accepted.load(std::memory_order_acquire) || !state.soleRuntime.load() || !state.api.recordExternalList)
        {
            status.reason = Reason::NoRuntime;
            return false;
        }
        status.reason = Reason::DeviceMismatch;
        if (!ExternalRect(f.color, device.Get(), f.colorX, f.colorY, f.width, f.height))
            return false;
        const auto d = f.color->GetDesc();
        const auto formats = ColorContract::ExternalNgxSource(d.Format);
        if (!formats)
        {
            status.reason = Reason::UnsupportedFormat;
            return false;
        }
        ColorEndpoint extent;
        extent.width = f.width;
        extent.height = f.height;
        extent.stage = Stage::BeforeSr;
        status.reason = Reason::NoRuntime;
        if (!timed(wall.bindingMs, [&] {
            return EnsureNativeBinding(f.stream, device.Get(), nullptr, d, {}, extent, {}, nullptr, true, &formats);
        }))
            return false;
        status.generation = state.ownedBinding.generation;
        state.filterTiming.BeginSource({f.stream, status.generation, 0, state.appliedSettings.load(std::memory_order_acquire)}, continuous);
        status.filterTimingTracked = true;
        unsigned blockingBindingSlot = 0;
        const auto blocked = ExternalState::Blocked(list, &blockingBindingSlot);
        const bool multiLane = state.ownedBinding.externalLaneCount > 1;
        auto *activeLane = static_cast<ExternalLane *>(&state);
        const auto noteBackpressure = [&](OwnedRuntime::Status result) {
            if (result == OwnedRuntime::Status::Busy || result == OwnedRuntime::Status::GpuPending)
                status.reason = Reason::EffectBatchPending;
            else
                activeLane->ResetExternalPreview();
        };
        OwnedRuntime::Lease lease;
        const auto acquire = [&](const OwnedRuntime::Binding &binding, unsigned index, ExternalLane &candidate, OwnedRuntime::Lease &target) {
            if (wall.sample.emit) ++wall.acquireCalls;
            return timed(wall.acquireMs, [&] {
                if (!multiLane) return OwnedRuntime::AcquireForRender(binding, state.coreModule, state.api, target);
                ExternalLaneAcquireScope scope(candidate);
                return OwnedRuntime::AcquireForRenderLane(binding, index, state.coreModule, state.api, target);
            });
        };
        const auto primaryCanReplay = [&] {
            return OwnedRuntime::WaitForExternalGpuIdle(state.ownedBinding, 0, 0) ==
                OwnedRuntime::ExternalWaitResult::ReplayableSubmitted;
        };
        const auto acquirePrimary = [&] {
            timed(wall.collectMs, [] { OwnedRuntime::TryCollect(); });
            return acquire(state.ownedBinding, 0, state, lease);
        };
        auto acquired = acquirePrimary();
        Editor::DraftSnapshot draft;
        const auto confirmed = [&](const ExternalLane &candidate) {
            return candidate.identity && candidate.sameSelection && candidate.comparedRevisions ==
                std::array<uint64_t, 3>{state.spatialRevision, Selection::Watch(candidate.identity).Read().revision, draft.revision};
        };
        struct Submit
        {
            OwnedRuntime::Lease &lease;
            WallReport &wall;
            ~Submit()
            {
                if (!lease) return;
                const auto slice = wall.Measure(wall.submitMs);
                OwnedRuntime::Completion tail;
                lease.Submit(tail);
            }
        };
        const auto prepare = [&](unsigned index, bool render) {
            if (wall.sample.emit) ++wall.siblingPrepares;
            auto &candidate = state.externalSiblings[index - 1];
            auto binding = state.ownedBinding;
            OwnedRuntime::Lease idle;
            if (!PrepareExternalMirror(state, candidate, draft) || !candidate.mirror.Configure(binding) ||
                acquire(binding, index, candidate, idle) != OwnedRuntime::Status::Ready) return false;
            Submit finish{idle, wall};
            auto *runtime = idle.Runtime();
            const auto receipt = idle.Receipt();
            if (!runtime || !receipt || (candidate.identity && candidate.identity != runtime) ||
                (candidate.receipt && candidate.receipt != receipt)) return false;
            candidate.identity = runtime;
            candidate.receipt = receipt;
            if (render) { report.laneIndex = index; status.reason = Reason::SelectionPending; }
            if (timed(wall.beginFrameMs, [&] { return idle.BeginFrame(); }) != OwnedRuntime::Status::Ready) return false;
            const auto selectionTiming = wall.Measure(wall.selectionMs);
            const auto mirror = candidate.mirror.Advance(idle, draft);
            if (mirror != Editor::SatellitePresetStatus::Ready) {
                if (render) report.selectionStep = "preset";
                if (mirror == Editor::SatellitePresetStatus::Unavailable) candidate.unavailableDraft = draft.revision;
                candidate.ResetExternalPreview();
                return false;
            }
            auto &selection = candidate.soleSelection;
            Selection::Capture(runtime, state.api, selection, false, idle.Generation(), Selection::CaptureAccess::SoleRuntime);
            if (!Selection::HasEnabledTechniques(selection) || selection.mappingDirty || selection.boundRuntime != runtime ||
                selection.boundGeneration != idle.Generation()) { if (render) report.selectionStep = "capture"; return false; }
            if (!ConfirmExternalSelection(state, candidate, idle, draft)) { if (render) report.selectionStep = "parity"; return false; }
            if (render) { activeLane = &candidate; lease = std::move(idle); report.selectionStep = "ready"; }
            return true;
        };
        if (multiLane && acquired == OwnedRuntime::Status::GpuPending)
        {
            const auto siblingTiming = wall.Measure(wall.siblingMs);
            report.replayableOwner = primaryCanReplay();
            if (report.replayableOwner && !blocked && state.spatialAllowed && state.soleSelection.valid &&
                state.spatialRevision == Selection::Watch(state.identity).Read().revision)
            {
                draft = state.editor.ReadSatelliteDraft();
                for (bool ready : {true, false}) {
                    for (unsigned index = 1; index < state.ownedBinding.externalLaneCount && primaryCanReplay(); ++index)
                        if (confirmed(state.externalSiblings[index - 1]) == ready && prepare(index, true)) {
                            acquired = OwnedRuntime::Status::Ready;
                            break;
                        }
                    if (lease) break;
                }
            }
        }
        else if (acquired == OwnedRuntime::Status::GpuPending)
        {
            const auto bindingCopy = state.ownedBinding;
            lock.unlock();
            const auto waited = timed(wall.waitCallMs, [&] {
                return OwnedRuntime::WaitForExternalGpuIdle(bindingCopy, 16, wall.fenceWait);
            });
            if (wall.sample.emit) {
                using WaitResult = OwnedRuntime::ExternalWaitResult;
                switch (waited) {
                case WaitResult::NoPending: wall.waitResult = "no-pending"; break;
                case WaitResult::Replayable: wall.waitResult = "replayable"; break;
                case WaitResult::Idle: wall.waitResult = "idle"; break;
                case WaitResult::TimedOut: wall.waitResult = "timed-out"; break;
                case WaitResult::ReplayableSubmitted: wall.waitResult = "replayable-submitted"; break;
                }
            }
            report.replayableOwner = waited == OwnedRuntime::ExternalWaitResult::Replayable;
            if (wall.fenceWait.calls)
                PipelineTiming::RecordCpuBlock(PipelineTiming::BlockSource::BeforeSrWait, wall.fenceWait.wallMs);
            timed(wall.lockMs, [&] { lock.lock(); });
            if (!state.accepted.load(std::memory_order_acquire) || !state.soleRuntime.load() ||
                !state.api.recordExternalList || !Selected(Stage::BeforeSr) ||
                state.ownedBinding.owner != bindingCopy.owner ||
                state.ownedBinding.generation != bindingCopy.generation ||
                state.ownedBinding.device != bindingCopy.device ||
                state.ownedBinding.width != bindingCopy.width ||
                state.ownedBinding.height != bindingCopy.height ||
                state.ownedBinding.format != bindingCopy.format ||
                !ExternalRect(f.color, device.Get(), f.colorX, f.colorY, f.width, f.height))
            {
                status.reason = Reason::NoRuntime;
                return false;
            }
            status.known = true;
            status.stage = Stage::BeforeSr;
            status.stream = f.stream;
            status.generation = state.ownedBinding.generation;
            status.observedAt = GetTickCount64();
            status.reason = Reason::NoRuntime;
            if (report.replayableOwner)
            {
                status.reason = Reason::EffectBatchPending;
                return false;
            }
            acquired = acquirePrimary();
        }
        if (acquired != OwnedRuntime::Status::Ready)
        {
            if (!report.laneIndex) noteBackpressure(acquired);
            return false;
        }
        auto &lane = *activeLane;
        if (blocked) lane.ResetExternalPreview();
        CollectExternalFilterTiming(state, GetTickCount64());
        Submit submit{lease, wall};
        auto *runtime = lease.Runtime();
        const auto receipt = lease.Receipt();
        if (!runtime || !receipt || (lane.identity && lane.identity != runtime) || (lane.receipt && lane.receipt != receipt))
            return false;
        lane.identity = runtime;
        lane.receipt = receipt;
        if (const auto begun = report.laneIndex ? OwnedRuntime::Status::Ready : timed(wall.beginFrameMs, [&] { return lease.BeginFrame(); });
            begun != OwnedRuntime::Status::Ready)
        {
            noteBackpressure(begun);
            return false;
        }
        auto *sdk = lease.Device();
        if (!sdk || lane.identity != runtime) return false;
        const auto gen = lease.Generation();
        auto &selection = lane.soleSelection;
        status.reason = Reason::SelectionPending;
        if (!report.laneIndex)
        {
            const auto selectionTiming = wall.Measure(wall.selectionMs);
            const auto edit = state.editor.OnRender(runtime, state.api, gen);
            if (edit != Editor::RenderChange::None)
            {
                if (edit != Editor::RenderChange::Values) lane.ResetExternalPreview();
                lane.spatialRevision = 0;
                Selection::InvalidateNatural(selection, false);
            }
            if (edit == Editor::RenderChange::Reloading)
                return false;
            Selection::Capture(runtime, state.api, selection, false, gen, Selection::CaptureAccess::SoleRuntime);
        }
        if (selection.capture.reason == Selection::CaptureReason::GlobalDisabled ||
            selection.capture.reason == Selection::CaptureReason::NoEnabledTechniques)
        {
            lane.ResetExternalPreview();
            status.reason = Reason::EffectsInactive;
            return false;
        }
        if (!Selection::HasEnabledTechniques(selection) || selection.mappingDirty ||
            selection.boundRuntime != runtime || selection.boundGeneration != gen)
            return false;
        const bool spatial = multiLane && ExternalSpatialSelection(lane);
        if (!report.laneIndex && spatial && !blocked) {
            const auto siblingTiming = wall.Measure(wall.siblingMs);
            draft = state.editor.ReadSatelliteDraft();
            const unsigned siblings = state.ownedBinding.externalLaneCount - 1;
            for (unsigned attempt = 0; attempt < siblings; ++attempt) {
                const unsigned offset = state.externalPrepCursor++ % siblings;
                if (!confirmed(state.externalSiblings[offset])) { prepare(offset + 1, false); break; }
            }
            if (!selection.valid || selection.boundRuntime != runtime || selection.boundGeneration != gen ||
                selection.naturalRevision != Selection::Watch(runtime).Read().revision) return false;
        }
        if (blocked)
        {
            status.reason = *blocked;
            report.blockingBindingSlot = blockingBindingSlot;
            return false;
        }
        auto inputTiming = wall.Measure(wall.inputsMs);
        const auto needs = EffectRequirements::Inspect(selection);
        const auto colorState = ExternalState::InputReadState(list, f.color);
        if (!colorState) { status.reason = Reason::StateUnknown; return false; }
        const auto depthState = ExternalState::InputReadState(list, f.depth);
        if (needs.status != EffectRequirements::Status::Ready)
        {
            status.reason = Reason::EffectOrderInvalid;
            return false;
        }
        if (lane.scratchGeneration != gen || lane.scratchRuntime != runtime ||
            lane.scratchFormat != formats.working || lane.scratchSrgb != formats.srgb ||
            !lane.scratch)
        {
            if (lane.scratch && lane.scratchGeneration == gen && lane.scratchRuntime == runtime)
                Depth::Clear(runtime);
            lane.scratch.reset();
            lane.ResetExternalDepth();
            lane.scratchGeneration = gen;
            lane.scratchRuntime = runtime;
            lane.scratchFormat = formats.working;
            lane.scratchSrgb = formats.srgb;
        }
        if (!lane.scratch)
        {
            auto target = std::make_unique<OwnedRtvBundle>();
            const auto usage = api::resource_usage::render_target | api::resource_usage::shader_resource |
                               api::resource_usage::copy_source | api::resource_usage::copy_dest;
            if (!sdk->create_resource(
                    api::resource_desc(f.width, f.height, 1, 1, formats.working, 1, api::memory_heap::gpu_only, usage),
                    nullptr, api::resource_usage::copy_dest, &target->color) ||
                !sdk->create_resource_view(target->color, api::resource_usage::render_target,
                                           api::resource_view_desc(formats.linear, 0, 1, 0, 1), &target->linear) ||
                !sdk->create_resource_view(target->color, api::resource_usage::render_target,
                                           api::resource_view_desc(formats.srgb, 0, 1, 0, 1), &target->srgb))
            {
                target->DestroyGpuObjects(sdk);
                return false;
            }
            std::unique_ptr<OwnedRuntime::Resource> resource(std::move(target));
            if (!lease.AdoptResource(resource, lane.scratch))
            {
                resource->DestroyGpuObjects(sdk);
                return false;
            }
        }
        auto &target = *static_cast<OwnedRtvBundle *>(lane.scratch.get());
        const bool flip = FilterDepthFlipY();
        Depth::Transform transform = Depth::Transform::None;
        std::shared_ptr<OwnedRuntime::Resource> depthOwner;
        Depth::Cache *depthCache = nullptr;
        bool depth = false;
        if (depthState && f.depthDirectionKnown && f.depth != f.color &&
            ExternalRect(f.depth, device.Get(), f.depthX, f.depthY, f.width, f.height))
        {
            const auto desc = f.depth->GetDesc();
            const auto df = desc.Format;
            const auto semantics = Depth::Semantics::InspectDirections(lane.soleCompiledDepth, runtime, selection,
                                                                       f.reversed, flip, true, OwnedDepthReloadSerial);
            transform = semantics.transform;
            DXGI_FORMAT storage = df, view = df;
            if (df == DXGI_FORMAT_R32_TYPELESS || df == DXGI_FORMAT_D32_FLOAT)
                storage = view = DXGI_FORMAT_R32_FLOAT;
            else if (df == DXGI_FORMAT_R32G8X24_TYPELESS || df == DXGI_FORMAT_D32_FLOAT_S8X24_UINT || df == DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS)
            {
                storage = DXGI_FORMAT_R32G8X24_TYPELESS;
                view = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
            }
            else if (df == DXGI_FORMAT_R24G8_TYPELESS || df == DXGI_FORMAT_D24_UNORM_S8_UINT || df == DXGI_FORMAT_R24_UNORM_X8_TYPELESS)
            {
                storage = DXGI_FORMAT_R24G8_TYPELESS;
                view = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
            }
            const bool wholeDepth = !f.depthX && !f.depthY && f.width == desc.Width && f.height == desc.Height;
            if (semantics.outcome == Depth::Semantics::Outcome::Ready &&
                (wholeDepth || !(desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)) &&
                Depth::ScalarDepthView(view))
            {
                const bool desiredReversed = f.reversed != Depth::ReversesZ(transform);
                const bool desiredFlipped = flip != Depth::FlipsY(transform);
                if (lane.externalDepth && lane.externalDepthGeneration == gen &&
                    lane.externalDepthRuntime == runtime)
                {
                    auto &existing = static_cast<OwnedDepthCacheBundle *>(lane.externalDepth.get())->depth;
                    if (!existing.quarantined && existing.device == sdk && existing.srv.handle &&
                        existing.width == f.width && existing.height == f.height &&
                        existing.sourceFormat == storage && existing.typedFormat == view &&
                        (transform == Depth::Transform::None || existing.transformedSrv.handle))
                    {
                        depthOwner = lane.externalDepth;
                        depthCache = &existing;
                    }
                }
                if (!depthOwner)
                {
                    auto fresh = std::make_unique<OwnedDepthCacheBundle>();
                    if (Depth::PrepareCopy(sdk, runtime, fresh->depth, f.width, f.height, storage, view, transform))
                    {
                        std::unique_ptr<OwnedRuntime::Resource> depthResource(std::move(fresh));
                        std::shared_ptr<OwnedRuntime::Resource> adoptedDepth;
                        if (!lease.AdoptResource(depthResource, adoptedDepth))
                        {
                            depthResource->DestroyGpuObjects(sdk);
                            return false;
                        }
                        lane.externalDepth = adoptedDepth;
                        lane.externalDepthGeneration = gen;
                        lane.externalDepthRuntime = runtime;
                        depthOwner = adoptedDepth;
                        depthCache = &static_cast<OwnedDepthCacheBundle *>(depthOwner.get())->depth;
                    }
                    else fresh->DestroyGpuObjects(sdk);
                }
                if (depthCache)
                {
                    const auto boundView = transform == Depth::Transform::None ? depthCache->srv : depthCache->transformedSrv;
                    depth = Depth::BindTexture(runtime, boundView, desiredReversed, desiredFlipped);
                }
            }
        }
        if (!depth)
        {
            Depth::Clear(runtime);
            depthOwner.reset();
            depthCache = nullptr;
        }
        status.depthBound = depth;
        if (needs.depth && !depth)
        {
            status.reason = Reason::RequiredDepthUnavailable;
            return false;
        }
        auto inputs = std::make_shared<ExternalInputs>();
        inputs->color = f.color;
        if (depth)
            inputs->depth = f.depth;
        const EffectPreparation::Key key{gen,
                                         f.stream,
                                         state.ownedBinding.generation,
                                         selection.snapshots,
                                         needs.launchpadNormals ? OwnedDepthReloadSerial(runtime) : 0,
                                         needs.normalsMode};
        const bool warmup =
            needs.launchpadNormals && !(lane.externalWarmup == key && lane.externalWarmupUse &&
                                        lane.externalWarmupUse->GpuIdle() && lane.externalWarmupUse->Executed());
        ExternalEffects effects{f, list, runtime, target, depthCache, selection, gen, transform, *colorState,
                                depthState.value_or(D3D12_RESOURCE_STATE_COMMON), depth, warmup};
        const bool preview = ExternalIdentity::IsZenlessProcess() &&
            std::any_of(selection.techniques.begin(), selection.techniques.end(), [](const auto &technique) {
                return technique.enabled && EffectRequirements::Effect(technique.effect, MxaoEffect);
            }) && std::any_of(selection.uniforms.begin(), selection.uniforms.end(), [](const auto &uniform) {
                return uniform.name == "MXAO_DEBUG_VIEW_ENABLE" &&
                       EffectRequirements::Effect(uniform.effect, MxaoEffect) &&
                       uniform.count == 1 && uniform.bools && uniform.bools[0];
            });
        if (!report.laneIndex && multiLane && std::exchange(state.primaryPreviewEnabled, preview) && !preview)
            for (auto &sibling : state.externalSiblings) sibling.ResetExternalPreview();
        const PreviewCadence::Key previewKey{f.stream, gen, state.appliedSettings.load(std::memory_order_acquire),
                                             preview ? OwnedDepthReloadSerial(runtime) : 0};
        if (preview)
        {
            const auto prior = std::move(lane.externalPreviewProbe);
            if (prior && lane.externalProbeKey == previewKey && prior->GpuIdle() && prior->Executed())
                lane.externalPreviewCadence.Recorded(previewKey);
            effects.previewProbe = lane.externalPreviewCadence.ProbeOnly(previewKey);
        }
        else
            lane.ResetExternalPreview();
        std::optional<Diagnostics::FilterProbe> probe;
        if (!warmup && !effects.previewProbe && !state.externalFilterSample) {
            state.filterTiming.BindRuntime({Key(runtime), gen, 0, Selection::Watch(runtime).Read().revision});
            probe = state.filterTiming.Probe(GetTickCount64(), state.externalSourceSequence + 1,
                Diagnostics::FilterTiming::QueueBinding::CallerAtSubmit);
            effects.sampleTiming = probe && target.gpuTiming.Init(*device.Get());
        }
        struct Call
        {
            CoreApi &api;
            OwnedRuntime::Lease &lease;
            ExternalEffects &effects;
            std::shared_ptr<OwnedRuntime::Resource> scratch;
            std::shared_ptr<OwnedRuntime::Resource> depth;
            std::shared_ptr<ExternalInputs> inputs;
            ExternalBatch::Use use;
        } call{state.api, lease, effects, lane.scratch, depthOwner, inputs};
        if (report.laneIndex && (!Selected(Stage::BeforeSr) || !primaryCanReplay() ||
            state.spatialRevision != Selection::Watch(state.identity).Read().revision))
        {
            status.reason = Reason::EffectBatchPending;
            return false;
        }
        inputTiming.End();
        report.selectionStep = "record";
        const auto record = [&] { return ExternalState::WithRestoredState(
            list,
            [](NativeList *native, void *data) {
                auto &c = *static_cast<Call *>(data);
                c.use = c.lease.BeginExternal(native);
                if (!c.use)
                    return false;
                if (!c.use->KeepAlive(c.scratch) || (c.depth && !c.use->KeepAlive(c.depth)) || !c.use->KeepAlive(c.inputs))
                {
                    c.use->Quarantine();
                    return false;
                }
                try
                {
                    return c.api.recordExternalList(c.effects.runtime, native, ExternalEffects::Record, &c.effects);
                }
                catch (...)
                {
                    c.use->Quarantine();
                    return false;
                }
            },
            &call); };
        const bool recorded = timed(wall.recordMs, record);
        if (call.use && warmup && effects.techniques)
        {
            lane.externalWarmupUse = call.use;
            lane.externalWarmup = key;
        }
        if (recorded && effects.previewProbe)
        {
            lane.externalProbeKey = previewKey;
            lane.externalPreviewProbe = call.use;
        }
        else if (preview && !call.use)
            lane.ResetExternalPreview();
        const bool applied = recorded && !effects.previewProbe;
        status.reason = warmup ? Reason::EffectInputsPending
                        : !recorded ? Reason::SelectionPending
                        : effects.previewProbe ? Reason::ExternalPreviewProbe
                                               : Reason::ExecutionUnverified;
        status.techniques = recorded ? effects.techniques : 0;
        if (call.use)
            status.submission = SubmissionState::RecordedOrUncertain;
        if (applied)
        {
            status.frame = ++state.externalSourceSequence;
            state.latestExternalFilterUse = call.use;
            if (effects.sampleTiming)
                state.externalFilterSample = State::ExternalFilterSample{*probe, call.use, lane.scratch};
            static std::atomic<uint64_t> count{};
            const auto n = ++count;
            if (OwnedRuntime::ShouldReportDiagnosticCount(n))
                LOG_INFO("HoYoShade external BeforeSR recorded count={} stream={} extent={}x{} color_format={} "
                         "depth_bound={} depth_transform={} techniques={} external_lane={}",
                         n, f.stream, f.width, f.height, unsigned(d.Format), depth, unsigned(transform),
                         effects.techniques, report.laneIndex);
        }
        wall.applied = applied;
        return applied;
    }
    catch (...)
    {
        wall.reason = Reason::InternalFailure;
        return false;
    }
}
