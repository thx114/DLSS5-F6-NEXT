#pragma once
#include <array>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <cstdint>
#include <utility>
#include <d3d12.h>
#include <wrl/client.h>

namespace DlssNrCurrentOutput
{
struct BridgeSourceObservation
{
    uint64_t ordinal{}, endpointUs{}, owner{};
    const char* modelStage = "finished-dispatch-not-reached";
    bool exactPicture{}, requestedFb16{}, guideReady{};
    unsigned result{}, reason{};
};

struct Mode101Stamp
{
    uint64_t ordinal{}, previousOrdinal{}, attempt{}, generation{}, feature{}, context{};
    uint64_t guideEpoch{}, configuration{}, captureSerial{};
    uintptr_t swapchain{}, backbuffer{}, producerQueue{}, producerList{}, producerFence{};
    uint64_t producerTarget{};
    unsigned bufferIndex{}, backbufferFormat{}, workingEncoding{}, sourceEncoding{};
    bool dx11Bridge{};
    bool genshinTextureHistory{}, guideReasonsEncoded{};

    bool Valid() const
    {
        return ordinal && previousOrdinal && ordinal > previousOrdinal && ordinal - previousOrdinal == 1 &&
            attempt && generation && feature && context && guideEpoch && guideEpoch != UINT64_MAX && captureSerial &&
            swapchain && backbuffer && producerQueue && producerList && producerFence && producerTarget &&
            backbufferFormat != DXGI_FORMAT_UNKNOWN && workingEncoding >= 1 && workingEncoding <= 3 &&
            sourceEncoding >= 1 && sourceEncoding <= 4;
    }
};

struct Mode101Evidence
{
    static constexpr std::array names{"raw", "fresh", "corrected", "pictureMotion", "pictureDistrust", "previousRaw"};
    using Sources = std::array<ID3D12Resource*, names.size()>;
    static constexpr size_t PreviousRawIndex = names.size() - 1;
    static constexpr size_t PostCopyTargetIndex = names.size();
    static constexpr unsigned RoiLimit = 256;
    static constexpr UINT64 RoiReadbackLimit = 6ull * RoiLimit * RoiLimit * 8 +
        (RoiLimit / 2) * D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
    static constexpr unsigned PreviousRawLimit = 512;
    static constexpr unsigned PreviousExtent(unsigned extent) { return extent < PreviousRawLimit ? extent : PreviousRawLimit; }
    struct Plane
    {
        Microsoft::WRL::ComPtr<ID3D12Resource> source;
        D3D12_RESOURCE_STATES state{};
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
        UINT64 rowBytes{};
        uintptr_t identity{};
        unsigned x{}, y{}, allocationWidth{}, allocationHeight{};
    };
    std::array<Plane,names.size()+1> planes{};
    Microsoft::WRL::ComPtr<ID3D12Resource> readback;
    Mode101Stamp stamp{};
    UINT64 size{};
    bool recorded{}, roiCapture{};

    bool Prepare(ID3D12Device* device, const Sources& sources, bool roi = false, ID3D12Resource* postCopyTarget = nullptr)
    {
        constexpr auto srv = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        static constexpr std::array<D3D12_RESOURCE_STATES,names.size()+1> states{srv, srv, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
            srv, srv | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, srv, D3D12_RESOURCE_STATE_PRESENT};
        if (!device || !sources[0] || (postCopyTarget && (!roi || postCopyTarget != sources[1]))) return false;
        const auto screen=sources[0]->GetDesc();
        if ((screen.Width & 1) || (screen.Height & 1) || screen.Width > 16384 || screen.Height > 16384 ||
            (!roi && screen.Width * screen.Height > 8'388'608ull)) return false;
        if (screen.Format != DXGI_FORMAT_R16G16B16A16_FLOAT && screen.Format != DXGI_FORMAT_R8G8B8A8_UNORM &&
            screen.Format != DXGI_FORMAT_R10G10B10A2_UNORM) return false;
        const unsigned screenWidth=static_cast<unsigned>(screen.Width), screenHeight=screen.Height;
        const unsigned roiWidth=screenWidth<RoiLimit?screenWidth:RoiLimit, roiHeight=screenHeight<RoiLimit?screenHeight:RoiLimit;
        const unsigned roiX=((screenWidth-roiWidth)/2)&~1u, roiY=((screenHeight-roiHeight)/2)&~1u;
        for (size_t index=0;index<planes.size();++index)
        {
            auto* source = index == PostCopyTargetIndex ? postCopyTarget : sources[index];
            if (!source)
            {
                if (index==PostCopyTargetIndex || (roi && index==PreviousRawIndex)) continue;
                return false;
            }
            if (index!=PostCopyTargetIndex)
                for (size_t prior=0;prior<index;++prior) if (sources[prior]==source) return false;
            auto& plane=planes[index]; const auto desc=source->GetDesc();
            const bool half=index==4;
            const unsigned divisor=half?2:1;
            const auto format=index==3?DXGI_FORMAT_R16G16B16A16_FLOAT:half?DXGI_FORMAT_R8_UNORM:screen.Format;
            Microsoft::WRL::ComPtr<ID3D12Device> owner;
            if (FAILED(source->GetDevice(IID_PPV_ARGS(&owner))) || owner.Get()!=device ||
                desc.Dimension!=D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count!=1 ||
                desc.DepthOrArraySize!=1 || desc.MipLevels!=1 || !desc.Width || !desc.Height ||
                desc.Width!=screen.Width/divisor || desc.Height!=screen.Height/divisor || desc.Format!=format) return false;
            auto copy=desc;
            plane.allocationWidth=static_cast<unsigned>(desc.Width); plane.allocationHeight=desc.Height;
            if (roi)
            {
                copy.Width=roiWidth/divisor; copy.Height=roiHeight/divisor;
                plane.x=roiX/divisor; plane.y=roiY/divisor;
            }
            else if (index==PreviousRawIndex)
            {
                copy.Width=PreviousExtent(plane.allocationWidth); copy.Height=PreviousExtent(plane.allocationHeight);
                plane.x=(plane.allocationWidth-static_cast<unsigned>(copy.Width))/2;
                plane.y=(plane.allocationHeight-copy.Height)/2;
            }
            const UINT64 offset=(size+D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT-1)&~UINT64(D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT-1);
            UINT rows{}; UINT64 bytes{};
            device->GetCopyableFootprints(&copy,0,1,offset,&plane.layout,&rows,&plane.rowBytes,&bytes);
            if (!bytes || bytes==UINT64_MAX || rows!=copy.Height || plane.layout.Offset!=offset || !plane.rowBytes ||
                plane.rowBytes>plane.layout.Footprint.RowPitch) return false;
            size=offset+UINT64(rows-1)*plane.layout.Footprint.RowPitch+plane.rowBytes;
            if (size>(roi?RoiReadbackLimit:272ull*1024*1024)) return false;
            plane.source=source; plane.state=states[index];
            plane.identity=index==PostCopyTargetIndex ? reinterpret_cast<uintptr_t>(static_cast<IUnknown*>(source)) :
                reinterpret_cast<uintptr_t>(source);
        }
        D3D12_RESOURCE_DESC buffer{}; buffer.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER; buffer.Width=size;
        buffer.Height=1; buffer.MipLevels=1; buffer.DepthOrArraySize=1; buffer.SampleDesc.Count=1; buffer.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        D3D12_HEAP_PROPERTIES heap{}; heap.Type=D3D12_HEAP_TYPE_READBACK; heap.CreationNodeMask=heap.VisibleNodeMask=1;
        roiCapture=roi;
        return SUCCEEDED(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&buffer,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&readback)));
    }
    void Copy(ID3D12GraphicsCommandList* list, size_t index) const
    {
        const auto& plane=planes[index];
        if (!plane.source) return;
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; barrier.Transition={plane.source.Get(),0,plane.state,D3D12_RESOURCE_STATE_COPY_SOURCE};
        list->ResourceBarrier(1,&barrier);
        D3D12_TEXTURE_COPY_LOCATION source{},dest{}; source.pResource=plane.source.Get(); source.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dest.pResource=readback.Get(); dest.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; dest.PlacedFootprint=plane.layout;
        const D3D12_BOX box{plane.x,plane.y,0,plane.x+plane.layout.Footprint.Width,plane.y+plane.layout.Footprint.Height,1};
        list->CopyTextureRegion(&dest,0,0,0,&source,&box);
        std::swap(barrier.Transition.StateBefore,barrier.Transition.StateAfter); list->ResourceBarrier(1,&barrier);
    }
    void ReleaseSources() { for (auto& plane:planes) plane.source.Reset(); }
    void Write(const std::filesystem::path& directory, uintptr_t queue, uintptr_t list, uintptr_t fence, uint64_t target, uint64_t completed) const
    {
        if (!recorded || !readback || !stamp.Valid() || !queue || !list || !fence || !target || completed==UINT64_MAX || completed<target)
            throw std::runtime_error("unverified mode 101 recording");
        std::filesystem::create_directories(directory.parent_path());
        if (!std::filesystem::create_directory(directory)) throw std::runtime_error("mode 101 directory collision");
        D3D12_RANGE range{0,static_cast<SIZE_T>(size)}; void* mapped=nullptr;
        if (FAILED(readback->Map(0,&range,&mapped)) || !mapped) throw std::runtime_error("mode 101 Map failed");
        struct Unmap { ID3D12Resource* buffer; ~Unmap(){D3D12_RANGE none{};buffer->Unmap(0,&none);} } unmap{readback.Get()};
        std::ostringstream manifest;
        const auto& previous = planes[PreviousRawIndex];
        const bool hasPrevious = previous.identity != 0;
        const bool previousFull = hasPrevious && previous.allocationWidth == previous.layout.Footprint.Width &&
            previous.allocationHeight == previous.layout.Footprint.Height;
        manifest<<"{\"schema\":\""<<(roiCapture?"f6.nr-mode101-roi.v1":"f6.nr-mode101-stages.v2")<<"\",\"pid\":"<<GetCurrentProcessId()
            <<",\"mode\":101,\"stage\":\"NR working colour after mode 101 dispatch and before corrected writeback or screen encoding\""
            <<",\"rawStage\":\"actual mode 101 input saved before the NR model\""
            <<",\"freshStage\":\"full current NR composition entering mode 101; not a separate model invocation or proof upstream temporal stages were off\""
            <<",\"srSceneCaptured\":false,\"nativeGuidesCaptured\":false,\"scanoutCaptured\":false,\"sceneCoverageVerified\":false"
            <<",\"previousRawRegionCaptured\":"<<(hasPrevious?"true":"false")<<",\"previousRawFullFrameCaptured\":"<<(previousFull?"true":"false")
            <<",\"previousFreshCaptured\":false,\"previousCorrectedCaptured\":false"
            <<",\"route\":\""<<(stamp.dx11Bridge?"dx11-bridge":"native-dx12")<<"\",\"ordinalKind\":\""
            <<(stamp.dx11Bridge?"bridge-source-boundary":"successful-SR-source")<<"\",\"ordinal\":"<<stamp.ordinal<<",\"previousHistoryOrdinal\":"<<stamp.previousOrdinal
            <<",\"attempt\":"<<stamp.attempt<<",\"generation\":"<<stamp.generation<<",\"feature\":"<<stamp.feature<<",\"context\":"<<stamp.context
            <<",\"guideEpoch\":"<<stamp.guideEpoch<<",\"configuration\":"<<stamp.configuration<<",\"captureSerial\":"<<stamp.captureSerial
            <<",\"genshinTextureHistory\":"<<(stamp.genshinTextureHistory?"true":"false")<<",\"guideReasonsEncoded\":"<<(stamp.guideReasonsEncoded?"true":"false")
            <<",\"swapchain\":"<<stamp.swapchain<<",\"backbuffer\":"<<stamp.backbuffer<<",\"bufferIndex\":"<<stamp.bufferIndex
            <<",\"backbufferFormat\":"<<stamp.backbufferFormat<<",\"workingEncoding\":\""
            <<(stamp.workingEncoding==1?"linear-scRGB":stamp.workingEncoding==2?"sRGB-code-values":"gamma-2.2-code-values")<<'"'
            <<",\"sourceEncodingChoice\":"<<stamp.sourceEncoding
            <<",\"producerQueue\":"<<stamp.producerQueue<<",\"producerList\":"<<stamp.producerList<<",\"producerFence\":"<<stamp.producerFence<<",\"producerTarget\":"<<stamp.producerTarget
            <<",\"producerOrder\":\"successful consumer queue Wait before NR recording\""
            <<",\"queue\":"<<queue<<",\"list\":"<<list<<",\"fence\":"<<fence<<",\"target\":"<<target<<",\"completed\":"<<completed
            <<",\"pictureMotionMeaning\":\"xy: current to previous, full-picture pixels\",\"pictureDistrustMeaning\":\"half-resolution normalized mask; 1 means distrust\"";
        if (roiCapture)
        {
            manifest<<",\"pictureMotionProvenance\":\"packed FinishedPictureGuide bound to FB16 endpoint dispatch\""
                <<",\"pictureDistrustProvenance\":\"input to FinishedPictureGuide, not a separately bound FB16 input or pixel-acceptance mask\"";
            const bool postCopyCaptured = planes[PostCopyTargetIndex].identity != 0;
            manifest<<",\"postCopyTargetCaptured\":"<<(postCopyCaptured?"true":"false");
            if (postCopyCaptured)
                manifest<<",\"postCopyTargetStage\":\"same command list after corrected writeback before Present or overlays\"";
            const auto& picture=planes.front();
            manifest<<",\"sourceExtent\":["<<picture.allocationWidth<<','<<picture.allocationHeight<<"],\"copyRect\":["
                <<picture.x<<','<<picture.y<<','<<picture.layout.Footprint.Width<<','<<picture.layout.Footprint.Height<<']';
        }
        manifest<<",\"images\":[";
        for(size_t index=0;index<planes.size();++index){
            const auto& plane=planes[index];const auto& layout=plane.layout.Footprint;
            if (!plane.identity) continue;
            const auto* name = index==PostCopyTargetIndex ? "postCopyTarget" : names[index];
            std::ofstream raw(directory/(std::string(name)+".raw"),std::ios::binary); raw.exceptions(std::ios::badbit|std::ios::failbit);
            for(UINT row=0;row<layout.Height;++row) raw.write(static_cast<const char*>(mapped)+plane.layout.Offset+UINT64(row)*layout.RowPitch,plane.rowBytes);
            raw.close(); manifest<<(index?",":"")<<"{\"name\":\""<<name<<"\",\"resource\":"<<plane.identity
                <<",\"dxgiFormat\":"<<layout.Format<<",\"allocationExtent\":["<<plane.allocationWidth<<','<<plane.allocationHeight
                <<"],\"copyRect\":["<<plane.x<<','<<plane.y<<','<<layout.Width<<','<<layout.Height<<"],\"rowBytes\":"<<plane.rowBytes<<'}';
        }
        std::ofstream meta(directory/"metadata.tmp",std::ios::binary); meta.exceptions(std::ios::badbit|std::ios::failbit);
        meta<<manifest.str()<<"],\"rows\":\"native little-endian typed pixels; tight rows, no flip\"}"; meta.close();
        std::filesystem::rename(directory/"metadata.tmp",directory/"metadata.json");
    }
};
}
