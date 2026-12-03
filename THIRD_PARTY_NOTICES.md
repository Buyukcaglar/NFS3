# Third-party notices

This port's own code (the lifter in `tools/`, the runtime and platform layers in `src/`) is written for this
project. Some of it follows the documented behaviour of the projects below. The game itself, its data and the
code translated from its executable belong to their owners; they are built locally from the user's own disc and
are never part of this repository.

## AZHP — Americus Maximus

<https://github.com/americusmaximus/AZHP>

The native renderer driver (`src/thrash/thrash.c`) follows AZHP's reimplementation of the Modern Patch DX7
renderer module: entry points, state numbers, texture and vertex formats. The native sound module
(`src/sound/eacsnd.c`) follows AZHP's DirectSound 5 module: the mixer callbacks and the order of service calls.

```
MIT License

Copyright (c) 2023 Americus Maximus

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

## nfs3-re — melroy89

<https://github.com/melroy89/nfs3-re>, Apache License 2.0

Used as a reference for function names, structure layouts and subsystem notes of the Modern Patch 1.6.1
executable while finding addresses such as the race resolution settings. No code from it is included.

## Modern Patch v1.6.1

The port's input is the Modern Patch's `nfs3.exe`, translated on the user's machine. The patch is not
redistributed by this repository.

## mbedTLS — The Mbed TLS Contributors

<https://github.com/Mbed-TLS/mbedtls>, version 3.6.8, Apache License 2.0 (the release is dual-licensed
Apache-2.0 OR GPL-2.0-or-later; this port uses it under Apache-2.0).

Compiled into every build for the TLS connection to the online lobby (`src/online/tls.c`, configured by
`src/online/tls_config.h`). `tools/fetch_deps.py` downloads the release and checks its published SHA-256; the
source is not kept in this repository. The full licence text is in the release (`LICENSE`); a package that
ships this port must include it with these notices.

## ISRG root certificates — Internet Security Research Group

`src/online/ca_roots.h` holds ISRG Root X1, X2, YE and YR as published at
<https://letsencrypt.org/certificates/>, the roots the nfs3.xyz lobby's certificate chains to.

## nfs3.xyz lobby — interoperability only

The online mode speaks to the public nfs3.xyz lobby (by Marcin Zadka, <https://github.com/mrz944/nfs3-web>).
No code from that project is used; the client in `src/online/online.c` was written from the lobby's observed
message exchange, and identifies itself with its own build tag so it is never put in a race with the
browser version.

## Libraries shipped with the Windows release

The Windows program is linked against these MSYS2 UCRT64 libraries, shipped unmodified as DLLs beside
`nfs3.exe`; their licence texts are in the release zip's `LICENSES/` folder.

| DLL | Project | Licence |
|---|---|---|
| `SDL2.dll` | sdl2-compat <https://github.com/libsdl-org/sdl2-compat> | zlib |
| `SDL3.dll` | SDL 3 <https://libsdl.org> | zlib |
| `libepoxy-0.dll` | libepoxy <https://github.com/anholt/libepoxy> | MIT |
| `libwinpthread-1.dll` | MinGW-w64 winpthreads <https://www.mingw-w64.org> | MIT and ZPL 2.1 |
| `libiconv-2.dll` | GNU libiconv <https://www.gnu.org/software/libiconv/> (used by SDL 3) | LGPL 2.1 or later; the library is dynamically linked and may be replaced with any compatible build; its source is at the address given |
