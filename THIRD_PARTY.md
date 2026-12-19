# Third-party notices and credits

## Included references to ps3recomp source

The adaptation scripts match portions of upstream source text and apply changes to a private copy during the build. The following notice covers material from [ps3recomp by Ned Heller / sp00nznet and contributors](https://github.com/sp00nznet/ps3recomp/tree/e85647a33ce5f9391788f0e3f52ab395a7fe6a89). Its MIT license applies to the upstream material only. See the [project notice](NOTICE.md) for the scope of this distribution.

```text
MIT License

Copyright (c) 2026 Ned Heller / sp00nznet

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

## Fetched separately during a local build

[The package manifest](tools/deps.py) pins the downloads and their SHA-256 digests. [The target definition](tools/target.py) pins the SDK. The source release excludes dependency archives and checkouts. Review each project's license files and component-specific notices in the private workspace.

| Project | Version or commit | Upstream notice |
| --- | --- | --- |
| ps3recomp | `e85647a33ce5f9391788f0e3f52ab395a7fe6a89` | [LICENSE](https://github.com/sp00nznet/ps3recomp/blob/e85647a33ce5f9391788f0e3f52ab395a7fe6a89/LICENSE) |
| Vulkan-Headers | `v1.4.341` | [LICENSE.md](https://github.com/KhronosGroup/Vulkan-Headers/blob/v1.4.341/LICENSE.md) |
| glslang | `16.1.0` | [LICENSE.txt](https://github.com/KhronosGroup/glslang/blob/16.1.0/LICENSE.txt) |
| SPIRV-Tools | `262bdab48146c937467f826699a40da0fdfc0f1a` | [LICENSE](https://github.com/KhronosGroup/SPIRV-Tools/blob/262bdab48146c937467f826699a40da0fdfc0f1a/LICENSE) |
| SPIRV-Headers | `b824a462d4256d720bebb40e78b9eb8f78bbb305` | [LICENSE](https://github.com/KhronosGroup/SPIRV-Headers/blob/b824a462d4256d720bebb40e78b9eb8f78bbb305/LICENSE) |
| SDL3 | `3.4.22` | [LICENSE.txt](https://github.com/libsdl-org/SDL/blob/release-3.4.22/LICENSE.txt) |

## Technical references

The [RPCS3 SPURS definitions](https://github.com/RPCS3/rpcs3/blob/master/rpcs3/Emu/Cell/Modules/cellSpurs.h), [scheduler](https://github.com/RPCS3/rpcs3/blob/master/rpcs3/Emu/Cell/Modules/cellSpurs.cpp) and public API identifiers informed the compatibility work. Credit for the timing and motion blur locations goes to illusion and for the wide camera location to Virjoinga in the [RPCS3 patch database](https://rpcs3.net/compatibility?patch&api=v1&v=1.2). No RPCS3 binary or game patch database is bundled. Windows, Visual Studio, 7-Zip, Python and GPU drivers are installed separately and remain subject to their own terms.
