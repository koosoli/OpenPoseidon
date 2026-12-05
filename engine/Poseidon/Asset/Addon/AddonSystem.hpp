#pragma once

#include <Poseidon/Asset/Addon/AddonInfo.hpp>
#include <Poseidon/Foundation/Strings/RString.hpp>
#include <Poseidon/Foundation/Containers/HashMap.hpp>
#include <Poseidon/Foundation/Containers/Array.hpp>

namespace Poseidon
{

class AddonSystem
{
  public:
    //! (from Open Malprave, debug idea 2 - triConfigSource) which addons' own configs write the entry at
    //! "Cfg/Class/key" (lower case, '/'), in merge order: "addon=value text" each. Recorded during the merge only
    //! when the game runs with --diag (OpDiag), empty otherwise. Text, not the configs: those are freed after it.
    static void ConfigProvenance(const char* path, AutoArray<RString>& out);
    static void            RegisterAddon(RString name, RString prefix);
    static const AddonInfo* FindAddonInfo(RString name);
    static void            ClearRegistry();

    static void LoadAddon(const char* addon);
    static void UnloadAddon(const char* addon);
    static void UnlockAllAddons();
    static void MarkAllAddonsLockable();

    // `ownFeaturePack`: the archive is one of the project's own feature packs (IsOwnFeaturePack), whose config may
    // change what the retail config locks when it is merged (ParamClass::SetTrustedUpdate)
    static bool   ParseAddonConfig(const RString& prefixPath, bool ownFeaturePack = false);
    // (OP) an archive under an assets\Mods\@OP_* folder: the engine's own content, which every player has. Not the
    // player's Mods\ folder, and not a name a mod can give itself (a CfgPatches class can be called anything).
    static bool   IsOwnFeaturePack(const char* archivePath);
    static void   ParseAllAddonConfigs();
    static void   ClearAddonConfigs();

    static RString          CheckAddonName(const ParamEntry& addon);
    static bool             CheckVersion(const RString& prefix, const ParamEntry& addon);
    static RString          GetAddonName(const ParamFile& config);
    static const ParamFile* FindAddonConfig(RStringB name);
    static bool             IsPreloadedAddon(RStringB name);

  private:
    typedef MapStringToClass<AddonInfo, AutoArray<AddonInfo>> AddonInfoMap;
    static AddonInfoMap                 s_addonRegistry;
    static AutoArray<SRef<ParamFile>>   s_addonConfigs;
    static AutoArray<const ParamFile*>  s_ownFeaturePackConfigs; // the configs parsed from IsOwnFeaturePack archives

    static void UnlockAddonCallback(const AddonInfo& addon, AddonInfoMap* map, void* context);
    static void MarkAddonLockableCallback(const AddonInfo& addon, AddonInfoMap* map, void* context);
};

} // namespace Poseidon
