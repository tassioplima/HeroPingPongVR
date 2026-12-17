#pragma once

#include "CoreTypes.h"

namespace hpp {

class Renderer {
public:
    Renderer() = default;
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    bool Initialize(const XrCapabilities& caps);
    void Shutdown();

    void RenderFrame(const FrameRenderTarget& target,
                     const SceneRenderState& scene,
                     const FontAtlasDesc& fontAtlas,
                     const UiRenderList& uiList);

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace hpp
