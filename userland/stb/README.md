# stb_image

`stb_image.h` in this directory is the unmodified upstream single-header
image loader from the stb collection, used by the JapOS graphical
interface to decode PNG icons and JPEG wallpapers.

- Upstream: https://github.com/nothings/stb
- File: `stb_image.h`, version 2.34
- Commit: `21866938dc8288aec83f31bb02e655a0d3847cd7`
- SHA-256: `dfc2aadda6295f67f677587773f25e5bf8c8ad427ed0db7c518525c91e72e020`

stb_image is dual licensed: it is available under the MIT License or as
public domain (Unlicense), at the user's choice. JapOS uses it under the
MIT License. The complete license text is preserved at the end of
`stb_image.h` itself, and the component is also listed in the `NOTICE`
file at the repository root. No upstream code has been modified; all
JapOS-specific choices are made through the header's own configuration
defines at the include site.

## Using it with the JapOS libc

The JapOS libc has no `math.h`, and stb_image includes it for the HDR and
linear-float code paths, so those paths must be turned off. Define the
following before including the header in the one translation unit that
provides the implementation:

```c
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_THREAD_LOCALS
#define STBI_NO_SIMD
#include "stb_image.h"
```

`STBI_NO_LINEAR` and `STBI_NO_HDR` are required: without them compilation
fails with `math.h file not found`, and the `pow`/`ldexp` calls they gate
have no implementation in the JapOS libc. `STBI_NO_THREAD_LOCALS` avoids
`__thread` storage, which JapOS userland does not support, and
`STBI_NO_SIMD` keeps the decoder on the portable C path. With these
defines the header compiles with the regular `USER_CFLAGS` and links
against `crt0.o` and `libc.a`; `stbi_load` works through the libc
`fopen`/`fread`/`fseek`/`ftell`/`fclose`, so no `STBI_NO_STDIO` is
needed. Other translation units that only need the declarations include
the header without `STB_IMAGE_IMPLEMENTATION` but with the same
`STBI_NO_LINEAR`/`STBI_NO_HDR` defines so the declared API matches.
