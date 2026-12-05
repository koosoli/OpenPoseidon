#pragma once
// CPU sampler (Open Malprave, 16 Nov 2026): where the main thread spends its time, without admin rights or outside
// tools. A thread of its own stops the calling thread about once a millisecond, reads where it is and walks its call
// stack (x64 unwind data), lets it go again; when the time is up it names the addresses (DbgHelp, the exe's PDB) and
// writes the functions the time went to - by themselves ("self") and with what they called ("total").
// Verb: triCpuSample seconds [-> the report's path when done, written beside the log: <game>\_mw\cpu-sample.txt].
// Windows x64 only; a test tool (the thread is suspended - nothing allocates while it is). 0.5 .. 120 s.
// Known risk (not seen): the unwind runs while the main thread is stopped - stopped inside LoadLibrary / FreeLibrary
// (holding the loader's function-table lock) the sampler would wait on it for ever and the game hang. Use it in tests,
// not in play.

namespace Poseidon
{
namespace Dev
{
namespace CpuSampler
{
//! start sampling the calling thread for `seconds`; the report goes to `outPath`. False when one is running already
bool Start(double seconds, const char* outPath);
bool Running();
} // namespace CpuSampler
} // namespace Dev
} // namespace Poseidon
