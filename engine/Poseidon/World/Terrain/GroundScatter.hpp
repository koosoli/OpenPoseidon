#pragma once

// Ground scatter (models.json "scatter", @OP_ForestGround / @OP_FabForest): what the world loader
// collects while it creates a world's objects, for Landscape::PlaceGroundScatter (GroundScatter.cpp)
// to lay rocks, deadwood and undergrowth around the forest squares afterwards.

#include <Poseidon/World/Model/ModelCache.hpp>

#include <vector>

namespace Poseidon
{
class Object;

struct GroundScatterInput
{
    struct Owner
    {
        Object* object = nullptr;
        const std::vector<ModelCache::Scatter>* sets = nullptr;
    };
    std::vector<Owner> owners;   ///< the stock models a pack scatters on (the forest squares)
    std::vector<Object*> forest; ///< every footprint that is not open ground (owners included)
    std::vector<Object*> roads;  ///< road segments (the manifests' "scatter_roads")

    /// One created world object: an owner, forest, road, or nothing to the scatter. Cheap when no
    /// pack scatters (ModelCache answers from an empty table).
    void Consider(Object* object, const char* name)
    {
        if (const auto* sets = ModelCache::ScatterFor(name))
        {
            owners.push_back({object, sets});
            forest.push_back(object);
            return;
        }
        switch (ModelCache::ScatterRole(name))
        {
            case 1:
                forest.push_back(object);
                break;
            case 2:
                roads.push_back(object);
                break;
            default:
                break;
        }
    }
};

} // namespace Poseidon
