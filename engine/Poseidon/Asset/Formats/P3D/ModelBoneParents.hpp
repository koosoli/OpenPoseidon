#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later
#include <cctype>
#include <map>
#include <string>
#include <vector>

namespace Poseidon::Asset::Formats
{
// The bone hierarchy of a rigid Arma model (ODOL skeleton: bone -> parent), by model path.
// An Arma model's named selections hold only their own bone's vertices; what turns with a
// part is its whole subtree (M163: otocvez -> otochlaven -> gatling, ammo_box, ammo_belt).
// The loader records it here; code that animates a part looks the children up.
inline std::string ModelBoneKey(std::string path)
{
    for (char& c : path)
    {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (c == '/')
            c = '\\';
    }
    while (!path.empty() && path[0] == '\\')
        path.erase(0, 1);
    return path;
}

inline std::map<std::string, std::map<std::string, std::string>>& ModelBoneParents()
{
    static std::map<std::string, std::map<std::string, std::string>> parents;
    return parents;
}

// The model.cfg animations an Arma model was binarised with (rotation, translation, hide), by
// model path: what a part does and how far, 1:1 -- the A-10's gear doors carry their own angles.
struct ModelAnimation
{
    std::string name, source, bone; // lower case
    unsigned type = 0;              // 0-3 rotation, 4-7 translation, 8 direct, 9 hide
    float minValue = 0, maxValue = 1;
    float angle0 = 0, angle1 = 0;   // radians
    float offset0 = 0, offset1 = 0;
    bool hasAxis = false;
    float axisPos[3] = {0, 0, 0}, axisDir[3] = {0, 0, 0};
};

inline std::map<std::string, std::vector<ModelAnimation>>& ModelAnimations()
{
    static std::map<std::string, std::vector<ModelAnimation>> animations;
    return animations;
}

//! the bone -> parent map of the model at `path` (a full or an archive-relative path), or null
inline const std::map<std::string, std::string>* FindModelBoneParents(const std::string& path)
{
    const std::string key = ModelBoneKey(path);
    auto& all = ModelBoneParents();
    if (const auto it = all.find(key); it != all.end())
        return &it->second;
    for (const auto& [name, parents] : all)
        if (name.size() > key.size() && name.compare(name.size() - key.size(), key.size(), key) == 0 &&
            name[name.size() - key.size() - 1] == '\\')
            return &parents;
    return nullptr;
}
//! the model.cfg animations of the model at `path`, or null
inline const std::vector<ModelAnimation>* FindModelAnimations(const std::string& path)
{
    const std::string key = ModelBoneKey(path);
    auto& all = ModelAnimations();
    if (const auto it = all.find(key); it != all.end())
        return &it->second;
    for (const auto& [name, anims] : all)
        if (name.size() > key.size() && name.compare(name.size() - key.size(), key.size(), key) == 0 &&
            name[name.size() - key.size() - 1] == '\\')
            return &anims;
    return nullptr;
}
} // namespace Poseidon::Asset::Formats
