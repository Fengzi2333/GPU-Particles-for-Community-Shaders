#define main MeshGeometryProbeUnused
#include "mesh_render_probe.cpp"
#undef main
#include <iomanip>

int main(int argc, char** argv) try {
    if (argc != 2 && argc != 3) throw std::runtime_error("usage: mesh_legacy_pixel_probe evidence-directory [mutant]");
    const std::string dir = argv[1];
    const bool mutant = argc == 3;
    D3D g;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> target;
    hr(g.d->CreateTexture2D(&desc, nullptr, &target));
    ComPtr<ID3D11RenderTargetView> targetView;
    hr(g.d->CreateRenderTargetView(target.Get(), nullptr, &targetView));
    auto* rtv = targetView.Get();
    g.c->OMSetRenderTargets(1, &rtv, nullptr);
    desc.BindFlags = 0; desc.Usage = D3D11_USAGE_STAGING; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> readback;
    hr(g.d->CreateTexture2D(&desc, nullptr, &readback));
    D3D11_VIEWPORT viewport{0, 0, 1, 1, 0, 1};
    g.c->RSSetViewports(1, &viewport);
    D3D11_RASTERIZER_DESC rasterDesc{};
    rasterDesc.FillMode = D3D11_FILL_SOLID; rasterDesc.CullMode = D3D11_CULL_NONE; rasterDesc.DepthClipEnable = true;
    ComPtr<ID3D11RasterizerState> raster;
    hr(g.d->CreateRasterizerState(&rasterDesc, &raster));
    g.c->RSSetState(raster.Get());
    g.c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    std::array<F, 5> fixture{F{.3f,.5f,.7f,.6f},F{0,0,2,0},F{0,0,0,0},F{.2f,.3f,.4f,0},F{.35f,.65f,0,0}};
    auto fixtureCB = g.buffer(fixture.data(), sizeof(fixture), D3D11_BIND_CONSTANT_BUFFER);
    auto* cb = fixtureCB.Get(); g.c->VSSetConstantBuffers(0, 1, &cb);
    Frame frame{};
    reinterpret_cast<unsigned*>(&frame.timing)[2] = 7;
    // Disable fog only: the matrix/height-fog integration has separate gates.
    reinterpret_cast<unsigned*>(&frame.timing)[3] = 1u << 11;
    auto frameCB = g.buffer(&frame, sizeof(frame), D3D11_BIND_CONSTANT_BUFFER);
    cb = frameCB.Get(); g.c->PSSetConstantBuffers(1, 1, &cb);
    Render render{};
    render.slots = {~0u,0,0,0}; render.uv = {1,1,0,0};
    render.base = {.4f,.6f,.8f,.7f}; render.emission = {.1f,.2f,.3f,.25f};
    render.parameters = {0,2,0,0}; // constant independent emission, no texture dependency
    render.textures = {~0u,~0u,~0u,~0u};
    auto renderSRV = g.srv(&render, 1, sizeof(render));
    auto* srv = renderSRV.Get(); g.c->PSSetShaderResources(1, 1, &srv);
    std::array<unsigned,16384> zero{};
    auto shared = g.buffer(zero.data(), 65536, D3D11_BIND_CONSTANT_BUFFER);
    auto feature = g.buffer(zero.data(), 65536, D3D11_BIND_CONSTANT_BUFFER);
    cb = shared.Get(); g.c->PSSetConstantBuffers(5, 1, &cb);
    cb = feature.Get(); g.c->PSSetConstantBuffers(6, 1, &cb);
    ComPtr<ID3D11Resource> renderResource; renderSRV->GetResource(&renderResource);
    std::ofstream numbers(dir + (mutant ? "/mutant-pixels.csv" : "/legacy-pixels.csv"));
    numbers << "variant,case,blend,path,r,g,b,a\n" << std::setprecision(9);
    unsigned comparisons = 0, nonzero = 0;
    for (unsigned variant = 0; variant < 4; ++variant) {
        const auto stem = std::to_string(variant);
        const auto sharedStem = std::to_string(variant & ~1u); // same current geometry for both old defines
        const auto vsBytes = load(dir + "/fixture-" + sharedStem + ".bin");
        ComPtr<ID3D11VertexShader> vs;
        hr(g.d->CreateVertexShader(vsBytes.data(), vsBytes.size(), nullptr, &vs));
        g.c->VSSetShader(vs.Get(), nullptr, 0);
        std::array<ComPtr<ID3D11PixelShader>,2> shaders;
        for (unsigned path = 0; path < 2; ++path) {
            const auto bytes = load(mutant && path && variant == 0 ? dir + "/mutant-ps.bin" :
                dir + (path ? "/mesh-" + sharedStem : "/baseline-" + stem) + ".bin");
            hr(g.d->CreatePixelShader(bytes.data(), bytes.size(), nullptr, &shaders[path]));
        }
        for (unsigned test = 0; test < 8; ++test) {
            fixture[0] = {.3f,.5f,.7f, test == 0 ? 0.f : .6f};
            fixture[1].z = test == 2 ? .25f : 2.f;
            fixture[4].z = (test & 1) ? 1.f : 0.f;
            render.soft.y = test == 2 ? 1.f : 0.f;
            render.base.w = test == 3 ? .2f : .7f;
            render.parameters.y = float(test == 4 ? 3u : test == 5 ? 34u : 2u);
            render.emission.w = test == 6 ? 2.f : .25f;
            if (test == 7) fixture[0].x = .9f;
            g.c->UpdateSubresource(fixtureCB.Get(),0,nullptr,fixture.data(),0,0);
            g.c->UpdateSubresource(renderResource.Get(),0,nullptr,&render,0,0);
            for (unsigned blend = 0; blend < 3; ++blend) {
                D3D11_BLEND_DESC blendDesc{};
                auto& state = blendDesc.RenderTarget[0];
                state.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
                // Three distinct equations: raw PS output, additive, premultiplied-over.
                state.BlendEnable = blend != 0;
                state.SrcBlend = D3D11_BLEND_ONE;
                state.DestBlend = blend == 1 ? D3D11_BLEND_ONE : D3D11_BLEND_INV_SRC_ALPHA;
                state.BlendOp = state.BlendOpAlpha = D3D11_BLEND_OP_ADD;
                state.SrcBlendAlpha = D3D11_BLEND_ONE; state.DestBlendAlpha = state.DestBlend;
                // Alpha and premultiplied receive the established premultiplied PS result.
                ComPtr<ID3D11BlendState> blendState;
                hr(g.d->CreateBlendState(&blendDesc, &blendState));
                g.c->OMSetBlendState(blendState.Get(), nullptr, ~0u);
                std::array<F,2> results{};
                for (unsigned path = 0; path < 2; ++path) {
                    const float background[4]{.13f,.17f,.23f,.19f};
                    g.c->ClearRenderTargetView(targetView.Get(), background);
                    g.c->PSSetShader(shaders[path].Get(),nullptr,0);
                    g.c->Draw(3,0);
                    g.c->CopyResource(readback.Get(),target.Get());
                    D3D11_MAPPED_SUBRESOURCE mapped{};
                    hr(g.c->Map(readback.Get(),0,D3D11_MAP_READ,0,&mapped));
                    std::memcpy(&results[path],mapped.pData,sizeof(F));g.c->Unmap(readback.Get(),0);
                    numbers << variant << ',' << test << ',' << blend << ',' << path;
                    for (unsigned c=0;c<4;++c) numbers << ',' << reinterpret_cast<float*>(&results[path])[c];
                    numbers << '\n';
                }
                for(unsigned c=0;c<4;++c) close(reinterpret_cast<float*>(&results[0])[c],reinterpret_cast<float*>(&results[1])[c]);
                if(test != 0 && results[0].w > .19f) ++nonzero;
                ++comparisons;
            }
        }
    }
    if(nonzero == 0) throw std::runtime_error("Vacuous legacy comparison: all draws empty");
    std::cout << "LEGACY_PIXEL_COMPARISONS=" << comparisons << " ASSERTIONS=" << assertions << " NONEMPTY=" << nonzero << "\n";
    std::cout << "SCOPE=actual baseline PS versus Mesh PS legacy branch; unlit material/independent emission/near fade/radial opacity/blend; no full lighting/fog/main integration claim\n";
    return 0;
} catch(const std::exception& error) { std::cerr << error.what() << '\n'; return 2; }
