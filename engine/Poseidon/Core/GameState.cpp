#include <chrono>
#include <filesystem>
#include <Poseidon/AI/AI.hpp>
#include <Poseidon/Core/Application.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Core/Config/EngineConfig.hpp>
#include <Poseidon/Core/Config/UserConfig.hpp>
#include <Poseidon/Foundation/Logging/Logging.hpp>
#include <Poseidon/Foundation/Memory/MemFreeReq.hpp>
#include <Poseidon/Foundation/Memory/MemoryBudget.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Foundation/Platform/AppConfig.hpp>
#include <Poseidon/Core/Config/Config.hpp>
#include <Poseidon/Core/ModSystem.hpp>

#include <Poseidon/Foundation/Common/Filenames.hpp>
#include <Poseidon/Foundation/Strings/Bstring.hpp>
#include <Poseidon/IO/Streams/QBStream.hpp>
#include <Poseidon/IO/ParamFile/ParamFile.hpp>
#include <Poseidon/UI/Locale/Stringtable/Stringtable.hpp>

#include <Poseidon/World/World.hpp>
#include <Poseidon/UI/Settings/GameSettingsConfig.hpp>
#include <Poseidon/Core/Progress.hpp>
#include <Poseidon/Game/Chat.hpp>
#include <Poseidon/Input/InputSubsystem.hpp>
#include <Poseidon/Network/Network.hpp>
#include <Poseidon/IO/FileServerMT.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/UI/Locale/Languages.hpp>
#include <Poseidon/Asset/Addon/AddonInfo.hpp>
#include <Poseidon/Asset/Addon/AddonSystem.hpp>
#include <Poseidon/Game/Compat/Arma1Compat.hpp>
#include <stdio.h>
#include <string.h>
#include <functional>
#include <string>
#include <Poseidon/Foundation/Containers/RStringArray.hpp>
#include <Poseidon/Foundation/Framework/DebugLog.hpp>
#include <Poseidon/Foundation/Strings/RString.hpp>
#include <Poseidon/Foundation/Time/Time.hpp>
#include <Poseidon/Foundation/Types/Pointers.hpp>
#include <Poseidon/Foundation/platform.hpp>

using Poseidon::AddonInfo;
using Poseidon::AddonSystem;
using Poseidon::CheckAddonContext;
using Poseidon::LoadBanksContext;

#include <Poseidon/Foundation/Common/Win.h>
#include <Poseidon/Foundation/Common/PlatformPaths.hpp>
#include <Poseidon/Foundation/Common/GamePaths.hpp>
#include <Poseidon/Core/Profile/ProfileService.hpp>

using namespace Poseidon;
// Archives declaring a product outside this list are refused at mount. "Arma 3"
// is accepted because loading Arma 3 content is the point of the compatibility
// work: every one of the 487 archives in a local Arma 3 install declares it, and
// without it not one of them mounts -- which is why an Arma 3 world loaded but
// drew white, with neither its terrain materials nor its object models resolving.
//
// Measured spellings in that install: "Arma 3" on 485 archives and "ArmA 3" on
// one. StringInList compares case-insensitively, so a single entry covers both.
//
// DZ-001 adds DayZ's two, for exactly the same reason and after exactly the same
// symptom. Measured across the owner's install (124 archives carrying a product
// property): "dayz" on 99, "dayz bliss" on 24, "undefined" on 1. None declares an
// encryption or a pboVersion, so the product name was the only thing refusing
// them -- and refusing them is silent, so the world loaded and then reported
// every one of its models as "file not found".
//
// "undefined" is deliberately not accepted: it names no product, so honouring it
// would mean mounting anything at all that forgot to fill the field in.
static const char* ProductList[] = {"OFP: Cold War Crisis", "OFP: Resistance", "VBS",
                                    "Arma 3",               "ArmA 2 OA",       "dayz",
                                    "dayz bliss",           nullptr};
static bool StringInList(const char* str, const char** list);

namespace Poseidon
{
const char** SupportedAddonProducts()
{
    return ProductList;
}

bool IsAddonMetadataAccepted(const char* product, const char* encryption, const char* formatVersion,
                             bool encryptionRequired, const char** productList)
{
    if (encryptionRequired && (!encryption || *encryption == 0))
    {
        return false;
    }

    if (formatVersion && *formatVersion != 0)
    {
        return false;
    }

    if (product && *product != 0 && !StringInList(product, productList))
    {
        return false;
    }

    return true;
}
} // namespace Poseidon

static bool StringInList(const char* str, const char** list)
{
    while (*list)
    {
        if (!strcmpi(*list, str))
        {
            return true;
        }
        list++;
    }
    return false;
}

static bool CheckProductCallback(QFBank* bank, BankContextBase* context)
{
    CheckAddonContext* cpc = static_cast<CheckAddonContext*>(context);
    RString product = bank->GetProperty("product");
    RString encryption = bank->GetProperty("encryption");
    RString formatVersion = bank->GetProperty("pboVersion");

    return Poseidon::IsAddonMetadataAccepted(product, encryption, formatVersion, cpc->encryptionRequired,
                                             cpc->productList);
}

extern bool GUseFileBanks;
extern void ClearShapes();
extern void DestroyMsgFormats();
extern RString CurrentCampaign;
extern RString CurrentBattle;
extern RString CurrentMission;
#include <Poseidon/Core/Version.hpp>
#include <Poseidon/World/Entities/Weapons/RecoilTuning.hpp>

namespace Poseidon
{
RString GetUserParams();
}
using Poseidon::Foundation::Time;
using Poseidon::Foundation::UITime;

// Non-static so main.cpp can call it.
RString& GetModPathInternal()
{
    static RString ModPath;
    return ModPath;
}

bool EnumModDirectories(ModDirectoryCallback callback, void* context)
{
    RString& ModPath = GetModPathInternal();
    if (ModPath.GetLength() > 0)
    {
        Temp<char> buffer((const char*)ModPath, ModPath.GetLength() + 1);

        char* ptr;
        while (ptr = strrchr(buffer, ';'))
        {
            *ptr = 0;
            if (callback(ptr + 1, context))
            {
                return true;
            }
        }
        if (callback((const char*)buffer, context))
        {
            return true;
        }
    }
    return callback("", context);
}

static bool ParseAddonConfigCallback(QFBank* bank, BankContextBase* context)
{
    const bool own = AddonSystem::IsOwnFeaturePack(bank->GetOpenName());
    LOG_INFO(Config, "Addon archive {} (prefix {}){}", (const char*)bank->GetOpenName(), (const char*)bank->GetPrefix(),
             own ? ": the project's own feature pack" : "");
    return AddonSystem::ParseAddonConfig(bank->GetPrefix(), own);
}

static void LoadBanks(const char* path, const char* fullPath, bool emptyPrefix, bool parseConfig = false)
{
    FindArrayRStringCI bankNames;
    FindBank find;
    if (find.First(fullPath))
    {
        do
        {
            char prefix[256];
            snprintf(prefix, sizeof(prefix), "%s", (const char*)find.GetName());
            strlwr(prefix);
            char* ext = strrchr(prefix, '.');
            PoseidonAssert(ext);
            *ext = 0;
            bankNames.AddUnique(prefix);
        } while (find.Next());
        find.Close();
    }
    RString bankPrefix = RString(path) + RString("\\");
    const char* langSuffix = GetLanguagePboSuffix(GLanguage);
    for (int i = 0; i < bankNames.Size(); i++)
    {
        const RString& bName = bankNames[i];
        // Skip base PBO when language-specific variant exists (e.g., skip "1985" when "1985.cz" exists)
        if (langSuffix)
        {
            RString langVariant = bName + RString(".") + RString(langSuffix);
            if (bankNames.Find(langVariant) >= 0)
                continue;
        }
        RString prefix;
        if (emptyPrefix)
        {
            prefix = bName;
        }
        else
        {
            prefix = bankPrefix + bName;
        }
        // Runtime bank prefix remapping for language-specific PBOs
        if (stricmp(GLanguage, "Czech") == 0 && stricmp(prefix, "fonts.cz") == 0)
            prefix = "fonts";
        else if (stricmp(GLanguage, "Russian") == 0 && stricmp(prefix, "fonts.russian") == 0)
            prefix = "fonts";
        else if (stricmp(GLanguage, "Polish") == 0 && stricmp(prefix, "fonts.polish") == 0)
            prefix = "fonts";
        // Strip language PBO suffix to remap to base prefix (e.g., "campaigns\1985.cz" → "campaigns\1985")
        if (langSuffix)
        {
            char dotSuffix[16];
            snprintf(dotSuffix, sizeof(dotSuffix), ".%s", langSuffix);
            int sLen = (int)strlen(dotSuffix);
            int pLen = (int)strlen(prefix);
            if (pLen > sLen && stricmp((const char*)prefix + pLen - sLen, dotSuffix) == 0)
            {
                char buf[256];
                memcpy(buf, (const char*)prefix, pLen - sLen);
                buf[pLen - sLen] = 0;
                prefix = buf;
            }
        }
        RString prefixPath = prefix + RString("\\");
        if (QIFStreamB::AutoBank(prefixPath))
        {
            continue;
        }

        Ref<CheckAddonContext> cpc = new CheckAddonContext;
        cpc->productList = ProductList;
        cpc->encryptionRequired = parseConfig && AppConfig::Instance().RequireEncryptedAddons();
        OpenCallback addonCallback = (OpenCallback) nullptr;
        if (parseConfig)
        {
            addonCallback = ParseAddonConfigCallback;
        }

        RString bankPath = RString(fullPath) + RString("\\");
        const auto tBank = std::chrono::steady_clock::now();
        GFileBanks.Load(bankPath, bankPrefix, bName, emptyPrefix, CheckProductCallback, addonCallback, cpc);
        const double bankMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tBank).count();
        if (bankMs > 20.0)
            LOG_INFO(Core, "Bank mount: {}{} {:.0f} ms", (const char*)bankPath, (const char*)bName, bankMs);
    }
}

static bool LoadBanksCallback(RStringB dir, void* context)
{
    LoadBanksContext* ctx = reinterpret_cast<LoadBanksContext*>(context);

    if (dir.GetLength() == 0)
    {
        dir = ctx->path;
    }
    else
    {
        dir = dir + RString("\\") + ctx->path;
    }

    LoadBanks(ctx->path, dir, ctx->emptyPrefix, ctx->parseConfig);
    return false;
}

static void LoadBanksEx(const char* path, bool emptyPrefix, bool parseConfig = false)
{
    LoadBanksContext ctx;
    ctx.path = path;
    ctx.emptyPrefix = emptyPrefix;
    ctx.parseConfig = parseConfig;
    EnumModDirectories(LoadBanksCallback, &ctx);
}

static void LoadAddonArchiveRoots()
{
    const RString& archivePaths = AppConfig::Instance().GetAddonArchivePaths();
    if (archivePaths.GetLength() == 0) return;

    Temp<char> buffer((const char*)archivePaths, archivePaths.GetLength() + 1);
    char* entry = buffer;
    while (char* separator = strrchr(entry, ';'))
    {
        *separator = 0;
        LoadBanks("addons", separator + 1, true, true);
    }
    LoadBanks("addons", entry, true, true);
}

namespace Poseidon::GroveCache
{
// GROVE-INGAME-GEN: a pack generated after the banks were mounted (the first start's Grove trees), or its staged
// fallback when generation failed, goes in now. Appended only: GFileBanks keeps its existing banks in place (a bank
// deleted from the middle would move the ones after it under the file server).
void MountPack(const std::string& modDir)
{
    const std::filesystem::path addons = std::filesystem::path(modDir) / "AddOns";
    LoadBanks("addons", addons.string().c_str(), true, true);
    LOG_INFO(Core, "Grove: mounted {}", addons.string().c_str());
}
} // namespace Poseidon::GroveCache

void Globals::Init()
{
    // PIM-RECOIL: the live recoil knobs from recoil_settings.cfg in the user folder. No file
    // leaves the built-in defaults (PhysicalInventory 17's values).
    Poseidon::LoadRecoilTuning();
    if (GUseFileBanks)
    {
        // Rebuild addon state from scratch for the current mod set: a re-mount keeps the
        // engine alive, so the previous mount's addon registry would otherwise persist.
        AddonSystem::ClearRegistry();
        GFileBanks.Clear();
        const auto tMount0 = std::chrono::steady_clock::now();
        if (GFileBankPrefix.GetLength() > 0)
        {
            LoadBanksEx(RString("dta\\") + GFileBankPrefix, true);
            LoadBanksEx(RString("addons\\") + GFileBankPrefix, true, true);
        }
        LoadAddonArchiveRoots();
        LoadBanksEx("dta", true);
        LoadBanksEx("addons", true, true);
        // The shareable build keeps what the retail game lacks in assets\ (Install.ps1 -Package): its
        // add-ons (cwr_logo.pbo) mount after the game's own, and a bank the game already has is skipped.
        LoadBanks("addons", "assets\\addons", true, true);
        LoadBanksEx("Campaigns", false);
        const auto tMount1 = std::chrono::steady_clock::now();
        // Local map previews mount only assets: foreign gameplay/config classes cannot replace CWA units.
        const std::string mapRoots = AppConfig::Instance().GetMapArchivePaths().Data();
        size_t mapStart = 0;
        while (mapStart < mapRoots.size())
        {
            const size_t mapEnd = mapRoots.find(';', mapStart);
            const std::filesystem::path root(mapRoots.substr(mapStart, mapEnd - mapStart));
            std::error_code ec;
            for (std::filesystem::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
            {
                if (it->is_regular_file(ec) && strcmpi(it->path().extension().string().c_str(), ".pbo") == 0)
                    GFileBanks.Load((root.string() + "\\").c_str(), "", it->path().stem().string().c_str(), true);
            }
            if (mapEnd == std::string::npos) break;
            mapStart = mapEnd + 1;
        }
        // --arma1: an installed Arma 1 folder, mounted data-only like the map roots above.
        Poseidon::Arma1Compat::MountArchives();
        const auto tMount2 = std::chrono::steady_clock::now();
        AddonSystem::ParseAllAddonConfigs();
        AddonSystem::ClearAddonConfigs();
        AddonSystem::MarkAllAddonsLockable();
        const auto tMount3 = std::chrono::steady_clock::now();
        const auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
        LOG_INFO(Core, "Bank mount: game banks {:.0f} ms, map roots + Arma 1 {:.0f} ms, addon configs {:.0f} ms",
                 ms(tMount0, tMount1), ms(tMount1, tMount2), ms(tMount2, tMount3));
    }

    remove("clipboard.txt");

    int fileMemory = ENGINE_CONFIG.fileHeapSize * (1024 * 1024);
    if (fileMemory < 1024 * 1024)
    {
        fileMemory = 1024 * 1024;
    }

    GFileServer = new FileServerST(fileMemory);
    GFileServer->Start();

    // Resolve and apply the coarse process-wide heap limits. Precedence: --maxmem CLI
    // (hard = N MB, soft = 75% of it) overrides everything; else per config field:
    // -1 = auto (a fixed-cap backstop clamped by physical RAM; inert on a normal
    // machine), 0 = unlimited, >0 = explicit MB. Idempotent: re-applied on each
    // in-place remount alongside the file cache.
    {
        const size_t mb = 1024u * 1024u;
        const size_t physBytes = Foundation::QueryPhysicalMemoryBytes();
        const int maxMemMB = AppConfig::Instance().GetMaxMemMB();
        size_t soft = 0;
        size_t hard = 0;
        const char* source = "auto";
        if (maxMemMB > 0)
        {
            hard = static_cast<size_t>(maxMemMB) * mb;
            soft = hard / 4 * 3; // soft watermark at 75% of the hard cap
            source = "--maxmem";
        }
        else
        {
            const Foundation::MemoryLimits autoLimits = Foundation::DeriveDefaultMemoryLimits(physBytes);
            auto resolve = [mb](int cfgMB, size_t autoBytes) -> size_t
            { return cfgMB < 0 ? autoBytes : static_cast<size_t>(cfgMB) * mb; };
            soft = resolve(ENGINE_CONFIG.memorySoftLimitMB, autoLimits.soft);
            hard = resolve(ENGINE_CONFIG.memoryHardLimitMB, autoLimits.hard);
            if (ENGINE_CONFIG.memorySoftLimitMB >= 0 || ENGINE_CONFIG.memoryHardLimitMB >= 0)
                source = "config";
        }
        Foundation::SetProcessMemoryLimits(soft, hard);
        if (hard == 0)
            LOG_INFO(Memory, "Process memory: {} MB physical, no limit ({})", physBytes / mb, source);
        else
            LOG_INFO(Memory, "Process memory: {} MB physical, soft={} MB hard={} MB ({})", physBytes / mb, soft / mb,
                     hard / mb, source);
    }

    drawTreshold = 2.0 * 2.0;
    shadowTreshold = reflectTreshold = 4 * 4;

    time = Time(0);
    uiTime = UITime(0);

    newGame = false;
    exit = false;
    demo = false;

    strcpy(header.filename, "Game001");
    RString worldInit = Pars >> "CfgWorlds" >> "initWorld";
    strcpy(header.worldname, worldInit);

    if (Glob.header.playerName.GetLength() == 0)
    {
        // Prefer an existing usable profile (the last-used one when it still
        // exists, otherwise a deterministic existing profile) over creating a
        // fresh OS-login/default profile; only create and remember a default
        // when no profile exists yet.
        ProfileService selector({std::string(Foundation::GamePaths::Instance().UserDir()),
                                 [] { return LoadActiveProfile(); }, [](const std::string& name)
                                 { SaveActiveProfile(name); }, [] { return Foundation::getCurrentUserName(); }});
        header.playerName = selector.ResolveStartupProfile().c_str();
    }

    header.playerFace = "Default";
    header.playerGlasses = "None";
    header.playerSpeaker = (Pars >> "CfgVoice" >> "voices")[0];
    header.playerPitch = 1.0;
    RString filename = Poseidon::GetUserParams();
    ParamFile cfg;
    cfg.Parse(filename);
    const ParamEntry* identity = cfg.FindEntry("Identity");
    if (identity)
    {
        header.playerFace = (*identity) >> "face";
        if (identity->FindEntry("glasses"))
        {
            header.playerGlasses = (*identity) >> "glasses";
        }
        header.playerSpeaker = (*identity) >> "speaker";
        header.playerPitch = (*identity) >> "pitch";
    }

    header.playerSide = TWest;
    USER_CONFIG.easyMode = true;
#if _ENABLE_CHEATS
    config.super = false;
#endif

    LoadGameSettings();

    InputSubsystem::Instance().LoadKeys();
    UserConfig_LoadDifficulties(USER_CONFIG);

    ParamFile userCfg;
    userCfg.Parse(Poseidon::GetUserParams());
}

void Globals::Clear()
{
    QIFStreamB::ClearBanks();
    GFileServer.Free();
    ClearShapes();
    Pars.Clear();
    ExtParsCampaign.Clear();
    ExtParsMission.Clear();
    Res.Clear();
    DestroyMsgFormats();
}

namespace Poseidon
{
Globals Glob;
}
