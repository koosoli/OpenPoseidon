#pragma once

#include <Poseidon/Graphics/Textures/TextureBank.hpp>
#include <Poseidon/Graphics/Dummy/TextureDummy.hpp>
#include <Poseidon/Foundation/Containers/Array.hpp>
#include <functional>
#include <string>

namespace Poseidon
{
class TextBankDummy : public AbstractTextBank
{
  private:
    LLinkArray<TextureDummy> _texture;

  public:
    // Where a texture's FILE is, for a tool whose models name textures by their in-game path
    // ("op_tunfab\\m12.paa") while the files lie loose somewhere else (PoseidonTools `model convert
    // --texroot`). The texture keeps its logical name; only its headers are read from the answer.
    // Empty answer: the name itself, as before. Without the headers a converted model loses its
    // IsAlpha/IsTransparent face flags, and its alpha faces are no longer sorted last.
    using SourceResolver = std::function<std::string(const char* logicalName)>;
    static void SetSourceResolver(SourceResolver resolver);
    static std::string ResolveSource(const char* logicalName);

    TextBankDummy();
    ~TextBankDummy() override;

    int Find(RStringB name1, TextureDummy* interpolate = nullptr);
    Ref<Texture> Load(RStringB) override;
    Ref<Texture> LoadInterpolated(RStringB, RStringB, float) override { return nullptr; }
    MipInfo UseMipmap(Texture* tex, int level, int top) override { return MipInfo(tex, level); }

    void Compact() override { _texture.Compact(); }
    void ReleaseMipmap() {}
    void Preload() override {}

    int NTextures() const override { return _texture.Size(); }
    Texture* GetTexture(int i) const override { return _texture[i]; }

    void FlushTextures() override { Compact(); }
    // Drop the cached texture links so a kept-alive engine doesn't accumulate stale
    // (auto-nulled) weak-link entries across in-process re-mounts.
    void ReleaseAllTextures() override { _texture.Clear(); }
    void FlushBank(QFBank* bank) override {}
};

} // namespace Poseidon
