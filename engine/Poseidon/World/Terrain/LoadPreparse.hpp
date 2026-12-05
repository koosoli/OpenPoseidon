#pragma once

#include <memory>
#include <string>
#include <vector>

namespace Poseidon
{
//! LOAD-PREPARSE: parse and convert the cold MLOD models a world load is about to ask for on the task pool,
//! and install them in the ShapeBank in `names` order, so the serial object loop finds them resident.
//! MAIN THREAD ONLY. Exact by construction: the same parse, the same bank tables (built here, on this thread,
//! in model order) and the same tables-mode conversion the native Reforger load runs on its pool; the install
//! is the ordinary ShapeBank::NewFromModel. A model whose conversion would load OTHER models (it carries
//! `proxy:` selections: LODShape::ScanProxies creates objects and calls Shapes.New) is never converted on a
//! worker -- that was the 2026-11-18 heap corruption. Its proxy children are prefetched first, then it is
//! converted here, on the main thread, from its pre-parsed IR.
//! Returns false when it did not run (switched off or no pool). POSEIDON_LOAD_PREPARSE=0 = off.
bool PreparseWorldModels(const std::vector<std::string>& names);

//! EARTH-LOAD-TREES (gap 2 of the SmartImposter Earth audit, 2026-11-30): the same parse and tables-mode
//! conversion as PreparseWorldModels, but NOT waited for. Request() starts the reads and parses on the task
//! pool and returns; Pump(), once a frame, builds the bank tables of what has been parsed (main thread, as
//! there), hands the conversion back to the pool, and installs at most `maxInstalls` converted models through
//! ShapeBank::NewFromModel inside a WorldModelScope (so the retained renderer registers them, RFG-099). A model
//! that cannot go this way (not an MLOD, all SP3X, carries proxies, no pool) is loaded the ordinary way by Pump,
//! one per call. MAIN THREAD ONLY. Measured motive: the first Whole World entry spent 4.2 s on the main thread
//! in 14 "Slow sync shape load"s of the Grove/OFP tree models (parse+adapt ~2.2 s of it).
class AsyncModelPreload
{
  public:
    AsyncModelPreload();
    ~AsyncModelPreload();
    AsyncModelPreload(const AsyncModelPreload&) = delete;
    AsyncModelPreload& operator=(const AsyncModelPreload&) = delete;
    //! Queue `names` (ShapeBank names, as Shapes.New takes them); resident or already queued ones are skipped.
    void Request(const std::vector<std::string>& names);
    //! Advance; returns how many models were installed (or given up) by this call.
    size_t Pump(size_t maxInstalls);
    //! Nothing requested is still on the way.
    bool Idle() const;
    //! Requested and not yet installed or given up.
    size_t Pending() const;
    //! The next Pump would install something (a renderer producer window is wanted around it).
    bool InstallReady() const;

  private:
    struct Item;
    std::vector<std::shared_ptr<Item>> _items;
    double _mainMs = 0.0, _worstMs = 0.0;
    size_t _installed = 0, _ordinary = 0;
};
} // namespace Poseidon
