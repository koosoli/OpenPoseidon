# Tree bark

`bark.png`, `bark-normal.png`, `bark-birch.png`, `bark-birch-normal.png` are copied unchanged from
SamG-Coder/BakedVoxelLighting, `public/textures/`, commit c7ca1495b7e211171cb14921703b150d5b426a92
(2026-10-31). That repository is MIT licensed:

    MIT License
    Copyright (c) 2026 SamG-Coder

Its `docs/asset-prompts.md` records them as generated material textures of that project (oak and birch
bark, 1254 x 1254, with derived approximate normal maps). The owner chose them on 2026-11-01 ("use the
trunk texture from the github reference"). `scripts/default-content/generate_trees.py` (`bark_textures`)
resizes them to 1024 px and repacks the normals into the engine's `_nohq` layout.
