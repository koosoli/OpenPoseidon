# Third-Party Notices

The source code of this project is licensed under the **GNU General Public License
v3.0 or later** (see [`LICENSE`](LICENSE)). This file records third-party notices. Binary packaging also requires the licenses of the exact resolved dependency versions.

There are three groups:

1. **Vendored components** — code that is actually included in this repository, under
   [`thirdparty/`](thirdparty). Their full license texts are reproduced below and are
   the legally operative notices for this distribution.
2. **Dependencies resolved via vcpkg** — declared in [`vcpkg.json`](vcpkg.json) and
   downloaded/built at configure time. They are **not** distributed in this
   repository; vcpkg delivers each package's authoritative `LICENSE`/`COPYING` file
   into your `vcpkg_installed/` tree at build time. They are listed here, with their
   license texts, for completeness and convenience.
3. **Rust dependencies (Cargo)** include the WGPU renderer, the master
   server and the Trident test orchestrator. Their manifests and the workspace
   lockfile select their dependencies. Cargo fetches their source at build time.
   The WGPU renderer is a Rust library linked with the C++ engine; other Rust
   tools also build standalone programs. The older dependency summary in section
   3 needs an exact resolved-version inventory before any binary distribution.

The `thirdparty/` directory and all components listed here are **excluded from the
project's GPL license**; each is governed by its own terms below.

---

# 1. Vendored components (in `thirdparty/`)

## 1.1 glad — OpenGL loader

`thirdparty/glad/` (`include/glad/gl.h`, `include/KHR/khrplatform.h`, `src/gl.c`)

The glad sources carry the SPDX identifier:

```
SPDX-License-Identifier: (WTFPL OR CC0-1.0) AND Apache-2.0
```

glad is a code generator; the generated loader code is dedicated to the public
domain and may be used under **CC0-1.0** (or, at your option, the WTFPL), while the
OpenGL/Khronos API definitions it embeds are made available under the **Apache
License 2.0**. To satisfy the `(WTFPL OR CC0-1.0)` term this project relies on
**CC0-1.0**; the Apache-2.0 portion is mandatory and its full text is reproduced in
[§1.4](#14-apache-license-20) below.


### OFP fracture and interior surfaces

The sources in content/default-packs/visual/source/destruction were made from
[Poly Haven CC0 material scans](https://polyhaven.com/license). They use a
one-metre repeat. The artwork adds the exposed fibres and folds and adapts
the colors to exposed clay, plaster and wood. The archive stores color,
tangent normals and AO/roughness/height as _co, _nohq and _arh maps.

| Use | Source | Credit |
| --- | --- | --- |
| Concrete aggregate | [Gravel Embedded Concrete](https://polyhaven.com/a/gravel_embedded_concrete) | Charlotte Baglioni |
| Brick and brick under plaster | [Broken Brick Wall](https://polyhaven.com/a/broken_brick_wall) | Amal Kumar |
| Plaster over brick | [Rough Plaster Brick 04](https://polyhaven.com/a/rough_plaster_brick_04) | Rob Tuytel |
| Plaster fracture, interior wall and ceiling | [White Plaster Rough 02](https://polyhaven.com/a/white_plaster_rough_02) | Rob Tuytel |
| Wood fibres | [Rough Wood](https://polyhaven.com/a/rough_wood) | Rob Tuytel |
| Interior boards | [Raw Plank Wall](https://polyhaven.com/a/raw_plank_wall) | Dimitrios Savva |
| Folded sheet metal | [Rusty Metal 04](https://polyhaven.com/a/rusty_metal_04) | Amal Kumar |
| Stone | [Quarry Wall 02](https://polyhaven.com/a/quarry_wall_02) | Dimitrios Savva |
| Broken clay tile, recolored mineral fragments | [Rubble](https://polyhaven.com/a/rubble) | Amal Kumar |
| Interior wood floor | [Old Wood Floor](https://polyhaven.com/a/old_wood_floor) | Guillaume Monsergent |
| Interior tile floor | [Worn Tile Floor](https://polyhaven.com/a/worn_tile_floor) | Dimitrios Savva |
| Interior concrete floor | [Worn Concrete Floor](https://polyhaven.com/a/worn_concrete_floor) | Dimitrios Savva |
| Interior timber ceiling | [Weathered Planks](https://polyhaven.com/a/weathered_planks) | Dario Barresi, Dimitrios Savva |

### CC0 1.0 Universal (Public Domain Dedication) — summary

> The person who associated a work with this deed has dedicated the work to the
> public domain by waiving all of their rights to the work worldwide under copyright
> law, including all related and neighboring rights, to the extent allowed by law.
> You can copy, modify, distribute and perform the work, even for commercial
> purposes, all without asking permission.
>
> THE WORK IS PROVIDED "AS IS" AND THE AUTHOR MAKES NO WARRANTIES OF ANY KIND.

Full CC0 1.0 legal code: <https://creativecommons.org/publicdomain/zero/1.0/legalcode>

The Khronos header `KHR/khrplatform.h` is additionally distributed under the
Khronos/MIT-style license reproduced in [§1.3](#13-khronos-group-khrplatformh).

## 1.2 RenderDoc — in-application API header

`thirdparty/renderdoc/renderdoc_app.h`

```
The MIT License (MIT)

Copyright (c) 2015-2026 Baldur Karlsson

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
```

## 1.3 Khronos Group — `khrplatform.h`

`thirdparty/glad/include/KHR/khrplatform.h`

```
Copyright (c) 2008-2018 The Khronos Group Inc.

Permission is hereby granted, free of charge, to any person obtaining a
copy of this software and/or associated documentation files (the
"Materials"), to deal in the Materials without restriction, including
without limitation the rights to use, copy, modify, merge, publish,
distribute, sublicense, and/or sell copies of the Materials, and to
permit persons to whom the Materials are furnished to do so, subject to
the following conditions:

The above copyright notice and this permission notice shall be included
in all copies or substantial portions of the Materials.

THE MATERIALS ARE PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
MATERIALS OR THE USE OR OTHER DEALINGS IN THE MATERIALS.
```

## 1.4 Apache License 2.0

Applies to the Khronos-derived API definitions in glad (see [§1.1](#11-glad--opengl-loader)),
and is one of the two license options of the vendored wgpu-hal (see [§1.6](#16-wgpu-hal-3001-patched)).

```
                                 Apache License
                           Version 2.0, January 2004
                        http://www.apache.org/licenses/

   TERMS AND CONDITIONS FOR USE, REPRODUCTION, AND DISTRIBUTION

   1. Definitions.

      "License" shall mean the terms and conditions for use, reproduction,
      and distribution as defined by Sections 1 through 9 of this document.

      "Licensor" shall mean the copyright owner or entity authorized by
      the copyright owner that is granting the License.

      "Legal Entity" shall mean the union of the acting entity and all
      other entities that control, are controlled by, or are under common
      control with that entity. For the purposes of this definition,
      "control" means (i) the power, direct or indirect, to cause the
      direction or management of such entity, whether by contract or
      otherwise, or (ii) ownership of fifty percent (50%) or more of the
      outstanding shares, or (iii) beneficial ownership of such entity.

      "You" (or "Your") shall mean an individual or Legal Entity
      exercising permissions granted by this License.

      "Source" form shall mean the preferred form for making modifications,
      including but not limited to software source code, documentation
      source, and configuration files.

      "Object" form shall mean any form resulting from mechanical
      transformation or translation of a Source form, including but
      not limited to compiled object code, generated documentation,
      and conversions to other media types.

      "Work" shall mean the work of authorship, whether in Source or
      Object form, made available under the License, as indicated by a
      copyright notice that is included in or attached to the work
      (an example is provided in the Appendix below).

      "Derivative Works" shall mean any work, whether in Source or Object
      form, that is based on (or derived from) the Work and for which the
      editorial revisions, annotations, elaborations, or other modifications
      represent, as a whole, an original work of authorship. For the purposes
      of this License, Derivative Works shall not include works that remain
      separable from, or merely link (or bind by name) to the interfaces of,
      the Work and Derivative Works thereof.

      "Contribution" shall mean any work of authorship, including
      the original version of the Work and any modifications or additions
      to that Work or Derivative Works thereof, that is intentionally
      submitted to Licensor for inclusion in the Work by the copyright owner
      or by an individual or Legal Entity authorized to submit on behalf of
      the copyright owner. For the purposes of this definition, "submitted"
      means any form of electronic, verbal, or written communication sent
      to the Licensor or its representatives, including but not limited to
      communication on electronic mailing lists, source code control systems,
      and issue tracking systems that are managed by, or on behalf of, the
      Licensor for the purpose of discussing and improving the Work, but
      excluding communication that is conspicuously marked or otherwise
      designated in writing by the copyright owner as "Not a Contribution."

      "Contributor" shall mean Licensor and any individual or Legal Entity
      on behalf of whom a Contribution has been received by Licensor and
      subsequently incorporated within the Work.

   2. Grant of Copyright License. Subject to the terms and conditions of
      this License, each Contributor hereby grants to You a perpetual,
      worldwide, non-exclusive, no-charge, royalty-free, irrevocable
      copyright license to reproduce, prepare Derivative Works of,
      publicly display, publicly perform, sublicense, and distribute the
      Work and such Derivative Works in Source or Object form.

   3. Grant of Patent License. Subject to the terms and conditions of
      this License, each Contributor hereby grants to You a perpetual,
      worldwide, non-exclusive, no-charge, royalty-free, irrevocable
      (except as stated in this section) patent license to make, have made,
      use, offer to sell, sell, import, and otherwise transfer the Work,
      where such license applies only to those patent claims licensable
      by such Contributor that are necessarily infringed by their
      Contribution(s) alone or by combination of their Contribution(s)
      with the Work to which such Contribution(s) was submitted. If You
      institute patent litigation against any entity (including a
      cross-claim or counterclaim in a lawsuit) alleging that the Work
      or a Contribution incorporated within the Work constitutes direct
      or contributory patent infringement, then any patent licenses
      granted to You under this License for that Work shall terminate
      as of the date such litigation is filed.

   4. Redistribution. You may reproduce and distribute copies of the
      Work or Derivative Works thereof in any medium, with or without
      modifications, and in Source or Object form, provided that You
      meet the following conditions:

      (a) You must give any other recipients of the Work or
          Derivative Works a copy of this License; and

      (b) You must cause any modified files to carry prominent notices
          stating that You changed the files; and

      (c) You must retain, in the Source form of any Derivative Works
          that You distribute, all copyright, patent, trademark, and
          attribution notices from the Source form of the Work,
          excluding those notices that do not pertain to any part of
          the Derivative Works; and

      (d) If the Work includes a "NOTICE" text file as part of its
          distribution, then any Derivative Works that You distribute must
          include a readable copy of the attribution notices contained
          within such NOTICE file, excluding those notices that do not
          pertain to any part of the Derivative Works, in at least one
          of the following places: within a NOTICE text file distributed
          as part of the Derivative Works; within the Source form or
          documentation, if provided along with the Derivative Works; or,
          within a display generated by the Derivative Works, if and
          wherever such third-party notices normally appear. The contents
          of the NOTICE file are for informational purposes only and
          do not modify the License. You may add Your own attribution
          notices within Derivative Works that You distribute, alongside
          or as an addendum to the NOTICE text from the Work, provided
          that such additional attribution notices cannot be construed
          as modifying the License.

      You may add Your own copyright statement to Your modifications and
      may provide additional or different license terms and conditions
      for use, reproduction, or distribution of Your modifications, or
      for any such Derivative Works as a whole, provided Your use,
      reproduction, and distribution of the Work otherwise complies with
      the conditions stated in this License.

   5. Submission of Contributions. Unless You explicitly state otherwise,
      any Contribution intentionally submitted for inclusion in the Work
      by You to the Licensor shall be under the terms and conditions of
      this License, without any additional terms or conditions.
      Notwithstanding the above, nothing herein shall supersede or modify
      the terms of any separate license agreement you may have executed
      with Licensor regarding such Contributions.

   6. Trademarks. This License does not grant permission to use the trade
      names, trademarks, service marks, or product names of the Licensor,
      except as required for reasonable and customary use in describing the
      origin of the Work and reproducing the content of the NOTICE file.

   7. Disclaimer of Warranty. Unless required by applicable law or
      agreed to in writing, Licensor provides the Work (and each
      Contributor provides its Contributions) on an "AS IS" BASIS,
      WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or
      implied, including, without limitation, any warranties or conditions
      of TITLE, NON-INFRINGEMENT, MERCHANTABILITY, or FITNESS FOR A
      PARTICULAR PURPOSE. You are solely responsible for determining the
      appropriateness of using or redistributing the Work and assume any
      risks associated with Your exercise of permissions under this License.

   8. Limitation of Liability. In no event and under no legal theory,
      whether in tort (including negligence), contract, or otherwise,
      unless required by applicable law (such as deliberate and grossly
      negligent acts) or agreed to in writing, shall any Contributor be
      liable to You for damages, including any direct, indirect, special,
      incidental, or consequential damages of any character arising as a
      result of this License or out of the use or inability to use the
      Work (including but not limited to damages for loss of goodwill,
      work stoppage, computer failure or malfunction, or any and all
      other commercial damages or losses), even if such Contributor
      has been advised of the possibility of such damages.

   9. Accepting Warranty or Additional Liability. While redistributing
      the Work or Derivative Works thereof, You may choose to offer,
      and charge a fee for, acceptance of support, warranty, indemnity,
      or other liability obligations and/or rights consistent with this
      License. However, in accepting such obligations, You may act only
      on Your own behalf and on Your sole responsibility, not on behalf
      of any other Contributor, and only if You agree to indemnify,
      defend, and hold each Contributor harmless for any liability
      incurred by, or claims asserted against, such Contributor by reason
      of your accepting any such warranty or additional liability.

   END OF TERMS AND CONDITIONS

   APPENDIX: How to apply the Apache License to your work.

      To apply the Apache License to your work, attach the following
      boilerplate notice, with the fields enclosed by brackets "[]"
      replaced with your own identifying information. (Don't include
      the brackets!)  The text should be enclosed in the appropriate
      comment syntax for the file format. We also recommend that a
      file or class name and description of purpose be included on the
      same "printed page" as the copyright notice for easier
      identification within third-party archives.

   Copyright [yyyy] [name of copyright owner]

   Licensed under the Apache License, Version 2.0 (the "License");
   you may not use this file except in compliance with the License.
   You may obtain a copy of the License at

       http://www.apache.org/licenses/LICENSE-2.0

   Unless required by applicable law or agreed to in writing, software
   distributed under the License is distributed on an "AS IS" BASIS,
   WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
   See the License for the specific language governing permissions and
   limitations under the License.
```

---

# 2. Dependencies resolved via vcpkg

Declared in [`vcpkg.json`](vcpkg.json). Not distributed in this repository — vcpkg
downloads and builds these, and places each package's authoritative license file
under `vcpkg_installed/.../share/<package>/copyright` at build time. Versions are
noted where pinned by an `overrides` entry in the manifest.

| Component | License (SPDX) | Copyright (summary) | Upstream |
|-----------|----------------|---------------------|----------|
| cJSON | MIT | © 2009–2017 Dave Gamble and cJSON contributors | <https://github.com/DaveGamble/cJSON> |
| curl | curl (MIT/X-style) | © 1996–2024 Daniel Stenberg and many contributors | <https://curl.se> |
| CLI11 *(2.4.0)* | BSD-3-Clause | © 2017–2024 University of Cincinnati | <https://github.com/CLIUtils/CLI11> |
| stb | MIT **OR** Public Domain (Unlicense) | © Sean Barrett | <https://github.com/nothings/stb> |
| mimalloc *(2.2.4)* | MIT | © 2018–2021 Microsoft Corporation, Daan Leijen | <https://github.com/microsoft/mimalloc> |
| SDL3 | Zlib | © 1997–2025 Sam Lantinga | <https://libsdl.org> |
| OpenAL Soft | LGPL-2.1-or-later | © the OpenAL Soft authors (Chris Robinson et al.) | <https://openal-soft.org> |
| Opus | BSD-3-Clause | © 2001–2023 Xiph.Org, Skype Limited, et al. | <https://opus-codec.org> |
| libogg | BSD-3-Clause | © 2002 Xiph.Org Foundation | <https://xiph.org/ogg> |
| libvorbis | BSD-3-Clause | © 2002–2020 Xiph.Org Foundation | <https://xiph.org/vorbis> |
| enkiTS | Zlib | © 2013 Doug Binks | <https://github.com/dougbinks/enkiTS> |
| Dear ImGui | MIT | © 2014–2025 Omar Cornut | <https://github.com/ocornut/imgui> |
| spdlog *(1.15.1)* | MIT (bundles fmt, MIT) | © 2016 Gabi Melman | <https://github.com/gabime/spdlog> |
| FreeType | FTL **OR** GPL-2.0 (dual) | © 1996–2024 David Turner, Robert Wilhelm, Werner Lemberg & the FreeType Project | <https://freetype.org> |
| zstd | BSD-3-Clause | © Meta Platforms, Inc. and affiliates | <https://github.com/facebook/zstd> |

## 2.1 MIT License

Applies to **cJSON, mimalloc, Dear ImGui, spdlog** (and, at your option, **stb**),
each with its own copyright holder as listed in the table above.

```
MIT License

Copyright (c) <year> <copyright holders, per the table above>

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## 2.2 BSD 3-Clause License

Applies to **CLI11, Opus, libogg, libvorbis, zstd**, each with its own copyright holder as
listed in the table above.

```
Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice, this
   list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.

3. Neither the name of the copyright holder nor the names of its contributors
   may be used to endorse or promote products derived from this software
   without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

## 2.3 zlib License

Applies to **SDL3** and **enkiTS**, each with its own copyright holder as listed in
the table above.

```
This software is provided 'as-is', without any express or implied warranty. In
no event will the authors be held liable for any damages arising from the use
of this software.

Permission is granted to anyone to use this software for any purpose, including
commercial applications, and to alter it and redistribute it freely, subject to
the following restrictions:

1. The origin of this software must not be misrepresented; you must not claim
   that you wrote the original software. If you use this software in a product,
   an acknowledgment in the product documentation would be appreciated but is
   not required.

2. Altered source versions must be plainly marked as such, and must not be
   misrepresented as being the original software.

3. This notice may not be removed or altered from any source distribution.
```

## 2.4 curl License

Applies to **curl**.

```
COPYRIGHT AND PERMISSION NOTICE

Copyright (c) 1996 - 2024, Daniel Stenberg, <daniel@haxx.se>, and many
contributors, see the THANKS file.

All rights reserved.

Permission to use, copy, modify, and distribute this software for any purpose
with or without fee is hereby granted, provided that the above copyright notice
and this permission notice appear in all copies.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT OF THIRD PARTY RIGHTS. IN
NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE
OR OTHER DEALINGS IN THE SOFTWARE.

Except as contained in this notice, the name of a copyright holder shall not be
used in advertising or otherwise to promote the sale, use or other dealings in
this Software without prior written authorization of the copyright holder.
```

## 2.5 GNU LGPL v2.1 (OpenAL Soft)

OpenAL Soft is licensed under the **GNU Lesser General Public License, version 2.1
or later**, which is compatible with this project's GPL-3.0-or-later license. The
standard library notice is:

```
OpenAL Soft is free software; you can redistribute it and/or modify it under the
terms of the GNU Lesser General Public License as published by the Free Software
Foundation; either version 2.1 of the License, or (at your option) any later
version.

OpenAL Soft is distributed in the hope that it will be useful, but WITHOUT ANY
WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A
PARTICULAR PURPOSE. See the GNU Lesser General Public License for more details.
```

Full license text: <https://www.gnu.org/licenses/old-licenses/lgpl-2.1.html>

**Local modifications.** OpenAL Soft is built from a locally patched copy via the vcpkg
overlay port in [`cmake/vcpkg-overlay-ports/openal-soft/`](cmake/vcpkg-overlay-ports/openal-soft).
The changes are:

- `fix-mixer-uaf-on-source-free.patch` — fixes a use-after-free in the mixer when a source is freed.
- `devendor-fmt.diff` — builds against the external fmt library instead of the vendored copy.
- `pkgconfig-cxx.diff` — corrects C++ linkage flags in the generated pkg-config file.

These patches are distributed under OpenAL Soft's own GNU LGPL-2.1-or-later. OpenAL Soft is
dynamically linked; as required by the LGPL, you may relink the program against your own
build of the library.

## 2.6 FreeType License (FTL) / GPLv2 (FreeType)

FreeType is dual-licensed: you may use it under the **FreeType License (FTL)**, a
BSD-style license with a credit clause, **or** under the **GNU General Public
License v2**. The FTL is compatible with GPL-3.0-or-later (it is *not* compatible
with GPLv2-only — which is why this project uses GPL "v3.0 *or later*"). FreeType
asks that distributions display the following credit:

```
Portions of this software are copyright © 1996-2024 The FreeType Project
(www.freetype.org). All rights reserved.
```

Full FTL text: <https://gitlab.freedesktop.org/freetype/freetype/-/raw/master/docs/FTL.TXT>
GPLv2 option: <https://gitlab.freedesktop.org/freetype/freetype/-/raw/master/docs/GPLv2.TXT>

## 2.7 The Unlicense (stb — public-domain option)

**stb** is offered under MIT (see [§2.1](#21-mit-license)) **or** the public-domain
Unlicense, at your option.

```
This is free and unencumbered software released into the public domain.

Anyone is free to copy, modify, publish, use, compile, sell, or distribute this
software, either in source code form or as a compiled binary, for any purpose,
commercial or non-commercial, and by any means.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS
FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS BE
LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF
CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

For more information, please refer to <https://unlicense.org>
```

## 1.5 GodotOceanWaves — Ocean Wave Spectrum & Shading Reference

`inspiration/GodotOceanWaves-main/` and adapted implementations in `engine/WgpuRenderer/rust/src/water/`

Portions of the ocean wave spectrum formulations, JONSWAP/TMA depth attenuation, bicubic normal filtering, and wave crest subsurface scattering algorithms are adapted from **GodotOceanWaves** under the MIT License:

```
MIT License

Copyright (c) 2024 KrautDev

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## 1.6 wgpu-hal 30.0.1 (patched)

`thirdparty/wgpu-hal-30.0.1-poolfix/`

The `wgpu-hal` 30.0.1 crate as published on crates.io (gfx-rs/wgpu), vendored unchanged
except for one patch in `src/vulkan/descriptor.rs` (`create_descriptor_pool`): a descriptor
pool that would otherwise have no pool sizes gets one placeholder sampler slot, because
`poolSizeCount = 0` is only valid from Vulkan 1.3.215 and older drivers (Intel `igvk64`)
crash on it. The change is our own code and is shipped as `poolfix.patch`; version,
checksum and origin are recorded in `PIN.txt`. It is wired in via `[patch.crates-io]` in
the root `Cargo.toml` and is compiled into `wgpu_renderer.dll`. Upstream issue
gfx-rs/wgpu#9845, upstream fix gfx-rs/wgpu#10124 (expected in wgpu 31; remove the vendored
copy then).

Licensed **MIT OR Apache-2.0**. Both license files ship in the folder (`LICENSE.MIT`,
`LICENSE.APACHE`); the Apache License 2.0 text is reproduced in
[§1.4](#14-apache-license-20), the MIT license is:

```
MIT License

Copyright (c) 2025 The gfx-rs developers

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## 1.7 Grove Studio generator and Solstice crates (GROVE-INGAME-GEN)

`engine/GroveGen/`

- `engine/GroveGen/src/` — the game-export path of **Grove Studio** (the project owner's tree workshop,
  https://github.com/koosoli/grove-studio, **GPL-3.0-or-later**), local branch `claude/grove-all` 8d45ba8; see
  `engine/GroveGen/README.md` for what was taken and what was changed.
- `engine/GroveGen/vendor/solstice-asset/`, `vendor/solstice-builder/` — **Solstice** by SamG-Coder
  (https://github.com/SamG-Coder/solstice, rev c347879d8f6b97a850db004ecfd6a9c5cf29768b), **MIT**, unchanged except
  their `Cargo.toml` (workspace inheritance resolved).
- `engine/GroveGen/vendor/solstice-procgen/` — Solstice's procedural species and surfaces as vendored by Grove Studio
  (MIT, with Grove's ports of upstream f214c0e: terminal shoots, twig colours).

Each vendored crate keeps its `LICENSE` (MIT, Copyright (c) SamG-Coder). The crates.io dependencies
(`block_compression` MIT, `meshopt` MIT OR Apache-2.0 with meshoptimizer MIT, `image`/`png` MIT OR Apache-2.0,
`glam`, `serde`, `serde_json`, `rayon` MIT OR Apache-2.0, `bytemuck` Zlib OR Apache-2.0 OR MIT, `miniz_oxide`
MIT OR Zlib OR Apache-2.0, `rustc-hash` Apache-2.0 OR MIT) are fetched by Cargo as in section 3. All are
GPL-3.0-compatible. Grove Studio's own notices for the parts NOT taken (GUI, audio, fonts) do not apply here.

## 1.8 FableFlight (FABLEFLIGHT-WHOLE-WORLD)

**FableFlight** by Rolandjg, https://github.com/Rolandjg/fableflight, commit `6d79627c` (2026-11-15), **MIT**.
Every file below that contains code
ported from FableFlight carries, under its own SPDX line,
`// Portions ported from FableFlight (c) 2026 Rolandjg, MIT; see THIRD_PARTY_NOTICES.md`.

Files with ported code, or whose design follows FableFlight's (grows with each work package):

| File | What comes from FableFlight |
|---|---|
| `engine/WgpuRenderer/EarthVectorTiles.cpp` | the OpenMapTiles layer/attribute mapping of `src/sources.rs` (`vector`): which `transportation`, `water`, `landcover` and `landuse` classes mean what. Rewritten in C++; no code copied |
| `engine/WgpuRenderer/rust/src/gfx3d/shader3d.wgsl` (WP2 block `earth_ground_materials`), `scripts/Prepare-EarthGroundMaterials.py` | from `src/shaders/terrain.wgsl` `ground` (the photo-colour rule for unmapped ground) and the colour rule of `det`; the scan normalisation of `src/materials.rs` (each texel over a blur of the map, mean 1). Anti-tiling (square-symmetry cells) and the WorldCover class weights are ours |
| `engine/WgpuRenderer/EarthPhoto3D.cpp/.hpp`, `tests/unit/engine/WgpuRenderer/test_earth_photo3d.cpp` | ported to C++ from `src/tiles3d.rs` and `src/gmaps.rs`: `session_of`, `resolve`, `parse_node`, the GLB decode (`accessor_f32`, `accessor_idx`, `node_matrix`, glTF y-up to ECEF), `lla_to_ecef`/`ecef_to_lla`, `Obb::dist`, the detail-level parameters and the screen-space-error REPLACE refinement; WP4 `update_datum` (the densest metre of the upper half); WP5 `relight.rs` `delight` (the photographed shadows lifted per channel by the tile's lit / shadow ratio) |
| `engine/Poseidon/World/Terrain/EarthLiveWeather.cpp/.hpp`, `tests/unit/engine/Poseidon/World/test_earth_live_weather.cpp` | ported from `src/livewx.rs`: the two request URLs, the METAR field handling (cover words, statute-mile visibility, CB/TCU/TS), the Open-Meteo field list, the three recorded METAR test cases |

**Not** taken and not covered by this notice: FableFlight's `assets/google_maps_logo.png` (Google's), its aircraft
art and audio, and `airports.tsv.gz` (provenance unstated). Data services FableFlight uses keep their own terms
(listed under "Whole world data streamed at runtime" below).

```
MIT License

Copyright (c) 2026 Rolandjg

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## 1.8b SmartImposter (LAWN)

**SmartImposter** by SamG-Coder, https://github.com/SamG-Coder/SmartImposter, commits `98bba77` / `efe3131` (the
"lawn"), merged at `7854fa8`, **MIT**. The parallax grass layer follows it; files carrying ported code say so under
their SPDX line (`// Portions ported from SmartImposter (c) 2026 SamG-Coder, MIT; see THIRD_PARTY_NOTICES.md`).

| File | What comes from SmartImposter |
|---|---|
| `engine/WgpuRenderer/rust/src/lawn/bake.rs` | `src/lawn.rs` `tile` (the blade tile) and its constants; the view layout of `shaders/bake.rgen` `bakeLawn`; the blade colours of `shaders/tri.rchit`. The bake itself is ours: a CPU max-height raster instead of ray tracing |
| `engine/WgpuRenderer/rust/src/lawn/lawn.wgsl` | `shaders/lawn.glsl` (`lawnTile`, `lawnPick`, `lawnMarch`, `lawnSun`), `shaders/lawnh.glsl` `lawnStands`, `shaders/shared.glsl` `lawnFrameDir` / `lawnFrameCoord`, and the lawn block of `shaders/tri.rchit`, in WGSL. The wind shear and the grass-rule cover are ours |
| `engine/WgpuRenderer/rust/src/lawn/mod.rs` | the view constants (azimuths, slopes, slope range) |
| `scripts/default-content/f16/make_f16.py` | the F-16C (WHOLE WORLD jet start, `@OP_Jet`): a re-implementation of `tools/make_f16.py` at commit `fe2ac7c` -- its published dimensions, outline tables (measured by SmartImposter from the Wikimedia Commons three-view "Lockheed F-16A Fighting Falcon 3-view line drawing.svg"), sections, parts, materials and UV atlas. Its Cycles renders, `.blend` and `.acm` outputs are left out; the speed brakes are split in two with a hinge of ours |
| `scripts/default-content/f16/f16_paint.py` | the F-16C's painted skin (albedo, ORM, normal map): a re-implementation of `tools/f16_paint.py` at `fe2ac7c` |
| `content/default-packs/jet/source/f16/` | the model and maps those two scripts generate, as the pack's source (`export_f16_plane.py`, ours, puts them on the retail Su-25's levels). No SmartImposter file is shipped or run; the F-16 flies on the engine's own flight model, not SmartImposter's `src/flight.rs` |

```
MIT License

Copyright (c) 2026 SamG-Coder

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## 1.9 codevember-2026 (HEAT-HAZE, MOSS)

**codevember-2026** by Adam Chernick, https://github.com/acher249/codevember-2026, commit `ca8c67d`
(2026-11-15), **MIT**. Two effects follow its ideas; the code is our own WGSL (the reference is a
three.js / TSL project), but the techniques and a few constants are taken from it:

| File | What comes from codevember-2026 |
|---|---|
| `engine/WgpuRenderer/rust/src/heat_haze.rs`, `heat_haze_mask.wgsl`, `tonemap.wgsl` (`heat_uv`) | `15-mirage/render.tsx`, the "heat" bend: two layers of 3D noise scrolling upward over time bend the sample by ~0.004-0.009 (broad wave 0.009 + fine shiver 0.0025 vertically, 0.004 sideways), under a band that fades out just above the horizon |
| `engine/WgpuRenderer/rust/src/moss.rs`, `moss.wgsl` | `05-moss/fibers.tsx` (`dressFibre`, `MossFibers`): fibres never thinner than a pixel, colour and light settling with distance, near-black stems / deep-green body / yellow-green tips, lean and a ~4 mm rooted sway, roots fixed to world cells hashed along the R2 sequence; `05-moss/field.ts` (`MossField`): a static habitat of noise pockets |

```
MIT License

Copyright (c) 2026 Adam Chernick

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## 1.10 Ocean Water Lab (WATER-LAB)

**Ocean Water Lab** by the Ocean Water Lab contributors, https://github.com/rahulbhola877/ocean-water-lab, commit
`0b53251` (2026-11-16), **MIT**. Ported (rewritten in WGSL/Rust, each behind its own `WGR_TW_*` switch):

| File | What comes from Ocean Water Lab |
|---|---|
| `engine/WgpuRenderer/rust/src/water_tw/tw_lab.wgsl` | `waterRogue` (the focusing wave group: envelope, Gerstner carrier with its second harmonic, slope, crest foam) and the bioluminescence term (glow x foam x moving noise) of `kit/glsl/water_weather.glsl` / `kit/glsl/ocean.frag`; the hash / value noise |
| `engine/WgpuRenderer/rust/src/water_tw/lab.rs` | `spawnRogue` / `stepRogue` of `demo/src/main.js` (aim, 650 m approach, focusing 0.3..1 x peak over 380 m, retire 700 m past); `bioGlow` (night-gated glow colour) |
| `engine/WgpuRenderer/rust/src/water_tw/lab_trail.rs` | the idea of the long-lived wake channel of `kit/glsl/foam_sim.frag` (a second foam lane with a longer life than the whitecaps); the stamped-track texture and its ageing are ours |

```
MIT License

Copyright (c) 2026 Ocean Water Lab contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## 1.10b Bevy, Godot VoxelGI, FidelityFX SSSR (GI-LOCAL, SSR-ALL, MOTION-BLUR)

Algorithms ported or followed (rewritten for this renderer, each behind its own default-off switch):

| File | Source | Licence | What |
|---|---|---|---|
| `engine/WgpuRenderer/rust/src/motion_blur.wgsl` | Bevy `crates/bevy_core_pipeline/src/motion_blur/motion_blur.wgsl`, https://github.com/bevyengine/bevy | MIT OR Apache-2.0 | the sample loop along the exposure vector with interleaved-gradient-noise jitter and the velocity-similarity weight against background bleeding (ported) |
| `engine/WgpuRenderer/rust/src/gfx3d/gi_voxel.wgsl` (GI-LOCAL) | Godot `servers/rendering/renderer_rd/shaders/environment/voxel_gi.glsl`, https://github.com/godotengine/godot | MIT | the structure of the light pass: per-cell attenuation and cone, facing test, shadow ray marched through the cells from the cell's edge to the light, emission added after (followed, not copied) |
| `engine/WgpuRenderer/rust/src/gfx3d/ssr_all.wgsl` (SSR-ALL) | AMD FidelityFX SSSR, https://github.com/GPUOpen-Effects/FidelityFX-SSSR | MIT | the pipeline shape: VNDF-sampled rays, hierarchical depth traversal, temporal reprojection with a neighbourhood clamp and a spatial filter (followed; the march is REFLECT-001's own) |

Bevy is dual-licensed MIT OR Apache-2.0 (Copyright (c) 2020 Carter Anderson); Godot is MIT (Copyright (c) 2014-present
Godot Engine contributors, (c) 2007-2014 Juan Linietsky, Ariel Manzur); FidelityFX SSSR is MIT (Copyright (c) 2020
Advanced Micro Devices, Inc.). The MIT text is the one reproduced in section 1.10 above.

# 3. Rust dependencies (Cargo)

The Rust components — the master server under `mserver/` (`Archive`, `CLI`, `Client`,
`MasterService`) and the `Trident` test orchestrator under `engine/Trident/` — depend on
third-party crates declared in each crate's `Cargo.toml` and pinned in its `Cargo.lock`.
Like the vcpkg dependencies, these crates are **fetched and built by Cargo** and are **not
distributed in this repository**.

These are standalone Rust programs; they are not linked into the GPL-licensed C++ engine.
Their crates are overwhelmingly permissive (MIT, Apache-2.0, `MIT OR Apache-2.0`, BSD, ISC).

If you distribute a compiled Rust binary (e.g. the master service), ship a complete
per-crate license report generated from the lockfile, and verify license policy:

    cargo install cargo-about cargo-deny
    cargo about generate about.hbs > THIRD_PARTY_RUST.html   # per-crate notices
    cargo deny check licenses                                # flag any disallowed license

The authoritative license text for each crate is delivered into the Cargo registry cache
at build time.
---

## 1.11 SmartImposter (EARTH-DEM, EARTH-WIND, EARTH-CITIES, EARTH-FACADES, EARTH-ROADS2, EARTH-GROUND2, EARTH-GROUND3, EARTH-TRAFFIC, EARTH-HORIZON-TREES, EARTH-SNOW, EARTH-BAYS, EARTH-LAWN, EARTH-RELIEF, EARTH-SI-BUILDINGS, EARTH-WATER-GATES)

**SmartImposter** by SamG-Coder, https://github.com/SamG-Coder/SmartImposter, commit `fe2ac7c` (2026-11-20), **MIT**.
Rewritten in C++ (no code copied verbatim), each behind its own switch:

| File | What comes from SmartImposter |
|---|---|
| `engine/WgpuRenderer/EarthDemFormat.cpp/.hpp`, `engine/WgpuRenderer/EarthDem.cpp/.hpp`, `tests/unit/engine/Poseidon/Graphics/test_earth_dem.cpp` | from `src/globe/dem.rs` and `etopo.rs`: the compact `.dem` block format (`SIDEM2` header, half-metre int16, gradient-predictor residuals, deflate), GLO-30's column bands (`cols_at`), the per-row column spacing across bands, Catmull-Rom sampling, "GLO-30 where it has a tile, ETOPO under its 0 m sea", the TIFF floating-point predictor decode. The range-read COG streaming, the overview levels by sample spacing and the Terrarium fallback are ours (`POSEIDON_EARTH_DEM=glo30`) |
| `engine/Poseidon/World/Terrain/EarthClimateWind.hpp` | `wind_at` and `noise3` of `src/globe/ocean.rs`: the zonal wind bands and their weather noise (`POSEIDON_EARTH_CLIMATE_WIND=1`) |

EARTH-WATER-GATES (`POSEIDON_EARTH_STEEP_WATER`, `_DESERT_WATER`, `_RESERVOIR_WATER`, one switch each) ports the water rules of SmartImposter
main PRs **#18** and **#19** (`8aefbfd`, `src/globe/tiles.rs` `water_field` and `src/globe/dem.rs` flatness and cover reads), rewritten, no code copied verbatim:

| File | What comes from SmartImposter |
|---|---|
| `engine/WgpuRenderer/EarthWaterGates.hpp`, `tests/unit/engine/Poseidon/Graphics/test_earth_water_gates.cpp` | the three rules: ground steeper than 1 in 3 over ten metres is not water (a mountain's shadow); in arid country the map's small waters are dune shadow and only water the heights have level too counts; a full reservoir, mapped when it was drawn down, is water where the heights are flat and more than 3 % mapped water lies within about 900 m. The thresholds are SmartImposter's, the height facts (DEM-sourced, exactly flat), the summed-area windows and the verdicts are ours |
| `engine/WgpuRenderer/EarthHeightCache.cpp` (`CoverFractions`, `Bake`) | where the rules act: on the WorldCover classes before they are counted into the cover atlas |

JET-FX (`WGR_JET_FX`, with `_FLAME`, `_CONE`, `_WING`, `_TRAIL`) ports the aircraft effects of the same commit `fe2ac7c`, rewritten in WGSL and C++ (no code copied verbatim):

| File | What comes from SmartImposter |
|---|---|
| `engine/WgpuRenderer/rust/src/jet_fx.wgsl`, `jet_fx.rs` | from `shaders/aircraft.glsl`: `tubeDepth` (the exact integral of a Gaussian tube, so the flame, the vortex cores and the trail need no march), `craftVolumes` (the afterburner's ten stretches of flame with its shock diamonds, the vapour cone's shell, wisps, fringe colours and ragged tail, the wing sheet, the tip and strake vortex tubes) and `contrailDepth` (the trail's spread `1 + 0.9 age` and thinning). Ours: a screen-space pass over the HDR scene, stopped at the scene depth, an aircraft frame scaled to the airframe at hand, value noise for its gradient noise, the trail kept as world points by the engine |
| `engine/Poseidon/World/Effects/JetFx.hpp/.cpp`, `tests/unit/engine/Poseidon/World/Effects/test_jet_fx.cpp` | from `src/flight.rs`: the three thresholds (`vapour_cone`, `wing_vapour`, `contrail`) and `humid`, and the 1976 atmosphere's temperature and speed of sound they run on. Ours: Mach, load factor and throttle read from the stock `Airplane`, the class gates, the trail bookkeeping |

EARTH-CITIES (`WGR_EARTH_CITIES=1`, Whole World only, default off) ports the city plan of SmartImposter **PR 12**
(https://github.com/SamG-Coder/SmartImposter/pull/12, open, head commit `1a6861b`, same MIT licence), from Rust to Rust
and from GLSL to WGSL. Its Vulkan ray-tracing shaders (`*.rchit`, `*.rgen`) and impostor bake are not used; the towns
are drawn by the engine's raster pipeline:

| File | What comes from SmartImposter PR 12 |
|---|---|
| `engine/WgpuRenderer/rust/src/earth_city/plan.rs` | from `src/globe/city.rs`: the plan's integer hash (`ihash`, `bh`, `bu`), the street lines every 128 x 104 m moved by their hash, arterials every 6th / 5th line with their half widths and sidewalks, `cell`, `interior`, the house lots (`house_lot`, `front_yard`, 21 m lots in two rows), `parking_block`, the zone thresholds' shape and the arterial frontage rule, the plan's bends (`warp`, without its Miami river spiral) and `twist`. Ours: the per-region mercator plane and region key (the plan covers every town on Earth, not one hand-made city), the zoning by WorldCover built-up share at two scales instead of downtown cores, the fixed-point inverse warp, the lot footprints for zones 1-3 and the 12-bit archetype variant ids |
| `engine/WgpuRenderer/rust/src/earth_city/mod.rs` | the per-stage timing counters (`CITY_NS`, `Timer`) of `src/globe/city.rs`; the rule that lots stand only on built-up dry land. The WorldCover mask, its upload and the plan thread are ours |
| `engine/WgpuRenderer/rust/src/gfx3d/shader3d.wgsl` (`EARTH_CITIES` block: `ec_*`, `earth_city_streets`) | from `shaders/globe.rchit` `cityGround`: `cHash`/`cBh`/`cBu`, `cLineX`/`cLineY`, the block and nearest-line search, the filtered roadway / sidewalk masks, the asphalt with its double yellow centre lines, dashed lanes and zebra crossings, the sidewalk slabs, kerb and grass verge, and their colours. Only the streets are drawn (over the imagery); the lots, parks, lamps and waterfront of `cityGround` are not |
| `engine/WgpuRenderer/EarthCities.cpp/.hpp` | nothing copied: the WorldCover town mask the plan is laid on (SmartImposter's idea that buildings go only where the 10 m land cover says built-up and dry) |

EARTH-SI-BUILDINGS (`WGR_EARTH_SI_BUILDINGS`, read every frame) follows SmartImposter's **city** branch (head `1a6861b`, "Cities, pass 68", MIT), on the real Overture / OSM buildings of EARTH-FACADES, in WGSL and C++ (no code copied verbatim).:

| File | What comes from SmartImposter's city branch |
|---|---|
| `engine/WgpuRenderer/rust/src/gfx3d/shader3d.wgsl` (`si_building`, the `bld_emit` block of the Earth surface branch) | from `shaders/building.rchit`: glass told apart window by window (a hashed tint per cell, `bHash`), the coating's Fresnel mirror (`trans.z`, here the SH sky instead of a traced reflection), a lit room behind about one window in five at dusk (warm or cool, `room`, the dimmer ones; its average where the pixel holds many windows), the walls' grime and rain streaks (`grime`, the `vnoise` on x + z and height) and the flat roofs' stained membrane (two noise bands). Ours: the glass is found by its palette colour on an upright face, the cell by the window-cell texture's uv or the wall's own metres, the per-draw switch (reflect1.y bit 5), the emission scaled to the sun above the air |
| `engine/WgpuRenderer/EarthFacades.cpp` (the crown block of `Build`) | from `src/city.rs` office towers: "crown: mechanical floors behind fins, on some a mast" -- the outline moved in 3 m, glass between fins, a cap, and on tall towers a mast. Ours: on the real outline of any flat-roofed convex tower of 55 m or more |

EARTH-HORIZON-TREES (`WGR_EARTH_HORIZON_TREES=1`, default off) follows SmartImposter's **main** branch
(https://github.com/SamG-Coder/SmartImposter, MIT), rewritten in C++:

| File | What comes from SmartImposter main |
|---|---|
| `engine/WgpuRenderer/EarthHorizonTrees.cpp/.hpp` | from `src/globe/forest.rs`: the tree tile quadtree (`TREE_LEVEL` / `TREE_LEVEL_MIN`, `NEAR`, `SPLIT`, `tiles_near`, `tree_range`), the same number of candidates per tile on every level so a tile k levels coarser keeps 1 / 4^k of the trees at true size, trees only on WorldCover tree cover; from `shaders/rt.glsl` `thinLevels`: the smooth thinning with distance inside a tile; from the README's impostor lighting: the crown's averaged ("normal spread") lighting. Ours: web mercator tiles and their numbers, low-poly crowns in the Earth batch path instead of ray-traced impostors, ground from the terrain stream's patch |

EARTH-FACADES (`WGR_EARTH_FACADES=1`, default off) ports the facade kit of SmartImposter **PR 12**
(https://github.com/SamG-Coder/SmartImposter/pull/12, head commit `1a6861b`, same MIT licence) from Rust to C++:

| File | What comes from SmartImposter PR 12 |
|---|---|
| `engine/WgpuRenderer/EarthFacades.cpp/.hpp` | from `src/city.rs`: the builder's `wall`, `strip`, `cap` / box and `inset`, and `volume`'s facades with their dimensions -- curtain walls with mullion fins and floor bands, glass ribbons between spandrels with their reveals, punched windows recessed in piers with sills and small balconies, set-back balcony floors with solid or glass parapets, open parking decks, shop fronts under a canopy band, parapets and roof plant. Ours: applied to real Overture / OSM outlines (any counter-clockwise polygon, concave too) instead of fixed archetypes, the facade chosen from OSM tags, height and levels, the Palette tones, and the chunked near / far switch with hysteresis and frame-budgeted uploads |

EARTH-ROADS2 (`WGR_EARTH_ROADS2=1`), EARTH-GROUND2 (`WGR_EARTH_GROUND2=1`) and EARTH-TRAFFIC (`WGR_EARTH_TRAFFIC=1`),
Whole World only, default off, follow SmartImposter **PR 12** (head commit `1a6861b`, same MIT licence):

| File | What comes from SmartImposter PR 12 |
|---|---|
| `engine/WgpuRenderer/rust/src/gfx3d/shader3d.wgsl` (`er2_*`, `earth_road2`) | from `shaders/globe.rchit` `cityGround` / the roads of its own: the street material -- asphalt from three noise bands, dashed lane paint (9 m period, a third painted), edge lines, a granite kerb band and slab sidewalks, every line filtered by the pixel footprint -- and its colours. Ours: applied to OSM ways through a per-vertex road frame (across, along, junction), lanes and paint by OSM class and tags, the paint dropped in junctions, the photo-matched asphalt brightness and the shoulder that fades into the satellite image |
| `engine/WgpuRenderer/EarthRoads2.cpp/.hpp` | nothing copied: the ribbons (mitred joints, kerb faces, sidewalks from OSM `sidewalk*` tags, lowered at junctions and crossings, the class-ordered heights) are ours |
| `engine/WgpuRenderer/rust/src/gfx3d/shader3d.wgsl` (`earth_ground_materials`, `ground2`) | from SmartImposter's ground (README "Ground"): cover-driven layers (leaf litter under the canopy, grass in the open) and layer edges broken by noise at several scales. The layers' Poly Haven scans (CC0) and the WorldCover classes are ours |
| `engine/WgpuRenderer/rust/src/gfx3d/shader3d.wgsl` (`earth_ground_materials`, `ground3`), `engine/WgpuRenderer/TerrainWgpu.cpp` (`UploadEarthGroundClasses` biome mask), `scripts/Prepare-EarthGround3.py` | EARTH-GROUND3 (`WGR_EARTH_GROUND3=1`, default off), from SmartImposter at commit `166bf65` (`shaders/tri.rchit` / `shaders/globe.rchit` `groundMaterial`, `src/world.rs` `ground_mask`, README "The ground blends twelve scanned surfaces"): the twelve-surface layer rules (leaf litter under closed canopy, moss on wet ground and under scattered trees, dry grass on convex sun-facing ground and lush in hollows, rock where too steep for soil with triplanar projection and strata, alpine scree and snow bands, pebble bars, mud and wet grass along the water), their thresholds, the noise-broken edges at ~3, 16 and 80 m, the large-scale brightness and hue variation, the small-relief normal and the per-layer albedo equalisation. Ours: the mask from ESA WorldCover and the near patch's heights instead of simulated crowns, the latitude-dependent treeline, the satellite photo kept as the colour of open ground, the atlas, the anti-tiling, the parallax march (SmartImposter's ground has none) and the scans (Poly Haven CC0; Megascans in `@OP_FabGround` only) |
| `engine/WgpuRenderer/EarthTraffic.cpp/.hpp` | from `src/city.rs` `car`: the car body (a prism with its ends rounded off), the raked glasshouse with a paint roof, lamps, bumpers and wheels, and the six archetypes' dimensions (compact, sedan, SUV, pickup, van, bus); from `src/globe/city.rs`: right-hand lanes by road kind. Ours: the lane graph from OSM, the IDM car-following simulation on a worker thread with turns at shared nodes, the paints and the night lamps |

EARTH-SNOW (on by default; `WGR_EARTH_SNOW=0` off), EARTH-BAYS (`WGR_EARTH_BAYS=1`) and the Overpass failover, Whole World only, follow
SmartImposter **PR 13** (merge `aced7e9`, commits `c77d740`, `2b13206`) and **PR 15** (merge `166bf65`, commit
`f72710d`), same MIT licence, rewritten for the raster renderer (its ray-tracing shaders are not used):

| File | What comes from SmartImposter PR 13 / 15 |
|---|---|
| `engine/Poseidon/World/Terrain/EarthClimateSnow.hpp` | from `src/globe/snow.rs`: `winter_north`, `temperature` (the zonal mean, the season by latitude, the lapse rates, the warm and cold anomalies and their centres and radii) and `cover`. The snowline for the objects (`SnowLine`) is ours |
| `engine/WgpuRenderer/rust/src/gfx3d/shader3d.wgsl` (`es_*`, the EARTH-SNOW block) | from `shaders/snow.glsl` (`climateTemp`, `snowCover`) and the snow of `shaders/globe.rchit`: the snowline broken by pole-facing aspect and two noise scales, thin snow sharpened into patches, cliffs shedding it, lakes freezing below -4 C with the snow on the ice blown off in places and the ice colour, ploughed roads with grey slush, the dark snow-laden canopy seen from afar, the snow's pillow relief. Ours: lat/lon per pixel from the tile pyramid's mercator position, the photograph's own water and canopy tests, our powder albedo and normal (`snow_material.wgsl`) |
| `engine/WgpuRenderer/rust/src/terrain/terrain.wgsl` (`snow_earth_shape`; the OFP-GROUND-EARTH block in `ground_pbr`) | OFP-SNOW-EARTH (`WGR_OFP_SNOW_EARTH`, default on) and OFP-GROUND-EARTH (`WGR_OFP_GROUND_EARTH=1`, default off): the rules above and SmartImposter's ground rules (`groundMaterial`) carried to the island maps -- the snow kept by pole-facing aspect and broken into patches and tongues by noise at two scales, thin snow sharpened into patches, steep faces shedding it along a noisy edge; bare, dry ground on convex sun-facing slopes and lush or mossy ground in damp hollows. Ours: the convexity from the island heightfield, the mapping onto the OFP ground sets and the deposit / snowline model they act on |
| `engine/WgpuRenderer/EarthTreeDetail.cpp/.hpp` | the idea of `src/globe/forest.rs` (`LOOK_WINTER`, `LOOK_BARE`, the snow decided tree by tree by chance along the snowline from bits that do not move the plants) and of `tools/snow_trees.py` (snow pads on the boughs). Ours: the procedural bare broadleaf (limbs and twigs) and the snow-loaded spray atlas |
| `engine/WgpuRenderer/WaterWgpu.cpp` (`BayLand`, `BayOpenWater`, the EARTH-BAYS block) | from `src/globe/scene.rs` `open_water` / `sea_state`: the fetch marched upwind over the 10 m land cover (ETOPO beyond), 25 m steps growing to 4 km, the nearest water in rings of 300 / 800 / 2000 m, the swell scaled by the open ocean's reach (3 to 60 km), re-measured every 400 m. Ours: Tidewater's fetch and swell lanes, the 15 % rebuild rule |
| `engine/WgpuRenderer/rust/src/gfx3d/shader3d.wgsl` (the EARTH-BAYS beach) | from `shaders/globe.rchit`: the wet swash band on a sea beach and the wrack line a few metres up it, their widths and colour |
| `engine/WgpuRenderer/EarthContentSource.cpp` (`OverpassMirrors`, `OverpassOrder`) | from `src/globe/roads.rs` (commit `2b13206`): the main Overpass server first, the mirrors on attempts 3 and 6 of every six, given up on quickly |
| `engine/WgpuRenderer/EarthContentSource.cpp` (`MainRoadsQuery`, `MainRoadsTiles`, `SliceTiles`, `EnsureMainRoads`), the Whole World menu's `overpass-main` content option | from `src/globe/roads.rs` (README `SI_ROADS`): only the main roads -- the `highway` filter `motorway|trunk|primary|secondary|tertiary` and their `_link` roads -- one Overpass request per zoom-10 map tile (~40 km), the request timeouts (120 s on the main server, 40 s on a mirror) and the mirror order. Ours: the tile kept whole on disk and cut into the 0.02-degree feature cells our streams read, the cache limits, no buildings from Overpass in this mode |

EARTH-LAWN (`WGR_EARTH_LAWN=1`, Whole World only) puts SmartImposter's **lawn** -- short grass as a tiling parallax
layer, a multi-view baked depth / coverage / colour / normal atlas of real blades marched per pixel, randomly shifted
tiles (`src/lawn.rs`, `shaders/lawn.glsl`, `shaders/lawnh.glsl`, `shaders/bake.rgen` `bakeLawn`, commits `98bba77` /
`efe3131`, MIT) -- on the Whole World ground, past our own blade rings, wherever the imagery is meadow. The port itself
(WGSL raster march and a CPU max-height bake instead of ray tracing) is listed in section 1.8b:

| File | What comes from SmartImposter |
|---|---|
| `engine/WgpuRenderer/rust/src/gfx3d/shader3d.wgsl` (the `EARTH_LAWN` block: `earth_lawn_*`), `engine/WgpuRenderer/rust/src/lawn/mod.rs` (`earth_on_now`) | the lawn marched in the ground's hit shader (`tri.rchit` lawn block), carried to the Earth ground's raster pixel shader; the switch and the handover to our blades are ours |

```
MIT License

Copyright (c) 2026 SamG-Coder

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

EARTH-RELIEF (`WGR_EARTH_RELIEF=1`, default off) follows SmartImposter **main** (MIT), rewritten in WGSL as a shading normal:

| File | What comes from SmartImposter main |
|---|---|
| `engine/WgpuRenderer/rust/src/gfx3d/shader3d.wgsl` (EARTH-RELIEF block) | from `src/globe/dem.rs` `relief()`: the slope gate (0.012 to 0.332), the three waves (150, 64 and 28 m, weights 1, 0.5 and 0.22, creased for the two larger), the 2.8 m scale, the leaving out of waves the sample spacing cannot show. Used as a normal, not a height; the value noise is the engine's own `earth_ground_noise` |
| `engine/WgpuRenderer/rust/src/gfx3d/si_bcenc.wgsl`, `si_bc.rs` (SI-BC, `WGR_SI_BC`) | from `shaders/bcenc.comp` at `8aefbfd`: one thread per 4x4 block, BC3 for albedo + AO and visibility, BC5 for normal and depth + coverage, zero-coverage texels left out of the endpoint fit. Rewritten in WGSL (64-bit index packing as two u32, principal-axis colour endpoints), no code copied verbatim; the disk cache is our own format. |

## 1.11c VBS1 Remastered (job-system ports, VBS1R-THREADS)

Source code adapted from **VBS1 Remastered**, a modified Poseidon engine (the VBS1 Remastered
authors; private repository, access given by its owner), **GPL-3.0-or-later** with the same
Section 7 additional terms as this project. Each port commit names its source commit.

| File | What comes from VBS1 Remastered |
|---|---|
| `engine/Poseidon/Foundation/Threads/ThreadRole.hpp/.cpp` | `c600e3d` ThreadRole.*: roles, per-site check with a first-hit log and hit count, summary at exit. Ours sits on ThreadAffinity's captured main thread, logs module+offset frames instead of symbolising, and does not stop unless asked |
| `engine/WgpuRenderer/RendererOwnerCheck.hpp` | the idea of `c600e3d`'s GL call wrapper (`GLThreadCheck_gen.py`), applied to direct `wgr_*` renderer calls |
| `engine/Poseidon/Core/TaskPool.hpp/.cpp` (TaskHandle, serial and stress modes) | `c600e3d` TaskPool: job handles, `VBS1R_JOBS=0` serial mode, `VBS1R_JOBS_STRESS=1` stress mode |
| `engine/Poseidon/Core/LaneVerify.hpp/.cpp` | the `*_VERIFY` convention of `64ee384`, `19f46bd`, `9d98d93` |

## 1.11d Malprave / Open Malprave (diagnostics layer, DIAG-001 and DIAG-MP-01..06)

Source code adapted from **Malprave** and its successor **Open Malprave** (Dec's fork of the same
Poseidon source, no shared git history), **GPL-3.0-or-later** with the same Section 7 additional
terms as this project (licence confirmed by the owner, 2026-11-29). The 2026-11-30 re-import is from
open-malprave `86b60ef1f`; the per-file list is in [`CREDITS.md`](CREDITS.md) (section "Malprave").

| Files here | What comes from (Open) Malprave |
|---|---|
| `engine/Poseidon/Dev/Diag/OpDiag*`, `CpuSampler.*` | `Dev/Diag/MwDiag*` (renamed MwDiag -> OpDiag), the CPU sampler |
| `engine/Poseidon/Dev/Debug/SoundOverlay.*`, `WorldDebugView.*`, `World/Scene/Camera/CamRecord.*` | the sound overlay, the dev panel's World tab, the camera recorder |
| `engine/Poseidon/Game/Commands/GameStateExtDebugTools.cpp`, `GameStateExtMalpraveTests.cpp` | `GameStateExtDebugTools.cpp` and 24 commands of `GameStateExtTestAudio.cpp` |
| `tools/opdiag/` | `tools/mwdiag` (test runner, live harness, offline report scripts) |

## 1.11e SmartImposter-WebGPU (CANOPY-GO, MrDudeX)

**SmartImposter-WebGPU** by SamG-Coder, https://github.com/SamG-Coder/SmartImposter-WebGPU, commit `a7097fd`
(2026-12-03), **MIT**. The MIT text is the one reproduced in section 1.10. Rewritten, no code copied verbatim,
each behind its own switch (`WGR_FOREST_SHADOW_GO`, `WGR_EARTH_CANOPY_SHADOW`, `WGR_SI_MARCH_BOUNDS`, `WGR_SHADOW_MIP_ALPHA`; default off):

| File | What comes from SmartImposter-WebGPU |
|---|---|
| `engine/WgpuRenderer/rust/src/shaders/canopy_go.wgsl`, `canopy_go_tests.rs` | from `harness/src/techniques/canopy_go.wgsl` and `canopy-study/REPORT.md`: the geometric-optical canopy model as a binding-free function (crossings from crown cover and crown aspect, ground seen, ground seen and sunlit with the overlap term). The equations are Li and Strahler 1992 / Wanner, Li and Strahler 1995; the check against a count of rays through random crowns is ours. |
| `engine/WgpuRenderer/rust/src/gfx3d/earth_shadow.wgsl` (EARTH-CANOPY-SHADOW, `WGR_EARTH_CANOPY_SHADOW`), `earth_shadow.rs`, `shader3d.wgsl` `earth_canopy_lit` | from `canopy-study/REPORT.md` section 4: a canopy layer over the ground marched toward the sun, crowns as a medium whose extinction keeps what the crowns' cover lets through. Here the layer is WorldCover's tree share in the existing terrain-shadow march, and the extinction comes from the gap law above. |
| `engine/WgpuRenderer/rust/src/sky/weather.rs` (EARTH-WEATHER-MAP, `WGR_EARTH_WEATHER_MAP`; SI-DEEP-AUDIT WP7) | ported from SmartImposter (desktop, https://github.com/SamG-Coder/SmartImposter, commit `f1a9995`, MIT, Copyright (c) 2026 SamG-Coder) `src/globe/weather.rs`: hash, value noise, fBm, the climate bands, marine decks, extratropical lows, background winding, ITCZ clusters, tropical cyclones and the land-grid blur, translated closely. Ours: the land source, map size, mip chain, cache, the shader lookup in `sky.wgsl` `earth_planet_cloud` and the decks/subtropics tests. |
| `engine/WgpuRenderer/rust/src/sky/earth_land_half_degree.bin` | reduced (half-degree cells, land where at least half the cell is land, 1 bit a cell) from **global-land-mask** 1.0.0 by Todd Karin, https://github.com/toddkarin/global-land-mask, **MIT**, Copyright (c) 2019 Todd Karin; itself derived from NOAA NGDC GLOBE 1 km elevation data (public domain). |
| `engine/WgpuRenderer/rust/src/gfx3d/shader3d.wgsl` `earth_sand_sea`, the EARTH-SAND-SEAS block in `earth_ground_materials`, `sand_seas_tests.rs` (`WGR_EARTH_SAND_SEAS`; SI-DEEP-AUDIT WP10) | from SmartImposter (desktop, MIT, `f1a9995`) `src/globe/dem.rs` `SAND_SEAS` / `sand_sea` and `shaders/globe.rchit` (commits `4f76be8`, `a8d9cae`): the list of 24 ergs with their linear sand albedo (data, copied), the smooth 15 % edge, the rule that only bare ground turns to sand and that there is no rock in a sand sea. The ripples and the layer wiring are ours. |
| `engine/WgpuRenderer/rust/src/gfx3d/shader3d.wgsl` `earth_material_ground` EARTH-FAR-UNDERSTORY block (`WGR_EARTH_FAR_UNDERSTORY`; SI-DEEP-AUDIT WP8) | idea from SmartImposter (MIT) commit `d1785db`: past the near grass a wetland's ground takes its reeds' colour in stands. Rewritten; the colours and the stand noise are ours. |
| `engine/WgpuRenderer/rust/src/gfx3d/si_bounds.wgsl`, `si_bounds.rs`, `gpu_driven.wgsl` `si_frame_box` / `si_slab` / `si_march_primary` (SI-MARCH-BOUNDS, `WGR_SI_MARCH_BOUNDS`) | from `RESULTS-march.md` (m05, m17) and `harness/src/techniques/tm_march.rs frame_bounds`, `tm_march.wgsl frame_box` / `march_frame`: per (frame, level) the box that holds everything a baked frame has, and a march that reads only the samples inside it. Theirs decodes the BC5 file on the CPU; ours reduces the baked atlas on the GPU, with its own margins and a CPU mirror test. |
| `engine/WgpuRenderer/rust/src/gfx3d/gpu_driven_shadow.wgsl` (SHADOW-MIP-ALPHA, `WGR_SHADOW_MIP_ALPHA`) | the finding of `RESULTS-near.md` experiment 21 (a fixed alpha cutoff thins a far forest; a coverage-preserving threshold does not). The lift is our own `gbuffer.wgsl mip_alpha_boost`, applied to the cascade shadow test; no code copied. |

## 1.V1 force-field-vfx-threejs — fire, smoke and spark look (MrDudeX-vfx)

Source: https://github.com/lejrimostfa/force-field-vfx-threejs (commit `b18d641`), MIT.
Not vendored: no file of it is in this repository. Ideas and constants of its TSL shaders were ported by hand to WGSL
(P0 of the VFX audit, 2026-11-24), each place marked `force-field-vfx-threejs, MIT, (c) 2026 lejrimostfa`:
`engine/WgpuRenderer/rust/src/fire/fire_march.wgsl` (hold hue, fire colour curve, smoke body edge, flame body,
relief) and `engine/WgpuRenderer/rust/src/debris/debris.wgsl` (spark colour, sparks carried by the blast air).

```
MIT License

Copyright (c) 2026 lejrimostfa

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## OFP materials and GGX for all surfaces (OFP-MATERIALS, GGX-ALL; references, no code copied)

`engine/WgpuRenderer/OfpMaterial.hpp`, `rust/src/gfx3d/gpu_driven.wgsl` (`#ifdef OFP_MATERIALS` / `GGX_ALL`),
`rust/src/shaders/shading.wgsl` (`REFLECT_CLASS_PBR`) and `rust/src/terrain/terrain.wgsl` (`GGX_GROUND`) are our own
implementations of published techniques; no source text was copied.

| Technique | Reference | Licence of the reference |
|---|---|---|
| GGX, height-correlated Smith, multiple-scattering compensation, reflectance -> F0 = 0.16 r^2, specular AA parameters | [Filament, "Physically Based Rendering in Filament"](https://google.github.io/filament/Filament.html) | Apache-2.0 (documentation; formulas only) |
| Specular occlusion from AO | Lagarde & de Rousiers, "Moving Frostbite to PBR", SIGGRAPH 2014 course | paper (formula only) |
| Specular anti-aliasing by normal variance | Tokuyoshi & Kaplanyan, "Improved Geometric Specular Antialiasing", I3D 2019 | paper (formula only) |
| SMDI channels: P = specularPower x B, G = level | [BI Community Wiki, HQ Normal Maps / Super shader](https://community.bistudio.com/wiki/Super_shader) | documentation (facts only) |
| Roughness and cavity from an albedo's local luminance | [Materialize](https://github.com/BoundingBoxSoftware/Materialize) (MIT), [pbr_batch](https://github.com/alexmmx/pbr_batch) | idea only, reimplemented |

## 1.11a VBS1 Remastered (ported engine fixes)

Source code ported from **VBS1 Remastered**, a modified Poseidon engine (the VBS1 Remastered
authors; private repository, read with the owner's invitation), commits `7f39710`, `e367673`,
`6300f26`, `95fae09`, `1531fd8`, `be42998`, `4514370`, `3d6a659`, `4bb3e58`, `f228b87`, `7aa1038`,
`80cb199` and `60a1b09`. Licence:
GNU General Public License v3.0 or later with Bohemia Interactive's additional Section 7
terms - identical to this project's [LICENSE](LICENSE), so no further notice is required. The
ported changes are marked "VBS1 Remastered" in source comments. See [CREDITS.md](CREDITS.md).

Mission editor (read at the fork's `80cb199`, editor files last changed in `1aee5ba`), same licence:

| Our file | From the fork |
|---|---|
| `engine/Poseidon/UI/Map/EditorOps.{hpp,cpp}` | `Game/Vbs1/EditorOps.{hpp,cpp}` (fingerprint, selection extract, composition templates, clipboard in the profile, mission check) and the undo history of `Game/Vbs1/EditorUi.cpp` |
| `engine/Poseidon/AI/ArcadeTemplate.*`, `Network/Network.*`, `NetworkServerMission.cpp`, `UI/DisplayUISetup*.cpp` (`description`) | the unit's MP description key and its lobby use (`AI/ArcadeTemplate.cpp`, `Network/Network.cpp`, `NetworkServerMission.cpp`, `UI/DisplayUISetupMP.cpp`) |
| `engine/Poseidon/UI/Map/TacticalSymbols.{hpp,cpp}`, the trigger zones in `UI/Map/UIMapExt.cpp` | `Game/Vbs1/TacticalSymbols.{hpp,cpp}` (classification and symbol geometry) and `UI/Map/UIMapExt.cpp` `Vbs1TriggerZone`; the line / disc primitives and the dialogs (`EditorDialogs.cpp`) are ours, the fork's `UiShapes`, `Vbs1Ui` theme and icon PAAs are not used |
| `engine/Poseidon/UI/Editor/EditorScreen.{hpp,cpp}` (the editor screen: tool rail F1-F9, browser, mission tree, inspector, layers, ruler, popups, template / object / help / find windows, hotkeys) and its hooks in `UI/Map/UIMap.cpp`, `UIMapExt.cpp`, `UIMapExtDisplay.cpp` | `Game/Vbs1/EditorUi.{hpp,cpp}` and its hooks; the fork's strikes, roles (`CfgVBS1RRoles`) and its stringtable texts are left out, the English texts are ours (`UI/Editor/EditorStrings.cpp`) |
| `engine/Poseidon/UI/Map/EditorWindows.{hpp,cpp}` (waypoint, trigger, group, marker, intel windows) | `UI/Map/EditorWindows.{hpp,cpp}`; the strike window and the Russian texts are left out |
| `engine/Poseidon/UI/Map/UnitWindow.{hpp,cpp}`, `UI/Editor/EditorStringsUnitWindow.cpp` | `UI/Map/UnitWindow.{hpp,cpp}`; roles, camo (`CfgVBS1RCamo`) and the loadout dialog are left out (they need the fork's config data), the texts are ours |
| `engine/Poseidon/UI/Editor/EditorTheme.{hpp,cpp}`, `UI/Editor/EditorHud.{hpp,cpp}` | `Game/Vbs1/UiTheme.cpp`, `Game/Vbs1/UiShapes.cpp` (full-window UI space, anti-aliased shapes) and the drawing primitives of `UI/InGame/SoldierHud.cpp`; the fork's interface sounds are not used |
| `engine/Poseidon/UI/Editor/EditorIcons.{hpp,cpp}` | the icon names and call shape of `Game/Vbs1/UiIcons.hpp`; the drawings are ours, vector primitives in place of the fork's icon PAAs (its data, not shipped) |
In-game interaction prompt, same licence (fork's `UI/InGame/InteractPrompt.cpp`): `engine/Poseidon/UI/InGame/InteractPrompt.{hpp,cpp}`, `InteractPromptRank.hpp` take the focus pick and the main-action rule (driver, gunner, commander, cargo, door, ladder, ammunition, weapon); the seat picker, the hold-F list, the medic and mine parts are left out. Off unless `POSEIDON_INTERACT_PROMPT=1`.

Ported as technique (the state and the rules, rewritten for the wgpu renderer; none of the fork's GL33
shader code):

- VBS1R-THERMAL, from `0c9ed90`, `6213e76` and `4023860`: the thermal imager's heat model (ambient by
  day and night, first-order relaxation, men and corpses, vehicles and wrecks, engine decks, exhausts,
  barrels and running gear, the sun on faces, the night sky's cooling) and its display (the gain round
  the ground's mean with a soft shoulder, two-scale edge-preserving local contrast, range fade, the cold
  even sky, detector noise, white / black hot). `engine/Poseidon/World/Scene/ThermalModel.*`,
  `engine/WgpuRenderer/rust/src/thermal.rs`, `thermal_heat.wgsl`, `thermal_display.wgsl`.

- VBS1R-THAW, from `9eec9ef`: rain on lying snow -- the air / melt / slush / meltwater state and its
  rates, `setThaw` / `setSnowMelt`, the uneven melt, the slush's colour and the meltwater in the prints.
  `engine/Poseidon/World/Weather/SnowMelt.hpp`, `GameStateExtThaw.cpp`, terrain.wgsl `snow_deposit`.

## 1.12 Godot Engine (TONE-AGX, FROXEL-FOG, SSS-ALL)

**Godot Engine**, https://github.com/godotengine/godot (master, read 2026-11-23), **MIT**,
Copyright (c) 2014-present Godot Engine contributors; (c) 2007-2014 Juan Linietsky, Ariel Manzur.

| File | What comes from Godot |
|---|---|
| `engine/WgpuRenderer/rust/src/tonemap.wgsl` (`agx`, `allenwp_curve`), `tonemap.rs` (`awp_params`) | `drivers/gles3/shaders/tonemap_inc.glsl` `tonemap_agx` / `allenwp_curve` (the Rec.709-to-Rec.2020 AgX inset and outset matrices and the curve) and `servers/rendering/storage/environment_storage.cpp` (the curve's toe/slope/w derivation, AgX white 16.29 and contrast 1.25 from `scene/resources/environment.h`). Godot's AgX approximates EaryChow's Blender AgX (https://github.com/EaryChow/AgX_LUT_Gen) |
| `engine/WgpuRenderer/rust/src/gfx3d/sss_bend.wgsl` (SSS-ALL, the `.g` channel), `shaders/frame.wgsl` `sss_all_occ`, `shaders/shading.wgsl` | PR #118045 "screen space contact shadows" (`servers/rendering/renderer_rd/shaders/effects/screen_space_contact_shadows.glsl`, read 2026-11-26), itself after Bend Studio's screen-space shadows (Apache-2.0, Sony Interactive Entertainment 2023): a depth-relative occluder thickness window as the halo control, a one-pixel depth-gradient bias against self-shadowing (here taken from the receiver's prepass normal instead of a second depth read), and the contact term joining the shadow-map term per light by min of visibilities; ideas reimplemented, no code copied |
| `engine/WgpuRenderer/rust/src/froxel_fog.rs`, `froxel_fog.wgsl` | the structure of `volumetric_fog.glsl` / `volumetric_fog_process.glsl`: per-froxel injection with temporal reprojection and slice jitter, a front-to-back integration pass, a squared depth distribution; reimplemented in WGSL, no code copied |

```
Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md).
Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## 1.V3 NVIDIA Flow — combustion and coupling-rate formulas (MrDudeX-vfx, FIRE-COMBUST E3/E4)

Source: NVIDIA Flow (github.com/NVIDIA-Omniverse/PhysX, `flow/`), BSD 3-Clause, Copyright (c) NVIDIA Corporation.
Not vendored: no file and no line of its code is in this repository. Only the published recipe was rewritten in
WGSL (E3/E4 of the VFX audit, 2026-11-25, both off by default): the combustion step (burn per temperature above the
ignition temperature, fuel / heat / smoke / divergence per burn) and the emitters' coupling rates (a source pulls a
cell toward a target value at a rate instead of adding). Places marked `NVIDIA Flow (BSD-3)` in
`engine/WgpuRenderer/rust/src/fire/fire_sim.wgsl` and `engine/WgpuRenderer/rust/src/fire/mod.rs`
(`fire_combust`, `fire_couple`). Licence text: section 2.2 above.

---

## Sky data (shipped in `resources/sky/`)

Both files below are **public domain**. They are shipped converted, not verbatim: the
converters are `tools/sky/make_star_catalogue.py` and `tools/sky/make_milkyway.py`, and the
originals are not kept in the tree.

| File | Source | Licence |
|---|---|---|
| `bright_stars.pstar` | Yale Bright Star Catalogue, 5th ed. (Hoffleit & Warren), as distributed by CDS/ADC as catalogue V/50 | Public domain |
| `milkyway.pskytex` | NASA/Goddard SVS, *Deep Star Maps 2020* (svs.gsfc.nasa.gov/4851), derived from ESA Gaia DR2 | Public domain |

NASA asks for credit where it does not require it, so: *Milky Way imagery courtesy NASA/Goddard
Space Flight Center Scientific Visualization Studio, from ESA/Gaia/DPAC data.*

A note on what was **not** used, because it will come up again: star-sky textures published on
mod sites are usually someone else's derived asset with no redistribution licence, and are
GPL-incompatible regardless of how freely they are downloaded. The two sources above were
chosen because they can actually be shipped.

## Moon surface (shipped in `assets/earth/moon/`)

| File | Source | Licence |
|---|---|---|
| `moon_albedo.pmoon` | NASA Lunar Reconnaissance Orbiter, Wide Angle Camera global mosaic (LRO_WAC_Mosaic_Global_303ppd_v02, served by NASA Moon Trek, trek.nasa.gov), level 3 of the tile pyramid: 4096 x 2048 | Public domain |

Converted (stitched, poles filled, mip chain written) by `tools/sky/make_moon_albedo.py`. Credit:
*Moon imagery courtesy NASA/GSFC/Arizona State University (LROC).*

| `moon_height.pmoh` | NASA Lunar Reconnaissance Orbiter, Lunar Orbiter Laser Altimeter (LOLA) gridded data record LDEM_16 (NASA PDS Geosciences Node), resampled to 4096 x 2048 | Public domain |

Converted (longitude rolled to the near side's centre, resampled, 16-bit, mip chain) by
`tools/sky/make_moon_relief.py`. Credit: *Moon topography courtesy NASA/GSFC (LRO LOLA).*

## Road asphalt (shipped in `op_ground_materials.pbo`, @OP_VisualUpgrade; ROAD-ASPHALT2)

| Files | Source | Licence | Used for |
|---|---|---|---|
| `road_asphalt2_{co,nohq,arh}`, `road_asphalt2r_{co,nohq}`, `road_asphalt2v_{co,nohq}` (sources in `content/default-packs/visual/source/ground-pbr/`) | Poly Haven [Asphalt 02](https://polyhaven.com/a/asphalt_02) by Rob Tuytel, 2K maps (diff, disp, rough, ao); rebuilt by `scripts/default-content/make_asphalt2.py` (its crack-free aggregate scattered over new tileable tiles, no mirroring; normals derived from the rebuilt height) | [CC0 1.0](https://polyhaven.com/license) | the runway tiles (terrain kind 12) and the stock asphalt roads (`silnice.paa`, `asfaltka.paa`), `WGR_ROAD_ASPHALT2` |

The wear on it (wheel paths, cracks, repairs, verge soil, large-scale tone) is our own shader code (`engine/WgpuRenderer/rust/src/shaders/asphalt.wgsl`, GPL). No Fab content is used: Fab Standard-License asphalt (Megascans) may not ship with GPL code. CC0 asks for no credit; it is given anyway.

## Whole world data streamed at runtime (not shipped; cached under the player's `world-stream` folder)

| Data | Source | Licence | Used for |
|---|---|---|---|
| ESA WorldCover 2021 v200, 10 m | `s3://esa-worldcover` (cloud-optimised GeoTIFFs, read by range requests: `EarthLandCover`) | CC-BY 4.0 | where forest is (`EarthCanopyTrees`) |
| NASA Black Marble 2016 (VIIRS) | NASA GIBS WMTS, layer `VIIRS_Black_Marble` (`EarthTileCache` night slots) | Public domain | city lights on the night side |
| Overture Maps buildings (release found from stac.overturemaps.org) | `tiles.overturemaps.org/<release>/buildings.pmtiles`, zoom-14 vector tiles by range request (`EarthOverture`) | ODbL (OpenStreetMap) / CDLA-Permissive-2.0 | building footprints, heights, floors, roof shapes |
| OpenFreeMap vector tiles (OpenMapTiles schema, zoom 14) | `tiles.openfreemap.org/planet` TileJSON, then its `{z}/{x}/{y}.pbf` template (`EarthVectorTiles`), only with `POSEIDON_EARTH_CONTENT_VECTOR=1` / `content = openfreemap` | ODbL (OpenStreetMap) | roads, waterways, lakes, forests, land use |
| aviationweather.gov METAR (`api/data/metar`) and Open-Meteo (`api.open-meteo.com/v1/forecast`) | `EarthLiveWeather`, only with `POSEIDON_EARTH_LIVE_WEATHER=1` / `live_weather = 1` | public domain (NOAA) / CC-BY 4.0 (Open-Meteo, free tier non-commercial) | the live weather at the player's place |
| Google Map Tiles API, Photorealistic 3D Tiles | `tile.googleapis.com/v1/3dtiles/...` (`EarthPhoto3D`), ONLY with `WGR_EARTH_PHOTO3D=1` and the player's own key; no disk cache | Google Maps Platform terms (the player's account); the logo and the tiles' copyright strings on screen | photogrammetry meshes |
| Poly Haven scans (shipped: `assets/earth/ground/earth_ground_layers.png`) | leafy_grass, farm_soil, rocks_ground_02, asphalt_02, sand_01, prepared by `scripts/Prepare-EarthGroundMaterials.py` | CC0 1.0 | Whole World ground materials (WP2) |
| Terrain Tiles (Terrarium) | AWS Open Data `elevation-tiles-prod`; sources per https://github.com/tilezen/joerd/blob/master/docs/attribution.md | per source (attribution) | elevation and, from zoom 10, sea depths |
| Copernicus DEM GLO-30 (2021 release), 1 arc-second | AWS Open Data `s3://copernicus-dem-30m` (cloud-optimised GeoTIFFs, range requests: `EarthDem`), only with `POSEIDON_EARTH_DEM=glo30` | Copernicus DEM licence (free, attribution required) | elevation |
| NOAA ETOPO 2022 15 arc-second surface | `www.ngdc.noaa.gov/mgg/global/relief/ETOPO2022/data/15s/15s_surface_elev_gtif/` (range requests: `EarthDem`), only with `POSEIDON_EARTH_DEM=glo30` | Public domain (NOAA NCEI) | sea depths under GLO-30's 0 m sea, coarse ground |

Credits: *Copernicus DEM: © DLR e.V. 2010-2014 and © Airbus Defence and Space GmbH 2014-2018 provided under COPERNICUS by the European Union and ESA; all rights reserved. ETOPO 2022: NOAA National Centers for Environmental Information.* *© ESA WorldCover project 2021 / Contains modified Copernicus Sentinel data (2021) processed by ESA
WorldCover consortium.* *Night lights: NASA Earth Observatory / NASA GIBS (Black Marble).* *Buildings: © OpenStreetMap contributors, © Overture Maps Foundation.* *Roads, water, land use (OpenFreeMap source): © OpenStreetMap contributors, OpenMapTiles, OpenFreeMap.*

## Object texture upgrades (TEX-UPGRADE, shipped in `@OP_VisualUpgrade\AddOns\op_ground_materials.pbo`)

Retail rock, cliff and dry-stone-wall textures replaced by super-tiles baked from Poly Haven scans
(`scripts/default-content/bake_object_set.py`, catalog `content/default-packs/visual/object-upgrades.json`; converted 1K
sources in `content/default-packs/visual/source/ground-pbr`, whose README lists author and real size per set). Each one
switches off with `WGR_TEX_UPGRADE_<NAME>=0`, all with `WGR_TEX_UPGRADE=0`.

| Set | Source | Author | Licence | Replaces |
|---|---|---|---|---|
| `wall_drystone` | [Broken Wall](https://polyhaven.com/a/broken_wall) | Rob Tuytel | CC0 1.0 | `data\kamennazed` |
| `rock_pale`, `rock_grey` | [Rock Boulder Dry](https://polyhaven.com/a/rock_boulder_dry), [Rock 08](https://polyhaven.com/a/rock_08) | Dimitrios Savva, Rico Cilliers; Rob Tuytel | CC0 1.0 | `data\skala_piskovec2` |
| `rock_quarry` (+ `cliff_dark`) | [Quarry Wall 02](https://polyhaven.com/a/quarry_wall_02), [Dark Rock 02](https://polyhaven.com/a/dark_rock_02) | Dimitrios Savva; Amal Kumar | CC0 1.0 | `data\skala_piskovec3` |
| `cliff_dark` + `rock_lichen` | [Dark Rock 02](https://polyhaven.com/a/dark_rock_02), [Rock Wall 02](https://polyhaven.com/a/rock_wall_02) | Amal Kumar; Rob Tuytel | CC0 1.0 | `o\skal\kamen04` (Nogova) |
| `rock_orange`, `rock_brown` | [Rock 06](https://polyhaven.com/a/rock_06), [Rock 05](https://polyhaven.com/a/rock_05) | Rob Tuytel | CC0 1.0 | `o\skal\kamen05` (Nogova) |

CC0 asks for no credit; it is given anyway.

## Notes

- The copyright lines for the vcpkg dependencies in §2 are summarised for reference.
  The authoritative, version-exact copyright and license files are produced by vcpkg
  under `vcpkg_installed/` when you build, and should be the ones shipped with any
  binary redistribution you make.
- Standard license bodies (MIT, BSD-3-Clause, zlib) are reproduced once and shared by
  several components; the specific copyright holder for each is given in the table in
  §2. Verbatim per-project headers remain in each upstream package.
- This file documents third-party components only. The project's own code remains
  under GPL-3.0-or-later with the Section 7 additional terms in [`LICENSE`](LICENSE).

## Tidewater (ocean, beach, boat, whale and sea sounds)

Parts of the ocean and shore rendering (waves, foam, sand and underwater look), the boat
model (`content/default-packs/tidewater-boat/`), the humpback whale and the sea sound
recordings (`content/default-packs/tidewater-wildlife/`) are ported or exported from
[Tidewater](https://github.com/dgreenheck/tidewater), an open-source WebGPU ocean demo.
Its sea recordings are CC0 1.0 Freesound field recordings; their recordists are listed in
`content/default-packs/tidewater-wildlife/source/sound/CREDITS.md`.

```
MIT License

Copyright (c) 2026 DRG Software Solutions LLC

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## Thunder recordings (shipped in `assets/Mods/@OP_Thunder/AddOns/op_thunder.pbo`; THUNDER-SOUND)

The lightning storm's thunder is twelve clips cut by `scripts/default-content/make_thunder_bank.py` from
Freesound field recordings, every one released under [CC0 1.0](https://creativecommons.org/publicdomain/zero/1.0/)
(checked on each sound's page, 2026-11-22). Clip-by-clip list: `content/default-packs/thunder/source/CREDITS.md`.

| Freesound sound | Recordist | Title | Licence | Clip |
|---|---|---|---|---|
| [717907](https://freesound.org/people/TRP/sounds/717907/) | TRP | 230713 Thunder, close crack crash big, mixpre6 AT875r EM272s, Stratford ON 2am | CC0 1.0 | `near_1.ogg` |
| [574412](https://freesound.org/people/TRP/sounds/574412/) | TRP | Thunder big crack explosive close ms 77mel 190903 | CC0 1.0 | `near_2.ogg` |
| [717909](https://freesound.org/people/TRP/sounds/717909/) | TRP | 230724 Thunder, close crack light rain, mixpreroof, Toronto 5pm | CC0 1.0 | `near_3.ogg` |
| [585151](https://freesound.org/people/TRP/sounds/585151/) | TRP | 210828 Thunder, two big claps, urban, TORONTO 8pm | CC0 1.0 | `near_4.ogg` |
| [567945](https://freesound.org/people/TRP/sounds/567945/) | TRP | 200817 Thunder, pretty close crack 4pm | CC0 1.0 | `mid_1.ogg` |
| [576965](https://freesound.org/people/TRP/sounds/576965/) | TRP | Thunder, med clap, rain, Stratford, 10 | CC0 1.0 | `mid_2.ogg` |
| [717888](https://freesound.org/people/TRP/sounds/717888/) | TRP | 230812 Thunder, med crack, rain stops dry rolling, Stratford 9am | CC0 1.0 | `mid_3.ogg` |
| [717860](https://freesound.org/people/TRP/sounds/717860/) | TRP | 230626 Thunder, med cracks dry, roof, EM272s, Toronto 2am | CC0 1.0 | `mid_4.ogg` |
| [577317](https://freesound.org/people/TRP/sounds/577317/) | TRP | Thunder, dry distant rolling, field, NOTL, 2011 | CC0 1.0 | `far_1.ogg` |
| [717890](https://freesound.org/people/TRP/sounds/717890/) | TRP | 230823 Thunder, dry distant rolling, R-07 EM272s, Stratford 12pm | CC0 1.0 | `far_2.ogg` |
| [567728](https://freesound.org/people/TRP/sounds/567728/) | TRP | 200602 Thunder, distant rolling low-pass filter | CC0 1.0 | `far_3.ogg` |
| [717845](https://freesound.org/people/TRP/sounds/717845/) | TRP | 230405 Thunder DRY rolling distant low rumbles, roof, EM272s, Toronto | CC0 1.0 | `far_4.ogg` |

## 1.13 kazehana / akari road shader (ROAD-WEAR)

**kazehana** by SamG-Coder, https://github.com/SamG-Coder/kazehana, commit `d7be52c` (2026-11-23), **MIT**,
`crates/akari/shaders/road.glsl`. Its procedural road-wear layers -- resurfaced stretches of different age,
polished wheel paths, the long utility-cut patch, bites out of the edge with grit and dust, manhole covers with
their tar ring, worn edge paint, damp ruts -- were re-written in WGSL for
`engine/WgpuRenderer/rust/src/shaders/asphalt.wgsl` (`#ifdef ROAD_WEAR`, switch `WGR_ROAD_WEAR`), with its
constants as the starting point. **Not** taken: road.glsl's crack, repair-patch and pothole decals, which are
Fab / Quixel Megascans scans (Standard License, not redistributable); the cracks and potholes here are procedural
(Voronoi grooves with a normal; potholes with their own height field, normal and parallax march).

```
MIT License

Copyright (c) 2026 SamG-Coder

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

Also consulted, no code taken: Sebastien Lagarde, "Water drop 3b - Physically based wet surfaces" (2013,
https://seblagarde.wordpress.com/2013/04/14/water-drop-3b-physically-based-wet-surfaces/) for the porosity /
darkening / gloss model of `shaders/rain_wet.wgsl` (`WGR_RAIN_WET_SURFACES`); the idea of beaded and running drops
on glass is the one Martijn Steinrucken's Shadertoy "Heartfelt" popularised (CC BY-NC-SA 3.0, so nothing of its
code is used; `rain_glass_drops` is written from scratch).

## 1.14 VBS1 Remastered (renderer techniques, VBS1R-FOG-SHADOW)

**VBS1 Remastered**, a modified Poseidon engine (the VBS1 Remastered authors), GNU General Public License v3.0 or
later with Bohemia Interactive's additional Section 7 terms -- identical to this project's [LICENSE](LICENSE), so
no further notice is required. Its renderer is GL 3.3 / GLSL; techniques were re-written for the wgpu renderer,
no code was copied.

| Fork commit | Technique | Here |
|---|---|---|
| `1627182` (1.8.6, "no shadows through fog") | the fog layer between a point and the sun dims the direct sun, so every shadow fades with it; grass dimmed the same way | grass only (`grass.wgsl` `grass_sun_open`, `frame.wgsl` `fog_sun_reach_agl`, switch `WGR_FOG_SHADOW`, default off): the ground and objects already took the layered fog's sun transmittance (`fog_sun_reach`) |

Compared and not ported, because the renderer already had the same or more: the terrain horizon map (`cb95513`;
ours is the marched terrain sun-shadow ceiling mask, `terrain_sun_shadow`), the screen-door LOD-band cross-fade
(`4e38344`; ours: TREE-LOD-FADE, LOD-TIMED-FADE and the grass rings' world-space hash dissolve) and the grass
cell size stepped by camera height (`b6060db`; our placement spacing never depended on the camera's height).

## 1.15 Earth Online (WW-FACADES, the shader's facades on the Whole World extrusions)

**Earth Online** (https://github.com/duolahypercho/earthonline, commit `8464619c`, 2026-12-02), Copyright its
authors, licensed under the **Apache License 2.0** (full text in [§1.4](#14-apache-license-20) above; its own
`NOTICE` file carries no further attribution text). Apache-2.0 code may be combined into this GPL-3.0-or-later work.

| Source | Ported | Here |
|---|---|---|
| `native/eo-render/src/far_box.wgsl` `fb_pulse_int`, `fb_pulse`, `fb_span` | the box-filtered pulse train (a periodic window term integrated over the pixel's footprint), translated with renamed identifiers | `shader3d.wgsl` `ww_pulse_int`, `ww_pulse`, `ww_span` |
| `far_box.wgsl` constants `FB_ROOM`, `FB_BLIND_ALBEDO`, `FB_SPANDREL` | three linear albedo values (room behind a pane, a white blind, a curtain-wall spandrel) | `WW_ROOM`, `WW_BLINDS`, `WW_SPANDREL` |
| `far_box.rs` / `far_box.wgsl` (idea) | a footprint box drawn as a facade by the shader from per-building words in its vertices, with no texture | `EarthBuildingStream.cpp` `ChooseFacade` / `MarkWall`, `shader3d.wgsl` `ww_facade` (written here, not copied) |

Changes: the facade words are carried in the vertex tangent / binormal instead of Earth Online's packed vertex
bytes; the kinds, storeys and bays are chosen from OSM / Overture tags instead of Earth Online's San Francisco
archetype planner.

## 1.16 mrdoob/codevember-2026 (MIRAGE, WGR_MIRAGE)

**codevember-2026** by mrdoob, https://github.com/mrdoob/codevember-2026 (a different repository from the
acher249 project of section 1.9). Licence: MIT. Only the idea and the shape of the mask are used, from day 15
(`15/post-processing.js`, "inferior mirage"); the code there is three.js TSL and is re-written here in WGSL.

| File | What comes from it |
|---|---|
| `heat_haze_mask.wgsl` (blue channel), `tonemap.wgsl` `mirage_sample` | the mirage mask: a grazing-angle band set by a Snell's-law thermal criterion (surface 303 K + up to 50 K, the air cooling with height, a widened band scale), times a far-ground distance fade (smoothstep(25, 65 m) and 1 - smoothstep(10 km, 24 km)), a level-ground mask, an in-frame mask and a sun-height heat term (smoothstep(0, 0.22, sin sun elevation)); the mirrored image is read from the already rendered frame instead of a second planar capture |

MIT License

Copyright (c) 2026 mrdoob

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit
persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

## 1.17 cloud-surfing (CLOUD-ORIENT, CLOUD-VIS, CLOUD-WORLEY)

**cloud-surfing** (https://github.com/Aureliengmz/cloud-surfing, commit `3a86fb1`, a single `index.html` with its shaders
inline), Copyright (c) 2026 Lumaris, licensed under the **MIT License**. MIT code may be combined into this
GPL-3.0-or-later work; the notice below is kept with the ported code.

| Source (`index.html`) | Ported | Here |
|---|---|---|
| ~2318 (`gN`) | surface orientation from the first sun tap against the local density, scaling the sun term | `sky.wgsl` `march_clouds` (`CLOUD_ORIENT`, `WGR_CLOUD_ORIENT`) |
| ~2330 (`vis`) | skylight visibility from the cloud above, `exp(-1.5 Cu)` | `sky.wgsl` `march_clouds` (`CLOUD_VIS`, `WGR_CLOUD_VIS`) |
| ~1190-1316 (`hash33`, `gnoise`, `worley`, `pfbm`, `wfbm`, `bub`, `FS_SHAPE`, `FS_DET`, `nrm`, `dnrm`) | the Perlin-Worley cloud shape and the bubble detail volume with the Schneider remap, rewritten from GLSL to Rust | `engine/WgpuRenderer/rust/src/sky/cloud_worley.rs` (`WGR_CLOUD_WORLEY`) |

```
MIT License

Copyright (c) 2026 Lumaris

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## Additional renderer and physics components

The vendored meshoptimizer implementation is pinned in
`thirdparty/meshoptimizer-clod/PIN.json`. Its full license remains in
`thirdparty/meshoptimizer-clod/LICENSE.md` and must accompany distributions.
The vcpkg manifest also resolves Box3D, glslang, sse2neon and zstd. Preserve the
copyright files installed by their pinned ports, including modified OpenAL Soft
source notices. This source notice file does not replace a binary dependency
license inventory. Renderer Cargo dependencies are pinned by the workspace
`Cargo.lock`; include their applicable licenses in binary distributions.

### AMD FidelityFX Super Resolution 1

The WGSL implementation in `engine/WgpuRenderer/rust/src/fsr1.wgsl` is ported
from AMD FidelityFX `ffx_fsr1.h` and `ffx_a.h`:
https://github.com/GPUOpen-Effects/FidelityFX-FSR/tree/master/ffx-fsr

```
Copyright (c) 2021 Advanced Micro Devices, Inc. All rights reserved.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
```

### ONNX Runtime C API headers

`thirdparty/onnxruntime/include/` holds the three unmodified C API headers of ONNX Runtime 1.31.0
(https://github.com/microsoft/onnxruntime), MIT License, Copyright (c) Microsoft Corporation. The full
licence text is in `thirdparty/onnxruntime/LICENSE`. The runtime DLL is not part of this repository.

### Fab packs (`content/fab-packs/`)

The compiled packs `@OP_FabForest`, `@OP_FabSnow`, `@OP_FabGround`, `@OP_FabBuildings` and `@OP_FabTrees` contain
content licensed from Fab (https://www.fab.com) under the Fab Standard License and the Fab End User License Agreement
(https://www.fab.com/eula). They are **not** covered by this project's GPL licence. Each pack's `LICENSE-FAB.md` lists
the listings and sellers it uses and the terms: use only as part of Open Poseidon Engine, no extraction, conversion or
reuse on their own.
