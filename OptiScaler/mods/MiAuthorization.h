#pragma once

namespace mi::auth
{
enum class Status
{
    Unavailable, Idle, Pending, Active, Expired, InvalidInput, Denied, NetworkError, InvalidResponse,
    DeviceUnavailable, DeviceMismatch, StorageError, Retrying
};
}

namespace gimi::runtime
{
void CheckAuthorizationAtPresent() noexcept;
}
