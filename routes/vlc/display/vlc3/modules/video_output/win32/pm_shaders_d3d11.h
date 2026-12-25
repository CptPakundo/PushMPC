// SPDX-License-Identifier: GPL-3.0-or-later
// PushMPC: a shader's text compiled once in a VLC process (platform/gpu/shader_kept.h), for VLC's own builder, which is C
#ifndef PM_SHADERS_D3D11_H
#define PM_SHADERS_D3D11_H
#include <windows.h>
#include <d3dcommon.h>
#ifdef __cplusplus
extern "C" {
#endif
/* as D3DCompile, for a text with the entry main and neither macros nor includes. compile: that function */
HRESULT PM_ShaderOnce(void *compile, const char *text, const char *target, ID3DBlob **code, ID3DBlob **errors);
#ifdef __cplusplus
}
#endif
#endif
