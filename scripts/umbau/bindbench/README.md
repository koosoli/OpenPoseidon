# bindbench (UMBAU-A2)

Mikro-Benchmark zu `docs/verification/wgpu-umbau-20261102.md` A.7: Kosten von `encoder.finish()`,
wenn je Draw eine Bindgruppe mit dynamischem Offset neu gesetzt wird – als Gruppe 1 vor einem
Bindless-Texturarray (wie `shader3d` heute) oder als letzte Gruppe.

Eigener Workspace, nicht Teil des Repo-Workspaces.

    cargo run --release -- <texturen> <draws>          # Vulkan (z. B. lavapipe)
    NOOP=1 cargo run --release -- <texturen> <draws>   # wgpu-Backend ohne Treiber: reine wgpu-core-Zeit
