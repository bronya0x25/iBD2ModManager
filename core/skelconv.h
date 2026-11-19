// skelconv.h -- Spine skeleton converters in the dylib: 4.1 JSON -> 4.1 binary (.skel, 0.6.12) and 4.1 binary -> 4.2 binary
// (0.8.1). No dependencies beyond libc, so regtest/run.sh compiles it on its own next to the Python tools it mirrors
// (tools/spine_json2skel.py, tools/spine_skel41to42.py).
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

// Converts the bytes of a Spine 4.1 binary skeleton to Spine 4.2 binary: the byte-identical port of
// tools/spine_skel41to42.py. Returns 0 with a malloc'd *out of *outlen bytes; 2 when the 4.2 binary cannot carry the
// skeleton (a mesh whose triangle count no hull count describes); 1 when the input is not a Spine 4.1 binary skeleton or
// is broken (cut short, an unknown type, bytes left over). Nothing is allocated for the caller on 1 or 2. `err` (may be
// NULL) gets the reason; `restated` (may be NULL) gets the number of meshes whose hull count was restated; `peak` (may be
// NULL) gets the bytes the conversion held at most, besides the input.
// The input is not trusted: a damaged file gives 1 (or 0 or 2 when it still reads as a skeleton). A real skeleton comes
// out a little smaller and costs its own size plus a sixteenth while it is converted. No input makes an output of more
// than three times its size, and a file built to cost memory costs less than nine times its size in all. Unlike the
// Python tool it gives 1 for an input of 2 GiB or more, and for one whose skin and event names, written in place at
// every use, would add more than the input's own size.
SKELCONV_API int bd2_skel_41to42(const unsigned char *skel, size_t n, unsigned char **out, size_t *outlen,
                                 char *err, size_t errcap, int *restated, size_t *peak);

// The Spine version a skeleton file names, as major * 100 + minor (401 for 4.1.x, 402 for 4.2.x), or 0 when it names
// none. A binary skeleton says it after its 8-byte hash, a JSON skeleton in "skeleton": { "spine": "..." }. `is_json`
// (may be NULL) says which of the two the bytes are (JSON = the first byte after an optional UTF-8 BOM and white space
// is '{', unless a version follows the first 8 bytes the way a binary skeleton writes it: a binary skeleton whose hash
// begins with '{'). The head of a file is enough: a JSON's version is found when its "spine" key lies in the bytes given.
SKELCONV_API int bd2_skel_version(const unsigned char *data, size_t n, bool *is_json);
#endif
