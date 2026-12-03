@echo off
setlocal DisableDelayedExpansion

if "%~1"=="" (
    echo Usage: %~nx0 ShaderName
    exit /b 1
)

set ShaderName=%1
call "%~dp0resolve_dxc.bat" || exit /b 1

echo Creating Vulkan Spir-V
"%DXC%" -spirv -T cs_6_0 -E CSMain -O3 -Qstrip_debug -D VK_MODE -Cc -Vi "%ShaderName%.hlsl" -Fo "%ShaderName%_Shader_Vk.spv" || exit /b 1

echo Creating Vulkan Header
python "%~dp0create_header.py" "%ShaderName%_Shader_Vk.spv" "%ShaderName%_Shader_Vk.h" %ShaderName%_spv
