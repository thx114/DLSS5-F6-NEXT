#pragma once
#include <filesystem>
#include <string>

namespace DlssNr::Nvfp4
{
// v0.9.0 ships only trained/numbered records. All share the base manifest's
// layout, so the trained record supplies its bounds when the untrained file
// is absent. Selected-set availability is checked separately by each layer.
inline std::filesystem::path LayoutWeights(const std::filesystem::path& folder, const std::string& stem)
{
    const auto base = folder / (stem + ".bin");
    std::error_code error;
    return std::filesystem::is_regular_file(base, error) ? base : folder / (stem + "_trained.bin");
}
}
