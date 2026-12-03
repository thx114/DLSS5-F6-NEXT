#include "GimiBufferCompute.h"
#include <runtime/PipelineTiming.h>
#include <bcrypt.h>
#include <d3dcompiler.h>
#include <algorithm>
#include <bit>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <utility>

#pragma comment(lib, "bcrypt.lib")

namespace gimi
{
namespace
{
using Microsoft::WRL::ComPtr;
bool Same(Binding a, Binding b) noexcept
{
    return a.object==b.object && a.view==b.view && a.generation==b.generation && a.stride==b.stride &&
        a.offset==b.offset && a.format==b.format && a.byteSize==b.byteSize;
}
bool OnDevice(ID3D11DeviceChild* child, ID3D11Device* expected) noexcept
{
    if (!child) return false;
    ComPtr<ID3D11Device> device; child->GetDevice(&device); return device.Get()==expected;
}
bool NoPredicate(ID3D11DeviceContext* context) noexcept
{
    ComPtr<ID3D11Predicate> predicate; BOOL value=FALSE;
    context->GetPredication(&predicate,&value); return !predicate;
}
D3D_RESOURCE_RETURN_TYPE TypedViewReturnType(DXGI_FORMAT format) noexcept
{
    switch (format)
    {
    case DXGI_FORMAT_R32G32B32A32_UINT: case DXGI_FORMAT_R32G32B32_UINT: case DXGI_FORMAT_R32G32_UINT: case DXGI_FORMAT_R32_UINT:
    case DXGI_FORMAT_R16G16B16A16_UINT: case DXGI_FORMAT_R16G16_UINT: case DXGI_FORMAT_R16_UINT:
    case DXGI_FORMAT_R8G8B8A8_UINT: case DXGI_FORMAT_R8G8_UINT: case DXGI_FORMAT_R8_UINT: case DXGI_FORMAT_R10G10B10A2_UINT:
    case DXGI_FORMAT_X24_TYPELESS_G8_UINT: case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
        return D3D_RETURN_TYPE_UINT;
    case DXGI_FORMAT_R32G32B32A32_SINT: case DXGI_FORMAT_R32G32B32_SINT: case DXGI_FORMAT_R32G32_SINT: case DXGI_FORMAT_R32_SINT:
    case DXGI_FORMAT_R16G16B16A16_SINT: case DXGI_FORMAT_R16G16_SINT: case DXGI_FORMAT_R16_SINT:
    case DXGI_FORMAT_R8G8B8A8_SINT: case DXGI_FORMAT_R8G8_SINT: case DXGI_FORMAT_R8_SINT:
        return D3D_RETURN_TYPE_SINT;
    case DXGI_FORMAT_R16G16B16A16_UNORM: case DXGI_FORMAT_R16G16_UNORM: case DXGI_FORMAT_R16_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_R8G8_UNORM: case DXGI_FORMAT_R8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: case DXGI_FORMAT_A8_UNORM: case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS: case DXGI_FORMAT_R1_UNORM: case DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM: case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8_B8G8_UNORM: case DXGI_FORMAT_G8R8_G8B8_UNORM:
    case DXGI_FORMAT_B5G6R5_UNORM: case DXGI_FORMAT_B5G5R5A1_UNORM: case DXGI_FORMAT_B4G4R4A4_UNORM: case DXGI_FORMAT_A4B4G4R4_UNORM:
    case DXGI_FORMAT_BC1_UNORM: case DXGI_FORMAT_BC1_UNORM_SRGB: case DXGI_FORMAT_BC2_UNORM: case DXGI_FORMAT_BC2_UNORM_SRGB:
    case DXGI_FORMAT_BC3_UNORM: case DXGI_FORMAT_BC3_UNORM_SRGB: case DXGI_FORMAT_BC4_UNORM: case DXGI_FORMAT_BC5_UNORM:
    case DXGI_FORMAT_BC7_UNORM: case DXGI_FORMAT_BC7_UNORM_SRGB:
        return D3D_RETURN_TYPE_UNORM;
    case DXGI_FORMAT_R16G16B16A16_SNORM: case DXGI_FORMAT_R16G16_SNORM: case DXGI_FORMAT_R16_SNORM:
    case DXGI_FORMAT_R8G8B8A8_SNORM: case DXGI_FORMAT_R8G8_SNORM: case DXGI_FORMAT_R8_SNORM:
    case DXGI_FORMAT_BC4_SNORM: case DXGI_FORMAT_BC5_SNORM:
        return D3D_RETURN_TYPE_SNORM;
    case DXGI_FORMAT_R32G32B32A32_FLOAT: case DXGI_FORMAT_R32G32B32_FLOAT: case DXGI_FORMAT_R32G32_FLOAT: case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R16G16_FLOAT: case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_R11G11B10_FLOAT: case DXGI_FORMAT_R9G9B9E5_SHAREDEXP: case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
    case DXGI_FORMAT_BC6H_UF16: case DXGI_FORMAT_BC6H_SF16:
        return D3D_RETURN_TYPE_FLOAT;
    default: return D3D_RESOURCE_RETURN_TYPE{};
    }
}
bool TypedViewMatches(D3D_RESOURCE_RETURN_TYPE expected, DXGI_FORMAT format) noexcept
{
    const auto actual = TypedViewReturnType(format);
    return actual && (actual == expected || (expected == D3D_RETURN_TYPE_FLOAT &&
        (actual == D3D_RETURN_TYPE_UNORM || actual == D3D_RETURN_TYPE_SNORM)));
}
bool NoUavConflict(ID3D11DeviceContext* context, ID3D11Resource* output) noexcept
{
    ComPtr<ID3D11Device> device; context->GetDevice(&device);
    const UINT slots=device->GetFeatureLevel()>=D3D_FEATURE_LEVEL_11_1 ? 64u : 8u;
    std::array<ID3D11UnorderedAccessView*,64> views{};
    context->CSGetUnorderedAccessViews(0,slots,views.data()); bool conflict=false;
    for (auto* view:views) if (view)
    { ComPtr<ID3D11Resource> resource; view->GetResource(&resource); conflict|=resource.Get()==output; view->Release(); }
    if (conflict) return false;
    views={}; context->OMGetRenderTargetsAndUnorderedAccessViews(0,nullptr,nullptr,0,slots,views.data());
    for (auto* view:views) if (view)
    { ComPtr<ID3D11Resource> resource; view->GetResource(&resource); conflict|=resource.Get()==output; view->Release(); }
    return !conflict;
}
bool NoOutputConflict(ID3D11DeviceContext* context, ID3D11Resource* output) noexcept
{
    // A UAV setter can implicitly null inputs in OTHER shader stages. Reject
    // those aliases before any setter instead of silently changing game state.
    using Getter=void (STDMETHODCALLTYPE ID3D11DeviceContext::*)(UINT,UINT,ID3D11ShaderResourceView**);
    constexpr Getter getters[]={&ID3D11DeviceContext::VSGetShaderResources,&ID3D11DeviceContext::HSGetShaderResources,
        &ID3D11DeviceContext::DSGetShaderResources,&ID3D11DeviceContext::GSGetShaderResources,
        &ID3D11DeviceContext::PSGetShaderResources,&ID3D11DeviceContext::CSGetShaderResources};
    for (auto getter:getters)
    {
        std::array<ID3D11ShaderResourceView*,128> views{};
        (context->*getter)(0,128,views.data()); bool conflict=false;
        for (auto* view:views) if (view)
        { ComPtr<ID3D11Resource> resource; view->GetResource(&resource); conflict|=resource.Get()==output; view->Release(); }
        if (conflict) return false;
    }
    return NoUavConflict(context, output);
}

std::array<char, 64> ComputeSourceDigest(std::vector<char>& source) noexcept
{
    std::array<UCHAR, 32> hash{};
    std::array<char, 64> result{};
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(source.data()),
        static_cast<ULONG>(source.size()), hash.data(), static_cast<ULONG>(hash.size())) < 0) return result;
    constexpr std::string_view digits = "0123456789ABCDEF";
    for (std::size_t index = 0; index < hash.size(); ++index)
    {
        result[index * 2] = digits[hash[index] >> 4];
        result[index * 2 + 1] = digits[hash[index] & 15];
    }
    return result;
}

UINT WordAt(const StaticResource& file, std::size_t index) noexcept
{
    UINT value = 0;
    std::memcpy(&value, file.bytes.data() + index * sizeof(value), sizeof(value));
    return value;
}

bool ReadSkinWeights(BufferComputeLibrary& library) noexcept
{
    const auto& files = library.skinFiles->Resources();
    for (const auto& program : library.plan->Programs())
    {
        const auto& commands = program.commands[0];
        if (std::none_of(commands.begin(), commands.end(), [&](const auto& command) {
            return command.op == CommandOp::Compute && library.plan->Computes()[command.index].mode == ComputeMode::ApmiSkin;
        })) continue;
        for (const auto& command : commands)
        {
            if (command.op != CommandOp::Reference || command.sourceTarget.kind != TargetKind::Resource) continue;
            const auto slot = ApmiSkinSlot(command.destination);
            if (slot != 1) continue;
            const auto& file = files[command.sourceTarget.index];
            auto& data = library.skinData[command.sourceTarget.index];
            const auto words = file.bytes.size() / sizeof(UINT);
            if (!words || file.bytes.size() % sizeof(UINT) || file.viewFormat != DXGI_FORMAT_R32_UINT ||
                file.buffer.Usage != D3D11_USAGE_IMMUTABLE) return false;
            if (!data.weights)
            {
                if (words % 8) return false;
                for (std::size_t index = 0; index < words; index += 8)
                    for (unsigned influence = 0; influence < 4; ++influence)
                    {
                        const float weight = std::bit_cast<float>(WordAt(file, index + influence));
                        if (!std::isfinite(weight)) return false;
                        if (!weight) continue;
                        const auto bone = WordAt(file, index + influence + 4);
                        if (bone >= data.bones.size()) return false;
                        data.bones[bone] = true;
                    }
                data.weights = static_cast<UINT>(words);
            }
        }
    }
    return true;
}

bool AttachCoverage(const Dx11StaticResources& statics, const Dx11ApmiAttachShader& shader,
                    const Dx11LeaseView& map, const Dx11LeaseView& palette, UINT poseBytes, ApmiPaletteWrite& write) noexcept
{
    const auto source = statics.SourceId(map);
    write.resource = statics.SourceId(palette);
    if (source == InvalidId || write.resource == InvalidId) return false;
    write.mapResource = source;
    const auto& file = statics.Files()->Resources()[source];
    const unsigned words = shader.MapFormat() == DXGI_FORMAT_R32_UINT ? 1 : 2;
    if (file.viewFormat != shader.MapFormat() || file.bytes.size() % (words * sizeof(UINT)) ||
        palette.binding.byteSize % 64) return false;
    const auto count = file.bytes.size() / (words * sizeof(UINT));
    for (std::size_t index = 0; index < count; ++index)
    {
        const auto bone = WordAt(file, index * words);
        const auto local = words == 1 ? index : WordAt(file, index * words + 1);
        if (local >= poseBytes / 64 || bone >= palette.binding.byteSize / 64) continue;
        if (bone >= write.bones.size() || write.bones[bone]) return false;
        write.bones[bone] = true;
    }
    return true;
}

bool Number(std::string_view text, UINT& value) noexcept
{
    const auto end = std::from_chars(text.data(), text.data() + text.size(), value);
    return end.ec == std::errc{} && end.ptr == text.data() + text.size();
}

struct Address
{
    UINT step = 0, offset = 0;
    explicit operator bool() const noexcept { return step != 0; }
};

class DispatchStores
{
    using Layout = BufferComputeShader::DispatchLayout;
    static constexpr std::string_view Lanes = "xyzw";
    std::array<std::array<Address, 4>, 4096> addresses_{};
    unsigned pending_ = 0, covered_ = 0, slot_ = 0;
    bool haveCase_ = false;

    static bool Register(std::string_view name, char file, UINT& index, std::string_view& mask) noexcept
    {
        const auto dot = name.find('.');
        if (name.size() < 2 || name.front() != file || dot == name.npos || !Number(name.substr(1, dot - 1), index)) return false;
        mask = name.substr(dot + 1);
        return !mask.empty() && mask.size() <= 4 && mask.find_first_not_of(Lanes) == mask.npos;
    }
    static bool Literal(std::string_view text, std::array<UINT, 4>& values) noexcept
    {
        if (!text.starts_with("l(") || !text.ends_with(')')) return false;
        text.remove_prefix(2); text.remove_suffix(1);
        unsigned count = 0;
        for (;;)
        {
            const auto comma = text.find(',');
            if (count == values.size() || !Number(text.substr(0, comma), values[count++])) return false;
            if (comma == text.npos) break;
            text.remove_prefix(comma + 1);
        }
        if (count == 1) values.fill(values[0]);
        return count == 1 || count == values.size();
    }

public:
    bool Validate(const std::vector<std::string>& body, Layout& layout, std::string& failure)
    {
        failure = body.empty() ? "missing compute executable" : body.front();
        constexpr std::string_view prefix[] = {"ld_indexable(texture1d)(float,float,float,float) r0.xy,l(0,0,0,0),t120.xyzw",
            "ftou r0.x,r0.x", "uge r0.x,vThreadID.x,r0.x", "if_nz r0.x", "ret", "endif"};
        if (body.size() < 18 || !std::equal(std::begin(prefix), std::end(prefix), body.begin()) ||
            !body[6].starts_with("lt r0.x,r0.y,l(") || !body[7].starts_with("lt r0.z,l(") || !body[7].ends_with("),r0.y") ||
            body[8] != "or r0.x,r0.z,r0.x" || body[9] != "if_nz r0.x" || body[10] != "ret" || body[11] != "endif" ||
            body[12] != "ftou r0.x,r0.y" || body[13] != "udiv null,r0.x,r0.x,l(10)" || body.back() != "ret") return false;
        const auto pose = [](std::string_view line, UINT& value) {
            const auto start = line.find("l(") + 2, end = line.find(')', start);
            return end != line.npos && line.substr(start, end - start).ends_with(".000000") &&
                Number(line.substr(start, end - start - 7), value);
        };
        if (!pose(body[6], layout.firstPose) || !pose(body[7], layout.lastPose) || layout.firstPose > layout.lastPose) return false;
        const UINT stride = layout.inputStrides[0];
        if (!stride || stride % 4 || stride > 64) return false;
        for (unsigned slot = 0; slot < layout.outputStrides.size(); ++slot) if (layout.outputStrides[slot]) pending_ |= 1u << slot;
        layout.batched = pending_ != (1u << 7);
        if (!pending_ || (layout.batched && (pending_ & (1u << 7)))) return false;
        if (!layout.batched) { slot_ = 7; haveCase_ = true; }
        bool inSwitch = false, ended = false;
        auto common = addresses_;
        const unsigned complete = (1u << (stride / 4)) - 1;
        for (std::size_t index = 14; index + 1 < body.size(); ++index)
        {
            failure = body[index];
            const std::string_view line = body[index];
            const auto space = line.find(' ');
            const auto opcode = line.substr(0, space);
            const auto args = space == line.npos ? std::string_view{} : line.substr(space + 1);
            if (opcode == "switch")
            {
                if (!layout.batched || inSwitch || ended || args != "r0.x") return false;
                inSwitch = true; common = addresses_; continue;
            }
            if (opcode == "case")
            {
                std::array<UINT, 4> values{};
                if (!inSwitch || haveCase_ || !Literal(args, values) || values[0] >= 7 || !(pending_ & (1u << values[0]))) return false;
                slot_ = values[0]; haveCase_ = true; covered_ = 0; addresses_ = common; continue;
            }
            if (opcode == "default")
            {
                if (!inSwitch || haveCase_ || pending_ || index + 2 >= body.size() || body[index + 1] != "break" || body[index + 2] != "endswitch") return false;
                index += 2; inSwitch = false; ended = true; continue;
            }
            if (opcode == "break")
            {
                if (!inSwitch || !haveCase_ || covered_ != complete) return false;
                pending_ &= ~(1u << slot_); haveCase_ = false; continue;
            }
            if (ended || (inSwitch && !haveCase_) || args.empty()) return false;
            if (opcode == "store_structured")
            {
                if (!haveCase_ || !Store(args, stride, layout.outputStrides[slot_])) return false;
                continue;
            }
            if (!WriteTemporary(opcode, args, layout.batched && !inSwitch)) return false;
        }
        return layout.batched ? ended && !inSwitch && !pending_ : covered_ == complete;
    }

private:
    bool WriteTemporary(std::string_view opcode, std::string_view args, bool protectSelector) noexcept
    {
        if (opcode.starts_with("if") || opcode.starts_with("call") || opcode.starts_with("break") ||
            opcode.starts_with("continue") || opcode.starts_with("ret") || opcode.starts_with("atomic") ||
            opcode.starts_with("imm_atomic")) return false;
        const auto comma = args.find(',');
        auto target = args.substr(0, comma);
        if (opcode == "imul" || opcode == "udiv" || opcode == "umul")
        {
            if (target != "null" || comma == args.npos) return false;
            args.remove_prefix(comma + 1); target = args.substr(0, args.find(','));
        }
        UINT reg = 0;
        std::string_view mask;
        if (!Register(target, 'r', reg, mask) || reg >= addresses_.size() ||
            (protectSelector && !reg && mask.find('x') != mask.npos)) return false;
        std::array<UINT, 4> step{}, offset{};
        bool linear = false;
        if (opcode == "imul" || opcode == "imad")
        {
            const auto begin = target.size() + 1;
            const auto end = args.find(',', begin);
            const auto operand = args.substr(begin, end == args.npos ? args.npos : end - begin);
            if (end != args.npos && (operand == "vThreadID.x" || operand == "vThreadID.xxxx"))
            {
                auto factors = args.substr(end + 1);
                const auto closing = factors.find(')');
                linear = closing != factors.npos && Literal(factors.substr(0, closing + 1), step) &&
                    (opcode == "imul" || Literal(factors.substr(closing + 2), offset));
            }
        }
        for (const auto lane : mask)
        {
            const auto component = Lanes.find(lane);
            addresses_[reg][component] = linear ? Address{step[component], offset[component]} : Address{};
        }
        return true;
    }
    bool Store(std::string_view args, UINT stride, UINT element) noexcept
    {
        const auto first = args.find(','), second = args.find(',', first + 1), third = args.find(',', second + 1);
        if (first == args.npos || second == args.npos || third == args.npos) return false;
        UINT output = 0;
        std::string_view mask;
        if (!Register(args.substr(0, first), 'u', output, mask) || output != slot_) return false;
        std::array<UINT, 4> byte{};
        if (!Literal(args.substr(second + 1, third - second - 1), byte) || byte[0] % 4) return false;
        const auto index = args.substr(first + 1, second - first - 1);
        UINT base = byte[0] / 4;
        if (element == 4 && slot_ < 7)
        {
            UINT reg = 0;
            std::string_view component;
            if (base || !Register(index, 'r', reg, component) || reg >= addresses_.size() || component.size() != 1) return false;
            const auto address = addresses_[reg][Lanes.find(component.front())];
            if (address.step != stride / 4) return false;
            base = address.offset;
        }
        else if (element != stride || index != "vThreadID.x") return false;
        for (const auto lane : mask)
        {
            const auto component = Lanes.find(lane);
            if (base >= stride / 4 || component >= stride / 4 - base) return false;
            covered_ |= 1u << (base + component);
        }
        return true;
    }
};

bool ReflectDispatch(ID3DBlob& bytes, ID3D11ShaderReflection& reflection, const D3D11_SHADER_DESC& desc,
                     BufferComputeShader& shader)
{
    auto& layout = shader.native;
    UINT height = 0, depth = 0;
    reflection.GetThreadGroupSize(&layout.threads, &height, &depth);
    if (!layout.threads || height != 1 || depth != 1) return false;
    std::array<bool, 3> inputs{};
    std::array<bool, 8> outputs{};
    for (UINT index = 0; index < desc.BoundResources; ++index)
    {
        D3D11_SHADER_INPUT_BIND_DESC bind{};
        if (FAILED(reflection.GetResourceBindingDesc(index, &bind)) || bind.BindCount != 1) return false;
        if (bind.Type == D3D_SIT_STRUCTURED && bind.Dimension == D3D_SRV_DIMENSION_BUFFER && bind.BindPoint >= 20 && bind.BindPoint <= 22)
            inputs[bind.BindPoint - 20] = true;
        else if (bind.Type == D3D_SIT_UAV_RWSTRUCTURED && bind.Dimension == D3D_SRV_DIMENSION_BUFFER && bind.BindPoint < outputs.size())
            outputs[bind.BindPoint] = true;
        else if (bind.Type == D3D_SIT_TEXTURE && bind.BindPoint == IniParameterRegister &&
                 bind.Dimension == D3D_SRV_DIMENSION_TEXTURE1D && bind.ReturnType == D3D_RETURN_TYPE_FLOAT) shader.parameters = true;
        else if (bind.Type == D3D_SIT_CBUFFER && bind.BindPoint == 0)
        {
            const auto* name = bind.Name;
            const auto cb = reflection.GetConstantBufferByName(name);
            D3D11_SHADER_BUFFER_DESC buffer{};
            if (!cb || FAILED(cb->GetDesc(&buffer)) || buffer.Size != 96) return false;
            shader.constantBytes[0] = buffer.Size;
        }
        else return false;
    }
    if (!shader.parameters || !shader.constantBytes[0]) return false;
    ComPtr<ID3DBlob> assembly;
    if (FAILED(D3DDisassemble(bytes.GetBufferPointer(), bytes.GetBufferSize(), 0, nullptr, &assembly))) return false;
    std::string_view text(static_cast<const char*>(assembly->GetBufferPointer()), assembly->GetBufferSize());
    std::vector<std::string> body;
    bool model = false;
    while (!text.empty())
    {
        const auto end = text.find('\n');
        const auto line = Trim(text.substr(0, end));
        text.remove_prefix(end == text.npos ? text.size() : end + 1);
        if (!model) { model = line == "cs_5_0"; continue; }
        if (line.empty() || line.starts_with("//") || line.front() == '\0') continue;
        const auto stride = [&](std::string_view prefix, UINT first, auto& strides) {
            auto rest = std::string_view(line).substr(prefix.size());
            const auto comma = rest.find(',');
            UINT slot = 0, value = 0;
            if (comma == rest.npos || !Number(rest.substr(0, comma), slot) || slot < first || slot - first >= strides.size() ||
                strides[slot - first] || !Number(Trim(rest.substr(comma + 1)), value) || !value || value % 4) return false;
            strides[slot - first] = value; return true;
        };
        constexpr std::string_view input = "dcl_resource_structured t", output = "dcl_uav_structured u";
        if (line.starts_with(input)) { if (!stride(input, 20, layout.inputStrides)) return false; }
        else if (line.starts_with(output)) { if (!stride(output, 0, layout.outputStrides)) return false; }
        else if (!line.starts_with("dcl_"))
        {
            std::size_t split = 0;
            unsigned parentheses = 0;
            for (; split < line.size(); ++split)
            {
                if (line[split] == '(') ++parentheses;
                else if (line[split] == ')') --parentheses;
                else if (!parentheses && (line[split] == ' ' || line[split] == '\t')) break;
            }
            auto& canonical = body.emplace_back();
            for (const auto character : std::string_view(line).substr(0, split))
                if (character != ' ' && character != '\t') canonical.push_back(character);
            if (split < line.size())
            {
                canonical.push_back(' ');
                for (const auto character : std::string_view(line).substr(split + 1))
                    if (character != ' ' && character != '\t') canonical.push_back(character);
            }
        }
    }
    for (unsigned slot = 0; slot < inputs.size(); ++slot) if (!inputs[slot] || !layout.inputStrides[slot]) return false;
    for (unsigned slot = 0; slot < outputs.size(); ++slot) if (outputs[slot] != (layout.outputStrides[slot] != 0)) return false;
    std::string failure;
    const bool valid = DispatchStores{}.Validate(body, layout, failure);
    if (!valid) shader.error = "compute write proof: " + failure;
    return valid;
}

bool Reflect(ID3DBlob& bytes, const ComputeSpec& spec, BufferComputeShader& out)
{
    ComPtr<ID3D11ShaderReflection> reflection;
    if (FAILED(D3DReflect(bytes.GetBufferPointer(),bytes.GetBufferSize(),IID_PPV_ARGS(&reflection)))) return false;
    D3D11_SHADER_DESC desc{};
    if (FAILED(reflection->GetDesc(&desc)) || D3D11_SHVER_GET_TYPE(desc.Version)!=D3D11_SHVER_COMPUTE_SHADER ||
        D3D11_SHVER_GET_MAJOR(desc.Version)!=5 || D3D11_SHVER_GET_MINOR(desc.Version)) return false;
    if (spec.mode == ComputeMode::AfterCaller) return ReflectDispatch(bytes, *reflection.Get(), desc, out);
    bool input=false, output=false;
    for (UINT n=0; n<desc.BoundResources; ++n)
    {
        D3D11_SHADER_INPUT_BIND_DESC bind{};
        if (FAILED(reflection->GetResourceBindingDesc(n,&bind)) || bind.BindCount!=1) return false;
        if (bind.Type==D3D_SIT_TEXTURE && bind.BindPoint==0 && bind.Dimension==D3D_SRV_DIMENSION_BUFFER && bind.ReturnType==D3D_RETURN_TYPE_FLOAT)
            input=true;
        else if (bind.Type==D3D_SIT_TEXTURE && bind.BindPoint==IniParameterRegister &&
            bind.Dimension==D3D_SRV_DIMENSION_TEXTURE1D && bind.ReturnType==D3D_RETURN_TYPE_FLOAT) out.parameters=true;
        else if (bind.Type==D3D_SIT_UAV_RWSTRUCTURED && bind.BindPoint==0 && bind.Dimension==D3D_SRV_DIMENSION_BUFFER) output=true;
        else if (bind.Type==D3D_SIT_CBUFFER && bind.BindPoint<14 && spec.pixelConstants[bind.BindPoint]!=InvalidId)
        {
            const auto cb=reflection->GetConstantBufferByName(bind.Name); D3D11_SHADER_BUFFER_DESC d{};
            if (!cb || FAILED(cb->GetDesc(&d)) || !d.Size || d.Size>65536 || d.Size%16) return false;
            out.constantBytes[bind.BindPoint]=d.Size;
        }
        else return false; // no hidden samplers, counters, other SRVs/UAVs/stages
    }
    // The bytecode declaration is the actual structured element ABI; names,
    // source structs and an IA stride cannot substitute for this value.
    ComPtr<ID3DBlob> assembly;
    if (FAILED(D3DDisassemble(bytes.GetBufferPointer(),bytes.GetBufferSize(),0,nullptr,&assembly))) return false;
    const std::string_view text(static_cast<const char*>(assembly->GetBufferPointer()),assembly->GetBufferSize());
    const auto declaration=text.find("dcl_uav_structured u0, ");
    if (declaration==text.npos) return false;
    const auto first=text.data()+declaration+std::string_view("dcl_uav_structured u0, ").size();
    const auto parsed=std::from_chars(first,text.data()+text.size(),out.structuredStride);
    return input && output && parsed.ec==std::errc{} && out.structuredStride && !(out.structuredStride%4);
}
}

bool NoComputeOutputConflict(ID3D11DeviceContext* context, ID3D11Resource* output) noexcept
{
    return NoOutputConflict(context, output);
}

Dx11ApmiMaterialShader Dx11ApmiMaterialShader::Load(ID3D11Device* device, const std::filesystem::path& path, ApmiMaterialKind kind)
{
    if (!device || device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0) return {};
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto size = file ? file.tellg() : std::streampos(-1);
    if (size <= 0 || size > 16 * 1024) return {};
    std::vector<char> source(static_cast<std::size_t>(size));
    file.seekg(0);
    if (!file.read(source.data(), source.size()) || file.peek() != std::char_traits<char>::eof()) return {};
    const auto digest = ComputeSourceDigest(source);
    const bool body = kind == ApmiMaterialKind::Body;
    constexpr std::string_view bodyHash = "E85B472778C5708EB3D09B0E26EAB750C45D359CDEC03433191AC16EDE22470B";
    constexpr std::string_view stockingHash = "1CE9099FB8F91D1004B72A92EB0382EEE5E73AE2519B2E0B4788F4DD04E12B51";
    if (std::string_view(digest.data(), digest.size()) != (body ? bodyHash : stockingHash)) return {};
    ComPtr<ID3DBlob> code;
    if (FAILED(D3DCompile(source.data(), source.size(), nullptr, nullptr, nullptr, "main", "cs_5_0",
        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, nullptr))) return {};
    ComPtr<ID3D11ShaderReflection> reflection;
    if (FAILED(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&reflection)))) return {};
    D3D11_SHADER_DESC description{};
    UINT width = 0, height = 0, depth = 0;
    reflection->GetThreadGroupSize(&width, &height, &depth);
    const UINT constantSlots = body ? 2u : 1u;
    if (width != 64 || height != 1 || depth != 1 || FAILED(reflection->GetDesc(&description)) ||
        description.BoundResources != constantSlots + 1) return {};
    unsigned slots = 0;
    for (UINT index = 0; index < description.BoundResources; ++index)
    {
        D3D11_SHADER_INPUT_BIND_DESC binding{};
        if (FAILED(reflection->GetResourceBindingDesc(index, &binding)) || binding.BindCount != 1) return {};
        unsigned slot = 0;
        if (binding.Type == D3D_SIT_CBUFFER && binding.BindPoint < constantSlots)
        {
            slot = binding.BindPoint;
            D3D11_SHADER_BUFFER_DESC buffer{};
            if (FAILED(reflection->GetConstantBufferByName(binding.Name)->GetDesc(&buffer)) || buffer.Size != ApmiMaterialBytes) return {};
        }
        else if (binding.Type == D3D_SIT_UAV_RWTYPED && !binding.BindPoint &&
            binding.Dimension == D3D_SRV_DIMENSION_BUFFER && binding.ReturnType == D3D_RETURN_TYPE_UINT &&
            (binding.uFlags & D3D_SIF_TEXTURE_COMPONENTS) == D3D_SIF_TEXTURE_COMPONENTS)
            slot = constantSlots;
        else return {};
        if (slots & (1u << slot)) return {};
        slots |= 1u << slot;
    }
    Dx11ApmiMaterialShader result;
    result.kind_ = kind;
    if (FAILED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &result.shader_))) return {};
    return result;
}

bool Dx11ApmiMaterialStorage::Initialize(ID3D11Device* device)
{
    if (!device || allocation_ || device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0) return false;
    auto allocation = std::make_shared<Allocation>();
    D3D11_BUFFER_DESC description{};
    description.ByteWidth = ApmiMaterialBytes;
    description.Usage = D3D11_USAGE_DEFAULT;
    description.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    if (FAILED(device->CreateBuffer(&description, nullptr, &allocation->work))) return false;
    D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_R32G32B32A32_UINT;
    view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    view.Buffer.NumElements = ApmiMaterialRows;
    if (FAILED(device->CreateUnorderedAccessView(allocation->work.Get(), &view, &allocation->output))) return false;
    description.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(device->CreateBuffer(&description, nullptr, &allocation->constants))) return false;
    D3D11_FEATURE_DATA_D3D11_OPTIONS options{};
    allocation->offsets = SUCCEEDED(device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &options, sizeof(options))) &&
        options.ConstantBufferOffsetting;
    allocation_ = std::move(allocation);
    return true;
}

bool Dx11ApmiMaterial::Constant::Covers(UINT bytes, ID3D11Device* device) const noexcept
{
    if (!OnDevice(buffer.Get(), device) || first % 16 || count % 16 || count > D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT ||
        std::uint64_t(count) * 16 < bytes) return false;
    D3D11_BUFFER_DESC description{};
    buffer->GetDesc(&description);
    return description.BindFlags == D3D11_BIND_CONSTANT_BUFFER && std::uint64_t(first) * 16 + bytes <= description.ByteWidth;
}

const char* Dx11ApmiMaterial::Prepare(ID3D11DeviceContext* context, const Dx11ApmiMaterialShader& shader,
    const Dx11ApmiMaterialStorage& storage, UINT pixelSlot, ID3D11Buffer* body,
    std::shared_ptr<const Dx11ApmiMaterialSnapshot> snapshot, ID3D11PixelShader* scene) noexcept
{
    const bool needsBody = shader.kind_ == ApmiMaterialKind::Body;
    if (state_ != State::Empty || !context || !shader || !storage.allocation_ || storage.allocation_.use_count() != 1 ||
        (pixelSlot != 2 && pixelSlot != 3) || needsBody != (bool(body) || bool(snapshot)) || (body && snapshot) ||
        context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
        return "APMI material packet or storage unavailable";
    if (snapshot && !(body = snapshot->Match(context))) return "APMI material snapshot is not owned by this draw";
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (!OnDevice(shader.shader_.Get(), device.Get()) || !OnDevice(storage.allocation_->work.Get(), device.Get()) || !NoPredicate(context))
        return "APMI material requires its immediate device and unpredicated dispatch";
    ranges_.Reset();
    vertex_ = {}; pixel_ = {}; computeConstants_ = {};
    if (storage.allocation_->offsets && FAILED(context->QueryInterface(IID_PPV_ARGS(ranges_.ReleaseAndGetAddressOf()))))
        return "APMI material constant buffer range interface unavailable";
    inputs_ = needsBody ? 2u : 1u;
    if (ranges_)
    {
        ranges_->VSGetConstantBuffers1(2, 1, vertex_.buffer.ReleaseAndGetAddressOf(), &vertex_.first, &vertex_.count);
        ranges_->PSGetConstantBuffers1(pixelSlot, 1, pixel_.buffer.ReleaseAndGetAddressOf(), &pixel_.first, &pixel_.count);
        for (UINT slot = 0; slot < inputs_; ++slot)
        {
            auto& saved = computeConstants_[slot];
            ranges_->CSGetConstantBuffers1(slot, 1, saved.buffer.ReleaseAndGetAddressOf(), &saved.first, &saved.count);
        }
    }
    else
    {
        context->VSGetConstantBuffers(2, 1, vertex_.buffer.ReleaseAndGetAddressOf());
        context->PSGetConstantBuffers(pixelSlot, 1, pixel_.buffer.ReleaseAndGetAddressOf());
        for (UINT slot = 0; slot < inputs_; ++slot)
            context->CSGetConstantBuffers(slot, 1, computeConstants_[slot].buffer.ReleaseAndGetAddressOf());
    }
    body_.buffer = body;
    if (!vertex_.Covers(ApmiMaterialBytes, device.Get()) || (needsBody && !body_.Covers(ApmiMaterialBytes, device.Get())) ||
        vertex_.buffer == storage.allocation_->constants || body_.buffer == storage.allocation_->constants ||
        pixel_.buffer == storage.allocation_->constants)
        return "APMI material source does not cover 89 constant registers";
    sceneShader_.Reset(); originalPixel_.Reset();
    if (scene)
    {
        UINT pixelClasses = 0;
        context->PSGetShader(originalPixel_.GetAddressOf(), nullptr, &pixelClasses);
        if (!needsBody || pixelClasses || !originalPixel_ || !OnDevice(scene, device.Get()) || vertex_.buffer != pixel_.buffer)
            return "APMI scene requires its original PS, shared material CB and static linkage";
        sceneShader_ = scene;
    }
    UINT classes = 0;
    context->CSGetShader(originalShader_.ReleaseAndGetAddressOf(), nullptr, &classes);
    if (classes) return "APMI material cannot replace compute class instances";
    context->CSGetUnorderedAccessViews(0, 1, originalOutput_.ReleaseAndGetAddressOf());
    if (originalOutput_ == storage.allocation_->output) return "APMI material private UAV is already bound";
    context_ = context;
    storage_ = storage.allocation_;
    snapshot_ = std::move(snapshot);
    shader_ = shader.shader_;
    pixelSlot_ = pixelSlot;
    state_ = State::Prepared;
    return nullptr;
}

bool Dx11ApmiMaterial::SubmitAndBind() noexcept
{
    if (state_ != State::Prepared) return false;
    const auto setCompute = [&](UINT slot, const Constant& constant) {
        auto* buffer = constant.buffer.Get();
        if (ranges_ && buffer) ranges_->CSSetConstantBuffers1(slot, 1, &buffer, &constant.first, &constant.count);
        else context_->CSSetConstantBuffers(slot, 1, &buffer);
    };
    context_->CSSetShader(shader_.Get(), nullptr, 0);
    setCompute(0, vertex_);
    if (inputs_ == 2) setCompute(1, body_);
    const UINT keep = D3D11_KEEP_UNORDERED_ACCESS_VIEWS;
    auto* output = storage_->output.Get();
    context_->CSSetUnorderedAccessViews(0, 1, &output, &keep);
    context_->Dispatch(2, 1, 1);
    output = originalOutput_.Get();
    context_->CSSetUnorderedAccessViews(0, 1, &output, &keep);
    for (UINT slot = 0; slot < inputs_; ++slot) setCompute(slot, computeConstants_[slot]);
    context_->CSSetShader(originalShader_.Get(), nullptr, 0);
    context_->CopyResource(storage_->constants.Get(), storage_->work.Get());
    auto* buffer = storage_->constants.Get();
    context_->VSSetConstantBuffers(2, 1, &buffer);
    context_->PSSetConstantBuffers(pixelSlot_, 1, &buffer);
    if (sceneShader_) context_->PSSetShader(sceneShader_.Get(), nullptr, 0);
    state_ = State::Bound;
    return true;
}

bool Dx11ApmiMaterial::Restore() noexcept
{
    if (state_ != State::Bound) return false;
    auto* vertex = vertex_.buffer.Get();
    auto* pixel = pixel_.buffer.Get();
    if (ranges_ && vertex) ranges_->VSSetConstantBuffers1(2, 1, &vertex, &vertex_.first, &vertex_.count);
    else context_->VSSetConstantBuffers(2, 1, &vertex);
    if (ranges_ && pixel) ranges_->PSSetConstantBuffers1(pixelSlot_, 1, &pixel, &pixel_.first, &pixel_.count);
    else context_->PSSetConstantBuffers(pixelSlot_, 1, &pixel);
    if (sceneShader_) context_->PSSetShader(originalPixel_.Get(), nullptr, 0);
    state_ = State::Restored;
    return true;
}

bool Dx11ApmiMaterialSnapshot::Storage::Initialize(ID3D11Device* device)
{
    if (!device || allocation_ || device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0) return false;
    auto allocation = std::make_shared<Allocation>();
    D3D11_BUFFER_DESC description{};
    description.ByteWidth = ApmiMaterialBytes;
    description.Usage = D3D11_USAGE_DEFAULT;
    description.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(device->CreateBuffer(&description, nullptr, &allocation->buffer))) return false;
    D3D11_FEATURE_DATA_D3D11_OPTIONS options{};
    allocation->offsets = SUCCEEDED(device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &options, sizeof(options))) &&
        options.ConstantBufferOffsetting;
    allocation_ = std::move(allocation);
    return true;
}

const char* Dx11ApmiMaterialSnapshot::Prepare(ID3D11DeviceContext* context, const Storage& storage) noexcept
{
    if (storage_ || !context || !storage.allocation_ || storage.allocation_.use_count() != 1 ||
        context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE || !NoPredicate(context))
        return "APMI body snapshot requires a free slot on the immediate context";
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (!OnDevice(storage.allocation_->buffer.Get(), device.Get())) return "APMI body snapshot uses a foreign device";
    context->VSGetConstantBuffers(0, 1, owners_[0].ReleaseAndGetAddressOf());
    context->VSGetConstantBuffers(1, 1, owners_[1].ReleaseAndGetAddressOf());
    if (!owners_[0] || !owners_[1]) return "APMI body snapshot needs actual view and object owners";
    source_ = {};
    if (storage.allocation_->offsets)
    {
        ComPtr<ID3D11DeviceContext1> ranges;
        if (FAILED(context->QueryInterface(IID_PPV_ARGS(&ranges)))) return "APMI body snapshot range interface unavailable";
        ranges->VSGetConstantBuffers1(2, 1, source_.buffer.ReleaseAndGetAddressOf(), &source_.first, &source_.count);
    }
    else context->VSGetConstantBuffers(2, 1, source_.buffer.ReleaseAndGetAddressOf());
    if (!source_.Covers(ApmiMaterialBytes, device.Get()) || source_.buffer == storage.allocation_->buffer)
        return "APMI body snapshot source does not cover 89 constant registers";
    storage_ = storage.allocation_;
    context_ = context;
    return nullptr;
}

bool Dx11ApmiMaterialSnapshot::SourceCurrent() const noexcept
{
    if (!storage_ || !context_ || !NoPredicate(context_.Get())) return false;
    for (UINT slot = 0; slot < owners_.size(); ++slot)
    {
        ComPtr<ID3D11Buffer> actual;
        context_->VSGetConstantBuffers(slot, 1, &actual);
        if (actual != owners_[slot]) return false;
    }
    ComPtr<ID3D11Buffer> actual;
    if (storage_->offsets)
    {
        ComPtr<ID3D11DeviceContext1> ranges;
        if (FAILED(context_.As(&ranges))) return false;
        UINT first, count;
        ranges->VSGetConstantBuffers1(2, 1, &actual, &first, &count);
        if (first != source_.first || count != source_.count) return false;
    }
    else context_->VSGetConstantBuffers(2, 1, &actual);
    return actual == source_.buffer;
}

bool Dx11ApmiMaterialSnapshot::Submit() noexcept
{
    if (!storage_ || submitted_) return false;
    D3D11_BUFFER_DESC description{};
    source_.buffer->GetDesc(&description);
    if (!source_.first && description.ByteWidth == ApmiMaterialBytes)
        context_->CopyResource(storage_->buffer.Get(), source_.buffer.Get());
    else
    {
        const UINT start = source_.first * 16;
        const D3D11_BOX region{start, 0, 0, start + ApmiMaterialBytes, 1, 1};
        context_->CopySubresourceRegion(storage_->buffer.Get(), 0, 0, 0, 0, source_.buffer.Get(), 0, &region);
    }
    submitted_ = true;
    return true;
}

ID3D11Buffer* Dx11ApmiMaterialSnapshot::Match(ID3D11DeviceContext* context) const noexcept
{
    if (!submitted_ || context != context_.Get()) return nullptr;
    for (UINT slot = 0; slot < owners_.size(); ++slot)
    {
        ComPtr<ID3D11Buffer> actual;
        context->VSGetConstantBuffers(slot, 1, &actual);
        if (actual != owners_[slot]) return nullptr;
    }
    return storage_->buffer.Get();
}

void Dx11ApmiMaterialSnapshot::ResetAfterRetirement() noexcept
{
    storage_.reset(); context_.Reset(); owners_ = {}; source_ = {}; submitted_ = false;
}

bool Dx11ApmiMaterialProgram::Load(ID3D11Device* device, const ApmiMaterialSpec& spec)
{
    if (!device || compute) return false;
    const bool body = !spec.pixel.empty();
    compute = Dx11ApmiMaterialShader::Load(device, spec.compute, body ? ApmiMaterialKind::Body : ApmiMaterialKind::Stocking);
    if (!compute || body != (spec.snapshot != InvalidId)) return false;
    if (!body) return spec.defaults.empty() && !spec.pixelSlot;
    std::ifstream stream(spec.pixel, std::ios::binary | std::ios::ate);
    const auto size = stream ? stream.tellg() : std::streampos(-1);
    if (size <= 0 || size > 256 * 1024) return false;
    std::vector<char> source(static_cast<std::size_t>(size));
    stream.seekg(0);
    if (!stream.read(source.data(), source.size()) || stream.peek() != std::char_traits<char>::eof()) return false;
    struct Pass { std::string_view digest; std::uint64_t original; UINT slot; };
    constexpr Pass passes[] = {
        {"C7B81912727562BE47916836B87B21236322BB46CA1262E381A95478C881059C", 0x3412d778adf96887, 2},
        {"DB84A47596DE618488273E26211AEE5FB951E1F5ADD8DBAC666C10878895D42D", 0x24f46d0cfae8f9c5, 2},
        {"DACA17C2CDE18C2FEF4E0D98372C61C290480B4A484A6261984C32D004AA4DAB", 0x1a7b1be92c53fc3b, 2},
        {"AE34AF8903B0DCE336C22D5EFFA33892E15829ABB74150A0299959D097337CD1", 0x4bf287b27892d3d2, 2},
        {"3BA2DFC083DE14EE106360692BDE609E7EFDC253FF8AD5689492B65F6C43E5B8", 0x7b3c997e778f3208, 3}
    };
    const auto digest = ComputeSourceDigest(source);
    const auto found = std::find_if(std::begin(passes), std::end(passes), [&](const Pass& pass) {
        return pass.digest == std::string_view(digest.data(), digest.size());
    });
    if (found == std::end(passes) || found->slot != spec.pixelSlot) return false;
    ComPtr<ID3DBlob> code;
    if (FAILED(D3DCompile(source.data(), source.size(), nullptr, nullptr, nullptr, "main", "ps_5_0",
        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, nullptr))) return false;
    ComPtr<ID3D11ShaderReflection> reflection;
    D3D11_SHADER_DESC description{};
    if (FAILED(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&reflection))) ||
        FAILED(reflection->GetDesc(&description)) || description.OutputParameters != 5 ||
        dxbc::InspectPixelBindings(code->GetBufferPointer(), code->GetBufferSize(), description.Version, pixelInputs) != dxbc::Linkage::Static ||
        !pixelInputs.qualified) return false;
    unsigned targets = 0;
    for (UINT index = 0; index < description.OutputParameters; ++index)
    {
        D3D11_SIGNATURE_PARAMETER_DESC output{};
        if (FAILED(reflection->GetOutputParameterDesc(index, &output)) || output.SystemValueType != D3D_NAME_TARGET ||
            output.Register >= 5 || output.SemanticIndex != output.Register || output.ComponentType != D3D_REGISTER_COMPONENT_FLOAT32 ||
            (targets & (1u << output.Register))) return false;
        targets |= 1u << output.Register;
    }
    if (FAILED(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &pixel))) return false;
    std::array<char, ApmiMaterialBytes> bytes{};
    std::ifstream material(spec.defaults, std::ios::binary);
    if (!material.read(bytes.data(), bytes.size()) || material.peek() != std::char_traits<char>::eof()) return false;
    D3D11_BUFFER_DESC buffer{};
    buffer.ByteWidth = ApmiMaterialBytes;
    buffer.Usage = D3D11_USAGE_IMMUTABLE;
    buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    const D3D11_SUBRESOURCE_DATA initial{bytes.data()};
    if (FAILED(device->CreateBuffer(&buffer, &initial, &defaults))) return false;
    slot = found->slot; originalPixel = found->original;
    return true;
}

bool Dx11ApmiMaterialProgram::Matches(std::uint64_t hash, UINT pixelSlot) const noexcept
{
    if (pixel) return originalPixel == hash && slot == pixelSlot;
    if (pixelSlot == 3) return hash == 0xdf63ee040c1a1a20;
    if (pixelSlot != 2) return false;
    constexpr std::uint64_t stocking[] = {0xb5d48ebb8b6580fc, 0x07c7684bfbb920a2, 0x8ddbe12e9d544838,
        0x930f4184ddbd6653, 0x3fdbb1ed836faa60, 0x3225c3a49fb571e0};
    return std::find(std::begin(stocking), std::end(stocking), hash) != std::end(stocking);
}

Dx11ApmiAttachShader Dx11ApmiAttachShader::Create(ID3D11Device* device, ID3DBlob& bytes) noexcept
{
    if (!device) return {};
    ComPtr<ID3D11ShaderReflection> reflection;
    if (FAILED(D3DReflect(bytes.GetBufferPointer(), bytes.GetBufferSize(), IID_PPV_ARGS(reflection.GetAddressOf())))) return {};
    D3D11_SHADER_DESC desc{};
    if (FAILED(reflection->GetDesc(&desc)) || D3D11_SHVER_GET_TYPE(desc.Version) != D3D11_SHVER_COMPUTE_SHADER ||
        D3D11_SHVER_GET_MAJOR(desc.Version) != 5 || D3D11_SHVER_GET_MINOR(desc.Version) || desc.BoundResources != 3) return {};
    UINT width = 0, height = 0, depth = 0;
    reflection->GetThreadGroupSize(&width, &height, &depth);
    if (width != 64 || height != 1 || depth != 1) return {};
    Dx11ApmiAttachShader shader;
    bool source = false, output = false;
    for (UINT index = 0; index < desc.BoundResources; ++index)
    {
        D3D11_SHADER_INPUT_BIND_DESC binding{};
        if (FAILED(reflection->GetResourceBindingDesc(index, &binding)) || binding.BindCount != 1) return {};
        const UINT components = (binding.uFlags & D3D_SIF_TEXTURE_COMPONENTS) / D3D_SIF_TEXTURE_COMPONENT_0 + 1;
        if (binding.Type == D3D_SIT_BYTEADDRESS && binding.BindPoint == 10 && binding.Dimension == D3D_SRV_DIMENSION_BUFFER)
            source = true;
        else if (binding.Type == D3D_SIT_TEXTURE && binding.BindPoint == 14 && binding.Dimension == D3D_SRV_DIMENSION_BUFFER &&
                 binding.ReturnType == D3D_RETURN_TYPE_UINT && (components == 1 || components == 2))
            shader.mapFormat_ = components == 1 ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R32G32_UINT;
        else if (binding.Type == D3D_SIT_UAV_RWTYPED && binding.BindPoint == 2 && binding.Dimension == D3D_SRV_DIMENSION_BUFFER &&
                 binding.ReturnType == D3D_RETURN_TYPE_FLOAT && components == 4)
            output = true;
        else return {};
    }
    if (!source || !output || shader.mapFormat_ == DXGI_FORMAT_UNKNOWN ||
        FAILED(device->CreateComputeShader(bytes.GetBufferPointer(), bytes.GetBufferSize(), nullptr, shader.shader_.GetAddressOf()))) return {};
    return shader;
}

Dx11ApmiSkinShader Dx11ApmiSkinShader::Create(ID3D11Device* device, ID3DBlob& bytes, UINT blocks, bool morph) noexcept
{
    if (!device || (blocks != 1 && blocks != 3)) return {};
    ComPtr<ID3D11ShaderReflection> reflection;
    if (FAILED(D3DReflect(bytes.GetBufferPointer(), bytes.GetBufferSize(), IID_PPV_ARGS(reflection.GetAddressOf())))) return {};
    D3D11_SHADER_DESC description{};
    if (FAILED(reflection->GetDesc(&description)) || D3D11_SHVER_GET_TYPE(description.Version) != D3D11_SHVER_COMPUTE_SHADER ||
        D3D11_SHVER_GET_MAJOR(description.Version) != 5 || D3D11_SHVER_GET_MINOR(description.Version) ||
        description.BoundResources != ApmiSkinInputCount(morph) + 1) return {};
    UINT width = 0, height = 0, depth = 0;
    reflection->GetThreadGroupSize(&width, &height, &depth);
    if (width != 64 || height != 1 || depth != 1) return {};
    unsigned slots = 0;
    for (unsigned index = 0; index < description.BoundResources; ++index)
    {
        D3D11_SHADER_INPUT_BIND_DESC binding{};
        if (FAILED(reflection->GetResourceBindingDesc(index, &binding)) || binding.BindCount != 1 ||
            binding.Dimension != D3D_SRV_DIMENSION_BUFFER) return {};
        const bool output = binding.Type == D3D_SIT_UAV_RWTYPED;
        const auto slot = ApmiSkinSlot({output ? TargetKind::ComputeOutput : TargetKind::ComputeTexture, binding.BindPoint});
        if (slot == ApmiSkinSlots || (slots & (1u << slot))) return {};
        if (slot == 3)
        {
            if (binding.Type != D3D_SIT_BYTEADDRESS) return {};
        }
        else
        {
            const auto returns = slot == 1 || slot == 5 ? D3D_RETURN_TYPE_UINT : D3D_RETURN_TYPE_FLOAT;
            const UINT components = (binding.uFlags & D3D_SIF_TEXTURE_COMPONENTS) / D3D_SIF_TEXTURE_COMPONENT_0 + 1;
            if (binding.Type != (slot == ApmiSkinInputs ? D3D_SIT_UAV_RWTYPED : D3D_SIT_TEXTURE) ||
                binding.ReturnType != returns || components != (slot == 2 ? 4u : 1u)) return {};
        }
        slots |= 1u << slot;
    }
    if (slots != ApmiSkinBindingMask(morph)) return {};
    Dx11ApmiSkinShader result;
    if (FAILED(device->CreateComputeShader(bytes.GetBufferPointer(), bytes.GetBufferSize(), nullptr, result.shader_.GetAddressOf()))) return {};
    result.blocks_ = blocks;
    result.morph_ = morph;
    return result;
}

const char* Dx11ApmiSkin::Prepare(ID3D11DeviceContext* context, const BufferComputeLibrary& library,
    const Dx11StaticResources& statics, const Dx11ApmiDrawSource& source, const Action& action,
    const std::array<Binding, ApmiSkinSlots>& bindings) noexcept
{
    if (shader_ || !context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE || !NoPredicate(context) ||
        library.skinFiles != statics.Files() || !source.ApmiFrame() || action.compute >= library.shaders.size() ||
        action.first != 1 || action.instances != 1) return "APMI Skin context, stage or dispatch axes";
    const auto& shader = library.shaders[action.compute].skin;
    const auto& spec = library.plan->Computes()[action.compute];
    if (!shader || spec.mode != ComputeMode::ApmiSkin || shader.morph_ != spec.apmiMorph) return "APMI Skin kernel not qualified";
    ComPtr<ID3D11Device> device;
    context->GetDevice(device.GetAddressOf());
    if (!OnDevice(shader.shader_.Get(), device.Get())) return "APMI Skin shader device";

    constexpr std::array formats{DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R32G32B32A32_FLOAT,
        DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_UINT};
    std::array<UINT, ApmiSkinInputs> elements{};
    std::array<Id, ApmiSkinInputs> ids{};
    Dx11ApmiSkin dispatch;
    dispatch.inputCount_ = ApmiSkinInputCount(shader.morph_);
    for (unsigned slot = 0; slot < dispatch.inputCount_; ++slot)
    {
        const auto binding = bindings[slot];
        ids[slot] = InvalidId;
        if (slot == 3)
        {
            if (Same(binding, {})) continue;
            dispatch.morph_ = source.ApmiMorph(binding);
            if (!dispatch.morph_ || !OnDevice(dispatch.morph_->srv.Get(), device.Get())) return "APMI Skin live morph has no current producer";
            const auto window = Dx11ApmiCopySource::Raw(device.Get(), dispatch.morph_->srv.Get());
            if (!window || window.Bytes() != binding.byteSize)
                return "APMI Skin live morph range";
            dispatch.inputs_[slot] = dispatch.morph_->srv;
            continue;
        }
        Dx11LeaseView input;
        if (!binding.object || binding.offset || !statics.Resolve(binding, input) || !input.buffer ||
            !OnDevice(input.srv, device.Get())) return "APMI Skin static input is not owned";
        D3D11_SHADER_RESOURCE_VIEW_DESC view{};
        input.srv->GetDesc(&view);
        if (view.ViewDimension != D3D11_SRV_DIMENSION_BUFFER || view.Format != formats[slot] ||
            view.Buffer.FirstElement || !view.Buffer.NumElements ||
            std::uint64_t(view.Buffer.NumElements) * FormatElementBytes(view.Format) != binding.byteSize)
            return "APMI Skin typed input range";
        ids[slot] = statics.SourceId(input);
        if (ids[slot] >= library.skinData.size() ||
            (slot != 2 && input.identity.buffer.Usage != D3D11_USAGE_IMMUTABLE) ||
            (slot == 2 && (!input.uav || !NoUavConflict(context, input.resource)))) return "APMI Skin input ownership or hazard";
        elements[slot] = view.Buffer.NumElements;
        dispatch.inputs_[slot] = input.srv;
    }
    const auto& weights = library.skinData[ids[1]];
    const UINT vertices = elements[0] / 10;
    if (!vertices || elements[0] % 10 || elements[1] != std::uint64_t(vertices) * shader.blocks_ * 8 || weights.weights != elements[1] ||
        elements[2] % 4 || action.count != (vertices + 63) / 64)
        return "APMI Skin input shapes or dispatch coverage";
    if (shader.morph_ && (elements[5] != vertices || elements[4] % 10)) return "APMI Skin morph input shapes";
    ApmiBoneMask written;
    if (!source.ApmiPalette(ids[2], written) || !written.any() || (weights.bones & ~written).any())
        return "APMI Skin palette is not covered by current-frame Attach";
    Dx11LeaseView result;
    const auto output = bindings[ApmiSkinInputs];
    if (!output.object || output.offset || !statics.Resolve(output, result) || statics.SourceId(result) != spec.output ||
        output.byteSize != elements[0] * sizeof(float) || !result.uav || !NoOutputConflict(context, result.resource))
        return "APMI Skin scalar output is not owned or conflicts with native bindings";
    dispatch.vertices_ = Dx11ApmiCopySource::Vertex(device.Get(), result.buffer, result.uav, output.byteSize);
    if (!dispatch.vertices_) return "APMI Skin output copy range";
    UINT classes = 0;
    context->CSGetShader(dispatch.original_.GetAddressOf(), nullptr, &classes);
    if (classes) return "APMI Skin cannot restore dynamic CS linkage";
    for (unsigned slot = 0; slot < dispatch.inputCount_; ++slot)
        context->CSGetShaderResources(8 + slot, 1, dispatch.originalInputs_[slot].GetAddressOf());
    context->CSGetUnorderedAccessViews(1, 1, dispatch.originalOutput_.GetAddressOf());
    dispatch.shader_ = shader.shader_; dispatch.output_ = result.uav;
    dispatch.outputBinding_ = output; dispatch.groups_ = action.count;
    *this = std::move(dispatch);
    return nullptr;
}

void Dx11ApmiSkin::Submit(ID3D11DeviceContext* context) const noexcept
{
    std::array<ID3D11ShaderResourceView*, ApmiSkinInputs> inputs{}, originalInputs{};
    for (unsigned slot = 0; slot < inputCount_; ++slot)
    { inputs[slot] = inputs_[slot].Get(); originalInputs[slot] = originalInputs_[slot].Get(); }
    auto* output = output_.Get();
    auto* originalOutput = originalOutput_.Get();
    constexpr UINT preserve = UINT_MAX;
    context->CSSetShader(shader_.Get(), nullptr, 0);
    context->CSSetShaderResources(8, inputCount_, inputs.data());
    context->CSSetUnorderedAccessViews(1, 1, &output, &preserve);
    context->Dispatch(groups_, 1, 1);
    context->CSSetUnorderedAccessViews(1, 1, &originalOutput, &preserve);
    context->CSSetShaderResources(8, inputCount_, originalInputs.data());
    context->CSSetShader(original_.Get(), nullptr, 0);
}

bool Dx11ApmiAttach::Prepare(ID3D11DeviceContext* context, const Dx11ApmiAttachShader& shader, ID3D11ShaderResourceView* pose,
                            ID3D11ShaderResourceView* map, ID3D11UnorderedAccessView* output, UINT groups) noexcept
{
    if (context_ || !context || !shader || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE || !groups || groups > 64 || !NoPredicate(context)) return false;
    ComPtr<ID3D11Device> device;
    context->GetDevice(device.GetAddressOf());
    if (!OnDevice(shader.shader_.Get(), device.Get()) || !OnDevice(pose, device.Get()) || !OnDevice(map, device.Get()) || !OnDevice(output, device.Get()))
        return false;
    D3D11_SHADER_RESOURCE_VIEW_DESC poseView{}, mapView{};
    pose->GetDesc(&poseView); map->GetDesc(&mapView);
    if (poseView.ViewDimension != D3D11_SRV_DIMENSION_BUFFEREX || poseView.Format != DXGI_FORMAT_R32_TYPELESS ||
        poseView.BufferEx.Flags != D3D11_BUFFEREX_SRV_FLAG_RAW || poseView.BufferEx.FirstElement || poseView.BufferEx.NumElements < 16 ||
        poseView.BufferEx.NumElements > ApmiCopyByteLimit / 4 || mapView.ViewDimension != D3D11_SRV_DIMENSION_BUFFER || mapView.Format != shader.mapFormat_ ||
        mapView.Buffer.FirstElement || !mapView.Buffer.NumElements || groups != (std::uint64_t(mapView.Buffer.NumElements) + 63) / 64)
        return false;
    ComPtr<ID3D11Resource> poseResource, mapResource, outputResource;
    pose->GetResource(poseResource.GetAddressOf()); map->GetResource(mapResource.GetAddressOf()); output->GetResource(outputResource.GetAddressOf());
    ComPtr<ID3D11Buffer> poseBuffer, mapBuffer, outputBuffer;
    if (!poseResource || !mapResource || !outputResource || FAILED(poseResource.As(&poseBuffer)) ||
        FAILED(mapResource.As(&mapBuffer)) || FAILED(outputResource.As(&outputBuffer))) return false;
    D3D11_BUFFER_DESC snapshot{}, mapping{}, palette{};
    poseBuffer->GetDesc(&snapshot); mapBuffer->GetDesc(&mapping); outputBuffer->GetDesc(&palette);
    D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
    output->GetDesc(&view);
    if (snapshot.Usage != D3D11_USAGE_DEFAULT || snapshot.BindFlags != D3D11_BIND_SHADER_RESOURCE || snapshot.CPUAccessFlags ||
        snapshot.MiscFlags != D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS || snapshot.StructureByteStride ||
        snapshot.ByteWidth != std::uint64_t(poseView.BufferEx.NumElements) * 4 ||
        mapping.Usage != D3D11_USAGE_IMMUTABLE || mapping.MiscFlags || mapping.StructureByteStride ||
        mapping.ByteWidth != std::uint64_t(mapView.Buffer.NumElements) * FormatElementBytes(mapView.Format) ||
        palette.Usage != D3D11_USAGE_DEFAULT || palette.BindFlags != (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS) ||
        palette.MiscFlags || palette.StructureByteStride || palette.CPUAccessFlags ||
        view.ViewDimension != D3D11_UAV_DIMENSION_BUFFER || view.Format != DXGI_FORMAT_R32G32B32A32_FLOAT ||
        view.Buffer.FirstElement || view.Buffer.Flags || !view.Buffer.NumElements || view.Buffer.NumElements > 4096 || view.Buffer.NumElements % 4 ||
        palette.ByteWidth != view.Buffer.NumElements * 16 || !NoOutputConflict(context, outputResource.Get())) return false;

    Dx11ApmiAttach dispatch;
    UINT classes = 0;
    context->CSGetShader(dispatch.original_.GetAddressOf(), nullptr, &classes);
    if (classes) return false;
    context->CSGetShaderResources(10, 1, dispatch.originalInputs_[0].GetAddressOf());
    context->CSGetShaderResources(14, 1, dispatch.originalInputs_[1].GetAddressOf());
    context->CSGetUnorderedAccessViews(2, 1, dispatch.originalOutput_.GetAddressOf());
    dispatch.context_ = context;
    dispatch.shader_ = shader.shader_;
    dispatch.inputs_[0] = pose; dispatch.inputs_[1] = map;
    dispatch.output_ = output;
    dispatch.groups_ = groups;
    *this = std::move(dispatch);
    return true;
}

void Dx11ApmiAttach::Submit() noexcept
{
    const UINT groups = std::exchange(groups_, 0u);
    if (!groups) return;
    constexpr UINT preserve = UINT_MAX;
    auto* pose = inputs_[0].Get(); auto* map = inputs_[1].Get(); auto* palette = output_.Get();
    context_->CSSetShader(shader_.Get(), nullptr, 0);
    context_->CSSetShaderResources(10, 1, &pose);
    context_->CSSetShaderResources(14, 1, &map);
    context_->CSSetUnorderedAccessViews(2, 1, &palette, &preserve);
    context_->Dispatch(groups, 1, 1);
    pose = originalInputs_[0].Get(); map = originalInputs_[1].Get(); palette = originalOutput_.Get();
    context_->CSSetUnorderedAccessViews(2, 1, &palette, &preserve);
    context_->CSSetShaderResources(14, 1, &map);
    context_->CSSetShaderResources(10, 1, &pose);
    context_->CSSetShader(original_.Get(), nullptr, 0);
}

Dx11GenericComputeShader Dx11GenericComputeShader::Create(ID3D11Device* device, ID3DBlob& bytes, std::string* error)
{
    const auto fail = [&](const char* msg) -> Dx11GenericComputeShader {
        if (error) *error = msg;
        return {};
    };
    if (!device) return fail("Missing D3D11 device");
    ComPtr<ID3D11ShaderReflection> reflection;
    if (FAILED(D3DReflect(bytes.GetBufferPointer(), bytes.GetBufferSize(), IID_PPV_ARGS(reflection.GetAddressOf()))))
        return fail("D3DReflect failed for generic compute shader");
    D3D11_SHADER_DESC desc{};
    if (FAILED(reflection->GetDesc(&desc)) || D3D11_SHVER_GET_TYPE(desc.Version) != D3D11_SHVER_COMPUTE_SHADER ||
        D3D11_SHVER_GET_MAJOR(desc.Version) != 5 || D3D11_SHVER_GET_MINOR(desc.Version))
        return fail("Generic compute shader must target cs_5_0");
    UINT width = 0, height = 0, depth = 0;
    reflection->GetThreadGroupSize(&width, &height, &depth);
    if (!width || !height || !depth) return fail("Invalid compute thread group size");
    Dx11GenericComputeShader shader;
    for (UINT index = 0; index < desc.BoundResources; ++index)
    {
        D3D11_SHADER_INPUT_BIND_DESC binding{};
        if (FAILED(reflection->GetResourceBindingDesc(index, &binding)) || binding.BindCount != 1)
            return fail("Generic compute shader has multi-slot or unreadable binding");
        if (binding.Type == D3D_SIT_BYTEADDRESS && binding.Dimension == D3D_SRV_DIMENSION_BUFFER &&
            binding.BindPoint < D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT)
        {
            shader.inputs_.push_back({binding.BindPoint, true, false, binding.Dimension});
        }
        else if (binding.Type == D3D_SIT_STRUCTURED && binding.Dimension == D3D_SRV_DIMENSION_BUFFER &&
                 binding.BindPoint < D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT)
        {
            shader.inputs_.push_back({binding.BindPoint, false, true, binding.Dimension});
        }
        else if (binding.Type == D3D_SIT_TEXTURE && binding.BindPoint == IniParameterRegister)
        {
            return fail("Generic compute shader IniParams t120 binding is unsupported");
        }
        else if (binding.Type == D3D_SIT_TEXTURE && binding.BindPoint < D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT)
        {
            shader.inputs_.push_back({binding.BindPoint, false, false, binding.Dimension, binding.ReturnType});
        }
        else if ((binding.Type == D3D_SIT_UAV_RWBYTEADDRESS || binding.Type == D3D_SIT_UAV_RWSTRUCTURED ||
                  binding.Type == D3D_SIT_UAV_RWTYPED) &&
                 binding.Dimension == D3D_SRV_DIMENSION_BUFFER && binding.BindPoint < D3D11_PS_CS_UAV_REGISTER_COUNT)
        {
            shader.outputs_.push_back({binding.BindPoint,
                binding.Type == D3D_SIT_UAV_RWBYTEADDRESS,
                binding.Type == D3D_SIT_UAV_RWSTRUCTURED,
                binding.Dimension, binding.ReturnType});
        }
        else return fail("Generic compute shader declares an unsupported resource binding type");
    }
    if (FAILED(device->CreateComputeShader(bytes.GetBufferPointer(), bytes.GetBufferSize(), nullptr, shader.shader_.GetAddressOf())))
        return fail("CreateComputeShader failed for generic compute shader");
    return shader;
}

const char* Dx11GenericCompute::Prepare(ID3D11DeviceContext* context, const Dx11GenericComputeShader& shader,
    const Dx11StaticResources& statics, std::span<const Binding, 128> inputBindings,
    std::span<const Binding, 8> outputBindings, std::span<const bool, 128> inputRaw,
    std::span<const bool, 8> outputRaw, const void* copiesPtr, unsigned copyCount,
    std::span<const ComPtr<ID3D11ShaderResourceView>> callerInputs,
    std::span<const ComPtr<ID3D11UnorderedAccessView>> callerOutputs,
    std::array<UINT, 3> groups, Dx11ComputeViewMismatch& mismatch)
{
    if (context_ || !context || !shader || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE ||
        !groups[0] || !groups[1] || !groups[2] || groups[0] > 65535 || groups[1] > 65535 || groups[2] > 65535 ||
        !NoPredicate(context))
        return "Generic compute invalid context, axes or predicate";
    ComPtr<ID3D11Device> device;
    context->GetDevice(device.GetAddressOf());
    if (!OnDevice(shader.shader_.Get(), device.Get())) return "Generic compute shader wrong device";
    UINT classes = 0;
    ComPtr<ID3D11ComputeShader> originalShader;
    context->CSGetShader(originalShader.GetAddressOf(), nullptr, &classes);
    if (classes) return "Generic compute cannot override CS class instances";

    const auto isStructuredBuffer = [](ID3D11Resource* res) noexcept -> bool {
        ComPtr<ID3D11Buffer> buf;
        if (!res || FAILED(res->QueryInterface(IID_PPV_ARGS(buf.GetAddressOf())))) return false;
        D3D11_BUFFER_DESC desc{};
        buf->GetDesc(&desc);
        return (desc.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) != 0;
    };

    const auto* copies = static_cast<const Dx11ApmiDispatch::Copy*>(copiesPtr);
    std::vector<InputBinding> resolvedInputs;
    resolvedInputs.reserve(shader.inputs_.size());
    std::vector<ID3D11Resource*> inputResources;
    inputResources.reserve(shader.inputs_.size());
    for (const auto& req : shader.inputs_)
    {
        const Binding binding = req.slot < inputBindings.size() ? inputBindings[req.slot] : Binding{};
        ComPtr<ID3D11ShaderResourceView> srv;
        if (binding.IsOriginalComputeSrv())
        {
            if (req.slot < callerInputs.size()) srv = callerInputs[req.slot];
        }
        else if (binding.object)
        {
            bool fromCopy = false;
            for (unsigned i = 0; copies && i < copyCount; ++i)
                if (Same(copies[i].binding, binding) && copies[i].target && copies[i].target->srv)
                { srv = copies[i].target->srv; fromCopy = true; break; }
            if (!fromCopy)
            {
                Dx11LeaseView view;
                if (!statics.Resolve(binding, view) || !view.srv || !OnDevice(view.srv, device.Get()))
                    return "Generic compute SRV is not owned";
                srv = view.srv;
            }
        }
        else if (req.slot < callerInputs.size() && callerInputs[req.slot] && Same(binding, {}))
        {
            srv = nullptr;
        }
        if (!srv && !binding.object) { /* explicit null bind allowed */ }
        else if (!srv) return "Generic compute missing SRV binding";
        if (srv && !OnDevice(srv.Get(), device.Get())) return "Generic compute SRV wrong device";
        if (srv)
        {
            ComPtr<ID3D11Resource> inputRes;
            srv->GetResource(inputRes.GetAddressOf());
            D3D11_SHADER_RESOURCE_VIEW_DESC d{};
            srv->GetDesc(&d);
            const bool isRaw = d.ViewDimension == D3D11_SRV_DIMENSION_BUFFEREX &&
                (d.BufferEx.Flags & D3D11_BUFFEREX_SRV_FLAG_RAW) != 0;
            const bool isStructured = d.ViewDimension == D3D11_SRV_DIMENSION_BUFFER &&
                d.Format == DXGI_FORMAT_UNKNOWN && isStructuredBuffer(inputRes.Get());
            if (req.slot < inputRaw.size() && inputRaw[req.slot] && !isRaw)
                return "Generic compute ref raw requires a RAW SRV";
            if (req.raw && !isRaw)
                return "Generic compute ByteAddressBuffer requires a RAW SRV";
            if (req.structured && !isStructured)
                return "Generic compute StructuredBuffer requires a structured SRV";
            if (!req.raw && !req.structured &&
                (isRaw || isStructured || static_cast<D3D_SRV_DIMENSION>(d.ViewDimension) != req.dimension))
                return "Generic compute typed SRV view type mismatch";
            if (!req.raw && !req.structured && !TypedViewMatches(req.returnType, d.Format))
            {
                mismatch = {{TargetKind::ComputeTexture, req.slot}, req.returnType, d.Format};
                return "Generic compute typed SRV return type mismatch";
            }
            if (inputRes) inputResources.push_back(inputRes.Get());
        }
        else if (req.slot < inputRaw.size() && inputRaw[req.slot])
        {
            return "Generic compute ref raw requires a non-null RAW SRV";
        }
        InputBinding entry;
        entry.slot = req.slot;
        entry.srv = std::move(srv);
        context->CSGetShaderResources(req.slot, 1, entry.original.GetAddressOf());
        resolvedInputs.push_back(std::move(entry));
    }

    std::vector<OutputBinding> resolvedOutputs;
    resolvedOutputs.reserve(shader.outputs_.size());
    std::vector<ID3D11Resource*> outputResources;
    outputResources.reserve(shader.outputs_.size());
    for (const auto& req : shader.outputs_)
    {
        const Binding binding = req.slot < outputBindings.size() ? outputBindings[req.slot] : Binding{};
        ComPtr<ID3D11UnorderedAccessView> uav;
        ID3D11Resource* outResource = nullptr;
        if (binding.IsOriginalComputeUav())
        {
            return "Generic compute UAV cannot write directly to untracked caller UAV";
        }
        else if (binding.object)
        {
            Dx11LeaseView view;
            if (!statics.Resolve(binding, view) || !view.uav || !view.resource || !OnDevice(view.uav, device.Get()))
                return "Generic compute UAV must be an owned static writable buffer";
            const auto resourceId = statics.SourceId(view);
            if (resourceId == InvalidId) return "Generic compute UAV has no static resource identity";
            writtenResources_[resolvedOutputs.size()] = resourceId;
            if (!NoOutputConflict(context, view.resource))
                return "Generic compute UAV conflicts with an active pipeline binding";
            if (std::find(inputResources.begin(), inputResources.end(), view.resource) != inputResources.end())
                return "Generic compute UAV conflicts with dispatch SRV input";
            if (std::find(outputResources.begin(), outputResources.end(), view.resource) != outputResources.end())
                return "Generic compute UAV aliases another UAV output";
            outResource = view.resource;
            uav = view.uav;
        }
        if (!uav) return "Generic compute missing UAV binding";
        D3D11_UNORDERED_ACCESS_VIEW_DESC d{};
        uav->GetDesc(&d);
        const bool isRaw = d.ViewDimension == D3D11_UAV_DIMENSION_BUFFER &&
            (d.Buffer.Flags & D3D11_BUFFER_UAV_FLAG_RAW) != 0;
        const bool isStructured = d.ViewDimension == D3D11_UAV_DIMENSION_BUFFER &&
            d.Format == DXGI_FORMAT_UNKNOWN && !isRaw && isStructuredBuffer(outResource);
        if (req.slot < outputRaw.size() && outputRaw[req.slot] && !isRaw)
            return "Generic compute ref raw requires a RAW UAV";
        if (req.raw && !isRaw)
            return "Generic compute RWByteAddressBuffer requires a RAW UAV";
        if (req.structured && !isStructured)
            return "Generic compute RWStructuredBuffer requires a structured UAV";
        if (!req.raw && !req.structured && (isRaw || isStructured || d.ViewDimension != D3D11_UAV_DIMENSION_BUFFER))
            return "Generic compute RWBuffer requires a typed buffer UAV";
        if (!req.raw && !req.structured && !TypedViewMatches(req.returnType, d.Format))
        {
            mismatch = {{TargetKind::ComputeOutput, req.slot}, req.returnType, d.Format};
            return "Generic compute typed UAV return type mismatch";
        }
        outputResources.push_back(outResource);
        OutputBinding entry;
        entry.slot = req.slot;
        entry.uav = std::move(uav);
        context->CSGetUnorderedAccessViews(req.slot, 1, entry.original.GetAddressOf());
        resolvedOutputs.push_back(std::move(entry));
    }

    context_ = context;
    shader_ = shader.shader_;
    original_ = std::move(originalShader);
    inputs_ = std::move(resolvedInputs);
    outputs_ = std::move(resolvedOutputs);
    groups_ = groups;
    return nullptr;
}

void Dx11GenericCompute::Submit() noexcept
{
    const UINT x = std::exchange(groups_[0], 0u);
    if (!x) return;
    context_->CSSetShader(shader_.Get(), nullptr, 0);
    for (const auto& input : inputs_)
    {
        auto* srv = input.srv.Get();
        context_->CSSetShaderResources(input.slot, 1, &srv);
    }
    constexpr UINT preserve = D3D11_KEEP_UNORDERED_ACCESS_VIEWS;
    for (const auto& output : outputs_)
    {
        auto* uav = output.uav.Get();
        context_->CSSetUnorderedAccessViews(output.slot, 1, &uav, &preserve);
    }
    context_->Dispatch(x, groups_[1], groups_[2]);
    for (auto it = outputs_.rbegin(); it != outputs_.rend(); ++it)
    {
        auto* uav = it->original.Get();
        context_->CSSetUnorderedAccessViews(it->slot, 1, &uav, &preserve);
    }
    for (auto it = inputs_.rbegin(); it != inputs_.rend(); ++it)
    {
        auto* srv = it->original.Get();
        context_->CSSetShaderResources(it->slot, 1, &srv);
    }
    context_->CSSetShader(original_.Get(), nullptr, 0);
}

bool Dx11ApmiDispatch::AddCopy(ID3D11Device* device, Target slot, Id resource, Binding original,
                             ID3D11ShaderResourceView* view, std::uint64_t object, Binding& destination) noexcept
{
    destination = {};
    if (context_ || copyCount_ == CopyCapacity || resource == InvalidId ||
        slot.kind != TargetKind::ComputeTexture || slot.index >= D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT ||
        !original.object || !original.view || !original.generation || !object || object == original.object) return false;
    const auto source = slot.index == 2 ? Dx11ApmiCopySource::Pose(device, view, original.byteSize) : Dx11ApmiCopySource::Raw(device, view);
    if (!source || source.Bytes() > original.byteSize) return false;
    destination = {object, object, original.generation, 4, 0, DXGI_FORMAT_R32_TYPELESS, source.Bytes()};
    copies_[copyCount_++] = {slot, resource, original, destination, {}, source, view, {}};
    return true;
}

bool Dx11ApmiDispatch::SetCopyTarget(unsigned index, std::shared_ptr<const Dx11ApmiCopyTarget> target) noexcept
{
    if (context_ || index >= copyCount_ || copies_[index].target || !target || !target->buffer || !target->srv) return false;
    copies_[index].target = std::move(target);
    return true;
}

const char* Dx11ApmiDispatch::Prepare(ID3D11DeviceContext* context, const BatchView& batch, const BufferComputeLibrary& library,
                                      const Dx11StaticResources& statics, std::array<UINT, 3> callerGroups,
                                      std::span<const ComPtr<ID3D11ShaderResourceView>> callerInputs,
                                      std::span<const ComPtr<ID3D11UnorderedAccessView>> callerOutputs,
                                      std::span<const Binding> callerInputBindings,
                                      std::span<const Binding> callerOutputBindings)
{
    viewMismatch_ = {};
    if (context_ || !context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE || !NoPredicate(context) ||
        !batch.plan || library.plan.get() != batch.plan || &statics.Files()->Commands() != batch.plan ||
        !batch.actions || !batch.count || !batch.final || batch.ordered || !batch.includesDrawBoundary || batch.skipOriginal ||
        !callerGroups[0] || !callerGroups[1] || !callerGroups[2]) return "incomplete APMI dispatch transaction";
    std::vector<Step> steps;
    steps.reserve((std::min)(batch.count, CopyCapacity * 2));
    std::vector<ApmiPaletteWrite> writes;
    std::array<Binding, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> simInputs{};
    std::array<Binding, D3D11_PS_CS_UAV_REGISTER_COUNT> simOutputs{};
    std::array<bool, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> inputRaw{};
    std::array<bool, D3D11_PS_CS_UAV_REGISTER_COUNT> outputRaw{};
    for (std::size_t i = 0; i < simInputs.size() && i < callerInputBindings.size(); ++i) simInputs[i] = callerInputBindings[i];
    for (std::size_t i = 0; i < simOutputs.size() && i < callerOutputBindings.size(); ++i) simOutputs[i] = callerOutputBindings[i];
    std::array<bool, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> inputDirty{};
    std::uint8_t outputDirtyMask = 0;
    unsigned copied = 0, attaches = 0;
    for (UINT index = 0; index < batch.count; ++index)
    {
        const auto& action = batch.actions[index];
        if (action.phase != Phase::Pre) return "APMI POST dispatch is unsupported";
        switch (action.op)
        {
        case ActionOp::SetParameter:
            break;
        case ActionOp::SetResource:
            if (action.destination.kind != TargetKind::Resource || action.destination.index >= batch.plan->Resources().size() ||
                batch.plan->Resources()[action.destination.index].kind != ResourceKind::Alias)
                return "APMI dispatch alias target is unsupported";
            break;
        case ActionOp::CopyBuffer:
        {
            if (copied == copyCount_ || index + 1 == batch.count) return "unqualified APMI raw copy";
            auto& copy = copies_[copied];
            const auto& assign = batch.actions[++index];
            ComPtr<ID3D11ShaderResourceView> live;
            context->CSGetShaderResources(copy.slot.index, 1, live.GetAddressOf());
            if (!copy.target || live.Get() != copy.originalView.Get() ||
                action.destination != Target{TargetKind::Resource, copy.resource} || copy.resource >= batch.plan->Resources().size() ||
                batch.plan->Resources()[copy.resource].kind != ResourceKind::RawCopyBuffer || action.copySource != copy.slot ||
                !Same(action.previous, copy.original) || !Same(action.binding, copy.binding) ||
                assign.phase != Phase::Pre || assign.op != ActionOp::SetResource || assign.destination != action.destination ||
                !Same(assign.binding, copy.binding)) return "APMI raw copy does not own the journaled destination";
            copy.replaced = assign.previous;
            auto& step = steps.emplace_back();
            step.kind = Step::Kind::Copy;
            step.copy = copied++;
            break;
        }
        case ActionOp::Bind:
        {
            const auto target = action.destination;
            if (target.kind == TargetKind::ComputeTexture && target.index < simInputs.size())
            {
                simInputs[target.index] = action.binding;
                inputRaw[target.index] = action.rawView;
                inputDirty[target.index] = true;
            }
            else if (target.kind == TargetKind::ComputeOutput && target.index < simOutputs.size())
            {
                simOutputs[target.index] = action.binding;
                outputRaw[target.index] = action.rawView;
                outputDirtyMask |= static_cast<std::uint8_t>(1u << target.index);
            }
            else return "unsupported APMI CS binding";
            break;
        }
        case ActionOp::Compute:
        {
            if (action.compute >= library.shaders.size() || action.compute >= batch.plan->Computes().size())
                return "invalid compute shader index";
            const auto mode = batch.plan->Computes()[action.compute].mode;
            if (mode == ComputeMode::ApmiAttach)
            {
                if (attaches == CopyCapacity || action.first != 1 || action.instances != 1 || inputRaw[14] || outputRaw[2])
                    return "unsupported APMI attach view or axes";
                const auto end = copies_.begin() + copied;
                const auto pose = std::find_if(copies_.begin(), end, [&](const Copy& candidate) {
                    return candidate.slot.index == 2 && Same(candidate.binding, simInputs[10]);
                });
                Dx11LeaseView map, palette;
                if (pose == end || !statics.Resolve(simInputs[14], map) || !map.srv || !statics.Resolve(simOutputs[2], palette) || !palette.uav)
                    return "APMI attach requires a fresh pose and private static map/palette";
                auto& step = steps.emplace_back();
                step.kind = Step::Kind::Attach;
                auto& attach = step.attach;
                const auto& kernel = library.shaders[action.compute].attach;
                if (!attach.Prepare(context, kernel, pose->target->srv.Get(), map.srv, palette.uav, action.count))
                    return "APMI attach reflection, binding range, or hazard refused";
                if (library.skinFiles)
                {
                    ApmiPaletteWrite write;
                    if (library.skinFiles != statics.Files() || !AttachCoverage(statics, kernel, map, palette, pose->source.Bytes(), write))
                        return "APMI Attach cannot prove its exact palette bone writes";
                    if (write.bones.any()) writes.push_back(std::move(write));
                }
                ++attaches;
                break;
            }
            if (mode == ComputeMode::Generic)
            {
                const auto& kernel = library.shaders[action.compute].generic;
                if (!kernel) return "generic compute shader unavailable";
                auto& step = steps.emplace_back();
                step.kind = Step::Kind::Generic;
                if (const char* err = step.generic.Prepare(context, kernel, statics, simInputs, simOutputs,
                    inputRaw, outputRaw, copies_.data(), copied, callerInputs, callerOutputs, {action.count, action.first, action.instances}, viewMismatch_))
                    return err;
                if (library.skinFiles)
                    for (const auto resource : step.generic.WrittenResources()) writes.push_back({resource, {}, InvalidId});
                break;
            }
            return "unsupported compute mode in dispatch transaction";
        }
        case ActionOp::OriginalDrawBoundary:
        {
            if (index + 1 != batch.count || copied != copyCount_ || action.skipOriginal)
                return "APMI dispatch must restore state before the unique original dispatch";
            for (std::size_t s = 0; s < inputDirty.size(); ++s) if (inputDirty[s])
            {
                const Binding orig = s < callerInputBindings.size() ? callerInputBindings[s] : Binding{};
                const bool origHandle = simInputs[s].IsOriginalComputeSrv() && simInputs[s].view == s + 1ull;
                if (!Same(simInputs[s], {}) && !Same(simInputs[s], orig) && !origHandle)
                    return "APMI dispatch must restore CS input SRV slots before original dispatch";
            }
            for (std::size_t u = 0; u < simOutputs.size(); ++u) if (outputDirtyMask & (1u << u))
            {
                const Binding orig = u < callerOutputBindings.size() ? callerOutputBindings[u] : Binding{};
                const bool origHandle = simOutputs[u].IsOriginalComputeUav() && simOutputs[u].view == u + 1ull;
                if (!Same(simOutputs[u], {}) && !Same(simOutputs[u], orig) && !origHandle)
                    return "APMI dispatch must restore CS output UAV slots before original dispatch";
            }
            steps_ = std::move(steps); context_ = context; callerGroups_ = callerGroups; ready_ = true;
            writes_ = std::move(writes);
            return nullptr;
        }
        default: return "unsupported APMI dispatch action";
        }
    }
    return "missing original APMI dispatch boundary";
}

void Dx11ApmiDispatch::Submit(Original original) noexcept
{
    if (!original || !std::exchange(ready_, false)) return;
    for (auto& step : steps_)
    {
        if (step.kind == Step::Kind::Copy)
        {
            const auto& copy = copies_[step.copy];
            copy.source.Submit(context_.Get(), *copy.target);
        }
        else if (step.kind == Step::Kind::Attach) step.attach.Submit();
        else if (step.kind == Step::Kind::Generic) step.generic.Submit();
    }
    original(context_.Get(), callerGroups_[0], callerGroups_[1], callerGroups_[2]);
}

std::shared_ptr<const BufferComputeLibrary> CreateBufferComputeLibrary(
    std::shared_ptr<const Plan> plan, ID3D11Device* device, std::vector<Diagnostic>& diagnostics,
    std::shared_ptr<const ResourceFiles> files)
{
    try
    {
        if (!plan || !device || (!plan->Computes().empty() && device->GetFeatureLevel()<D3D_FEATURE_LEVEL_11_0))
            throw std::runtime_error("Private buffer compute requires the real FL11 device");
        auto library=std::make_shared<BufferComputeLibrary>(); library->plan=plan; library->shaders.resize(plan->Computes().size());
        library->materials.resize(plan->ApmiMaterials().size());
        for (Id index = 0; index < library->materials.size(); ++index)
        {
            const auto& material = plan->ApmiMaterials()[index];
            if (!library->materials[index].Load(device, material))
            {
                diagnostics.push_back({DiagnosticCode::Unsupported, material.source, "APMI material shader, MRT signature or default buffer refused"});
                return {};
            }
        }
        if (plan->Touches().apmiSkin)
        {
            if (!files || files->PlanOwner() != plan) throw std::runtime_error("APMI Skin requires its exact preloaded immutable data owners");
            library->skinFiles = std::move(files); library->skinData.resize(plan->Resources().size());
            if (!ReadSkinWeights(*library)) throw std::runtime_error("APMI Skin weights are unsupported");
        }
        std::size_t total=0;
        for (Id n=0; n<library->shaders.size(); ++n)
        {
            const auto& spec=plan->Computes()[n];
            auto fail=[&](std::string message) { diagnostics.push_back({DiagnosticCode::Unsupported,spec.source,std::move(message)}); };
            std::ifstream file(spec.shader,std::ios::binary|std::ios::ate);
            const auto size=file ? file.tellg() : std::streampos(-1);
            if (size<=0 || size>1024*1024 || total>8u*1024u*1024u-static_cast<std::size_t>(size))
            { fail("Compute source missing or exceeds preload budget"); return {}; }
            std::vector<char> source(static_cast<std::size_t>(size)); file.seekg(0);
            if (!file.read(source.data(),source.size()) || file.peek()!=std::char_traits<char>::eof())
            { fail("Compute source changed/incomplete during preload"); return {}; }
            total+=source.size();
            ComPtr<ID3DBlob> bytes, errors;
            const D3D_SHADER_MACRO macros[]={{"COMPUTE_SHADER",""},{nullptr,nullptr}};
            const auto name=PathUtf8(spec.shader);
            auto& shader=library->shaders[n];
            const bool skin = spec.mode == ComputeMode::ApmiSkin;
            const auto flags = D3DCOMPILE_OPTIMIZATION_LEVEL3 | (skin ? 0u : D3DCOMPILE_ALL_RESOURCES_BOUND);
            if (skin || (spec.mode == ComputeMode::ApmiAttach && library->skinFiles))
            {
                const auto digest = ComputeSourceDigest(source);
                const std::string_view hash(digest.data(), digest.size());
                constexpr std::string_view skin4 = "4CECC9BE9C815685784DAEF4602439A2927A35850D73446651615FA92F2AD229";
                constexpr std::string_view skin12 = "75F5051C9B7F8B2727E653E958DC12A8DECC64C94264089AB5BD7DD8B53948FE";
                constexpr std::string_view sceneSkin4 = "7D1AAF6CDF6444FEC5EB0C9B437BB47C31E8E75AA252EE5146EBABF4E34992A4";
                constexpr std::string_view sceneSkin12 = "A6B028C3162C11A2AA0C9252498E1DD43E437204B969CD00E76211FCC3B42E2E";
                constexpr std::string_view attach = "2FB53677D54911D3E49F4444AF7C04C54834BB171922731E15D54C87815066E8";
                constexpr std::string_view rigid = "3DE4AFF8AAFAF85B70B166087BA2581579EE5B1EB1D264C116BCDA49340AE9D6";
                if (skin)
                {
                    const auto fourWeights = spec.apmiMorph ? skin4 : sceneSkin4;
                    const auto twelveWeights = spec.apmiMorph ? skin12 : sceneSkin12;
                    if (hash != fourWeights && hash != twelveWeights)
                    { fail("APMI Skin kernel has no verified full-output proof for its input layout"); return {}; }
                    if (FAILED(D3DCompile(source.data(), source.size(), name.c_str(), macros, nullptr, "main", "cs_5_0", flags, 0,
                        &bytes, &errors)) || !bytes || !(shader.skin = Dx11ApmiSkinShader::Create(device, *bytes.Get(),
                            hash == fourWeights ? 1 : 3, spec.apmiMorph)))
                    { fail("APMI Skin compile/reflected input and output contract refused"); return {}; }
                    continue;
                }
                if (hash != attach && hash != rigid)
                { fail("APMI Attach kernel has no verified palette-write proof"); return {}; }
            }
            const bool compiled = SUCCEEDED(D3DCompile(source.data(),source.size(),name.c_str(),macros,nullptr,"main","cs_5_0",
                flags,0,&bytes,&errors)) && bytes;
            if (spec.mode == ComputeMode::ApmiAttach)
            {
                if (!compiled || !(shader.attach = Dx11ApmiAttachShader::Create(device, *bytes.Get())))
                { fail("APMI Attach compile/reflected t10/t14/u2 contract refused"); return {}; }
                continue;
            }
            if (spec.mode == ComputeMode::Generic)
            {
                std::string error;
                if (!compiled || !(shader.generic = Dx11GenericComputeShader::Create(device, *bytes.Get(), &error)))
                { fail(error.empty() ? "Generic compute compile/reflection refused" : error); return {}; }
                continue;
            }
            if (!compiled || !Reflect(*bytes.Get(),spec,shader))
            { fail(spec.mode == ComputeMode::AfterCaller ? (shader.error.empty() ? "Native compute shader reflection refused" : shader.error) :
                                         "Compute compile/reflected t0/t120/u0/PS-CB reader contract refused"); return {}; }
            if ((spec.mode == ComputeMode::VertexFromIa && shader.structuredStride!=plan->Resources()[spec.output].stride) ||
                FAILED(device->CreateComputeShader(bytes->GetBufferPointer(),bytes->GetBufferSize(),nullptr,&shader.shader)))
            { fail("Compute UAV structured stride differs from bytecode or shader creation failed"); return {}; }
        }
        return library;
    }
    catch (const std::exception& e) { diagnostics.push_back({DiagnosticCode::Unsupported,{},e.what()}); return {}; }
}

struct Dx11BufferCompute::Storage
{
    ComPtr<ID3D11Device> device;
    std::shared_ptr<const Dx11StaticResources> statics;
    std::shared_ptr<const BufferComputeLibrary> library;
    struct Output { Dx11LeaseView view; ComPtr<ID3D11Buffer> staging; std::uint64_t version=1; };
    std::vector<Output> outputs;
    struct Shape { UINT bytes=0, offset=0; };
    std::array<Shape,32> requests{};
    std::array<std::shared_ptr<const BufferComputeInput>,32> inputs{};
    std::uint64_t inputBytes=0, lastInvocation=0;
    bool failed=false, constantOffsets=false;
    Output* Find(Binding binding) noexcept
    {
        for (auto& out:outputs) if (Same(binding,out.view.binding)) return &out;
        return nullptr;
    }
};

Dx11BufferCompute::Dx11BufferCompute(ID3D11Device* device, std::shared_ptr<const Dx11StaticResources> statics,
    std::shared_ptr<const BufferComputeLibrary> library) : state_(std::make_unique<Storage>())
{
    auto& s=*state_;
    if (!device || !statics || !library || library->plan!=statics->Files()->PlanOwner()) throw std::invalid_argument("Invalid compute owners");
    s.device=device; s.statics=std::move(statics); s.library=std::move(library);
    D3D11_FEATURE_DATA_D3D11_OPTIONS options{};
    s.constantOffsets=SUCCEEDED(device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS,&options,sizeof(options))) && options.ConstantBufferOffsetting;
    for (Id n=0; n<s.library->plan->Resources().size(); ++n)
    {
        const auto kind=s.library->plan->Resources()[n].kind;
        if (kind!=ResourceKind::WritableStructuredBuffer && kind!=ResourceKind::PositionsBuffer) continue;
        Storage::Output out;
        if (!s.statics->Get(n,out.view) || !out.view.buffer || !out.view.uav || !out.view.binding.byteSize) throw std::runtime_error("Missing private compute output owner");
        D3D11_BUFFER_DESC desc{}; desc.ByteWidth=out.view.binding.byteSize; desc.Usage=D3D11_USAGE_STAGING; desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        if (FAILED(device->CreateBuffer(&desc,nullptr,&out.staging))) throw std::runtime_error("Private scalar staging allocation failed");
        s.outputs.push_back(std::move(out));
    }
}
Dx11BufferCompute::~Dx11BufferCompute()=default;

void Dx11BufferCompute::PrepareInputs()
{
    auto& s=*state_;
    for (unsigned n=0; n<s.requests.size(); ++n)
    {
        const auto request=s.requests[n];
        if (!request.bytes || s.inputs[n]) continue;
        const auto bytes=request.bytes-request.offset;
        if (bytes>8u*1024u*1024u || s.inputBytes+bytes>64u*1024u*1024u) continue;
        auto input=std::make_shared<BufferComputeInput>(); input->sourceBytes=request.bytes; input->offset=request.offset;
        D3D11_BUFFER_DESC desc{}; desc.ByteWidth=bytes; desc.Usage=D3D11_USAGE_DEFAULT; desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        D3D11_SHADER_RESOURCE_VIEW_DESC view{}; view.Format=DXGI_FORMAT_R32_FLOAT; view.ViewDimension=D3D11_SRV_DIMENSION_BUFFER; view.Buffer.NumElements=bytes/4;
        if (FAILED(s.device->CreateBuffer(&desc,nullptr,&input->copy)) || FAILED(s.device->CreateShaderResourceView(input->copy.Get(),&view,&input->view)))
            throw std::runtime_error("Exact compute VB float copy/view creation failed");
        s.inputBytes+=bytes; s.inputs[n]=std::move(input);
    }
}

bool Dx11BufferCompute::Prepare(ID3D11DeviceContext* context, const Action& action, Dx11ResourceProvider& provider,
    BufferComputeDispatch& out) noexcept
{
    out={}; auto& s=*state_;
    if (s.failed || !context || context->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE || !OnDevice(context,s.device.Get()) ||
        action.op!=ActionOp::Compute || action.compute>=s.library->shaders.size()) return false;
    const auto& spec=s.library->plan->Computes()[action.compute]; const auto& shader=s.library->shaders[action.compute];
    if (spec.mode != ComputeMode::VertexFromIa) return false;
    auto* output=s.Find(action.binding);
    if (!output || output->version==UINT64_MAX || !action.previous.object || action.previous.generation!=s.statics->DeviceGeneration() ||
        action.previous.offset%4 || action.previous.byteSize%4 || action.previous.offset>=action.previous.byteSize || !action.previous.stride) return false;
    ComPtr<ID3D11Buffer> vertex; UINT stride=0,offset=0;
    context->IAGetVertexBuffers(spec.vertexSlot,1,&vertex,&stride,&offset);
    if (!vertex || stride!=action.previous.stride || offset!=action.previous.offset ||
        !provider.RetainVertexRead(vertex.Get(),nullptr,out.vertex) || out.vertex.buffer!=vertex.Get() ||
        out.vertex.object!=action.previous.object || out.vertex.generation!=action.previous.generation ||
        out.vertex.bufferDesc.ByteWidth!=action.previous.byteSize) return false;
    unsigned slot=0;
    for (;slot<s.requests.size();++slot)
        if (!s.requests[slot].bytes || (s.requests[slot].bytes==action.previous.byteSize && s.requests[slot].offset==offset)) break;
    if (slot==s.requests.size()) return false;
    s.requests[slot]={action.previous.byteSize,offset};
    if (!s.inputs[slot]) return false; // exact copy/view creation is queued to Present
    out.input=s.inputs[slot];
    if (s.constantOffsets) context->QueryInterface(IID_PPV_ARGS(&out.ranges));
    for (Id n=0;n<14;++n) if (shader.constantBytes[n])
    {
        ComPtr<ID3D11Buffer> cb; UINT first=0,count=0;
        if (out.ranges) out.ranges->PSGetConstantBuffers1(spec.pixelConstants[n],1,&cb,&first,&count);
        else context->PSGetConstantBuffers(spec.pixelConstants[n],1,&cb);
        if (!cb || !provider.RetainVertexRead(cb.Get(),nullptr,out.constants[n]) || out.constants[n].buffer!=cb.Get() ||
            out.constants[n].generation!=s.statics->DeviceGeneration() || !OnDevice(cb.Get(),s.device.Get())) return false;
        const auto bytes=out.constants[n].bufferDesc.ByteWidth;
        if (!out.ranges) count=bytes/16;
        if (!count || std::uint64_t(first)*16+shader.constantBytes[n]>bytes || std::uint64_t(count)*16<shader.constantBytes[n]) return false;
        out.first[n]=first; out.count[n]=count;
        if (out.ranges) out.ranges->CSGetConstantBuffers1(n,1,&out.savedConstants[n],&out.savedFirst[n],&out.savedCount[n]);
        else context->CSGetConstantBuffers(n,1,&out.savedConstants[n]);
    }
    if (!NoPredicate(context) || !NoOutputConflict(context,output->view.resource)) return false;
    UINT classes=0; context->CSGetShader(&out.savedShader,nullptr,&classes); if (classes) return false;
    context->CSGetShaderResources(0,1,&out.savedInput); context->CSGetShaderResources(IniParameterRegister,1,&out.savedParameters);
    context->CSGetUnorderedAccessViews(0,1,&out.savedOutput);
    out.library=s.library; out.statics=s.statics; out.output=output->view; out.shader=action.compute;
    out.x=action.count; out.y=action.first; out.z=action.instances;
    return out.x && out.y && out.z;
}

bool Dx11BufferCompute::Submit(ID3D11DeviceContext* context, const BufferComputeDispatch* dispatch, ID3D11ShaderResourceView* parameters) noexcept
{
    auto& s=*state_;
    if (!dispatch || dispatch->library!=s.library || dispatch->statics!=s.statics || !dispatch->input ||
        dispatch->shader>=s.library->shaders.size() || s.failed || !OnDevice(context,s.device.Get())) return false;
    const auto& d=*dispatch; const auto& shader=s.library->shaders[d.shader];
    if (shader.parameters && !parameters) return false;
    auto* output=s.Find(d.output.binding);
    if (!output || output->version==UINT64_MAX || !NoPredicate(context) || !NoOutputConflict(context,output->view.resource)) return false;
    D3D11_BOX box{d.input->offset,0,0,d.input->sourceBytes,1,1};
    context->CopySubresourceRegion(d.input->copy.Get(),0,0,0,0,d.vertex.buffer,0,&box);
    auto* input=d.input->view.Get(); auto* uav=d.output.uav; const UINT keep=UINT32_MAX;
    context->CSSetShader(shader.shader.Get(),nullptr,0); context->CSSetShaderResources(0,1,&input);
    if (shader.parameters) context->CSSetShaderResources(IniParameterRegister,1,&parameters);
    for (Id n=0;n<14;++n) if (shader.constantBytes[n])
    {
        auto* cb=d.constants[n].buffer;
        if (d.ranges) d.ranges->CSSetConstantBuffers1(n,1,&cb,&d.first[n],&d.count[n]);
        else context->CSSetConstantBuffers(n,1,&cb);
    }
    context->CSSetUnorderedAccessViews(0,1,&uav,&keep);
    context->Dispatch(d.x,d.y,d.z);
    ID3D11UnorderedAccessView* empty=nullptr; context->CSSetUnorderedAccessViews(0,1,&empty,&keep);
    input=d.savedInput.Get(); context->CSSetShaderResources(0,1,&input);
    if (shader.parameters) { input=d.savedParameters.Get(); context->CSSetShaderResources(IniParameterRegister,1,&input); }
    for (Id n=0;n<14;++n) if (shader.constantBytes[n])
    {
        auto* cb=d.savedConstants[n].Get();
        if (d.ranges) d.ranges->CSSetConstantBuffers1(n,1,&cb,&d.savedFirst[n],&d.savedCount[n]);
        else context->CSSetConstantBuffers(n,1,&cb);
    }
    uav=d.savedOutput.Get(); context->CSSetUnorderedAccessViews(0,1,&uav,&keep); context->CSSetShader(d.savedShader.Get(),nullptr,0);
    ++output->version;
    return SUCCEEDED(s.device->GetDeviceRemovedReason());
}

bool Dx11BufferCompute::CanClear(Binding binding, Dx11LeaseView& out) const noexcept
{
    auto& s=*state_; auto* output=s.Find(binding);
    if (!output || s.failed || output->version==UINT64_MAX) return false;
    out=output->view; return true;
}
bool Dx11BufferCompute::Clear(ID3D11DeviceContext* context, Binding binding) noexcept
{
    auto& s=*state_; Dx11LeaseView view;
    if (!OnDevice(context,s.device.Get()) || !CanClear(binding,view) || !NoPredicate(context)) return false;
    const UINT zero[4]{}; context->ClearUnorderedAccessViewUint(view.uav,zero); ++s.Find(binding)->version;
    return SUCCEEDED(s.device->GetDeviceRemovedReason());
}
BufferStoreResult Dx11BufferCompute::ReadScalar(ID3D11DeviceContext* context, Binding binding, Id scalar,
    std::uint64_t invocation, float& value) noexcept
{
    auto& s=*state_; BufferStoreResult result; auto* output=s.Find(binding);
    if (s.failed || !output || !invocation || invocation<=s.lastInvocation || !OnDevice(context,s.device.Get()) ||
        context->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE || std::uint64_t(scalar)*4+4>output->view.binding.byteSize || !NoPredicate(context)) return result;
    s.lastInvocation=invocation; result.invocation=invocation; result.writeVersion=output->version;
    const auto start=std::chrono::steady_clock::now();
    result.issued=true;
    // Whole structured-resource copy: both boundaries are stride-aligned.
    // This staging image is never reused after a failed Map.
    context->CopyResource(output->staging.Get(),output->view.buffer);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(output->staging.Get(),0,D3D11_MAP_READ,0,&mapped))) { s.failed=true; return result; }
    float actual=0; std::memcpy(&actual,static_cast<const unsigned char*>(mapped.pData)+std::size_t(scalar)*4,4);
    context->Unmap(output->staging.Get(),0);
    result.microseconds=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
    PipelineTiming::RecordCpuBlock(PipelineTiming::BlockSource::GimiSyncReadback, static_cast<double>(result.microseconds) / 1000.0);
    result.ready=std::isfinite(actual) && SUCCEEDED(s.device->GetDeviceRemovedReason());
    if (result.ready) value=actual;
    return result;
}
}
