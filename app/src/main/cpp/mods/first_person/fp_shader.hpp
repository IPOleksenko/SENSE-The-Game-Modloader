#pragma once

#include <api/types.hpp>
#include <cstdint>

struct IDirect3DDevice9;
struct IDirect3DTexture9;
struct IDirect3DVertexShader9;
struct IDirect3DPixelShader9;
struct IDirect3DVertexDeclaration9;
struct ID3D11Device;
struct ID3D11Texture2D;
struct ID3D11ShaderResourceView;
struct ID3D11VertexShader;
struct ID3D11PixelShader;
struct ID3D11SamplerState;
struct ID3D11Buffer;
struct ID3D11BlendState;
struct ID3D11RasterizerState;
struct ID3D11DepthStencilState;

namespace sense::fp {

struct ShaderParams {
    float timeSec = 0.0f;
    float horizonNorm = 0.43f;
    float camYaw = 0.0f;
    float camPitch = 0.0f;
    float camX = 0.0f;
    float camY = 1.78f;
    float camZ = 0.0f;
    float groundY = 0.0f;
    float invFocalW = 1.0f; // screenW / focal
    float invFocalH = 1.0f; // screenH / focal
    float sunDirX = -0.78f;
    float sunDirY = 0.44f;
    float sunDirZ = 0.44f;
    float seaDropM = 5.4f;
};

// Real GPU HLSL post-processing & atmospheric shader pass supporting both Direct3D 9 (ps_3_0)
// and Direct3D 11 (ps_4_0) via dynamic d3dcompiler_47.dll loading.
// Adds 3D volumetric drifting clouds, golden-hour Mie sun glow, true world-space ocean wave
// normals with Schlick Fresnel reflection and GGX sun glitter path, dappled drifting cloud
// shadows & micro-grain on the elevated meadow/road, selective soft bloom, ACES filmic tone
// mapping, and subtle vignette. Applied strictly before HUD rendering so text stays crisp.
class FPShader {
public:
    FPShader() = default;
    ~FPShader();

    FPShader(const FPShader&) = delete;
    FPShader& operator=(const FPShader&) = delete;

    void apply(SDL_Renderer* renderer, int screenW, int screenH, const ShaderParams& params);
    void onDeviceReset();
    void release();
    bool isActive() const { return m_backend != Backend::None && !m_failed; }

private:
    enum class Backend { None, D3D9, D3D11 };

    bool init(SDL_Renderer* renderer);
    bool initD3D9(SDL_Renderer* renderer);
    bool initD3D11(SDL_Renderer* renderer);
    void applyD3D9(SDL_Renderer* renderer, int screenW, int screenH, const ShaderParams& params);
    void applyD3D11(SDL_Renderer* renderer, int screenW, int screenH, const ShaderParams& params);

    Backend m_backend = Backend::None;
    bool m_initAttempted = false;
    bool m_failed = false;
    SDL_Renderer* m_renderer = nullptr;
    int m_texW = 0;
    int m_texH = 0;
    uint32_t m_texFmt = 0;

    IDirect3DTexture9* m_d3d9Tex = nullptr;
    bool m_d3d9IsEx = false;
    IDirect3DVertexShader9* m_d3d9VS = nullptr;
    IDirect3DPixelShader9* m_d3d9PS = nullptr;
    IDirect3DVertexDeclaration9* m_d3d9Decl = nullptr;

    ID3D11Texture2D* m_d3d11Tex = nullptr;
    ID3D11ShaderResourceView* m_d3d11SRV = nullptr;
    ID3D11VertexShader* m_d3d11VS = nullptr;
    ID3D11PixelShader* m_d3d11PS = nullptr;
    ID3D11SamplerState* m_d3d11Sampler = nullptr;
    ID3D11Buffer* m_d3d11CB = nullptr;
    ID3D11BlendState* m_d3d11Blend = nullptr;
    ID3D11RasterizerState* m_d3d11Rast = nullptr;
    ID3D11DepthStencilState* m_d3d11DS = nullptr;
};

} // namespace sense::fp
