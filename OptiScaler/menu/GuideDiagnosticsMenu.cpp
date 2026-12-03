// SPDX-License-Identifier: GPL-3.0-or-later
#include "pch.h"
#include "GuideDiagnosticsMenu.h"
#include <Config.h>
#include <State.h>
#include <dlssnr/HistoryThresholds.h>
#include <Util.h>
#include <runtime/GameIdentity.h>
#include <runtime/GuideCapture.h>
#include <runtime/GuideDiagnostics.h>
#include <runtime/GuideCalibrationRuntime.h>
#include <runtime/GuidePairExport.h>
#include <menu/UiLocalization.h>
#include <shaders/dlssnr/DlssNr_HistoryDebug.h>
#include <shaders/dlssnr/DlssNr_ZzzFinishedResidual.h>
#include <menu/NrPresentFb16StatusText.h>
#include <imgui/imgui.h>
#include <bcrypt.h>
#include <json.hpp>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#pragma comment(lib,"bcrypt.lib")
#if defined(_MSC_VER)
#pragma execution_character_set("utf-8")
#endif

namespace GuideDiagnosticsMenu {
namespace {
bool frozen=false,sessionPreviewOff=false;
bool historyWindowOpen=false,historyTableFrozen=false,historyMeasurementRequested=false;
unsigned historyView=0;
constexpr auto& FinishedPreviewChoices = DlssNr::PresentFb16::PreviewChoices;

bool FinishedRoute()
{
    using namespace DlssNr::ZzzFinishedResidual;
    return SelectedRoute() != Route::None;
}

bool FinishedHistoryPreview(const Config& config)
{
    return FinishedRoute() && (config.DlssNrHoldFrame.value_or_default() ||
        DlssNr::ZzzFinishedResidual::WantsFilter(config.DlssNrReconstruction.value_or_default(),
            config.DlssNrApplyModel.value_or_default(), config.DlssNrCompare.value_or_default() ||
            config.DlssNrDebugView.value_or_default() || config.DlssNrShowSkinMask.value_or_default(),
            config.DlssNrReconstructionStrength.value_or_default(), config.DlssNrReconstructionHistoryMs.value_or_default()));
}

unsigned HistoryViewFor(bool finished)
{
    return finished && (historyView + 1 >= IM_ARRAYSIZE(FinishedPreviewChoices) ||
        !FinishedPreviewChoices[historyView + 1]) ? 0u : historyView;
}

GuideCapture::Stream StreamFor(unsigned mode) {
    if(mode==1)return GuideCapture::Stream::Source;
    if(mode>=2&&mode<=4)return GuideCapture::Stream::NrModel;
    if(mode>=5&&mode<=7)return GuideCapture::Stream::Fg;
    if(mode==8)return GuideCapture::Stream::History;
    return GuideCapture::Stream::Count;
}
void SyncDemand(Config* c) {
    if(!c)return;
    GuideCapture::PreviewDemand d;
    const auto mode=sessionPreviewOff?0u:std::min(c->DlssNrGuidePreview.value_or_default(),8u);
    d.mode=static_cast<GuideCapture::PreviewMode>(mode);
    d.raw=c->DlssNrGuidePreviewRaw.value_or_default();
    d.flipY=c->DlssNrGuidePreviewFlipY.value_or_default();
    d.gain=c->DlssNrGuidePreviewMotionGain.value_or_default();d.frozen=frozen;
    d.historyView=HistoryViewFor(mode==8 && FinishedHistoryPreview(*c));
    if(mode)GuideDiagnostics::OnlyGenerated().store(false,std::memory_order_release);
    GuideCapture::SetPreviewDemand(d);
}
std::string DiskSha256(const std::filesystem::path& path){
    BCRYPT_ALG_HANDLE algorithm=nullptr;BCRYPT_HASH_HANDLE hash=nullptr;
    struct Cleanup{BCRYPT_ALG_HANDLE& a;BCRYPT_HASH_HANDLE& h;~Cleanup(){if(h)BCryptDestroyHash(h);if(a)BCryptCloseAlgorithmProvider(a,0);}} cleanup{algorithm,hash};
    DWORD length=0,bytes=0;
    if(BCryptOpenAlgorithmProvider(&algorithm,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0||
       BCryptGetProperty(algorithm,BCRYPT_OBJECT_LENGTH,reinterpret_cast<PUCHAR>(&length),sizeof(length),&bytes,0)<0)return {};
    std::vector<unsigned char> object(length);
    if(BCryptCreateHash(algorithm,&hash,object.data(),length,nullptr,0,0)<0)return {};
    std::ifstream file(path,std::ios::binary);if(!file)return {};
    std::array<unsigned char,65536> block{};
    while(file){file.read(reinterpret_cast<char*>(block.data()),block.size());const auto got=file.gcount();
        if(got>0&&BCryptHashData(hash,block.data(),static_cast<ULONG>(got),0)<0)return {};}
    if(!file.eof())return {};
    std::array<unsigned char,32> digest{};if(BCryptFinishHash(hash,digest.data(),static_cast<ULONG>(digest.size()),0)<0)return {};
    std::ostringstream out;out<<std::hex<<std::uppercase<<std::setfill('0');for(auto c:digest)out<<std::setw(2)<<unsigned(c);return out.str();
}

struct ExportState {
    std::atomic<bool> busy{false};
    std::mutex mutex;
    std::string result;
};
ExportState& Exports(){static auto* state=new ExportState;return *state;}
struct ExportJob {
    GuideCapture::Stream stream;
    std::filesystem::path dll,output;
    GuidePairExport::ExportIdentity identity;
    HMODULE module=nullptr;
    bool pair=true,viewKnown=false,aligned=false;
    std::string pairCaptureStatus;
    GuideDiagnostics::View view;
};
nlohmann::ordered_json FactsJson(const FrameTrace::Facts& f) {
    nlohmann::ordered_json j;
    j["kind"]=static_cast<unsigned>(f.kind);j["kindName"]=FrameTrace::KindName(f.kind);
    j["api"]=static_cast<unsigned>(f.api);
#define F6_FACT(name) j[#name]=f.name
    F6_FACT(evaluateOrdinal);F6_FACT(apiFeature);F6_FACT(epoch);F6_FACT(feature);F6_FACT(configuration);F6_FACT(owner);
    F6_FACT(context);F6_FACT(colour);F6_FACT(depth);F6_FACT(motion);F6_FACT(queue);F6_FACT(fenceValue);
    F6_FACT(token);F6_FACT(tokenKnown);F6_FACT(querySequence);F6_FACT(queryBeginTick);F6_FACT(queryEndTick);
    F6_FACT(presentedInterval);F6_FACT(sdkStatus);F6_FACT(queryIntervalKnown);
    F6_FACT(scaleX);F6_FACT(scaleY);F6_FACT(jitterX);F6_FACT(jitterY);F6_FACT(constantsKnown);
    F6_FACT(depthInverted);F6_FACT(reset);F6_FACT(nrResult);F6_FACT(nrReason);F6_FACT(nrOutcomeKnown);
    F6_FACT(pixelPhaseVerified);F6_FACT(generatedIdentityKnown);F6_FACT(displayIdentityKnown);
#undef F6_FACT
    return j;
}
nlohmann::ordered_json SnapshotJson(const GuideDiagnostics::Snapshot& v) {
    nlohmann::ordered_json j={{"source",v.source},{"epoch",v.epoch},{"feature",v.feature},
        {"owner",v.owner},{"configuration",v.configuration},{"tick",v.tick},
        {"stage",GuideDiagnostics::StageName(v.stage)},{"reason",v.reason}};
#define F6_SNAP(name) j[#name]=v.name
    F6_SNAP(sdkQueryObserved);F6_SNAP(sdkQueryResult);F6_SNAP(sdkQuerySequence);F6_SNAP(sdkPreviousQueryTick);
    F6_SNAP(sdkQueryTick);F6_SNAP(sdkQueryBeginNs);F6_SNAP(sdkQueryEndNs);F6_SNAP(sdkPreviousQueryEndNs);
    F6_SNAP(sdkPresentedInterval);F6_SNAP(sdkIntervalKnown);F6_SNAP(sdkStatus);F6_SNAP(sdkStatusKnown);
    F6_SNAP(sdkOptionsKnown);F6_SNAP(sdkOptionsCalled);F6_SNAP(sdkOptionsResult);F6_SNAP(sdkOptionsMode);
    F6_SNAP(scaleX);F6_SNAP(scaleY);F6_SNAP(jitterX);F6_SNAP(jitterY);
    F6_SNAP(generatedIdentityKnown);F6_SNAP(phaseVerified);
#undef F6_SNAP
    return j;
}
void WriteSnapshot(const ExportJob& job,const std::filesystem::path& path) {
    nlohmann::ordered_json report={{"schema","f6.guide-trace.v2"},{"pid",job.identity.pid},
        {"diskDllSHA",job.identity.diskDllSHA},{"loadedMemoryKnown",false},{"loadedMemorySHA",nullptr},
        {"observationOnly",true},{"traceSnapshotKnown",job.viewKnown},
        {"droppedEvents",job.view.droppedEvents},{"revision",job.view.revision}};
    if(job.pair)report["pairCaptureStatus"]=job.pairCaptureStatus;
    for(const auto& lane:job.view.lanes)report["consumers"].push_back({
        {"observations",lane.observations},{"latest",SnapshotJson(lane.latest)},{"completed",SnapshotJson(lane.completed)}});
    auto events=job.view.events;
    std::sort(events.begin(),events.end(),[](const auto& a,const auto& b){return a.sequence<b.sequence;});
    for(const auto& e:events)if(e.sequence)report["events"].push_back({
        {"sequence",e.sequence},{"tick",e.tick},{"tickNs",e.tickNs},{"source",e.source},{"sourceTick",e.sourceTick},
        {"picture",e.picture},{"providerFrame",e.providerFrame},{"consumer",static_cast<unsigned>(e.consumer)},
        {"stage",GuideDiagnostics::StageName(e.stage)},{"reason",e.reason},{"resultKnown",e.resultKnown},
        {"apiResult",e.apiResult},{"presentReturned",e.presentReturned},{"facts",FactsJson(e.facts)}});
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path,std::ios::binary);out<<report.dump(2);out.flush();
    if(!out)throw std::runtime_error("snapshot write failed");
}
void StampExport(ExportJob& job) {
    job.identity.diskDllSHA=DiskSha256(job.dll);
    SYSTEMTIME utc{};GetSystemTime(&utc);
    std::ostringstream time;time<<std::setfill('0')<<std::setw(4)<<utc.wYear<<'-'
        <<std::setw(2)<<utc.wMonth<<'-'<<std::setw(2)<<utc.wDay<<'T'
        <<std::setw(2)<<utc.wHour<<':'<<std::setw(2)<<utc.wMinute<<':'<<std::setw(2)<<utc.wSecond<<'Z';
    job.identity.capturedUtc=time.str();
}
std::string WriteAlignedPairs(ExportJob& job) {
    constexpr std::array names{"source","nr-model","fg","nr-history"};
    std::array<std::vector<GuideCapture::Image>,names.size()> pairs;
    const auto deadline=GuideDiagnostics::Now()+15000;
    while(GuideDiagnostics::Now()<deadline){
        bool ready=true;
        for(size_t i=0;i<pairs.size();++i){
            if(pairs[i].empty())pairs[i]=GuideCapture::DrainPairs(static_cast<GuideCapture::Stream>(i));
            ready=ready && pairs[i].size()==2;
        }
        if(ready)break;
        Sleep(20);
    }
    StampExport(job);
    for(size_t i=0;i<pairs.size();++i){
        if(const char* why=GuidePairExport::Validate(pairs[i],job.identity))
            return std::string("Pair unavailable (")+names[i]+"): "+why;
        for(size_t j=0;j<2;++j){
            const auto& src=pairs[0][j].stamp.rawSource;
            const auto& actual=pairs[i][j].stamp.rawSource;
            if(!src || !actual || !src->evaluateFrame || src->evaluateFrame!=actual->evaluateFrame ||
               src->context!=actual->context || src->generation!=actual->generation || src->feature!=actual->feature ||
               src->inputDepth!=actual->inputDepth || src->inputMotion!=actual->inputMotion)
                return "Pair unavailable: NGX source identity differs";
        }
    }
    if(pairs[0][1].stamp.rawSource->evaluateFrame-pairs[0][0].stamp.rawSource->evaluateFrame!=1)
        return "Pair unavailable: nonadjacent NGX evaluates";
    const auto directory=job.output.parent_path()/job.output.stem();
    std::filesystem::create_directories(directory);
    for(size_t i=0;i<pairs.size();++i){
        std::ofstream out(directory/(std::string(names[i])+".json"),std::ios::binary);
        if(!GuidePairExport::Write(out,pairs[i],job.identity) || !out.flush())
            return std::string("Write failed: ")+names[i];
    }
    return "Aligned source pairs exported: "+directory.string();
}
std::string WriteSceneGates(const ExportJob& job,const std::vector<GuideCapture::Image>& images) {
    using Json=nlohmann::ordered_json;
    const auto& first=images.front().stamp;
    if(!first.rawSource || !first.rawSource->evaluateFrame || first.rawSource->evaluateFrame==UINT64_MAX ||
       !first.rawSource->context || !first.rawSource->generation || !first.rawSource->feature || !first.owner || !first.configuration)
        return "Gate pair unavailable: missing Evaluate identity";
    Json report={{"schema","f6.nr-scene-gates.v1"},{"pid",job.identity.pid},{"diskDllSHA",job.identity.diskDllSHA},
        {"loadedMemoryKnown",false},{"layout",{"compactReason,fullReason,compactScale,appliedScale","pixelXY,oldBaseXY",
        "oldFractionXY,currentDepth,fullBranch","tap0: weight,oldDepth,appearance,motionError","tap1","tap2","tap3",
        "motionXY,compactCellXY","depthTexelXY,motionTexelXY","compactDepth,compactWeight,commonMotionXY"}},
        {"branchKey","0 pass; 1 invalid current key or outside; 2 no footprint; 10+8*tap+offset: 0 invalid history, 1 absolute depth limit, 2 appearance, 3 depth and motion, 4 unsupported depth footprint, 5 motion"},
        {"compactReasonKey","integer part: original preview reason; fractional part times 16: 1 current footprint insufficient, 2 invalid prior primary, 3 nearer primary incompatible, 4 insufficient accepted history mass"},
        {"classOrder",{"neither","compactOnly","fullOnly","both"}}};
    for(size_t index=0;index<images.size();++index){
        const auto& image=images[index];const auto& stamp=image.stamp;const auto& raw=stamp.rawSource;
        if(!image.valid || image.stream!=GuideCapture::Stream::SceneGates || image.width!=160 || image.height!=96 || image.colour.size()!=160*96 ||
           !raw || raw->evaluateFrame!=first.rawSource->evaluateFrame+index || raw->context!=first.rawSource->context ||
           raw->feature!=first.rawSource->feature || raw->generation!=first.rawSource->generation || stamp.source!=first.source+index ||
           stamp.owner!=first.owner || stamp.feature!=first.feature || stamp.epoch!=first.epoch || stamp.configuration!=first.configuration)
            return "Gate pair unavailable: nonadjacent Evaluate, domain or atlas layout";
        Json frame={{"stamp",SnapshotJson(stamp)},{"evaluate",raw->evaluateFrame},{"rawContext",raw->context},
            {"evaluateClock",stamp.colourChoice=="owned ZZZ NGX wrapper Evaluate attempt"?"zzz-wrapper-source-attempt":"producer-evaluate"},
            {"rawGeneration",raw->generation},{"historySource",stamp.historySource},{"historyAvailable",stamp.historyAvailable},
            {"pictureSize",{stamp.colour.region.width,stamp.colour.region.height}},{"previewFlipY",image.sceneGateFlipY},
            {"grid",{16,96}},{"sampleOrder","resource rows top to bottom, x increasing; previewFlipY reverses rows only for display statistics"}};
        std::array<std::array<unsigned,4>,2> counts{};
        unsigned compactOutside=0, fullOutside=0;
        const auto guide=[](const GuideDiagnostics::Resource& resource) {
            const auto& rect=resource.region;
            return Json{{"format",resource.format},{"allocation",{resource.width,resource.height}},
                {"rect",{rect.x,rect.y,rect.width,rect.height}}};
        };
        frame["evaluateGuides"]={{"depth",guide(raw->depth)},{"motion",guide(raw->motion)},
            {"mvScale",{raw->scaleX,raw->scaleY}},{"jitter",{raw->jitterX,raw->jitterY}},
            {"jitterKnown",raw->jitterKnown},{"flagsKnown",raw->flagsKnown},{"depthInverted",raw->depthInverted},
            {"lowResMotion",raw->lowRes},{"motionJittered",raw->jittered}};
        for(unsigned row=0;row<96;++row)for(unsigned col=0;col<16;++col){
            const auto* values=image.colour.data()+row*160+col*10;
            if(stamp.historyAvailable){
                const bool compact=values->r!=0.f && values->r!=12.f, full=values->g!=0.f;
                ++counts[(image.sceneGateFlipY?95-row:row)>=48][unsigned(compact)+2u*unsigned(full)];
                compactOutside+=values->r>=6.f && values->r<7.f;
                fullOutside+=values->g==6.f;
            }
            Json sample=Json::array();
            for(unsigned field=0;field<10;++field){const auto& value=values[field];sample.push_back({value.r,value.g,value.b,value.a});}
            frame["samples"].push_back(std::move(sample));
        }
        frame["historyOutsideSamples"]={{"sampled",stamp.historyAvailable?1536:0},
            {"compact",compactOutside},{"full",fullOutside}};
        frame["displayTopBottomCounts"]=counts;report["frames"].push_back(std::move(frame));
    }
    std::ofstream out(job.output,std::ios::binary);out<<report.dump();out.flush();
    return out?"Scene gate pair exported: "+job.output.string():"Scene gate export write failed";
}
void RunPairExport(std::unique_ptr<ExportJob> job) noexcept {
    std::string result="Pair export failed";
    try {
        if(job->aligned)result=WriteAlignedPairs(*job);
        else {
        const auto deadline=GuideDiagnostics::Now()+15000;
        std::vector<GuideCapture::Image> images;
        while(job->pair&&GuideDiagnostics::Now()<deadline){
            images=GuideCapture::DrainPairs(job->stream);
            if(!images.empty())break;
            Sleep(20); // this explicit offline worker never blocks a source/render callback
        }
        if(job->pair&&images.size()!=2){
            std::array<GuideCapture::Image,2> incomplete;
            if(GuideCapture::ReadPair(job->stream,incomplete,job->pairCaptureStatus))
                images.assign(std::make_move_iterator(incomplete.begin()),std::make_move_iterator(incomplete.end()));
        }
        StampExport(*job);
        auto tracePath=job->output;tracePath.replace_extension(".trace.json");
        WriteSnapshot(*job,tracePath);
        if(!job->pair)result="Snapshot exported: "+tracePath.string();
        else if(images.size()!=2)result="Pair unavailable: "+job->pairCaptureStatus+"; trace exported";
        else if(job->stream==GuideCapture::Stream::SceneGates)result=WriteSceneGates(*job,images);
        else {
            if(const char* why=GuidePairExport::Validate(images,job->identity))result=std::string("Pair unavailable: ")+why;
            else {
                std::filesystem::create_directories(job->output.parent_path());
                std::ofstream out(job->output,std::ios::binary);
                if(out&&GuidePairExport::Write(out,images,job->identity)){
                    out.flush();result=out?"Pair exported: "+job->output.string():"Pair export write failed";
                }else result="Pair export write failed";
            }
        }
        }
    }catch(const std::exception& e){result=std::string("Pair export failed: ")+e.what();}
    catch(...){result="Pair export failed";}
    auto& state=Exports();
    {std::lock_guard lock(state.mutex);state.result=std::move(result);}
    state.busy.store(false,std::memory_order_release);
}
DWORD WINAPI PairWorker(void* context) noexcept {
    const auto module=static_cast<ExportJob*>(context)->module;
    RunPairExport(std::unique_ptr<ExportJob>(static_cast<ExportJob*>(context)));
    if(module)FreeLibraryAndExitThread(module,0);
    return 0;
}
void ExportPair(unsigned mode,bool pair=true,bool aligned=false,bool gates=false) {
    auto& state=Exports();bool expected=false;
    if(!state.busy.compare_exchange_strong(expected,true,std::memory_order_acq_rel))return;
    auto job=std::make_unique<ExportJob>();
    job->stream=gates?GuideCapture::Stream::SceneGates:StreamFor(mode);job->dll=Util::DllPath();job->pair=pair;
    job->aligned=aligned;
    job->viewKnown=GuideDiagnostics::Read(job->view);
    job->identity.pid=GetCurrentProcessId();
    GuideCapture::PreviewSnapshot displayed;
    job->identity.configuration=GuideCapture::ReadDisplayed(displayed)?std::to_string(displayed.configuration):"unobserved";
    job->output=job->dll.parent_path()/"diagnostics"/
        ((gates?"nr-gates-":"guide-pair-")+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GuideDiagnostics::Now())+".json");
    if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,reinterpret_cast<LPCWSTR>(&PairWorker),&job->module)){
        state.busy.store(false);return;}
    if(pair && !(aligned?GuideCapture::RequestAlignedPairs():GuideCapture::RequestPair(job->stream))){
        FreeLibrary(job->module);std::lock_guard lock(state.mutex);state.result="Capture busy; request again";state.busy.store(false);return;}
    {std::lock_guard lock(state.mutex);state.result=pair?"Waiting for two adjacent actual source frames (15 s maximum)":"Exporting immutable event snapshot";}
    auto* context=job.release();const auto thread=CreateThread(nullptr,0,PairWorker,context,0,nullptr);
    if(thread)CloseHandle(thread);else{
        std::unique_ptr<ExportJob> failed(context);FreeLibrary(failed->module);state.busy.store(false);}
}
void SnapshotStatus() {
    GuideCapture::PreviewSnapshot displayed;
    const bool have=GuideCapture::ReadDisplayed(displayed);
    // Fixed three-line region: identity always belongs to the displayed snapshot.
    ImGui::BeginChild("GuideDisplayedStatus",ImVec2(0,ImGui::GetTextLineHeightWithSpacing()*7.3f),false);
    if(have){
        const auto now=GuideDiagnostics::Now();
        MenuText::Text("已提交预览源帧 %llu／代次 %llu／快照 %llu",
            displayed.source,displayed.epoch,displayed.serial);
        MenuText::Text("feature %llu／配置 %llu／owner %llu",
            displayed.feature,displayed.configuration,displayed.owner);
        MenuText::Text("%u × %u／源帧年龄 %llu ms／%s",
            displayed.width,displayed.height,now>=displayed.tick?now-displayed.tick:0,frozen?"已冻结":"实时预览");
    }else{
        MenuText::TextUnformatted("显示源帧／代次：尚不可用");
        MenuText::TextUnformatted("显示 feature／配置／owner：尚不可用");
        MenuText::TextUnformatted("等待所选 GPU 快照完成、Reset 并提交显示");
    }
    GuideCapture::PreviewProgress progress;
    if(GuideCapture::ReadPreviewProgress(progress)){
        MenuText::TextWrapped("采样：%s",progress.producerReason);
        MenuText::TextWrapped("输出：%s",progress.outputReason);
        MenuText::Text("进程累计：录制 %llu／提交 %llu／GPU完成 %llu／Reset %llu／发布 %llu／预览提交 %llu",
            progress.recorded,progress.submitted,progress.gpuCompleted,progress.reset,progress.published,progress.outputSubmitted);
        MenuText::Text("限频 %llu／槽忙 %llu／锁忙 %llu；图像为全屏背景，不在窗口内嵌入",
            progress.rateLimited,progress.slotsBusy,progress.lockBusy);
    }
    ImGui::EndChild();
}
}
void ExportPreviewPair(Config& config) {
    const auto mode = sessionPreviewOff ? 0u : config.DlssNrGuidePreview.value_or_default();
    ExportPair(StreamFor(mode) == GuideCapture::Stream::Count ? 2u : mode,true,false,config.DlssNrReconstruction.value_or_default());
}
void Visibility(bool visible) noexcept {
    if(!visible){NrHistoryDebug::Request(false);GuideCapture::RequestHistoryMeasurement(false);}
    GuideDiagnostics::SetConsumerObservationDemand(visible);
    try {
        if(GuideCalibrationRuntime::Active())GuideCalibrationRuntime::Stop();
        if(!visible)GuideDiagnostics::OnlyGenerated().store(false,std::memory_order_release);
        SyncDemand(Config::Instance()); // menu closure does not stop the GPU preview
    }catch(...){}
}
void RenderHistoryThresholds(Config& config, bool reconstruction)
{
    const float depthMax = reconstruction ? DlssNr::HistoryThresholds::ReconstructionDepthMax : .05f;
    const float motionMax = reconstruction ? DlssNr::HistoryThresholds::ReconstructionMotionMax : 32.f;
    const float colourMax = reconstruction ? DlssNr::HistoryThresholds::ReconstructionColourMax : .50f;
    float depth = reconstruction ? DlssNr::HistoryThresholds::Depth(config) :
        std::min(depthMax, config.DlssNrPresentedTemporalDepthTolerance.value_or_default());
    float motion = reconstruction ? DlssNr::HistoryThresholds::Motion(config) :
        config.DlssNrPresentedTemporalMotionTolerance.value_or_default();
    float colour = reconstruction ? DlssNr::HistoryThresholds::Colour(config) :
        config.DlssNrPresentedTemporalColourTolerance.value_or_default();
    if (MenuText::SliderFloat(reconstruction ? "重构：深度阈值" : "持续保留：深度容差", &depth, 0.f, depthMax, "%.3f"))
    {
        if (reconstruction) config.DlssNrReconstructionDepthTolerance = depth;
        else config.DlssNrPresentedTemporalDepthTolerance = depth;
    }
    if (reconstruction)
        MenuText::ItemHelp("放宽相容草层的相对深度，不关闭人物遮挡检查。模型网格路线仍使用其保守限制。");
    if (MenuText::SliderFloat(reconstruction ? "重构：运动阈值" : "持续保留：运动容差", &motion,
                              DlssNr::HistoryThresholds::MotionMin, motionMax, "%.2f px"))
    {
        if (reconstruction) config.DlssNrReconstructionMotionTolerance = motion;
        else config.DlssNrPresentedTemporalMotionTolerance = motion;
    }
    if (reconstruction)
        MenuText::ItemHelp("控制局部运动差容差（扣除有证据的共同镜头运动后比较）；调高可减少草叶等局部晃动导致的紫色拒绝。");
    if (MenuText::SliderFloat(reconstruction ? "重构：颜色阈值" : "持续保留：颜色容差", &colour,
                              DlssNr::HistoryThresholds::ColourMin, colourMax, "%.3f"))
    {
        if (reconstruction) config.DlssNrReconstructionColourTolerance = colour;
        else config.DlssNrPresentedTemporalColourTolerance = colour;
    }
    if (reconstruction)
        MenuText::ItemHelp("原画变化过大时减少历史贡献。独立于持续保留，不是 Look 的颜色强度。");
}

void RenderHistoryTuning(Config& config, bool reconstruction) {
    MenuText::SeparatorText(reconstruction ? "NR重构(实验性)" : "每源帧持续保留：可信范围");
    RenderHistoryThresholds(config, reconstruction);
    if (reconstruction) return;
    MenuText::TextWrapped("持续保留的相对深度容差最多为 5%；颜色限制原画与历史的差异，运动限制局部运动场的差异。");
    if(MenuText::TreeNode("持续保留高级参数")) {
        float noise=config.DlssNrPresentedTemporalNoiseFloor.value_or_default();
        if(MenuText::SliderFloat("持续保留：噪声下限",&noise,0.0f,0.1f,"%.3f"))config.DlssNrPresentedTemporalNoiseFloor=noise;
        ImGui::TreePop();
    }
}
void OpenHistoryWindow() noexcept {
    if(!historyWindowOpen)historyMeasurementRequested=false;
    historyWindowOpen=true;
}
void RenderHistoryPreviewSelector(Config& config)
{
    constexpr const char* images[] = { "关闭", "实际贡献", "拒绝原因", "历史年龄", "重投影出生颜色",
                                       "当前 NR（模型域）", "融合结果（模型域）", "最终稳定权重" };
    const bool english = NextgenUi::English();
    const char* finishedImages[] = { "关闭", english ? "RGB difference###Fb16Diff" : "RGB 差值###Fb16Diff",
        "拒绝原因", "历史年龄", "重投影出生颜色",
        english ? "Fresh NR (picture)###ZzzFreshNR" : "当前 NR（成片）###ZzzFreshNR",
        english ? "Corrected NR (picture)###ZzzCorrectedNR" : "历史修正 NR（成片）###ZzzCorrectedNR", "最终稳定权重" };
    const bool finished = FinishedHistoryPreview(config);
    int image = config.DlssNrGuidePreview.value_or_default() == 8 && !sessionPreviewOff ? int(HistoryViewFor(finished) + 1) : 0;
    const char* label = finished ? (english ? "Present FB16 preview###NrHistoryPreview" : "呈现 FB16 预览###NrHistoryPreview")
                                 : "细节保留调试图###NrHistoryPreview";
    if (MenuText::Segmented(label, &image, finished ? finishedImages : images, IM_ARRAYSIZE(images),
                           nullptr, finished ? FinishedPreviewChoices : nullptr))
    {
        sessionPreviewOff = false;
        config.DlssNrGuidePreview = image ? 8u : 0u;
        if (image)
            GuideDiagnostics::OnlyGenerated().store(false, std::memory_order_release);
        historyView = image ? unsigned(image - 1) : 0u;
        SyncDemand(&config);
    }
    if (finished && image == 1)
        MenuText::TextWrapped("%s", DlssNr::PresentFb16::DifferenceText(english));
}
void RenderHistoryWindow(Config* config) {
    if(!historyWindowOpen||!config){NrHistoryDebug::Request(false);GuideCapture::RequestHistoryMeasurement(false);return;}
    ImGui::SetNextWindowSize(ImVec2(860,570),ImGuiCond_FirstUseEver);
    const bool visible=MenuText::Begin("NR 每帧细节保留调试###NrHistoryPerFrame",&historyWindowOpen);
    if(!visible||!historyWindowOpen)
    {NrHistoryDebug::Request(false);GuideCapture::RequestHistoryMeasurement(false);ImGui::End();return;}
    NextgenUi::DrawWindowShadow();
    NrHistoryDebug::Request(!historyTableFrozen);
    static NrHistoryDebug::View view;
    const bool reconstruction=config->DlssNrReconstruction.value_or_default();
    const bool finished = FinishedHistoryPreview(*config);
    const bool active=config->DlssNrEnabled.value_or_default() &&
        (reconstruction ? config->DlssNrReconstructionStrength.value_or_default()>0.f : config->DlssNrPresentedTemporalDetail.value_or_default());
    ImGui::BeginDisabled(!active);
    MenuText::Checkbox("采样历史贡献（GPU 读回）",&historyMeasurementRequested);
    ImGui::EndDisabled();
    const bool measure=active && historyMeasurementRequested;
    GuideCapture::RequestHistoryMeasurement(measure);
    if(!historyTableFrozen)NrHistoryDebug::Read(view);
    MenuText::Checkbox("冻结帧记录（图像冻结用原预览条）",&historyTableFrozen);
    if (finished)
        MenuText::TextWrapped("%s", DlssNr::PresentFb16::DifferenceText(NextgenUi::English()));
    else
        MenuText::TextWrapped("拒绝图：绿=历史有贡献；黄绿=低可信稳定；蓝=有效但没有修正；灰=无相邻历史；浅灰=无效运动；紫=局部运动不符；褐=全尺寸可见性否决；黄=过期；橙=深度不符；红=越界；青=原画/结构不符；暗红=无效输入。");
    SnapshotStatus();
    const auto now=NrHistoryDebug::Now();
    if(view.count) {
        const auto& f=view.frames[(view.next+view.frames.size()-1)%view.frames.size()];
        MenuText::Text("显示源 %llu／历史源 %llu／配置 %llu／%llu ms 前",f.source,f.historySource,f.configuration,now>=f.tick?now-f.tick:0);
        MenuText::Text("深度 %s %u×%u／运动 %s %u×%u／工作 %u×%u／相位 %s",
            f.depth?"收到":"缺失",f.depthWidth,f.depthHeight,f.motion?"收到":"缺失",f.motionWidth,f.motionHeight,
            f.width,f.height,f.phase?"验证":"未验证");
        MenuText::Text("MV scale %.6g, %.6g／MV phase %.6g, %.6g／Z phase %.6g, %.6g",
            f.scaleX,f.scaleY,f.motionPhaseX,f.motionPhaseY,f.depthPhaseX,f.depthPhaseY);
        MenuText::Text("源间隔 %.2f ms／衰减 %.2f s／最长 %.2f s／强度 %.3f",f.delta*1000,f.duration,f.maxAge,f.strength);
        if (!finished)
            MenuText::Text("实际阈值：深度 %.3f／颜色 %.3f／运动 %.2f px／重构 %.0f ms",
                f.depthTolerance,f.colourTolerance,f.motionTolerance,f.stabilitySeconds*1000);
        if(measure) {
            static GuideCapture::ContributionSample measured;
            GuideCapture::ReadHistoryMeasurement(measured);
            const auto sampleNow=GuideDiagnostics::Now();
            if(measured.Matches(f.owner,f.configuration,f.source,sampleNow)) {
                if (finished)
                    MenuText::Text(NextgenUi::English()
                        ? "Completed RGB difference readback: %.2f%% of samples exceed %.0e; source %llu (%llu ms ago)."
                        : "RGB 差值读回：%.2f%% 的采样点超过 %.0e；源帧 %llu（%llu ms 前）。",
                        measured.changed*100, GuideCapture::ContributionThreshold, measured.source, sampleNow-measured.tick);
                else
                    MenuText::Text("已完成贡献采样：%.2f%% 采样点／源 %llu／%llu ms 前（独立异步采样，非每帧读回）",
                        measured.changed*100,measured.source,sampleNow-measured.tick);
            }
            else MenuText::TextUnformatted("已完成贡献采样：等待本配置结果；录制/准入不代表实际贡献。");
        }
    }else MenuText::TextUnformatted("等待当前源帧；NR 或持续保留关闭时不会伪造历史。");
    if(ImGui::BeginTable("NrHistoryFrames",8,ImGuiTableFlags_BordersInnerV|ImGuiTableFlags_RowBg|ImGuiTableFlags_ScrollY,ImVec2(0,0))) {
        constexpr const char* columns[]{"源帧","历史源","准入/历史","录制","提交","GPU完成","Reset","原因"};
        for(auto name:columns)MenuText::TableSetupColumn(name);
        ImGui::TableSetupScrollFreeze(0,1);ImGui::TableHeadersRow();
        for(unsigned n=0;n<view.count;++n) {
            const auto& f=view.frames[(view.next+view.frames.size()-1-n)%view.frames.size()];
            ImGui::TableNextRow();ImGui::TableNextColumn();MenuText::Text("%llu",f.source);
            ImGui::TableNextColumn();MenuText::Text("%llu",f.historySource);
            ImGui::TableNextColumn();MenuText::Text("%s / %s",f.admitted?"是":"否",f.history?"可用":"不可用");
            ImGui::TableNextColumn();MenuText::TextUnformatted(f.recorded?"是":"否");
            ImGui::TableNextColumn();MenuText::TextUnformatted(f.submitted?"是":"未证明");
            ImGui::TableNextColumn();MenuText::TextUnformatted(f.completed?"是":"未证明");
            ImGui::TableNextColumn();MenuText::TextUnformatted(f.reset?"已闭合":"未闭合");
            ImGui::TableNextColumn();MenuText::TextUnformatted(f.quarantined?"quarantined":f.reason);
        }
        ImGui::EndTable();
    }
    ImGui::End();
}
void Render(Config* config) {
    const bool nrEnabled=config&&config->DlssNrEnabled.value_or_default();
    const bool historyEnabled=config&&(config->DlssNrDetailReuse.value_or_default()||(config->DlssNrPresentedTemporalDetail.value_or_default() || config->DlssNrReconstruction.value_or_default()));
    MenuText::SeparatorText("深度与运动诊断");
    static GuideDiagnostics::View view;
    static uint64_t refreshed=0;
    const auto now=GuideDiagnostics::Now();
    if(!refreshed||now-refreshed>=250){if(GuideDiagnostics::Read(view))refreshed=now;}
    constexpr const char* consumers[]{"NR 模型","细节持续反馈","FG"};
    constexpr const char* stages[]{"未知","收到","拒绝","已录制","已提交","GPU 完成"};
    if(ImGui::BeginTable("GuideConsumerStates",3,ImGuiTableFlags_BordersInnerV)){
        for(unsigned n=0;n<3;++n){const auto& lane=view.lanes[n];const auto& s=lane.latest;
            ImGui::TableNextRow();ImGui::TableNextColumn();
            const auto display=GuideDiagnostics::Display::StateFor(static_cast<GuideDiagnostics::Consumer>(n),s,nrEnabled,historyEnabled);
            const bool observed=display==GuideDiagnostics::Display::State::Observed;
            const bool enabled=display!=GuideDiagnostics::Display::State::Disabled;
            MenuText::Text("%s：%s%s",consumers[n],!enabled?"已关闭":observed?stages[static_cast<unsigned>(s.stage)]:"尚未观测",
                observed&&GuideDiagnostics::Stale(s,now)?"（陈旧）":"");
            ImGui::TableNextColumn();
            if(!enabled)MenuText::TextUnformatted("未运行；深度／运动尚未观测");
            else if(!observed)MenuText::TextUnformatted("深度／运动尚未观测；准入尚未观测");
            else MenuText::Text("源 %llu；深度 %s／运动 %s；准入 %s",s.source,
                s.depth.present?"收到":"缺失",s.motion.present?"收到":"缺失",
                GuideDiagnostics::Display::Accepted(display,s)?"接受":"未接受");
            ImGui::TableNextColumn();
            if(lane.completed.tick)MenuText::Text("上次完成 %llu；年龄 %llu ms",lane.completed.source,
                GuideDiagnostics::Age(lane.completed,now));
            else MenuText::TextUnformatted("上次完成：尚未观测");
        }
        ImGui::EndTable();
    }
    if(MenuText::TreeNode("消费者详情与拒绝原因")){
        for(unsigned n=0;n<3;++n){ImGui::PushID(static_cast<int>(n));const auto& lane=view.lanes[n];const auto& s=lane.latest;
            MenuText::SeparatorText(consumers[n]);
            const auto display=GuideDiagnostics::Display::StateFor(static_cast<GuideDiagnostics::Consumer>(n),s,nrEnabled,historyEnabled);
            if(display!=GuideDiagnostics::Display::State::Observed){
                MenuText::TextUnformatted(display==GuideDiagnostics::Display::State::Disabled?
                    "当前消费者已关闭；未运行，深度／运动尚未观测":"当前消费者尚未观测到深度／运动");
                if(lane.completed.tick)MenuText::Text("上次完成 %llu；年龄 %llu ms",lane.completed.source,
                    GuideDiagnostics::Age(lane.completed,now));
                ImGui::PopID();continue;
            }
            MenuText::TextWrapped("原因：%s",s.reason.c_str());
            MenuText::Text("源 %llu；代次 %llu；配置 %llu；相位 %s",s.source,s.epoch,s.configuration,s.phaseVerified?"已验证":"未知");
            if(n==2&&!s.sdkConstantsKnown)
                MenuText::Text("深度行翻转 %d／运动行翻转 %d／运动 Y 取反 %d；SDK scale 未知；jitter 未知",
                    s.depthFlip,s.motionFlip,s.yNegated);
            else
                MenuText::Text("深度行翻转 %d／运动行翻转 %d／运动 Y 取反 %d；SDK scale %.7g, %.7g；jitter %.7g, %.7g",
                    s.depthFlip,s.motionFlip,s.yNegated,s.scaleX,s.scaleY,s.jitterX,s.jitterY);
            if(n==0)MenuText::Text("模型实际成功：%s",s.modelSuccess?"是":"未证明");
            if(n==1){MenuText::Text("历史源 %llu；可用 %d；融合已录制 %d；重置：%s",
                s.historySource,s.historyAvailable,s.fusionRecorded,s.resetReason.c_str());
                const auto& c=lane.completed;
                if(c.contributionKnown)MenuText::Text("源 %llu 的实际非零贡献比例 %.3f%%／有效覆盖 %.3f%%",
                    c.source,c.contribution*100.f,c.coverage*100.f);
                else MenuText::TextUnformatted("实际历史贡献：未知（录制融合不等于非零贡献）");
            }
            if(n==2){MenuText::Text("SDK 配置确认 %d；查询 result %d／status %u；生成帧身份：未知",
                s.sdkOptionsKnown,s.sdkQueryResult,s.sdkStatus);
                MenuText::TextUnformatted(s.uiProtected?"UI 已提供保护输入":"UI 未保护");
            }
            if(ImGui::BeginTable("GuideFields",3,ImGuiTableFlags_BordersInnerV)){
                for(unsigned f=0;f<static_cast<unsigned>(GuideDiagnostics::Field::Count);++f){
                    const auto& v=s.fields[f];ImGui::TableNextRow();ImGui::TableNextColumn();
                    MenuText::TextUnformatted(GuideDiagnostics::FieldNames[f]);ImGui::TableNextColumn();
                    if(v.valid)MenuText::Text("%.9g",v.value);else MenuText::TextUnformatted("未知");
                    ImGui::TableNextColumn();MenuText::TextUnformatted(GuideDiagnostics::OriginName(v.origin));
                }
                ImGui::EndTable();
            }
            ImGui::PopID();
        }
        ImGui::TreePop();
    }
}
void RenderPreviewStrip(Config* config) {
    if(!config)return;
    ImGui::PushID("UnifiedGuidePreview");
    if(MenuText::Button("打开每帧细节保留调试"))OpenHistoryWindow();
    const bool finished = FinishedHistoryPreview(*config);
    const bool english = NextgenUi::English();
    const char* names[]={"关闭","NR 编码前颜色","NR 输入颜色","NR 深度","NR 运动",
        "FG 颜色","FG 深度","FG 运动", finished ? (english ? "FB16 preview" : "FB16 预览")
                                                   : (english ? "History preview" : "历史预览")};
    int mode=sessionPreviewOff?0:static_cast<int>(std::min(config->DlssNrGuidePreview.value_or_default(),8u));
    if(MenuText::Segmented("输入资源预览",&mode,names,IM_ARRAYSIZE(names))){
        sessionPreviewOff=false;config->DlssNrGuidePreview=static_cast<uint32_t>(mode);
        if(mode)GuideDiagnostics::OnlyGenerated().store(false,std::memory_order_release);
    }
    MenuText::Checkbox("冻结最后完成的快照",&frozen);
    bool only=GuideDiagnostics::OnlyGenerated().load(std::memory_order_acquire);
    if(MenuText::Checkbox("临时只看生成帧（关闭菜单恢复）",&only)){
        if(only){sessionPreviewOff=true;mode=0;}
        GuideDiagnostics::OnlyGenerated().store(only,std::memory_order_release);
    }
    if(mode){
        bool raw=config->DlssNrGuidePreviewRaw.value_or_default();
        if(MenuText::Checkbox("原始资源坐标和值",&raw))config->DlssNrGuidePreviewRaw=raw;
        bool flip=config->DlssNrGuidePreviewFlipY.value_or_default();
        if(MenuText::Checkbox("仅预览上下翻转",&flip))config->DlssNrGuidePreviewFlipY=flip;
        if(mode==4||mode==7||(mode==8&&HistoryViewFor(finished)==0)){
            float gain=config->DlssNrGuidePreviewMotionGain.value_or_default();
            if(MenuText::SliderFloat("显示增益",&gain,.01f,4096.f,"%.2f",ImGuiSliderFlags_Logarithmic))
                config->DlssNrGuidePreviewMotionGain=gain;
        }
    }
    SyncDemand(config);
    SnapshotStatus();
    if(MenuText::TreeNode("预览详情／离线双帧")){
        const auto status=GuideCapture::PreviewStatus();
        MenuText::TextWrapped("%s",status.c_str());
        MenuText::TextWrapped("关闭菜单继续全屏预览；选择关闭才停止新增采样。当前不支持 HDR 输入／输出。显示变换不修改 NR／FG 输入。");
        MenuText::TextWrapped("双帧导出仅采集两张连续真实源帧；只有该请求使用 CPU 读回。缺少 guides 或来源身份时保持不可用。");
        ImGui::BeginDisabled(!mode||Exports().busy.load(std::memory_order_acquire));
        if(MenuText::Button("导出一次连续源帧对"))ExportPair(static_cast<unsigned>(mode));
        ImGui::EndDisabled();
        ImGui::BeginDisabled(Exports().busy.load(std::memory_order_acquire));
        if(MenuText::Button("导出同源帧 NR 与 FG 对照"))ExportPair(0,true,true);
        if(MenuText::Button("导出当前诊断快照"))ExportPair(static_cast<unsigned>(mode),false);
        ImGui::EndDisabled();
        {std::unique_lock lock(Exports().mutex,std::try_to_lock);if(lock.owns_lock()&&!Exports().result.empty())
            MenuText::TextWrapped("%s",Exports().result.c_str());}
        ImGui::TreePop();
    }
    ImGui::PopID();
}
} // namespace GuideDiagnosticsMenu
