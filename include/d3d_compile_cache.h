#pragma once

#include <d3dcommon.h>

namespace BZROpenShim
{
    // Redirects D3DCompile (imported by RenderSystem_Direct3D11.dll) through a
    // content-addressed DXBC disk + memory cache and keeps the window pumped during
    // slow compiles. Safe to call repeatedly; does nothing until the renderer
    // is loaded.
    void InstallD3DCompileCacheIfPossible();

    // Content-addressed cached D3DCompile for OpenShim's own internal DX11 shaders
    // (SSAO/GTAO, HDR/Bloom, CinematicLook, etc.). Serves hits from RAM or the
    // on-disk DXBC cache, failing closed to direct D3DCompile when disabled.
    // Background DXBC prewarm ([Graphics] ShaderPrewarm, default on; env
    // OPENSHIM_DISABLE_SHADER_PREWARM). The shell notification (main menu,
    // UI thread) starts or wakes one low-priority worker that compiles, from
    // the loose sources on disk, recorded programs whose key the cache lacks.
    // It never runs unless the mission run-state seam is installed
    // (missionStateKnown), and stops between compiles once a mission starts.
    void NotifyShaderPrewarmShell(bool missionStateKnown);
    void NotifyShaderPrewarmMissionRunState(bool missionStarted);
    // Bounded join (250 ms); a compile in flight is abandoned to process exit.
    void ShutdownShaderPrewarm();

    HRESULT CompileHlslCached(
        LPCVOID pSrcData, SIZE_T SrcDataSize, LPCSTR pSourceName,
        const D3D_SHADER_MACRO* pDefines, LPCSTR pEntrypoint, LPCSTR pTarget,
        UINT Flags1, UINT Flags2, ID3DBlob** ppCode, ID3DBlob** ppErrorMsgs);
}
