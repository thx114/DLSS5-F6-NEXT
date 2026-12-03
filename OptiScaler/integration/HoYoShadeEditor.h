#pragma once
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace HoYoShade::Editor
{
using Value = std::variant<std::vector<float>, std::vector<int32_t>,
                           std::vector<uint32_t>, std::vector<uint8_t>>;

struct Technique {
    std::string effect, name, label, tooltip;
    bool enabled = false, editable = false;
};
struct Uniform {
    std::string name, label, category, tooltip, widget, help;
    std::vector<std::string> choices;
    Value value;
    uint32_t rows = 0, columns = 0, arrayLength = 0;
    std::optional<double> min, max, step;
};
struct Definition {
    std::string name;
    std::optional<std::string> defaultValue, inheritedValue, overrideValue;
};
struct View {
    uint64_t lifetime = 0, topology = 0;
    std::string effect, preset;
    std::vector<Technique> techniques;
    std::vector<Uniform> uniforms;
    std::vector<Definition> definitions;
    bool catalogReady = false, mxaoSelected = false;
};
enum class Action { EnableMxao, LoadAll, Reload, SelectEffect, Toggle, Move, Set, Reset,
                    SetDefinition };
enum class Result { None, Pending, Applied, Loading, Stale, Rejected, IoError, NoEffects, LoadTimeout };
enum class SaveResult { None, Pending, Saved, IoError, EditFailed };
struct Edit {
    Action action = Action::SelectEffect;
    uint64_t lifetime = 0, topology = 0;
    std::string effect, name, text;
    Value value;
    int direction = 0;
    bool enabled = false;
};
struct Status {
    bool managed = false, available = false, sourceValues = false, busy = false;
    Result result = Result::None;
    std::shared_ptr<const View> view;
    std::shared_ptr<const Edit> uniformEdit;
};

// UI receives value copies; SDK objects and rendering-thread ownership stay private.
Status Read() noexcept;
bool Request(Edit edit) noexcept;
SaveResult SavePreset() noexcept;
SaveResult ReadPresetSave() noexcept;
bool SetSourceValues(bool enabled) noexcept;
}

#ifdef HOYOSHADE_STAGE_TEST
namespace HoYoShade::Testing {
bool PrepareHostEditor(const char* config, const char* base, const char* saved) noexcept;
}
#endif
