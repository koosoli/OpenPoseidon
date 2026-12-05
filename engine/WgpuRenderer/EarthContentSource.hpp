#pragma once
#include <filesystem>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace Poseidon
{
// Optional content provider. Either a pre-tiled HTTPS source (POSEIDON_EARTH_CONTENT_URL with {kind}{lat}{lon}),
// or -- only when the player opts in (POSEIDON_EARTH_CONTENT_OVERPASS, the Whole World menu's OpenStreetMap
// toggle) -- an Overpass API endpoint queried one 0.02-degree cell at a time. Overpass replies are the same
// JSON the prepare scripts cache, so both streams read them unchanged. Every cell is cached; transfers are
// serialized; a failed cell is not retried for a minute (Overpass fair use).
// Third, keyless: OpenFreeMap's vector tiles (EarthVectorTiles, POSEIDON_EARTH_CONTENT_VECTOR=1) for the
// feature cells (roads, waterways, lakes, forests, land use); buildings stay with Overture. Order for a
// feature cell: a prepared cell on disk, a generated one, the vector tiles, Overpass (only if opted in).
// Both presentation workers share a serialized, cancellable transfer budget.
class EarthContentSource
{
  public:
    static constexpr size_t MaxBytes = 4 * 1024 * 1024;
    explicit EarthContentSource(std::string urlTemplate = {}, bool loopbackTest = false, int vector = -1);
    // vector: -1 from POSEIDON_EARTH_CONTENT_VECTOR, 0 off, 1 on (tests)
    bool Enabled() const { return !_url.empty() || !_overpass.empty() || !_mainRoads.empty() || _vector; }
    bool Overpass() const { return !_overpass.empty(); }
    bool MainRoads() const { return !_mainRoads.empty(); }
    // overpass-main (POSEIDON_EARTH_CONTENT_OVERPASS_MAIN, after SmartImposter's roads.rs, MIT): only the main roads
    // (motorway to tertiary and their links), one Overpass request per zoom-10 map tile (~40 km), the tile kept whole
    // on disk and cut into the 0.02-degree feature cells the streams read. No buildings come from it.
    // MainRoadsQuery: the query of one tile (x, y). MainRoadsTiles: the tiles a cell reaches into (one, or up to four
    // across a boundary). SliceTiles: the cell's own JSON cut out of whole tiles (ways whose line crosses the cell,
    // duplicates across tiles dropped, never more than the cell limits allow).
    static std::string MainRoadsQuery(int tileX, int tileY);
    static std::vector<std::pair<int, int>> MainRoadsTiles(int latitude, int longitude);
    static std::string SliceTiles(const std::vector<std::string>& tiles, int latitude, int longitude);
    bool Vector() const { return _vector; }
    static std::string OverpassQuery(const char* kind, int latitude, int longitude);
    static std::filesystem::path StreamPath(const std::filesystem::path& cache, const char* kind, int latitude,
                                            int longitude);
    bool Ensure(const std::filesystem::path& cache, const char* kind, int latitude, int longitude,
                const std::function<bool()>& cancelled = {}, bool* downloaded = nullptr);
    bool EnsureNeighborhood(const std::filesystem::path& cache, const char* kind, int latitude, int longitude,
                            const std::function<bool()>& cancelled);
    static bool ValidCell(const std::string& bytes, const char* kind);

  private:
    bool EnsureMainRoads(const std::filesystem::path& cache, int latitude, int longitude,
                         const std::function<bool()>& cancelled, bool* downloaded);
    std::string _url;
    std::string _overpass;  // Overpass interpreter endpoint (opt-in)
    std::string _mainRoads; // Overpass interpreter endpoint, main roads only (opt-in)
    bool _loopbackTest = false;
    bool _vector = false;
};
} // namespace Poseidon
