# TinyGL port for JapOS

TinyGL 0.4.1 by Fabrice Bellard, the latest official release
(March 5, 2022), from https://bellard.org/TinyGL/

Release archive: `TinyGL-0.4.1.tar.gz`
SHA-256: `b314f019a778d583a3778cb14bcc2a57626a8f866cbed0693705bb1bb785b16f`

License: MIT. Version 0.4.1 changed the license to MIT; the complete
text is preserved unmodified in `LICENSE`, and the copyright and
permission notices in the upstream sources are preserved unchanged.
The MIT license has no source-disclosure or relink obligation, but
JapOS ships the complete upstream source in this directory and in the
`tinygl` package source tree anyway.

Layout:

- `include/GL/` and `src/` are the upstream files, unmodified except
  one Latin-1 comment character in `src/zmath.c` re-encoded as UTF-8
  so the tree can be published through the UTF-8 snapshot push. `README.upstream`, `Changelog` and `LIMITATIONS` are the
  upstream documents.
- `glue/japos_tgl.c` is JapOS code: the surface, damage conversion and
  the VirtioGPU/framebuffer/CPU present backends described in
  `docs/tinygl.md`.
- The X11 GLX (`src/glx.c`) and NanoX (`src/nglx.c`) layers are kept in
  the tree for completeness but are not compiled; JapOS has neither X11
  nor NanoX. Everything else, including `oscontext.c`, is compiled into
  `libTinyGL.a`.
- Endianness is selected by build flags
  (`-DBYTE_ORDER=1234 -DLITTLE_ENDIAN=1234 -DBIG_ENDIAN=4321`) because
  the JapOS libc has no `endian.h`; without them the upstream
  `#if BYTE_ORDER == BIG_ENDIAN` tests would silently pick the
  big-endian conversion paths on this little-endian system.

See `docs/tinygl.md` for the backend design, the libgui integration
API and the measured present numbers.
