# ONNX Runtime C API headers (1.31.0)

The three C API headers of ONNX Runtime 1.31.0 (MIT, see `LICENSE`), unmodified, from
`onnxruntime-win-x64-1.31.0.zip` (sha256 `3958d8a4...b82195`). The engine loads `onnxruntime.dll`
at run time from `assets/voice/onnxruntime/` (staged by `scripts/Build-Voice.ps1`), so nothing links
against it and a build without the download still compiles. Used by the local Paradee voice
(`engine/Poseidon/Dev/NpcChat/NpcChatParadee.cpp`). Keep these headers at the DLL's version.
