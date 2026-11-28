# polygon-step-reader

A small shared library that reads STEP files with [Open CASCADE Technology](https://dev.opencascade.org/) (OCCT) and
reports what OCCT finds through a plain C interface. [Polygon](https://polygonjs.com) loads it at run time to check the
STEP files it writes, and later to read the STEP files its users open.

It is a few hundred lines of C++ around OCCT's STEP reader, with OCCT linked statically inside one file per platform:

| platform | file |
| --- | --- |
| linux | `libpolygon_step_reader.so` |
| macOS | `libpolygon_step_reader.dylib` |
| Windows | `polygon_step_reader.dll` |

## What it does

`include/polygon_step_reader.h` is the whole interface. Three calls:

- `polygon_step_reader_layout_version`: the version of the header the library was built with. A host uses the
  library only when it matches its own.
- `polygon_step_reader_occt_version`: the OCCT version inside it.
- `polygon_step_reader_check`: takes a file's bytes, reads them with OCCT's `STEPControl_Reader`, and fills a plain C
  struct: whether OCCT's `BRepCheck_Analyzer` finds the shape valid, the counts of solids, shells, faces, edges and
  vertices, the volume and area OCCT's `BRepGProp` measures, the length unit they are in (OCCT converts to the
  millimetre by default), and an error code with a short message.

No OCCT type crosses the interface, and every C++ exception is caught inside it.

## Licence

- The library is licensed under the GNU Lesser General Public License version 2.1 with the Open CASCADE exception
  version 1.0, OCCT's own terms: `LICENSE`.
- The header `include/polygon_step_reader.h` is licensed under the MIT licence (`LICENSE-HEADER`), so a program of any
  licence can include it.
- This repository holds no OCCT source. The build fetches OCCT's source at a pinned release tag and checks its SHA-256
  (both at the top of `scripts/build`).

This product uses facilities provided by the Open CASCADE Technology software.

## How to build it

Needs CMake 3.21 or later, a C++17 compiler, Python 3, `curl` and `tar` (and on Windows, Visual Studio 2022 and a bash
shell such as Git Bash).

```bash
sudo install -d -o "$USER" /opt/vendor
git clone <this repository> /opt/vendor/polygon-step-reader
/opt/vendor/polygon-step-reader/scripts/build
```

On Windows, clone to `C:\work\polygon-step-reader` and run `scripts/build` from Git Bash.

Build from those neutral paths, never from a home directory: compilers record the paths they are handed, and the
build refuses a file that names a personal directory. The script:

1. fetches OCCT's source at the pinned tag into `build/download/` and checks its SHA-256;
2. builds OCCT static, with only the toolkits the reader needs, into `build/occt-install/` (the first build takes a
   while; later ones reuse it);
3. builds the library and copies it into `build/output/<platform>/`;
4. checks it (`scripts/check_library.py`): no personal path inside, only the three calls exported, no OCCT shared
   library loaded, and the library loads and refuses bytes that are not STEP. It writes `SHA256SUMS` beside it.

Logs are in `build/logs/`. The CI (`.github/workflows/build.yml`) runs the same script on the three platforms and
publishes the files and one `SHA256SUMS` to the release of each `v*` tag.

## How to replace the library in Polygon

The LGPL lets you use your own build of this library, modified or not, in place of the one Polygon ships. Polygon's
releases do not carry the library yet: today only Polygon's own tests load it. Once a release carries it:

1. Build it as above, from this repository or your own copy of it.
2. Put the file beside the Polygon executable, under the same name, in place of the one there.
3. Polygon loads it at the next start, provided its layout version matches the one Polygon expects. A library
   with another layout version is refused by name, never loaded.

Polygon will look for the library beside its executable only, never on a search path, so a file planted elsewhere is
not loaded.
