#pragma once

#include "GimiConfig.h"
#include <utility>

namespace gimi::detail
{
// Shared by the language parser and plan compiler, preserving the original
// source and diagnostic category across both compilation boundaries.
struct CompileFailure { Diagnostic diagnostic; };
[[noreturn]] inline void Fail(const SourceLocation& source, std::string message,
                             DiagnosticCode code = DiagnosticCode::Unsupported)
{
    throw CompileFailure{{code, source, std::move(message)}};
}
} // namespace gimi::detail
