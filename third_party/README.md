# Native dependencies

The `native/` prefix supplies C/C++ headers and native libraries for Linux x86-64.
The project links directly to these libraries. Keep the library symbolic links
when copying or extracting the package. GMP's C++ wrapper is linked
statically; its arithmetic engine and the other mathematical libraries are
shared libraries.

| Component | Version | Included artifact provenance |
| --- | --- | --- |
| FLINT | 3.6.0 | Official release headers; unchanged shared library from the python-flint 0.9.0 native dependency bundle |
| GMP | 6.3.0 | Unchanged shared library from that bundle; Ubuntu `libgmp-dev` headers and C++ wrapper archive |
| MPFR | 4.2.2 | Unchanged shared library from that bundle; official release header |
| Z3 | 5.1.0.0 | Native headers and shared library from the z3-solver 5.1.0.0 distribution |
| nlohmann JSON | 3.12.0 | Official single-header release |

FLINT's public configuration header was generated from its official 3.6.0 source
for this Linux x86-64 environment. Distribution names above identify the sources
of the bundled native artifacts; only their listed C/C++ components are required.

## Upstream sources and notices

- FLINT: https://github.com/flintlib/flint/releases/tag/v3.6.0
- GMP: https://gmplib.org/download/gmp/gmp-6.3.0.tar.xz
- MPFR: https://www.mpfr.org/mpfr-4.2.2/mpfr-4.2.2.tar.xz
- Z3: https://github.com/Z3Prover/z3/releases/tag/z3-5.1.0
- nlohmann JSON: https://github.com/nlohmann/json/releases/tag/v3.12.0

FLINT's notices are in `native/COPYING` and `native/COPYING.LESSER`. GMP and MPFR
notices, including Ubuntu packaging attribution, are in `notices/`. Z3 and
nlohmann JSON retain their MIT notices there. `notices/PROBABLY-LICENSE` preserves
the Apache-2.0 attribution for the pGCL grammar consulted in implementing the
frontend. These notices remain applicable to the corresponding upstream material.

## Building with local native dependencies

Install compatible FLINT, GMP with GMPXX, MPFR and Z3 development libraries and
the nlohmann JSON header. Build this project using CMake 3.20 or later and a
C++20 compiler:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
    -DREDIP_NATIVE_PREFIX=/absolute/native/prefix
cmake --build build -j4
cmake --install build --prefix "$PWD"

cmake -S baseline -B build-baseline -DCMAKE_BUILD_TYPE=Release \
    -DREDIP_NATIVE_PREFIX=/absolute/native/prefix
cmake --build build-baseline -j4
cmake --install build-baseline --prefix "$PWD/baseline"
```

The prefix should contain `include/` and `lib/`; standard installed dependency
locations are also searched. Use a fresh build directory when changing the
dependency prefix. The installation commands update the executables used by the
experiment scripts. Shared libraries may be replaced by compatible locally built
versions; the versions above are the supplied configuration. The bundled headers
and libraries are specific to Linux x86-64. Other architectures require a complete
matching dependency prefix. The process watchdog also requires Linux.

The baseline's separate `baseline/third_party/python/` directory contains the
original SymPy 1.14.0 and mpmath 1.3.0 wheels, including their licenses. Its
positivity adapter imports these wheels directly under Python 3.9 or later; no
Python package installation is required.
