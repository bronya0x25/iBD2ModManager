// skelconv.h -- Spine 4.1 JSON skeleton -> Spine 4.1 binary (.skel), in the dylib (0.6.12). No dependencies beyond libc,
// so regtest/run.sh compiles it on its own next to the Python tool it mirrors (tools/spine_json2skel.py).
#ifndef BD2_SKELCONV_H
#define BD2_SKELCONV_H
#include <stddef.h>
#include <stdbool.h>

#define SKELCONV_API __attribute__((visibility("hidden")))

// Converts the bytes of a Spine 4.1 JSON skeleton (a UTF-8 BOM is skipped) to Spine 4.1 binary: the byte-identical port
// of tools/spine_json2skel.py. Returns 0 with a malloc'd *out of *outlen bytes; 2 when the skeleton
// uses something the binary format cannot carry (a version other than 4.1, a clipping attachment without an end slot, a
// default skin with bones or constraints, a second root bone, a mesh index above 65535, skins as an object: keep the
// JSON); 1 on broken input (bad JSON, a reference to a bone or slot that does not exist, ...). Nothing is allocated for
// the caller on 1 or 2. `err` (may be NULL) gets the reason; `peak` (may be NULL) gets the bytes the conversion held at
// most, besides the input, for the bake's memory accounting. `nonessential` keeps the editor-only data (bone and
// attachment colors, mesh edges and size, fps, image and audio paths), like the Python tool's default.
SKELCONV_API int bd2_skel_convert(const unsigned char *json, size_t n, bool nonessential, unsigned char **out, size_t *outlen,
                                  char *err, size_t errcap, size_t *peak);
#endif
