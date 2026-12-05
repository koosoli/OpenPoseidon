#pragma once

#include <Poseidon/Foundation/Strings/RString.hpp>
#include <string>
#include <cstdint>
#include <vector>

// Forward declaration for CLI11
namespace CLI
{
class App;
}

namespace Poseidon::Foundation
{

/// Centralized application configuration parsed from command-line arguments.
///
/// Usage: AppConfig::Instance().IsWindowMode()
///
/// All getters are const and thread-safe after ParseCommandLine() completes.
class AppConfig
{
  public:
    static AppConfig& Instance();

    /// Call early in main(), before any subsystem initializes.
    void ParseCommandLine(int argc, char** argv);

    bool HasParseFatalError() const { return _parseFatalExitCode != 0; }
    int GetParseFatalExitCode() const { return _parseFatalExitCode; }
    const std::string& GetParseFatalError() const { return _parseFatalError; }

    static std::string DescribeLaunchError(const std::string& cliError, int argc, const char* const* argv);
    // Args tolerated by allow_extras() but matched to no option; reported so a typo'd
    // launch flag isn't silently dropped.
    const std::vector<std::string>& GetUnrecognizedArgs() const { return _unrecognizedArgs; }

    /// Apply parsed config values to process-wide globals.
    void ApplyToLegacyGlobals();

    // Display & Graphics

    bool IsWindowMode() const { return _windowMode; }

    /// Check if --window / --fullscreen was explicitly provided on the CLI
    bool IsWindowFlagExplicit() const { return _windowFlagExplicit; }

    /// Get display mode string: "windowed", "borderless", "exclusive"
    const std::string& GetDisplayMode() const { return _displayMode; }

    /// Check if display mode was explicitly set on command line
    bool IsDisplayModeExplicit() const { return _displayModeExplicit; }

    int GetWindowWidth() const { return _windowWidth; }

    int GetWindowHeight() const { return _windowHeight; }

    /// Check if width was explicitly set on command line
    bool IsWidthExplicit() const { return _widthExplicit; }

    /// Check if height was explicitly set on command line
    bool IsHeightExplicit() const { return _heightExplicit; }

    bool NoSplash() const { return _noSplash; }

    /// How long the main loop may wait for the startup animation AFTER the world is
    /// loaded. Zero -- the default -- means it does not wait at all: the logo plays for
    /// the duration of the load and stops being a reason to hold the mission back.
    /// Measured before this existed, the wait was 5.3 s of an 8.4 s load on a heavy
    /// world and ~6.3 s of 7.8 s on a stock one.
    float SplashWaitSeconds() const { return _splashWaitSeconds; }

    /// Check if the ASCII-art dedicated-server startup banner should be skipped
    bool NoBanner() const { return _noBanner; }

    const std::string& GetRenderBackend() const { return _renderBackend; }

    /// Enable Pentium III optimizations (flush-to-zero mode)
    bool EnablePIII() const { return _enablePIII; }

    /// Enable hardware transform & lighting (T&L, default on unless --sw-tl)
    bool EnableHWTL() const { return !_disableHWTL; }

    bool DualMonitorMode() const { return _dualMonitor; }

    bool NoTextures() const { return _noTextures; }

    /// Whether mouse grab (cursor confinement + hiding) is disabled
    bool NoMouseGrab() const { return _noMouseGrab; }

    bool NoFreeType() const { return _noFreeType; }

    // Multiplayer

    bool IsHostServer() const { return _createServer; }

    /// Server configuration file path
    const RString& GetServerConfig() const { return _serverConfig; }

    /// PID file path (for dedicated server process management)
    const RString& GetPidFile() const { return _pidFile; }

    /// IP address to connect to
    const RString& GetConnectIP() const { return _connectIP; }

    /// Network port (0 = use default)
    int GetNetworkPort() const { return _networkPort; }

    /// Remote connect port (0 = use GetNetworkPort)
    int GetConnectPort() const { return _connectPort; }

    /// Public address advertised to the master server (empty = detected local address)
    const RString& GetAdvertiseAddress() const { return _advertiseAddress; }

    /// Process memory cap override in MB (0 = not set, use config / auto-derived)
    int GetMaxMemMB() const { return _maxMemMB; }

    /// TaskPool thread cap override (-1 = auto/capped, 0 = uncapped, >0 = explicit)
    int GetMaxThreads() const { return _maxThreads; }

    /// Master server / directory host override
    const RString& GetMasterServer() const { return _masterServer; }

    /// True when master-server publishing/listing is disabled for a LAN/private server.
    bool IsPrivateServer() const { return _privateServer; }

    /// True when this dedicated server should publish itself to the master server.
    bool IsPublicServer() const { return _publicServer; }

    /// Server password
    const RString& GetPassword() const { return _password; }

    /// Player name
    const RString& GetPlayerName() const { return _playerName; }

    /// Ranking log file path
    const RString& GetRankingLog() const { return _rankingLog; }

    /// Auto-start server when N human players are ready (--mp-auto-start N, 0=disabled)
    int GetMPAutoStart() const { return _mpAutoStart; }

    /// Force JIP on all missions regardless of mission config (--force-jip)
    bool GetForceJIP() const { return _forceJIP; }

    /// Auto-assign client to side:slot (--mp-assign WEST:1), empty=disabled
    const std::string& GetMPAssign() const { return _mpAssign; }

    /// Print the exact MP compatibility tuple and exit before opening a window.
    bool PrintMPVersion() const { return _printMPVersion; }

    // Audio

    bool NoSound() const { return _noSound; }

    const std::string& GetAudioBackend() const { return _audioBackend; }

    // Configuration files

    /// Mod directory paths (semicolon-separated)
    const RString& GetModPaths() const { return _modPaths; }
    const std::vector<std::string>& GetDefaultContentDiagnostics() const { return _defaultContentDiagnostics; }

    /// PBO archive directories from --addon-root, mounted ahead of conventional mods.
    const RString& GetAddonArchivePaths() const { return _addonArchivePaths; }
    const RString& GetMapArchivePaths() const { return _mapArchivePaths; }
    const std::string& GetLocalMapWorldId() const { return _localMapWorldId; }
    void SetLocalMapMount(const std::string& roots, const std::string& worldId)
    {
        _mapArchivePaths = roots.c_str();
        _localMapWorldId = worldId;
    }
    /// --arma1 / --arma2 / --arma3: the installed Arma 1 (ArmA Gold), Arma 2 or Arma 3 folder
    /// whose archives are mounted read-only. The newest generation given wins (one at a time).
    const std::string& GetArma1Root() const
    {
        return !_arma3Root.empty() ? _arma3Root : !_arma2Root.empty() ? _arma2Root : _arma1Root;
    }
    /// 3 for --arma3, 2 for --arma2, 1 for --arma1, 0 for none.
    int GetArmaGeneration() const
    {
        return !_arma3Root.empty() ? 3 : !_arma2Root.empty() ? 2 : !_arma1Root.empty() ? 1 : 0;
    }
    /// MENU-SWITCH-PATHS: each game's own folder as given, independent of the others (several of
    /// --arma1/--arma2/--arma3 may be given together). GetArma1Root()/GetArmaGeneration() above keep
    /// their "newest generation wins" meaning; nothing reads these yet.
    const std::string& GetArma1OnlyRoot() const { return _arma1Root; }
    const std::string& GetArma2OnlyRoot() const { return _arma2Root; }
    const std::string& GetArma3OnlyRoot() const { return _arma3Root; }
    /// Root for generation 1, 2 or 3 (ArmaGame value); empty for anything else.
    const std::string& GetArmaRootForGeneration(int generation) const
    {
        static const std::string kNone;
        return generation == 1 ? _arma1Root : generation == 2 ? _arma2Root : generation == 3 ? _arma3Root : kNone;
    }
    /// How many of --arma1/--arma2/--arma3 were given (0..3).
    int GetArmaRootCount() const
    {
        return int(!_arma1Root.empty()) + int(!_arma2Root.empty()) + int(!_arma3Root.empty());
    }
    /// --arma2oa: the Arma 2: Operation Arrowhead folder (Expansion, BAF, PMC, ACR), optional.
    const std::string& GetArma2OaRoot() const { return _arma2OaRoot; }
    /// --arma1-mission / --arma2-mission / --arma3-mission: mission folder inside the mounted
    /// mission archives.
    const std::string& GetArma1Mission() const
    {
        return !_arma3Mission.empty() ? _arma3Mission : !_arma2Mission.empty() ? _arma2Mission : _arma1Mission;
    }
    /// --arma{1,2,3}-test-seconds: start without briefing, play N seconds, exit.
    float GetArma1TestSeconds() const
    {
        return _arma3TestSeconds > 0.0f   ? _arma3TestSeconds
               : _arma2TestSeconds > 0.0f ? _arma2TestSeconds
                                          : _arma1TestSeconds;
    }
    /// --arma-original-ui: draw the mounted Arma game's own HUD and menus (its ui.pbo
    /// patched over CWA's resource) instead of CWA's. Off by default.
    bool GetArmaOriginalUi() const { return _armaOriginalUi; }
    /// --arma{1,2,3}-campaign: start a campaign from its mounted archive.
    const std::string& GetArma1Campaign() const
    {
        return !_arma3Campaign.empty() ? _arma3Campaign : !_arma2Campaign.empty() ? _arma2Campaign : _arma1Campaign;
    }
    uint32_t GetWaitForParent() const { return _waitForParent; }
    const std::string& GetReforgerWorld() const { return _reforgerWorld; }

    /// Resolved absolute --mods-dir, or "" when not given. The mods root the MODS
    /// screen scans for local @<mod> folders (else GamePaths::ModsDir()).
    const RString& GetModsDir() const { return _modsDir; }

    /// Resolved absolute --workshop-dir, or "" when not given. The root the MODS
    /// screen scans/installs downloaded mods into (else GamePaths::WorkshopDir()).
    const RString& GetWorkshopDir() const { return _workshopDir; }

    /// Language override (from --lang CLI parameter)
    const std::string& GetLanguage() const { return _language; }

    /// Require addon banks to declare encryption metadata
    bool RequireEncryptedAddons() const { return _requireEncryptedAddons; }

    /// Use legacy game-folder paths for profiles, config, and editor missions.
    bool OldPaths() const { return _oldPaths; }

    // Initialization flags

    bool NoMap() const { return _noMap; }

    bool CheckInitAndExit() const { return _checkInit; }

    /// Boot, perform one in-process re-mount, then exit (re-mount smoke test)
    bool IsRemountSelfTest() const { return _remountSelfTest; }

    /// Boot, re-mount bare -> with --mod -> bare, asserting load/unload, then exit
    bool IsModCycleSelfTest() const { return _modCycleSelfTest; }

    /// Boot, re-mount several times, asserting loaded-content metrics stay at a clean baseline
    bool IsReloadCleanSelfTest() const { return _reloadCleanSelfTest; }

    /// Boot, run the intro, re-mount, then pump World::Simulate frames on the re-mounted world
    bool IsRemountSimSelfTest() const { return _remountSimSelfTest; }

    /// Boot, force a failed re-mount, then pump frames — a bad re-mount must roll back, not crash
    bool IsRemountFailSelfTest() const { return _remountFailSelfTest; }

    /// Boot, raise a simulated critical error (ErrorMessage), and assert the process survives
    /// under --no-strict instead of exit(1) — proves the player build stays alive
    bool IsErrorResilienceSelfTest() const { return _errorResilienceSelfTest; }

    /// Audit editor-visible CfgVehicles model references during boot.
    bool AuditCfgVehiclesModels() const { return _auditCfgVehiclesModels; }

    /// Keep focus when window loses focus
    bool KeepFocus() const { return _keepFocus; }

    /// Strict mode: any ERROR-level log (incl. SQF/SQS script errors) is fatal —
    /// the app requests a clean shutdown with a non-zero exit code. Default on in
    /// Debug only; off in RelWithDebInfo and shipping (the build players run).
    /// Automated tests pass --strict explicitly. --no-strict / --strict overrides.
    bool Strict() const { return _strict; }

    bool NoLandscape() const { return _noLandscape; }

    /// Frame validation stats — log per-frame pass/draw counts every
    /// N frames.  Default off so steady-state gameplay logs nothing.
    /// The frame validator (SceneExtractor → BuildFrame →
    /// ValidateFrame) runs regardless; this flag only controls the
    /// summary log line.
    bool RenderFrameLog() const { return _renderFrameLog; }

    // Debug & Testing

    bool BenchmarkMode() const { return _benchmark; }

    /// Dev mode (--dev) — gates the Ctrl+` developer panel (Cheats /
    /// Game / Console / Profile / Memory / Font tabs).  In ship builds
    /// the panel never opens when the flag isn't set.
    bool DevMode() const { return _devMode; }

    /// Stall-detector deadline (--watchdog-limit), in seconds; 0 means do not arm one.
    ///
    /// The default is 30 seconds, and the number is chosen by what the watched scopes
    /// legitimately cost rather than by what would catch a hang soonest. The longest of
    /// them is the world file load, which on this content is seconds even warm and can be
    /// tens of seconds cold off spinning media; a limit tight enough to be "responsive"
    /// would fire on every mission start. A watchdog that cries wolf during loading gets
    /// switched off, and then it guards nothing — so the deadline is set past the slowest
    /// honest case, and what it detects is the class of failure it was built for: a scope
    /// that is never going to finish at all.
    float WatchDogLimitSeconds() const { return _watchDogLimitSeconds; }

    /// Confirm-revert modal timeout (seconds).  0 = use the engine default
    /// (15s).  Tests set this to a small value via --confirm-revert-timeout
    /// to exercise the auto-revert path without paying the full 15-second
    /// real-time wait.
    float ConfirmRevertTimeoutSeconds() const { return _confirmRevertTimeoutSeconds; }

    /// Generic app auto-exit timeout in seconds. 0 = disabled.
    float AppTimeoutSeconds() const { return _appTimeoutSeconds; }

    /// Test mission path (--test-mission)
    const std::string& GetTestMissionPath() const { return _testMissionPath; }
    bool TestEditor() const { return _testEditor; }
    const std::vector<std::string>& GetTestModelPaths() const { return _testModelPaths; }
    // Overrides the .wrp the landscape loads, whatever world the mission asked
    // for. The only way to point the engine at an Arma 3 world today: those live
    // in CfgWorlds entries this build has no configs for.
    const std::string& GetTestWorldPath() const { return _testWorldPath; }
    // 0 = no cap. Triage lever for DayZ-scale worlds (2.97M placements).
    int GetTestWorldMaxObjects() const { return _testWorldMaxObjects; }
    // Where to stand once the substituted world is up. A mission written for one
    // world puts the player at coordinates that mean nothing in another -- the
    // OFP training start lands in open sea on Stratis.
    const std::vector<float>& GetTestWorldPos() const { return _testWorldPos; }
    // Deterministic horizontal camera turn for a substituted-world capture.
    // Positive values rotate right; negative values rotate left.
    float GetTestWorldYaw() const { return _testWorldYaw; }
    // Exact camera target for a substituted-world capture. Coordinates are X Z Y,
    // matching the developer camera readout and --test-world-pos ordering.
    const std::vector<float>& GetTestWorldLookAt() const { return _testWorldLookAt; }
    // Exact elevated developer-camera pose for a substituted-world capture:
    // X Z Y azimuth elevation, in the same order the free-fly readout reports.
    const std::vector<float>& GetTestWorldFreeFly() const { return _testWorldFreeFly; }
    bool GetTestWorldLandStart() const { return _testWorldLandStart; }
    // Optional deterministic time of day for substituted-world captures.
    // Negative means retain the mission's configured date and time.
    float GetTestWorldHour() const { return _testWorldHour; }
    float GetTestModelDistance() const { return _testModelDistance; }
    float GetTestModelScale() const { return _testModelScale; }

    /// True when --check and --test-mission are combined to run a bounded mission smoke boot.
    bool IsMissionSmokeCheck() const { return _checkInit && (!_testMissionPath.empty() || !GetArma1Mission().empty()); }

    /// True when --check and --simulate are combined to run a bounded MP smoke boot.
    bool IsSimulateSmokeCheck() const { return _checkInit && _simulateMode; }

    /// Test type: "autotest" (mission self-terminates) or "screenshot" (capture first frame and exit)
    const std::string& GetTestType() const { return _testType; }
    bool IsScreenshotTest() const { return _testType == "screenshot"; }

    /// Stats interval in seconds (--stats N), 0 = disabled
    int GetStatsInterval() const { return _statsInterval; }

    /// Time scale for simulate mode (--time-scale N), 1 = realtime
    int GetTimeScale() const { return _timeScale; }

    /// Simulate mode (--simulate): headless mission execution without players
    bool IsSimulateMode() const { return _simulateMode; }

    /// Simulation duration in seconds (--duration N, 0 = run until triEndGame or Ctrl+C)
    int GetSimulateDuration() const { return _simulateDuration; }

    bool LogFileOps() const { return _logFileOps; }

    bool NetLog() const { return _netLog; }

    /// Write MP after-action report to timestamped file in UserDir
    bool WriteMPReport() const { return _writeMPReport; }

    bool AutoTest() const { return _autoTest; }

    /// Auto-keys specification for scripted input injection (--auto-keys "frame:scancode,...")
    const std::string& GetAutoKeys() const { return _autoKeys; }

    /// Auto-screenshot specification (--auto-screenshot "frame:path")
    const std::string& GetAutoScreenshot() const { return _autoScreenshot; }

    /// RenderDoc trigger specification (--rdc-trigger "frame|<sec>s")
    /// — fires api->TriggerCapture() on the matching frame, captures
    /// next swap.  No-op if game wasn't launched from RenderDoc.
    const std::string& GetRdcTrigger() const { return _rdcTrigger; }

    /// Number of gameplay frames to wait before capturing screenshot (--screenshot-delay N, default 10)
    int GetScreenshotDelay() const { return _screenshotDelay; }

    /// UI test scenario name (--ui-test "exit")
    const std::string& GetUITest() const { return _uiTest; }

    /// TCP harness server port (--harness <port>): -1 = disabled, 0 = auto-assign, >0 = explicit
    int GetHarnessPort() const { return _harnessPort; }
    // Separate opt-in startup source admission probe; no fine-frontier consumer yet.
    const std::string& GetGeometryOriginalPath() const { return _geometryOriginalPath; }
    const std::string& GetGeometryOriginalSha256() const { return _geometryOriginalSha256; }
    const std::string& GetGeometryOriginalKey() const { return _geometryOriginalKey; }
    uint64_t GetGeometryOriginalBytes() const { return _geometryOriginalBytes; }
    const std::vector<std::string>& GetGeometrySurfaceManifest() const {return _geometrySurfaceManifest;}
    const std::vector<std::string>& GetGeometrySurfaceCertificate() const {return _geometrySurfaceCertificate;}

    // DIAG-001 (Dev/Diag/OpDiag.hpp). Registered only when POSEIDON_DIAG and not a release build.
    /// --diag <dir>: write events.jsonl + summary.json there; empty = diagnostics off
    const std::string& GetDiagDir() const { return _diagDir; }
    /// --diag-cats a,b,c: event types to write (empty / "all" = all but the noisy opt-in ones)
    const std::string& GetDiagCats() const { return _diagCats; }
    bool DiagDraw() const { return _diagDraw; }
    bool DiagKeepGoing() const { return _diagKeepGoing; }
    float DiagSlowMs() const { return _diagSlowMs; }
    /// --diag-seed N: GRandGen seed applied once the test mission has booted (-1 = engine default)
    int DiagSeed() const { return _diagSeed; }
    /// --diag-fixed-dt S: pin the frame delta (sets POSEIDON_LOCKSTEP_HZ = 1/S unless already set)
    float DiagFixedDt() const { return _diagFixedDt; }
    float DiagStuckSec() const { return _diagStuckSec; }

    // Logging

    /// Get log level (trace, debug, info, warn, error, critical, off)
    const std::string& GetLogLevel() const { return _logLevel; }
    const std::string& GetLogCategories() const { return _logCategories; }
    const std::string& GetLogFormat() const { return _logFormat; }
    const std::string& GetAppTag() const { return _appTag; }
    bool GetLegacyLogs() const { return _legacyLogs; }

    /// Log file path (--log-file), empty = no file logging
    const std::string& GetLogFile() const { return _logFile; }

    /// True when --no-log-file disables the automatic per-run log file.
    bool NoLogFile() const { return _noLogFile; }

    /// Chrome trace JSON output path (--perf-trace), empty = disabled.
    /// File loads in https://ui.perfetto.dev/ or chrome://tracing.
    const std::string& GetPerfTracePath() const { return _perfTracePath; }

    /// Get working directory (game data directory)
    const std::string& GetWorkingDirectory() const { return _workingDirectory; }

    // Mission file

    /// Mission file to load (positional argument)
    const std::string& GetMissionFile() const { return _missionFile; }

    // Viewer mode

    /// True when launched with --viewer (single-model preview mode).
    bool IsViewerMode() const { return _viewerMode; }

    /// P3D model path to load in viewer.
    const std::string& GetViewerModelPath() const { return _viewerModelPath; }

    /// RTM animation path to bind to the viewer model (empty = none).
    const std::string& GetViewerAnimPath() const { return _viewerAnimPath; }

    /// Viewer animation playback speed (1.0 = real-time).
    float GetViewerAnimSpeed() const { return _viewerAnimSpeed; }

    /// Viewer animation loop mode: "none", "repeat", or "ping-pong".
    const std::string& GetViewerAnimLoop() const { return _viewerAnimLoop; }

    /// True if texture loader should fall back to .png / .tga next to expected .paa.
    bool LooseTextures() const { return _looseTextures; }

    /// Viewer starts with on-screen help hidden.
    bool ViewerNoHelp() const { return _viewerNoHelp; }

    /// Screenshot output path (empty = no screenshot)
    const std::string& GetScreenshotPath() const { return _screenshotPath; }

    /// Optional JSON sidecar written with renderer timings for a capture.
    const std::string& GetCaptureMetricsPath() const { return _captureMetricsPath; }

    /// CLI view distance override (--vd N, 0 = use config file value)
    float GetViewDistanceOverride() const { return _viewDistanceOverride; }

  private:
    AppConfig();
    ~AppConfig() = default;

    AppConfig(const AppConfig&) = delete;
    AppConfig& operator=(const AppConfig&) = delete;

    // Display & Graphics
    bool _windowMode = false;
    bool _windowFlagExplicit = false;
    std::string _displayMode = "borderless";
    bool _displayModeExplicit = false;
    int _windowWidth = 800;
    int _windowHeight = 600;
    bool _widthExplicit = false;
    bool _heightExplicit = false;
    bool _noSplash = false;
    float _splashWaitSeconds = 0.0f;
    bool _noBanner = false;
    bool _noMenuScene = false;
    // WGPU is the default backend. GL33 remains fully supported and is one flag away
    // (--render gl33); it is the fallback, not the target. Nothing here silently falls
    // back -- selecting a backend that fails to start is a failure, which is the whole
    // point of CORE-NEG-001's no-silent-fallback check.
    std::string _renderBackend = "wgpu";
    bool _enablePIII = false;
    bool _enableHWTL = false;
    bool _disableHWTL = false;
    bool _showFps = false;
    bool _dualMonitor = false;
    bool _noTextures = false;
    bool _noMouseGrab = false;
    bool _noFreeType = false;

    // Multiplayer
    bool _createServer = false;
    RString _serverConfig;
    RString _pidFile;
    RString _connectIP;
    int _networkPort = 1985;
    int _connectPort = 0;
    RString _bindAddress = "0.0.0.0";
    RString _advertiseAddress;
    int _maxMemMB = 0;
    int _maxThreads = -1;
    // Stall-detector deadline in seconds (--watchdog-limit); 0 = do not arm. See the
    // accessor for why the default is 30. Fractional because the only way to exercise the
    // detector against real engine scopes is to set a deadline under one of them, and the
    // longest scope it watches is a sub-second world load on warm storage.
    float _watchDogLimitSeconds = 30.0f;
    bool _privateServer = false;
    bool _publicServer = false;
    RString _masterServer;
    RString _password;
    RString _playerName;
    RString _rankingLog;
    int _mpAutoStart = 0;
    bool _forceJIP = false;
    std::string _mpAssign;

    bool _printMPVersion = false;

    // Audio
    bool _noSound = false;
    std::string _audioBackend;

    // Configuration files (parsed in Pass 1 - early init)
    RString _modPaths;
    std::vector<std::string> _defaultContentDiagnostics;
    RString _addonArchivePaths;
    RString _mapArchivePaths;
    std::string _localMapWorldId;
    std::string _arma1Root;
    std::string _arma1Mission;
    float _arma1TestSeconds = 0.0f;
    std::string _arma1Campaign;
    std::string _arma2Root;
    std::string _arma2OaRoot;
    std::string _arma2Mission;
    float _arma2TestSeconds = 0.0f;
    std::string _arma2Campaign;
    std::string _arma3Root;
    std::string _arma3Mission;
    float _arma3TestSeconds = 0.0f;
    std::string _arma3Campaign;
    bool _armaOriginalUi = false;
    uint32_t _waitForParent = 0;
    std::string _reforgerWorld;
    RString _modsDir;     // resolved --mods-dir base ("" if unset)
    RString _workshopDir; // resolved --workshop-dir base ("" if unset)
    std::string _language;
    bool _requireEncryptedAddons = false;
    bool _oldPaths = false;

    // Initialization flags
    bool _noMap = false;
    bool _checkInit = false;
    bool _remountSelfTest = false;
    bool _modCycleSelfTest = false;
    bool _reloadCleanSelfTest = false;
    bool _remountSimSelfTest = false;
    bool _remountFailSelfTest = false;
    bool _errorResilienceSelfTest = false;
    bool _auditCfgVehiclesModels = false;
    bool _keepFocus = false;
    bool _strict = false;
    bool _noLandscape = false;
    bool _noTerrainCache = false;
    bool _renderFrameLog = false;

    // Debug & Testing
    bool _benchmark = false;
    bool _logFileOps = false;
    bool _netLog = false;
    bool _writeMPReport = false;
    bool _autoTest = false;
    bool _devMode = false;
    float _confirmRevertTimeoutSeconds = 0.f; // 0 → engine default (15s)
    float _appTimeoutSeconds = 0.f;
    std::string _testMissionPath;
    bool _testEditor = false;
    std::vector<std::string> _testModelPaths;
    std::string _testWorldPath;
    int _testWorldMaxObjects = 0;
    std::vector<float> _testWorldPos;
    float _testWorldYaw = 0.0f;
    std::vector<float> _testWorldLookAt;
    std::vector<float> _testWorldFreeFly;
    bool _testWorldLandStart = false;
    float _testWorldHour = -1.0f;
    float _testModelDistance = 10.0f;
    float _testModelScale = 1.0f;
    /// --dev-map NAME: scratch map to boot, resolved against ./dev-missions/.
    std::string _devMapName;
    std::string _testType = "autotest";
    std::string _simulateMissionPath;
    bool _simulateMode = false;
    int _simulateDuration = 0;
    int _statsInterval = 0;
    int _timeScale = 1;
    std::string _autoKeys;
    std::string _autoScreenshot;
    std::string _rdcTrigger;
    int _screenshotDelay = 10;
    std::string _uiTest;
    std::string _geometryOriginalPath, _geometryOriginalSha256, _geometryOriginalKey;
    uint64_t _geometryOriginalBytes=0;
    std::vector<std::string> _geometrySurfaceManifest,_geometrySurfaceCertificate;
    int _harnessPort = -1; // -1 = disabled, 0 = auto-assign, >0 = explicit
    // DIAG-001 diagnostics (--diag ...)
    std::string _diagDir;
    std::string _diagCats;
    bool _diagDraw = false;
    bool _diagKeepGoing = false;
    float _diagSlowMs = 0.0f;
    int _diagSeed = -1;
    float _diagFixedDt = 0.0f;
    float _diagStuckSec = 0.0f;

    // Logging
    std::string _logLevel = "info";
    std::string _logCategories = ""; // Empty = all categories
    std::string _logFormat = "text"; // Log format: text (default) or jsonl
    std::string _appTag = "";        // App identifier tag for log lines (--app-tag)
    bool _legacyLogs = false;        // Show legacy bridge logs (--legacy-logs)
    std::string _logFile = "";       // Log file path (--log-file), empty = no file
    bool _noLogFile = false;         // Disable the automatic per-run log file (--no-log-file)
    std::string _perfTracePath = ""; // Chrome trace JSON path (--perf-trace), empty = disabled
    // Mission file
    std::string _missionFile;

    // Viewer mode
    bool _viewerMode = false;
    std::string _viewerModelPath;
    std::string _viewerAnimPath;
    float _viewerAnimSpeed = 1.0f;
    std::string _viewerAnimLoop = "ping-pong";
    bool _looseTextures = false;
    bool _viewerNoHelp = false;

    // Screenshot output (shared between --viewer and --test-mission screenshot)
    std::string _screenshotPath;
    std::string _captureMetricsPath;

    // Working directory
    std::string _workingDirectory; // Game data directory (empty = current directory)

    // View distance override
    float _viewDistanceOverride = 0;

    // Flag to ensure ParseCommandLine is only called once
    bool _parsed = false;
    int _parseFatalExitCode = 0;
    std::string _parseFatalError;
    std::vector<std::string> _unrecognizedArgs;
};

} // namespace Poseidon::Foundation

using AppConfig = Poseidon::Foundation::AppConfig;
