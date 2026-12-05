#include <Poseidon/Graphics/Rendering/Shape/ShapeOdolExport.hpp>

#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/World/Model/ModelCache.hpp>
#include <Poseidon/World/Model/ShapeAdapter.hpp>

#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>

namespace Poseidon
{
const char* LevelName(float resolution);  // ShapeLOD.cpp
bool ProbeSp3xOnlyMlod(const char* name); // ShapeLOD.cpp (LOAD-005)

std::string OdolLodName(float resolution)
{
    const char* name = LevelName(resolution);
    return name ? std::string(name) : std::to_string(resolution);
}

std::vector<std::string> CheckOdolV7Limits(const LODShape& shape)
{
    std::vector<std::string> issues;
    for (int l = 0; l < shape.NLevels(); ++l)
    {
        const Shape* lod = shape.Level(l);
        if (!lod)
            continue;
        const std::string where = "LOD " + std::to_string(l) + " (" + OdolLodName(shape.Resolution(l)) + ")";
        // Vertices are what faces index; points are what _vertexToPoint names. Both go out as 16 bits.
        if (lod->NVertex() > OdolV7MaxIndex + 1)
            issues.push_back(where + ": " + std::to_string(lod->NVertex()) + " vertices, ODOL v7 holds at most " +
                             std::to_string(OdolV7MaxIndex + 1) + " per LOD (16-bit indices). Split the LOD or " +
                             "reduce it, or keep this model as MLOD.");
        if (lod->NPoints() > OdolV7MaxIndex + 1)
            issues.push_back(where + ": " + std::to_string(lod->NPoints()) + " points, ODOL v7 holds at most " +
                             std::to_string(OdolV7MaxIndex + 1) + " per LOD.");
        for (int s = 0; s < lod->NNamedSel(); ++s)
        {
            const NamedSelection& sel = lod->NamedSel(s);
            int maxFace = -1;
            for (int i = 0; i < sel.Faces().Size(); ++i)
                maxFace = std::max(maxFace, static_cast<int>(sel.Faces()[i]));
            if (maxFace > OdolV7MaxIndex)
                issues.push_back(where + ": selection \"" + std::string(sel.Name() ? sel.Name() : "") +
                                 "\" names face " + std::to_string(maxFace) + " of " + std::to_string(lod->NFaces()) +
                                 "; ODOL v7 stores face indices in 16 bits " + "(at most " +
                                 std::to_string(OdolV7MaxIndex) + ").");
        }
    }
    return issues;
}

LODShapeWithShadow* LoadMlodLikeGame(const std::string& path, std::string* error)
{
    // The same decision ShapeBank::New makes (ShapeDraw.cpp): an all-SP3X MLOD is read by the legacy
    // loader -- the one that draws the MLOD the owner compares against -- unless POSEIDON_SP3X_ADAPTER=1
    // sends it through the adapter, as it does in the game.
    const char* adapterEnv = std::getenv("POSEIDON_SP3X_ADAPTER");
    const bool sp3xAdapter = adapterEnv && *adapterEnv == '1';
    if (!sp3xAdapter && ProbeSp3xOnlyMlod(path.c_str()))
    {
        auto* shape = new LODShapeWithShadow(path.c_str(), false);
        if (shape->NLevels() > 0)
        {
            // The legacy loader builds sections only when the config has CfgModels (ShapeLOD.cpp), which a
            // tool has not loaded. An ODOL without a section table is not read back the way it was meant:
            // Model::compile then makes face-unit sections that the adapter walks as v7 byte offsets. Every
            // LOD with faces leaves here with the sections the game's own load would give it.
            for (int l = 0; l < shape->NLevels(); ++l)
            {
                Shape* lod = shape->Level(l);
                if (lod && lod->NFaces() > 0 && lod->NSections() == 0)
                    lod->FindSections();
            }
            return shape;
        }
        delete shape;
        if (error)
            *error = "the legacy SP3X loader read no LOD";
        return nullptr;
    }
    std::string parseError;
    const auto model = ModelCache::LoadLooseFile(path, &parseError, nullptr);
    if (!model)
    {
        if (error)
            *error = parseError.empty() ? "cannot parse the model" : parseError;
        return nullptr;
    }
    LODShapeWithShadow* shape = Model::ShapeAdapter::convertToLODShape(*model, false);
    if (!shape || shape->NLevels() <= 0)
    {
        delete shape;
        if (error)
            *error = "the model converted to no LOD";
        return nullptr;
    }
    return shape;
}
} // namespace Poseidon
