# Third-Party Dependencies

Vendored libraries and headers included directly in the build.

| Directory | License | Description |
|-----------|---------|-------------|
| `glad/` | Generated | OpenGL 4.5 Core loader |
| `renderdoc/` | MIT | RenderDoc in-application API header |
| `efx-presets/` | LGPL-2.1-or-later | EFX reverb preset table from OpenAL Soft, read by the Steam Audio backend's reverb |
| `onnxruntime/` | MIT | ONNX Runtime 1.31.0 C API headers; the DLL is loaded at run time for the local Paradee voice |
| `wgpu-hal-30.0.1-poolfix/` | MIT OR Apache-2.0 | wgpu-hal 30.0.1 from crates.io with one Vulkan descriptor-pool patch for older Intel drivers (see `PIN.txt`); used via `[patch.crates-io]`, remove with wgpu 31 |

Additional dependencies managed via **vcpkg** (see `vcpkg.json`):
catch2, cli11, stb, mimalloc, freetype, sdl3, openal-soft, opus, enkits, imgui, spdlog.
