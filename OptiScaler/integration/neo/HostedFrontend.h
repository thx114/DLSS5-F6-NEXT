#pragma once
struct ID3D11Device;
struct ID3D11DeviceContext;
struct IDXGISwapChain;
namespace F6Neo {
bool Requested();
void OnDevice(ID3D11Device*, ID3D11DeviceContext*, IDXGISwapChain*);
}
