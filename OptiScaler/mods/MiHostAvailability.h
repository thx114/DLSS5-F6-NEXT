#pragma once

#include "MiAuthorization.h"

namespace gimi
{
bool IsMiAsiAvailable() noexcept;
bool IsMiAsiStartupComplete() noexcept;
bool IsMiAuthorized() noexcept;
mi::auth::Status MiAuthorizationStatus() noexcept;
void RestoreMiAuthorization() noexcept;
void RequestMiAuthorization(const char* token) noexcept;
}
