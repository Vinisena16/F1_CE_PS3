// Index lists and raw vertex regions, written once for both renderers: this file is included in each one's anonymous
// namespace, after these are defined:
//   u8* ring_alloc(u32 bytes, ptrdiff_t* off)                  space in the stream ring
//   ptrdiff_t idx_stream(const u32* data, u32 n)               a list used by this draw only
//   u32* idx_stream_space(u32 n, ptrdiff_t* off)                space for such a list, written in place (or nullptr)
//   bool idx_store(const u32* data, u32 n, u32& off, u32& bytes)   a cached list in the index arena
//   void heap_copy_begin(), void heap_copy(ptrdiff_t ring_off, u32 heap_off, u32 n)   stream ring -> vertex heap
//   BlockHeap g_heap, g_iheap; constexpr bool LINE_LOOP_AS_STRIP; constexpr u32 RING_SEG (stream ring segment size)

// debug (F1CE_STALE_CHECK=1): a draw whose vertex region, index region or list (or texture) is not hashed again - checked
// earlier in the frame, or a sparse check - compares the guest memory with the data it uses and logs a difference: a
// draw with old data (at most 100 lines)
inline bool stale_check() { static const bool v = getenv("F1CE_STALE_CHECK") != nullptr; return v; }
inline bool stale_log() { static u32 n = 0; return n++ < 100; }

struct IdxEntry {
    u32 off = ~0u, bytes = 0;   // block in the index arena (~0u: none)
    u64 hash = 0; u32 count = 0, min_v = 0, max_v = 0; u64 last_change = 0, last_frame = 0;
    u32 id_src = 0, id_count = 0, id_flags = 0;
    u64 seen_frame = 0;   // as VtxEntry::seen_frame
    u64 checked_frame = ~0ull;
};
std::unordered_map<u64, IdxEntry> g_idx_cache;   // converted index lists (see draw())
// Index regions: the raw index buffer (byte-swapped, restart index marked) converted over a range that grows to cover
// the draws, which then draw at an offset with base vertex -min_v instead of rebuilding and rebasing their own list
// (sub-ranges of static index buffers change with the camera; ~500k indices were rebuilt per frame)
struct IdxRegion {
    u32 off = ~0u, bytes = 0;   // block in the index arena
    u32 ea = 0, flags = 0, first = 0, count = 0;
    u64 hash = 0, checked_frame = ~0ull, last_frame = 0, last_change = 0;
    ww::Watch watch;
    u32 changes = 0;   // content changes seen: rewritten (ring) buffers go back to per-draw lists
    std::vector<u32> cpu;                                   // converted indices (for min/max of sub-ranges)
    std::unordered_map<u64, std::pair<u32, u32>> minmax;    // (first << 32 | count) -> vertex range
};
std::unordered_map<u64, IdxRegion> g_idx_regions;

// Direct-mapped pointer caches in front of the maps above and g_raw_regions: a map lookup is two cache misses (the bucket
// array, then the node), and each draw looks up an index region or list and a raw region per attribute group (the
// largest costs of draw() in the renderer's profile, 2026-11-25). Node pointers stay valid until their entry is erased,
// which clears its slot (or the whole cache).
template <class V> struct PtrCache {
    static constexpr u32 N = 16384;
    struct Slot { u64 key; V* v; };
    // the keys looked up last, in front (a draw mostly uses the buffers of the draws before it): the 256 KB table below
    // missed the cache on most lookups (~4% of the renderer thread)
    Slot recent[8] = {};
    Slot slot[N] = {};
    template <class Map> V& get(Map& m, u64 key) {
        Slot& r = recent[(key >> 14) & 7];
        if (r.key == key && r.v) return *r.v;
        Slot& e = slot[key & (N - 1)];
        if (e.key != key || !e.v) e = {key, &m[key]};
        r = e;
        return *e.v;
    }
    void drop(u64 key) {
        Slot& e = slot[key & (N - 1)];
        if (e.key == key) e.v = nullptr;
        Slot& r = recent[(key >> 14) & 7];
        if (r.key == key) r.v = nullptr;
    }
    bool has(u64 key) const {
        const Slot& r = recent[(key >> 14) & 7];
        const Slot& e = slot[key & (N - 1)];
        return (r.key == key && r.v) || (e.key == key && e.v);
    }
    void clear() { memset(recent, 0, sizeof(recent)); memset(slot, 0, sizeof(slot)); }
};
PtrCache<IdxEntry> g_idx_cache_ptr;
PtrCache<IdxRegion> g_idx_regions_ptr;

// drops entries not drawn for 120 frames from 1/slices of the map's buckets (cursor: the next bucket). The race keeps
// 50-120k index lists: one pass over all of them took 7-15 ms, so a frame missed its vblank every 2 s; called every
// frame with 60 slices, each entry is still looked at once every 60 frames. (erase never rehashes, so the buckets hold
// still during a slice; a rehash between frames only moves the cursor's place)
template <class Map, class Cache> void evict_slice(Map& m, Cache& cache, size_t& cursor, u32 slices) {
    const size_t nb = m.bucket_count();
    if (!nb || m.empty()) return;
    const size_t per = slices <= 1 ? nb : nb / slices + 1;
    static std::vector<u64> dead;
    dead.clear();
    for (size_t i = 0; i < per && i < nb; i++) {
        const size_t b = (cursor + i) % nb;
        for (auto it = m.begin(b); it != m.end(b); ++it)
            if (g_frame - it->second.last_frame > 120) dead.push_back(it->first);
    }
    cursor = (cursor + per) % nb;
    for (u64 k : dead) {
        auto it = m.find(k);
        heap_free(g_iheap, it->second.off, it->second.bytes);
        m.erase(it);
        cache.drop(k);
    }
}
void evict_index_caches(u32 slices) {
    static size_t regions_cursor = 0, lists_cursor = 0;
    evict_slice(g_idx_regions, g_idx_regions_ptr, regions_cursor, slices);
    evict_slice(g_idx_cache, g_idx_cache_ptr, lists_cursor, slices);
}

// Raw vertex data per buffer region (vertex pulling): as RegionEntry, but the guest bytes are copied unconverted
// into a heap block. Keyed by base address, stride and element size (the bytes a record's attribute occupies).
struct alignas(64) RawRegion {   // (the first 64 bytes: what a draw reads of a region checked earlier in the frame)
    u32 off = ~0u, bytes = 0;   // heap block
    u32 base_ea = 0, stride = 0, elem = 0, first = 0, count = 0;
    u64 checked_frame = ~0ull, last_frame = 0, last_change = 0;
    u64 hash = 0, seen_frame = 0;
    u64 sentinel = 0;   // sparse hash (one word per 256 bytes) taken with the last full hash of a large region; 0: none
    ww::Watch watch;
    bool partial = false;   // a change was seen that the sparse words did not show: always checked in full
};
std::unordered_map<u64, RawRegion> g_raw_regions;
// ~18000 lookups per frame over ~6500 regions (cleared when entries go)
PtrCache<RawRegion> g_raw_lookup;
RawRegion& raw_region(u64 key) { return g_raw_lookup.get(g_raw_regions, key); }

void evict_raw_regions() {
    g_raw_lookup.clear();
    for (auto it = g_raw_regions.begin(); it != g_raw_regions.end();)
        if (g_frame - it->second.last_frame > 120) {
            heap_free(g_heap, it->second.off, it->second.bytes);
            it = g_raw_regions.erase(it);
        } else ++it;
}

// the "rsx mem:" part common to both renderers: index lists / regions (with their host copies) and raw vertex regions
std::string shared_mem_report() {
    size_t host = g_idx_cache.size() * (sizeof(IdxEntry) + 32);
    for (const auto& [k, r] : g_idx_regions) host += sizeof(r) + 32 + r.cpu.capacity() * 4 + r.minmax.size() * 40;
    host += g_raw_regions.size() * (sizeof(RawRegion) + 32);
    char b[256];
    snprintf(b, sizeof(b), "index lists %zu + regions %zu, raw regions %zu (host ~%.1f MB) | vertex heap %.0f/%u MB, index arena %.0f/%u MB",
             g_idx_cache.size(), g_idx_regions.size(), g_raw_regions.size(), host / 1048576.0, g_heap.used / 1048576.0,
             g_heap.size >> 20, g_iheap.used / 1048576.0, g_iheap.size >> 20);
    return b;
}

// The vertex buffers of a draw. Attributes interleaved in one record share a region: the buffer is hashed and copied once,
// not once per attribute (va_fetch reads bytes at any offset). Same stride, and together they fit in a record.
// draw() works them out before it looks up its program and textures: the lookup slots (plan_attrs), then the regions
// (touch) are on their way into the cache by the time setup_attrs_gpu reads them.
struct AttrPlan {
    u32 group_ea[16], group_end[16], group_of[16], group_stride[16];
    u64 group_key[16];
    u32 ngroups = 0;
    bool fresh = false;   // made for this draw
    void touch() const {
        for (u32 g = 0; g < ngroups; g++) {
            const auto& s = g_raw_lookup.slot[group_key[g] & (g_raw_lookup.N - 1)];
            if (s.key == group_key[g] && s.v) __builtin_prefetch(s.v);
        }
    }
};
AttrPlan g_attr_plan;
void plan_attrs() {
    AttrPlan& p = g_attr_plan;
    const u32 input_mask = reg(0x1FF0);
    p.ngroups = 0;
    p.fresh = true;
    for (u32 i = 0; i < 16; i++) {
        u32 fmt = reg(0x1740 + i * 4);
        u32 type = fmt & 0xF, size = (fmt >> 4) & 0xF, stride = (fmt >> 8) & 0xFF;
        p.group_of[i] = 16;
        if (!size || !(input_mask & (1u << i)) || !stride || (fmt >> 16) > 1) continue;
        u32 off = reg(0x1680 + i * 4);
        u32 ea = location_to_ea(off & 0x7FFFFFFF, off >> 31);
        u32 end = ea + (type == 6 ? 4 : std::min(size, 4u) * (type == 2 ? 4 : type == 4 || type == 7 ? 1 : 2));
        u32 g = 0;
        for (; g < p.ngroups; g++) {
            if (p.group_stride[g] != stride) continue;
            if (std::max(end, p.group_end[g]) - std::min(ea, p.group_ea[g]) <= stride) break;
        }
        if (g == p.ngroups) { p.group_ea[g] = ea; p.group_end[g] = end; p.group_stride[g] = stride; p.ngroups++; }
        p.group_ea[g] = std::min(ea, p.group_ea[g]);
        p.group_end[g] = std::max(end, p.group_end[g]);
        p.group_of[i] = g;
    }
    for (u32 g = 0; g < p.ngroups; g++) {
        p.group_key[g] = mix64(((u64)p.group_ea[g] << 32) ^ (p.group_stride[g] << 8) ^ (p.group_end[g] - p.group_ea[g])) ^ 0x7f4a7c15ull;
        if (g_draw_fast) __builtin_prefetch(&g_raw_lookup.slot[p.group_key[g] & (g_raw_lookup.N - 1)]);
    }
}

// sets u_va for the attributes of this draw (vertices min_v .. max_v); the draw then uses base vertex 0
void setup_attrs_gpu(u32 min_v, u32 max_v, int* va) {
    u32 input_mask = reg(0x1FF0), nverts = max_v - min_v + 1;
    memset(va, 0, 64 * sizeof(int));
    struct Memo { u64 key, h; };
    Memo memo[16];
    u32 nmemo = 0;
    auto hash_of = [&](u32 ea, u32 n, bool fresh = false) {   // fresh: read now, not remembered from an earlier attribute
        u64 memo_key = ((u64)ea << 32) ^ n;
        for (u32 m = 0; m < nmemo && !fresh; m++) if (memo[m].key == memo_key) return memo[m].h;
        u64 th = dt_usec();
        u64 h = hash_range(gmem(ea), n, n > 65536 ? 64 : 8);
        g_prof.t_hash += dt_usec() - th;
        g_prof.hashed += n;
        if (nmemo < 16) memo[nmemo++] = {memo_key, h};
        return h;
    };
    // raw bytes into the stream ring: offset of the copy, or -1
    auto stream = [&](u32 ea, u32 n) -> long long {
        ptrdiff_t roff;
        u8* rp = ring_alloc(n, &roff);
        if (!rp) return -1;
        u64 tc = dt_usec();
        memcpy(rp, gmem(ea), n);
        g_prof.t_conv += dt_usec() - tc;
        return (long long)roff;
    };
    if (!g_attr_plan.fresh) plan_attrs();
    g_attr_plan.fresh = false;
    const auto& [group_ea, group_end, group_of, group_stride, group_key, ngroups, plan_fresh] = g_attr_plan;
    // the group's region: offset of record min_v in the vertex heap, or -1 (streamed); found once for all its attributes
    long long group_base[16];
    bool group_done[16] = {};
    for (u32 i = 0; i < 16; i++) {
        u32 fmt = reg(0x1740 + i * 4);
        u32 type = fmt & 0xF, size = (fmt >> 4) & 0xF;
        if (!size || !(input_mask & (1u << i))) continue;   // disabled: type 0
        u32 stride = (fmt >> 8) & 0xFF, freq = fmt >> 16;
        bool modulo = ((reg(0x1FC0) >> i) & 1) != 0;
        u32 off = reg(0x1680 + i * 4);
        u32 base_ea = location_to_ea(off & 0x7FFFFFFF, off >> 31);
        u32 elem = type == 6 ? 4 : std::min(size, 4u) * (type == 2 ? 4 : type == 4 || type == 7 ? 1 : 2);
        u32 rmin = min_v, rmax = max_v;
        if (freq > 1) {
            if (modulo) { rmin = 0; rmax = std::min(freq, nverts) - 1; } else { rmin = min_v / freq; rmax = max_v / freq; }
        }
        if (!stride) rmin = rmax = 0;
        u32 src = base_ea + rmin * stride, bytes = (rmax - rmin) * stride + elem;
        long long base = -1;   // byte offset of the attribute's record rmin
        bool in_ring = true;
        const u32 attr_ea = base_ea;
        if (stride && freq <= 1 && group_done[group_of[i]]) {   // (the group's region was found for an earlier attribute)
            if (group_base[group_of[i]] >= 0) {
                base = group_base[group_of[i]] + (attr_ea - group_ea[group_of[i]]);
                in_ring = false;
            }
        } else if (stride && freq <= 1) {
            const u32 g = group_of[i], base_ea = group_ea[g], elem = group_end[g] - base_ea;
            group_done[g] = true;
            group_base[g] = -1;
            const u64 key = group_key[g];
            RawRegion& re = raw_region(key);
            if (re.base_ea != base_ea || re.stride != stride || re.elem != elem) {
                heap_free(g_heap, re.off, re.bytes);
                re = RawRegion{};
                re.base_ea = base_ea; re.stride = stride; re.elem = elem;
            }
            if (re.last_frame != g_frame) re.last_frame = g_frame;   // (no store: the line stays clean)
            auto region_bytes = [&](u32 count) { return (count - 1) * stride + elem; };
            auto upload = [&](u32 first, u32 count) {   // a new block with records first .. first+count-1
                u32 n = region_bytes(count), ea = base_ea + first * stride;
                heap_free(g_heap, re.off, re.bytes);
                re.off = heap_alloc(g_heap, n);
                re.bytes = n;
                re.first = first; re.count = count;
                re.watch.at = 0;
                if (re.off == ~0u) return;
                u64 tc = dt_usec();
                heap_copy_begin();
                for (u32 done = 0; done < n;) {   // in pieces of at most one ring segment
                    u32 k = std::min(n - done, RING_SEG);
                    ptrdiff_t roff;
                    u8* rp = ring_alloc(k, &roff);
                    if (!rp) break;
                    memcpy(rp, gmem(ea + done), k);
                    heap_copy(roff, re.off + done, k);
                    done += k;
                }
                g_prof.t_conv += dt_usec() - tc;
                g_prof.conv_verts += count;
            };
            bool covers = re.off != ~0u && min_v >= re.first && max_v < re.first + re.count;
            if (covers) {
                // small regions that changed recently (ring buffers rewritten between draws) are checked every draw
                bool small = re.count * stride <= 16384 && g_frame - re.last_change < 60;
                const u32 n = region_bytes(re.count), ea = base_ea + re.first * stride;
                if (re.checked_frame != g_frame && re.watch.clean(ea, n)) {   // no store to its pages since its hash
                    re.checked_frame = g_frame;
                } else if (small || re.checked_frame != g_frame) {
                    const bool written = re.watch.written(ea, n);
                    const u64 watch = re.watch.begin(ea, n, g_frame - re.last_change, g_frame);
                    // Meshes over 64 KB that have not changed for 60 frames: on 7 frames of 8 (staggered) only a word per 256 bytes
                    // is compared (the full checks read ~6 MB per frame, memory-bound); a mesh streamed into the buffer
                    // rewrites nearly every line, so the sparse words see it in the same frame, anything else within 8.
                    // Not for buffers the CPU rewrites in part: the interface's vertices (51 KB buffers in video memory)
                    // change a few quads on a screen change or a team switch in the garage, the sparse words missed that
                    // and the menus drew old vertices for up to 7 frames (UI flashes, more often at 60 fps, where 60
                    // frames are 1 s). Such a change, once seen, keeps a region on full checks (partial).
                    static const u32 sparse_min = getenv("F1CE_VTX_SPARSE_MIN") ? (u32)atoi(getenv("F1CE_VTX_SPARSE_MIN")) : 65536;   // debug
                    bool sparse_ok = false;
                    if (!watch && !written && n > sparse_min && re.sentinel && !re.partial && g_frame - re.last_change > 60 && (g_frame + (key >> 7)) % 8 != 0) {
                        u64 th = dt_usec();
                        sparse_ok = (hash_range(gmem(ea), n, 256) | 1) == re.sentinel;
                        g_prof.t_hash += dt_usec() - th;
                        g_prof.hashed += n / 32;
                        if (stale_check() && sparse_ok && hash_of(ea, n) != re.hash && stale_log())
                            LOG_W("stale check: vertex region %08x (%u bytes) changed, the sparse check missed it (frame %llu, last change %llu)",
                                  ea, n, (unsigned long long)g_frame, (unsigned long long)re.last_change);
                    }
                    if (!sparse_ok) {
                        u64 h = hash_of(ea, n, watch != 0);
                        const u64 sentinel = n > 16384 ? hash_range(gmem(ea), n, 256) | 1 : 0;
                        if (h != re.hash) {
                            upload(re.first, re.count); re.hash = h; g_prof.conv_changed += re.count; re.last_change = g_frame;
                            if (sentinel && sentinel == re.sentinel) re.partial = true;
                        } else re.watch.keep(watch, ea, n);
                        re.sentinel = sentinel;
                    }
                    re.checked_frame = g_frame;
                } else if (stale_check()) {   // hashed by an earlier draw of this frame
                    if (hash_of(ea, n) != re.hash && stale_log())
                        LOG_W("stale check: vertex region %08x (%u bytes) changed since its check earlier in frame %llu", ea, n, (unsigned long long)g_frame);
                }
            } else if (re.off == ~0u && re.seen_frame && re.seen_frame != g_frame) {
                // seen in an earlier frame: give the region its own block
                re.hash = hash_of(base_ea + min_v * stride, region_bytes(nverts));
                upload(min_v, nverts);
                re.checked_frame = re.last_change = g_frame;
                g_prof.conv_new += nverts;
            } else if (re.off != ~0u) {
                // grow to the union when the ranges are close, else start over at this draw's range
                u32 nf = std::min(re.first, min_v), ne = std::max(re.first + re.count, max_v + 1);
                if (ne - nf > 4 * std::max(re.count, nverts) + 4096) { nf = min_v; ne = max_v + 1; }
                re.hash = hash_of(base_ea + nf * stride, region_bytes(ne - nf));
                upload(nf, ne - nf);
                re.checked_frame = re.last_change = g_frame;
                g_prof.conv_new += re.count;
            } else {
                re.seen_frame = g_frame;   // first sighting (ring-buffer data at a new address every frame): streamed
            }
            if (re.off != ~0u && min_v >= re.first && max_v < re.first + re.count) {
                group_base[g] = (long long)re.off + (long long)(rmin - re.first) * stride;
                base = group_base[g] + (attr_ea - base_ea);
                in_ring = false;
            }
        }
        if (base < 0) {
            base = stream(src, bytes);
            g_prof.conv_new += rmax - rmin + 1;
            if (base < 0) { LOG_W("rsx: vertex data of %u bytes does not fit the stream ring", bytes); continue; }
        }
        va[i * 4] = (int)(base - (long long)rmin * stride);   // record 0 (may lie before the buffer start)
        va[i * 4 + 1] = (int)stride;
        va[i * 4 + 2] = (int)(type | (size << 4) | (modulo ? 256 : 0) | (in_ring ? 512 : 0));
        va[i * 4 + 3] = (int)freq;
    }
}

// the draw's index list in the arena (or the buffer idx_stream gave); false when there is nothing to draw
struct DrawGeom { u32 min_v, max_v, idx_count; ptrdiff_t idx_offset; };
bool gather_indices(bool indexed, DrawGeom& out) {
    constexpr u32 RESTART = 0xFFFFFFFFu;
    u32 min_v = ~0u, max_v = 0, idx_count = 0;
    ptrdiff_t idx_offset = 0;   // index lists stay absolute: every draw uses base vertex -min_v
    {
        auto& ranges = indexed ? g_index_ranges : g_array_ranges;
        u32 first = ranges[0].first, count = 0;   // the game splits long draws into 256-element commands
        bool contiguous = true;
        for (auto& r : ranges) { contiguous &= r.first == first + count; count += r.count; }
        u32 ifmt = reg(0x1820);
        bool u16idx = ((ifmt >> 4) & 0xF) == 1;
        bool restart = indexed && (reg(0x1DAC) & 1);
        u32 rv = reg(0x1DB0);
        u32 ea = indexed ? location_to_ea(reg(0x181C), (ifmt & 0xF) != 0) : 0;
        u32 isz = u16idx ? 2 : 4;
        IdxEntry* ie = nullptr;
        bool need = true;
        u64 h = 0;
        static const bool idx_nocache = getenv("F1CE_IDX_NOCACHE") != nullptr;   // debug
        static const bool no_idx_region = getenv("F1CE_IDX_NOREGION") != nullptr;   // debug
        bool region = false, rewritten = false;
        // regions are per 16K-index chunk of the buffer, so draws far apart in one buffer don't fight over a region
        u32 chunk = first >> 14;
        // 64 KB pages of index buffers found rewritten between draws, stamped with the frame (a region with 3 changes):
        // their draws skip the region map (a miss per draw: ~1700 ring lists at new places every frame) for 600 frames
        static u32 rewritten_page[1 << 16];
        static const bool idx_direct = !(getenv("F1CE_IDX_DIRECT") && atoi(getenv("F1CE_IDX_DIRECT")) == 0);
        u32& page = rewritten_page[ea >> 16];
        if (indexed && idx_direct && page && (u32)g_frame - page < 600) rewritten = true;
        else if (indexed && contiguous && g_prim != 8 && g_prim != 9 && !(LINE_LOOP_AS_STRIP && g_prim == 3) && !idx_nocache && !no_idx_region && count &&
            ((first + count - 1) >> 14) == chunk) {
            u32 flags = (u16idx ? 1u : 0u) | (restart ? 2u | (rv << 8) : 0u) | (chunk << 24);
            IdxRegion& ir = g_idx_regions_ptr.get(g_idx_regions, mix64(((u64)ea << 32) ^ flags) ^ 0x2545F491ull);
            if (ir.ea != ea || ir.flags != flags) { heap_free(g_iheap, ir.off, ir.bytes); ir = IdxRegion{}; ir.ea = ea; ir.flags = flags; }
            ir.last_frame = g_frame;
            if (ir.changes >= 3) { rewritten = true; page = (u32)g_frame | 1; goto idx_per_draw; }
            auto build = [&](u32 f, u32 n) {   // convert raw indices f .. f+n-1 into the region
                ir.first = f; ir.count = n;
                ir.cpu.resize(n);
                const u8* q = gmem(ea + f * isz);
                u32 lo = ~0u, hi = 0;
                convert_indices(q, n, u16idx, restart, rv, ir.cpu.data(), lo, hi);
                idx_store(ir.cpu.data(), n, ir.off, ir.bytes);   // (full arena: off stays ~0u, the draws stream)
                ir.hash = hash_range(q, n * isz, 8);
                ir.checked_frame = ir.last_change = g_frame;
                ir.watch.at = 0;
                ir.minmax.clear();
                g_prof.idx_built += n;
            };
            bool covers = !ir.cpu.empty() && first >= ir.first && first + count <= ir.first + ir.count;
            if (covers) {
                bool small = ir.count * isz <= 16384 && ir.changes > 0;   // rewritten before: check every draw
                const u32 rea = ea + ir.first * isz, rn = ir.count * isz;
                if ((small || ir.checked_frame != g_frame) && ir.watch.clean(rea, rn)) {   // no store to its pages since its hash
                    ir.checked_frame = g_frame;
                } else if (small || ir.checked_frame != g_frame) {
                    const u64 watch = ir.watch.begin(rea, rn, g_frame - ir.last_change, g_frame);
                    u64 hh = hash_range(gmem(rea), rn, 8);
                    g_prof.hashed += ir.count * isz;
                    if (hh != ir.hash) {
                        if (++ir.changes >= 3) { rewritten = true; page = (u32)g_frame | 1; goto idx_per_draw; }
                        build(ir.first, ir.count);
                        g_prof.ir_changed += ir.count;
                    } else ir.watch.keep(watch, rea, rn);
                    ir.checked_frame = g_frame;
                } else if (stale_check() && hash_range(gmem(ea + ir.first * isz), ir.count * isz, 8) != ir.hash && stale_log()) {
                    LOG_W("stale check: index region %08x (%u indices) changed since its check earlier in frame %llu", ea + ir.first * isz,
                          ir.count, (unsigned long long)g_frame);
                }
            } else {
                u32 nf = first, ne = first + count;
                if (!ir.cpu.empty()) {   // grow to the union (bounded by the chunk)
                    nf = std::min(ir.first, first);
                    ne = std::max(ir.first + ir.count, first + count);
                }
                build(nf, ne - nf);
                g_prof.ir_grow += ne - nf;
            }
            u64 mk = ((u64)first << 32) | count;
            auto mm = ir.minmax.find(mk);
            if (mm == ir.minmax.end()) {
                u32 lo = ~0u, hi = 0;
                index_minmax(&ir.cpu[first - ir.first], count, lo, hi);
                mm =ir.minmax.emplace(mk, std::make_pair(lo, hi)).first;
            }
            min_v = mm->second.first;
            max_v = mm->second.second;
            if (min_v > max_v) return false;
            if (max_v - min_v > 1000000) { LOG_W("rsx: absurd vertex range %u..%u", min_v, max_v); return false; }
            idx_count = count;
            if (ir.off != ~0u) idx_offset = (ptrdiff_t)ir.off + (ptrdiff_t)(first - ir.first) * 4;
            else idx_offset = idx_stream(&ir.cpu[first - ir.first], count);
            region = true;
            need = false;
        }
    idx_per_draw:
        // A buffer rewritten between draws (the geometry jobs' index ring: new lists every frame, ~1700 draws) gets no
        // cache lookups: its list is converted straight into the stream ring (F1CE_IDX_DIRECT=0: the old path).
        if (rewritten && idx_direct && g_prim != 8 && g_prim != 9 && !(LINE_LOOP_AS_STRIP && g_prim == 3)) {
            ptrdiff_t off;
            if (u32* o = idx_stream_space(count, &off)) {
                for (auto& r : ranges) { convert_indices(gmem(ea + r.first * isz), r.count, u16idx, restart, rv, o, min_v, max_v); o += r.count; }
                if (min_v > max_v) return false;
                if (max_v - min_v > 1000000) { LOG_W("rsx: absurd vertex range %u..%u", min_v, max_v); return false; }
                g_prof.idx_built += count; g_prof.idx_old += count;
                out = {min_v, max_v, count, off};
                return true;
            }
        }
        if (!region && contiguous && !idx_nocache) {
            u32 id_src = indexed ? ea + first * isz : first;
            u32 id_flags = g_prim | (indexed ? 0x100 : 0) | (u16idx ? 0x200 : 0) | (restart ? 0x400 | (rv << 16) : 0);
            u64 key = mix64(((u64)id_src << 32) ^ count) ^ mix64(id_flags);
            // Most lists rebuilt per draw are never drawn again (the geometry jobs write new lists every frame, at new
            // places): a key seen for the first time, or only in this frame, is built and streamed without a hash or a
            // map entry; from its first draw in a later frame on it goes through the cache (stored one frame later than
            // before). The tags are refreshed by every draw that uses the cache, so a cached list keeps its place.
            struct SeenTag { u64 key, frame; };
            static SeenTag seen[1 << 16];
            SeenTag& st = seen[key >> 48];
            const bool known = (st.key == key && st.frame != g_frame) || g_idx_cache_ptr.has(key);
            if (st.key != key) st = {key, g_frame};
            if (known) {
                st.frame = 0;   // (known: stays known while this tag holds it)
                ie = &g_idx_cache_ptr.get(g_idx_cache, key);
                bool cached = ie->off != ~0u;
                if (cached && (ie->id_src != id_src || ie->id_count != count || ie->id_flags != id_flags)) ie->hash = 0;   // collision
                ie->id_src = id_src; ie->id_count = count; ie->id_flags = id_flags;
                if (cached && !indexed && ie->hash == 1) need = false;   // array draws: the list depends on the range only
                else if (!indexed) h = 1;
                else if (cached && count * isz > 16384 && ie->checked_frame == g_frame) {
                    need = false;   // large index lists are checked once per frame (the same mesh is drawn in several passes)
                    if (stale_check() && hash_range(gmem(ea + first * isz), count * isz, 8) != ie->hash && stale_log())
                        LOG_W("stale check: index list %08x (%u indices) changed since its check earlier in frame %llu", ea + first * isz, count,
                              (unsigned long long)g_frame);
                } else {
                    h = hash_range(gmem(ea + first * isz), count * isz, 8);
                    g_prof.hashed += count * isz;
                    need = !cached || h != ie->hash;
                    ie->checked_frame = g_frame;
                }
                if (cached) ie->last_frame = g_frame;
            }
        }
        if (need) {
            // one pass: byte swap, restart index, vertex range (the lists stay absolute: drawn with base vertex -min_v)
            static std::vector<u32> indices;
            indices.resize(count);
            u32* o = indices.data();
            for (auto& r : ranges) {
                if (indexed) {
                    convert_indices(gmem(ea + r.first * isz), r.count, u16idx, restart, rv, o, min_v, max_v);
                    o += r.count;
                } else if (r.count) {
                    for (u32 i = 0; i < r.count; i++) *o++ = r.first + i;
                    min_v = std::min(min_v, r.first); max_v = std::max(max_v, r.first + r.count - 1);
                }
            }
            indices.resize(o - indices.data());
            if (min_v > max_v) return false;
            if (max_v - min_v > 1000000) { LOG_W("rsx: absurd vertex range %u..%u", min_v, max_v); return false; }
            if (g_prim == 8 || g_prim == 9) {   // quads / quad strips as triangle lists
                std::vector<u32> tris;
                size_t seg = 0;
                for (size_t i = 0; i <= indices.size(); i++) {
                    if (i < indices.size() && indices[i] != RESTART) continue;
                    size_t n = i - seg;
                    if (g_prim == 8)
                        for (size_t q = seg; q + 3 < seg + n; q += 4) {
                            u32 a = indices[q], b = indices[q + 1], c = indices[q + 2], d = indices[q + 3];
                            tris.insert(tris.end(), {a, b, c, a, c, d});
                        }
                    else
                        for (size_t q = seg; q + 3 < seg + n; q += 2) {
                            u32 a = indices[q], b = indices[q + 1], c = indices[q + 2], d = indices[q + 3];
                            tris.insert(tris.end(), {a, b, d, a, d, c});
                        }
                    seg = i + 1;
                }
                indices.swap(tris);
            }
            if (LINE_LOOP_AS_STRIP && g_prim == 3) {   // no line loops in Vulkan: closed line strips
                std::vector<u32> loop;
                size_t seg = 0;
                for (size_t i = 0; i <= indices.size(); i++) {
                    if (i < indices.size() && indices[i] != RESTART) continue;
                    if (i > seg) {
                        loop.insert(loop.end(), indices.begin() + seg, indices.begin() + i);
                        loop.push_back(indices[seg]);
                        loop.push_back(RESTART);
                    }
                    seg = i + 1;
                }
                indices.swap(loop);
            }
            idx_count = (u32)indices.size();
            if (!idx_count) return false;   // (quads with fewer than four indices: no triangle, and no empty block cached)
            g_prof.idx_built += idx_count; g_prof.idx_old += idx_count;
            // first sightings are streamed, as for vertex data
            if (ie && ie->off == ~0u && !(ie->seen_frame && ie->seen_frame != g_frame && ie->hash == h)) {
                if (ie->seen_frame != g_frame || ie->hash != h) ie->seen_frame = g_frame;
                ie->hash = h;
                ie->last_frame = g_frame;
                ie = nullptr;
            }
            if (ie && idx_store(indices.data(), idx_count, ie->off, ie->bytes)) {
                ie->hash = h; ie->count = idx_count; ie->min_v = min_v; ie->max_v = max_v;
                ie->last_change = ie->last_frame = g_frame;
                idx_offset = (ptrdiff_t)ie->off;
            } else {
                idx_offset = idx_stream(indices.data(), idx_count);   // (arena full: also cached lists stream)
            }
        } else if (!region) {
            idx_count = ie->count;
            min_v = ie->min_v;
            max_v = ie->max_v;
            idx_offset = (ptrdiff_t)ie->off;
        }
        if (!idx_count) return false;
    }
    out = {min_v, max_v, idx_count, idx_offset};
    return true;
}
