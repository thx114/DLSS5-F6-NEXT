#pragma once

struct ID3D11DeviceContext;

namespace gimi::runtime
{
bool UsesStreamPrewarm() noexcept;
void StreamShaderBound(ID3D11DeviceContext* context) noexcept;
}
