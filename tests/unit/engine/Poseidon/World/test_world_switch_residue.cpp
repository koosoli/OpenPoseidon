// WORLD-LEAK (owner 2026-11-23): load an Arma 1 world (Sahrani), then an OFP world (Everon), and the
// first world's trees stand in the second one's sky. A world switch is Landscape::Init; everything
// the renderer holds for the previous world must be gone when it returns, whichever loader filled it.
#include <catch2/catch_test_macros.hpp>
#include <Poseidon/Graphics/Dummy/EngineDummy.hpp>
#include <Poseidon/World/Scene/Object.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include "test_fixtures.hpp"

#include <unordered_set>
#include <vector>

using namespace Poseidon;

namespace
{
// Keeps the books a GPU-driven backend keeps: which objects are in its retained scene and how many
// far-proxy rows it holds. GetWorldResidue reports them exactly as EngineWgpu does.
class ResidueEngine : public EngineDummy
{
  public:
    void SceneObjectCreated(Object* obj) override { _objects.insert(obj); }
    void SceneObjectRemoved(Object* obj) override { _objects.erase(obj); }
    void SetFarProxyInstances(const FarProxyInstance* data, size_t count) override
    {
        _farRows = data != nullptr ? count : 0;
    }
    WorldResidue GetWorldResidue() const override
    {
        WorldResidue r;
        r.retainedObjects = _objects.size();
        r.farProxyRows = _farRows;
        return r;
    }

  private:
    std::unordered_set<const Object*> _objects;
    size_t _farRows = 0;
};

struct EngineScope
{
    Engine* previous = GEngine;
    explicit EngineScope(Engine* engine) { GEngine = engine; }
    ~EngineScope() { GEngine = previous; }
};

struct LandscapeScope
{
    Landscape* previous = GLandscape;
    explicit LandscapeScope(Landscape* landscape) { GLandscape = landscape; }
    ~LandscapeScope() { GLandscape = previous; }
};
} // namespace

TEST_CASE("World switch leaves no renderer state of the previous world", "[World][Terrain][world-switch]")
{
    ResidueEngine engine;
    EngineScope engineScope(&engine);
    Landscape landscape(nullptr, nullptr);
    LandscapeScope landscapeScope(&landscape);

    // The previous world, as an OPRW (Arma 1/2/3) load leaves it: static objects registered with the
    // retained scene (AddObject -> SceneObjectCreated) and the far instance tier uploaded straight
    // from the placement rows (LoadOprwModern -> SetFarProxyInstances) -- one proxy per placement.
    std::vector<Ref<ObjectPlain>> trees;
    for (int i = 0; i < 4; ++i)
    {
        trees.push_back(new ObjectPlain(nullptr, 100 + i));
        landscape.AddObject(trees.back(), nullptr, nullptr, true);
    }
    std::vector<Engine::FarProxyInstance> rows(3);
    engine.SetFarProxyInstances(rows.data(), rows.size());
    REQUIRE(engine.GetWorldResidue().retainedObjects == trees.size());
    REQUIRE(engine.GetWorldResidue().farProxyRows == rows.size());

    // The next world's load starts here (SerializeBin / LoadOptimized / LoadOprwModern all call it).
    landscape.Init();

    const Engine::WorldResidue after = engine.GetWorldResidue();
    CHECK(after.retainedObjects == 0);
    CHECK(after.farProxyRows == 0); // the leak: an OFP world never uploads a far set to replace it
    CHECK(after.Total() == 0);
}
