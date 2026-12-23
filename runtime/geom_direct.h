// Covered mesh pieces computed straight from guest memory (geom_direct.cpp; layout: GEOMETRY_JOB.md, "Straight from
// guest memory"). Used by hle_geom.cpp Pool::run_job.
#pragma once
#include "kernel.h"

#if defined(__AVX2__) && defined(__FMA__)
#define GEOM_DIRECT 1   // (the build without AVX2 keeps the job in the local store)
#else
#define GEOM_DIRECT 0
#endif

struct GeomDirectIn {
    const u8 *P, *M;       // op14's 0x68 bytes; op15's matrix or null
    const u8 *pos, *tri;   // big-endian float3 positions, u16 triangles
    u32 nv, ntri;
};
struct GeomPiece {
    GeomDirectIn in;
    const u8* par;   // the parameter block (0x30 bytes)
    u32 kept;        // triangles left after the cull
};
struct GeomDone { u32 B, idx, kick; };   // a completion: in-order line, job index, kick value

constexpr u32 GEOM_DIRECT_MAX_TRI = 5000, GEOM_DIRECT_MAX_VERT = 0x4000;
struct GeomDirectWork {   // scratch of one worker
    alignas(64) __m128 vert[GEOM_DIRECT_MAX_VERT + 8];
    alignas(64) u8 tris[GEOM_DIRECT_MAX_TRI * 6 + 64];
};

// The job of a queue entry (words 0 and 1) as a piece; false: not the covered form.
bool geom_direct_parse(u32 e0, u32 e1, GeomPiece& d);
// The kept triangles, as the big-endian indices the job puts into the ring, to w.tris. False: an index past the vertices.
bool geom_direct_cull(GeomPiece& d, GeomDirectWork& w);
// The piece's RSX commands (bs bytes) for indices at ring offset off; false when they do not fit.
bool geom_direct_block(u8* c, u32 bs, u32 off, u32 count);

// In-order completions of SPU k. A job that cannot complete yet is parked instead of waited for.
class GeomDoneQueue {
public:
    void add(u32 k, const GeomDone& d);
    void flush(u32 k, bool all);   // all: waits until the queue is empty
    bool empty() const { return !n; }
    u32 oldest() const { return e[0].idx; }   // (not empty)
    u64 parked = 0;
private:
    GeomDone e[64];
    u32 n = 0;
};
// Ring space, indices, commands and completion of a culled piece. False before any side effect (the ring has no room).
bool geom_direct_finish(GeomDoneQueue& q, const GeomPiece& d, const GeomDirectWork& w, u32 k, u32 idx);
