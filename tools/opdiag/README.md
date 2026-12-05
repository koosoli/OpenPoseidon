# tools/opdiag - test and debug scripts from Open Malprave

Open Malprave's `tools/mwdiag` scripts (open-malprave 86b60ef1f), pointed at Open Poseidon: one exe
(`OpenPoseidon.exe`, the OpDiag commands are in every dev build), game folder `G:\CWA-OLI` by default. Content
builders (sounds, textures, Conker, Amnesia, Cry of Fear) and Open Malprave's step lists were left behind.

The guide is [docs/DEBUG-TOOLS.md](../../docs/DEBUG-TOOLS.md); every command is in
[docs/DEBUG-TOOLS-INDEX.md](../../docs/DEBUG-TOOLS-INDEX.md).

Two rules of this repository the scripts do not enforce themselves: on the owner's machine every game run goes
through `scripts/with-game-lock.sh` (one game instance at a time), and `-GameDir` must name a test copy, never the
owner's Steam folder (the scripts write `_mw\` there). The `tri*` commands they use exist only in non-Release
builds and refuse to work in a multiplayer session.
