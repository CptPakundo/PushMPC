// SPDX-License-Identifier: GPL-3.0-or-later
#include "pm_shaders_d3d11.h"
#include <cstring>
#include <string>
#include "../../../../../../../platform/gpu/shader_kept.h"

HRESULT PM_ShaderOnce(void *compile, const char *text, const char *target, ID3DBlob **code, ID3DBlob **errors)
{
    typedef HRESULT (WINAPI *Compile)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *, ID3DInclude *, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);
    *errors = nullptr;
    return pm::ShadersKept::Get(std::string(target) + "\n" + text, pm::ShadersKept::Text::Made, code, [&](ID3DBlob **to) {
        return reinterpret_cast<Compile>(compile)(text, std::strlen(text), nullptr, nullptr, nullptr, "main", target, 0, 0, to, errors);
    });
}
