// Engine Fixes and Tweaks for Vampire: The Masquerade - Bloodlines.
// Copyright (c) 2026 bigbannng. GPL-3.0-only with additional terms: see LICENSE and NOTICE.
// The drawing side of a frame:
// 1. fast_models: the vertices of faces that speak or blink are copied to the graphics card with
//    SSE, the source is fetched ahead, and the facial shapes, the bone matrices and the lengths of
//    vectors are worked out with SSE (StudioRender.dll, client.dll).
// 2. fast_shader_constants: the check for constants that did not change, their copy and the
//    turning of matrices (shaderapidx9.dll).
// 3. remember_traces: a ray that is checked against the walls of the level only gives the same
//    answer as long as the level is loaded. The light on each character and the muffling of each
//    sound send the same rays again in every frame while nobody moves; they get the stored answer.
//
// 4. fast_view: which parts of the level and which boxes are in view (engine.dll).
// 5. fast_memory_checks: the Unofficial Patch's questions to Windows about the game's memory.
//
// The arithmetic is the original's, step by step and in the same order. The original keeps more
// digits between two steps (the processor's old floating-point unit with 64-bit precision, which
// the game leaves switched on), so a result can differ from it in the last digit of a float. The
// tests compare both ways: bit for bit with the old unit set to 32 bits, and within a few last
// digits with the setting the game has. Colors, constants and traces are the same.
#ifndef ENGINE_FIXES_PERF_RENDER_INL
#define ENGINE_FIXES_PERF_RENDER_INL
#include <emmintrin.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include "code_check.h"

namespace perf_render {
using code_check::Function;

inline __m128 load3(const float* p) { // no byte beyond the three floats is read
    return _mm_movelh_ps(_mm_castsi128_ps(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(p))), _mm_load_ss(p + 2));
}
inline void store3(float* p, __m128 v) {
    _mm_storel_epi64(reinterpret_cast<__m128i*>(p), _mm_castps_si128(v));
    _mm_store_ss(p + 2, _mm_movehl_ps(v, v));
}
template <int I> __m128 all(__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(I, I, I, I)); }

// --- vectors and matrices ---

alignas(16) const std::uint32_t only_w[4] = {0, 0, 0, 0xffffffffu};
alignas(16) const std::uint32_t minus_zero[4] = {0x80000000u, 0x80000000u, 0x80000000u, 0};

// One row of a 3x4 matrix product. The three products are added in the order of the original's
// row: `First` + `Second` + `Third`, then the row's own offset. (x + -0 is x for every x.)
template <int First, int Second, int Third> __m128 concat_row(const float* a, const __m128 (&b)[3]) {
    const __m128 row = _mm_loadu_ps(a);
    const __m128 sum = _mm_add_ps(_mm_add_ps(_mm_mul_ps(all<First>(row), b[First]), _mm_mul_ps(all<Second>(row), b[Second])),
                                  _mm_mul_ps(all<Third>(row), b[Third]));
    return _mm_add_ps(sum, _mm_or_ps(_mm_and_ps(row, _mm_load_ps(reinterpret_cast<const float*>(only_w))),
                                     _mm_load_ps(reinterpret_cast<const float*>(minus_zero))));
}
// StudioRender.dll+0xeba0. Its callers may rely on ecx being left alone: see the thunk.
inline void __fastcall studio_concat_body(const float* a, const float* b, float* out) {
    const __m128 rows[3] = {_mm_loadu_ps(b), _mm_loadu_ps(b + 4), _mm_loadu_ps(b + 8)};
    const __m128 x = concat_row<0, 1, 2>(a, rows), y = concat_row<2, 1, 0>(a + 4, rows), z = concat_row<2, 1, 0>(a + 8, rows);
    _mm_storeu_ps(out, x);
    _mm_storeu_ps(out + 4, y);
    _mm_storeu_ps(out + 8, z);
}
__declspec(naked) inline void studio_concat() {
    __asm {
        push    ecx
        mov     ecx, [esp + 8]
        mov     edx, [esp + 12]
        push    dword ptr [esp + 16]
        call    studio_concat_body
        mov     eax, [esp + 8]
        mov     edx, [esp + 16]
        pop     ecx
        ret
    }
}
// client.dll+0x108a50: other orders.
inline float* __cdecl client_concat(float* a, const float* b, float* out) {
    const __m128 rows[3] = {_mm_loadu_ps(b), _mm_loadu_ps(b + 4), _mm_loadu_ps(b + 8)};
    const __m128 x = concat_row<0, 2, 1>(a, rows), y = concat_row<0, 2, 1>(a + 4, rows), z = concat_row<2, 1, 0>(a + 8, rows);
    _mm_storeu_ps(out, x);
    _mm_storeu_ps(out + 4, y);
    _mm_storeu_ps(out + 8, z);
    return a;
}
// start + scale * direction (StudioRender.dll+0xf150, client.dll+0x108fd0)
inline float* __cdecl vector_ma(float* start, float scale, const float* direction, float* out) {
    store3(out, _mm_add_ps(_mm_mul_ps(load3(direction), _mm_set1_ps(scale)), load3(start)));
    return start;
}

constexpr float tiny = 1.1920929e-7f;
// Makes the vector in the low three lanes one unit long. `length`: what the original returns.
inline __m128 normalized(__m128 v, __m128& length) {
    const __m128 square = _mm_mul_ps(v, v);
    length = _mm_sqrt_ss(_mm_add_ss(_mm_add_ss(square, all<1>(square)), all<2>(square)));
    const __m128 factor = _mm_div_ss(_mm_set_ss(1.0f), _mm_add_ss(length, _mm_set_ss(tiny)));
    return _mm_mul_ps(v, all<0>(factor));
}
// StudioRender.dll+0xd4b0: the vector in ecx; the length is returned in st(0). The original leaves
// eax, ecx and edx alone, and so does this.
__declspec(naked) inline void studio_normalize() {
    static const float one = 1.0f, small_part = tiny;
    __asm {
        movss   xmm0, dword ptr [ecx]
        movss   xmm1, dword ptr [ecx + 4]
        movss   xmm2, dword ptr [ecx + 8]
        movaps  xmm3, xmm0
        mulss   xmm3, xmm3
        movaps  xmm4, xmm1
        mulss   xmm4, xmm4
        addss   xmm3, xmm4
        movaps  xmm4, xmm2
        mulss   xmm4, xmm4
        addss   xmm3, xmm4
        sqrtss  xmm3, xmm3
        lea     esp, [esp - 4]
        movss   dword ptr [esp], xmm3
        fld     dword ptr [esp]
        lea     esp, [esp + 4]
        addss   xmm3, small_part
        movss   xmm4, one
        divss   xmm4, xmm3
        mulss   xmm0, xmm4
        mulss   xmm1, xmm4
        mulss   xmm2, xmm4
        movss   dword ptr [ecx], xmm0
        movss   dword ptr [ecx + 4], xmm1
        movss   dword ptr [ecx + 8], xmm2
        ret
    }
}
// client.dll+0x1077e0: the quick one, from the processor's estimate of 1 / square root.
inline void __fastcall client_normalize(float* v) {
    const __m128 vector = load3(v), square = _mm_mul_ps(vector, vector);
    const __m128 sum = _mm_add_ss(_mm_add_ss(_mm_add_ss(square, all<1>(square)), all<2>(square)), _mm_set_ss(tiny));
    const __m128 guess = _mm_rsqrt_ss(sum);
    const __m128 factor = _mm_mul_ss(_mm_mul_ss(_mm_set_ss(0.5f), guess),
                                     _mm_sub_ss(_mm_set_ss(3.0f), _mm_mul_ss(_mm_mul_ss(sum, guess), guess)));
    store3(v, _mm_mul_ps(vector, all<0>(factor)));
}
// A point on the curve through p2 and p3 (client.dll+0x10a980): cables and ropes.
inline float* __cdecl curve_point(const float* p1, const float* p2, const float* p3, const float* p4, float t, float* out) {
    const auto times = [](const float f, __m128 v) { return _mm_mul_ps(_mm_set1_ps(f), v); };
    const __m128 a = load3(p1), b = load3(p2), c = load3(p3), d = load3(p4);
    const __m128 time = _mm_set_ss(t);
    const __m128 half_square = _mm_mul_ss(_mm_mul_ss(time, time), _mm_set_ss(0.5f)), half_cube = _mm_mul_ss(time, half_square);
    const float h2 = _mm_cvtss_f32(half_square), h3 = _mm_cvtss_f32(half_cube);
    const float half = _mm_cvtss_f32(_mm_mul_ss(time, _mm_set_ss(0.5f)));
    const auto product = [](float x, float y) { return _mm_cvtss_f32(_mm_mul_ss(_mm_set_ss(x), _mm_set_ss(y))); };
    __m128 sum = _mm_add_ps(_mm_add_ps(_mm_add_ps(times(h3, d), times(product(h3, -3.0f), c)), times(product(h3, 3.0f), b)), times(-h3, a));
    sum = _mm_add_ps(_mm_add_ps(_mm_add_ps(_mm_add_ps(times(-h2, d), sum), times(product(h2, 4.0f), c)), times(product(h2, -5.0f), b)),
                     times(product(h2, 2.0f), a));
    sum = _mm_add_ps(_mm_add_ps(times(half, c), sum), times(-half, a));
    store3(out, _mm_add_ps(sum, b));
    return out;
}

// --- faces ---

// What StudioRender's renderer object holds (`this` of the two functions below).
constexpr std::size_t shape_weights = 0x84, shape_cache = 0x1170, cache_vertices = 0x1174;
constexpr std::size_t cache_stamp = 0x1d5df0, cache_table = 0x1d5e00;
struct CacheEntry { std::uint32_t stamp; std::uint16_t vertex, unused; };
struct Vertex { std::uint32_t bones[3]; float position[3], normal[3], uv[2]; };
static_assert(sizeof(Vertex) == 44 && offsetof(Vertex, uv) == 36, "mstudiovertex_t");
struct Shaped { float position[3], normal[3], tangent[4]; };
static_assert(sizeof(Shaped) == 40, "a vertex changed by facial shapes");
template <class T> T& at(void* base, std::size_t offset) { return *reinterpret_cast<T*>(static_cast<unsigned char*>(base) + offset); }
template <class T> const T& at(const void* base, std::size_t offset) {
    return *reinterpret_cast<const T*>(static_cast<const unsigned char*>(base) + offset);
}
struct Mesh { const Vertex* vertices; const float* tangents; };
inline Mesh mesh_vertices(const void* mesh) {
    const int model = at<int>(mesh, 4), first = at<int>(mesh, 12);
    const auto owner = static_cast<const unsigned char*>(mesh) + model;
    return {reinterpret_cast<const Vertex*>(owner + at<int>(owner, 0x94)) + first,
            reinterpret_cast<const float*>(owner + at<int>(owner, 0x98)) + 4 * first};
}

// The graphics card's buffers are write-combining memory: the processor collects 64 bytes and sends
// them in one go, but only if all 64 were written. A vertex has 64 bytes, and the game leaves out
// the fields that the material does not use (the color of a face, the third texture coordinate of
// a cable), so that every vertex went out in pieces. Where the vertex is laid out as below, all of
// it is written, front to back; the fields that are not used get a neutral value.
constexpr int whole_vertex = 64;
inline bool field_at(const void* builder, std::size_t size, const unsigned char* field, const unsigned char* start, int offset) {
    return at<int>(builder, size) == whole_vertex && field == start + offset;
}

// StudioRender.dll+0x1b430: copies the vertices of one group of a mesh with facial shapes into the
// graphics card's buffer.
inline void __fastcall copy_shaped_vertices(void* renderer, void*, const void* mesh, unsigned char* builder, int count, const std::uint16_t* group) {
    if (count <= 0) return;
    const Mesh source = mesh_vertices(mesh);
    const auto table = at<const CacheEntry*>(renderer, cache_table);
    const auto stamp = at<const std::uint32_t>(renderer, cache_stamp);
    const auto shaped = &at<Shaped>(renderer, cache_vertices);
    const std::int32_t position_size = at<std::int32_t>(builder, 0), weight_size = at<std::int32_t>(builder, 4),
                       index_size = at<std::int32_t>(builder, 8), normal_size = at<std::int32_t>(builder, 0xc),
                       color_size = at<std::int32_t>(builder, 0x10), tangent_size = at<std::int32_t>(builder, 0x34),
                       weights = at<std::int32_t>(builder, 0x40), first = at<std::int32_t>(builder, 0x98);
    const std::int32_t uv_size[4] = {at<std::int32_t>(builder, 0x18), at<std::int32_t>(builder, 0x1c), at<std::int32_t>(builder, 0x20), at<std::int32_t>(builder, 0x24)};
    auto position = at<unsigned char*>(builder, 0xa8), normal = at<unsigned char*>(builder, 0xac), uv = at<unsigned char*>(builder, 0xb0);
    auto weight = at<unsigned char*>(builder, 0x48) + first * weight_size, index = at<unsigned char*>(builder, 0x4c) + first * index_size,
         tangent = at<unsigned char*>(builder, 0x78) + first * tangent_size;
    const auto start = position;
    const bool whole = position_size == whole_vertex && weights == 2 && !(reinterpret_cast<std::uintptr_t>(start) & 15) &&
                       field_at(builder, 4, weight, start, 12) && field_at(builder, 8, index, start, 20) && field_at(builder, 0xc, normal, start, 24) &&
                       field_at(builder, 0x10, at<unsigned char*>(builder, 0xc0), start, 36) && field_at(builder, 0x18, uv, start, 40) &&
                       field_at(builder, 0x34, tangent, start, 48);
    constexpr int ahead = 6;
    for (int i = 0; i < count; ++i) {
        const unsigned number = group[i];
        if (i + ahead < count) {
            const unsigned next = group[i + ahead];
            _mm_prefetch(reinterpret_cast<const char*>(source.vertices + next) + 12, _MM_HINT_T0);
            _mm_prefetch(reinterpret_cast<const char*>(source.vertices + next) + 43, _MM_HINT_T0);
            if (table) _mm_prefetch(reinterpret_cast<const char*>(table + next), _MM_HINT_T0);
        }
        const Vertex& vertex = source.vertices[number];
        __m128 at_position, at_normal, at_tangent;
        if (table && table[number].stamp == stamp) {
            Shaped& s = shaped[table[number].vertex];
            __m128 length;
            at_position = load3(s.position);
            at_normal = normalized(load3(s.normal), length);
            store3(s.normal, at_normal); // as the original: the next group with this vertex starts from it
            at_tangent = _mm_loadu_ps(s.tangent);
        } else {
            at_position = load3(vertex.position);
            at_normal = load3(vertex.normal);
            at_tangent = _mm_loadu_ps(source.tangents + 4 * number);
        }
        if (whole) {
            const auto line = reinterpret_cast<float*>(start + whole_vertex * i);
            const __m128 z = _mm_movehl_ps(at_normal, at_normal), white = _mm_castsi128_ps(_mm_cvtsi32_si128(-1)), one = _mm_set_ss(1.0f);
            const __m128 pair = _mm_castsi128_ps(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(vertex.uv)));
            _mm_store_ps(line, _mm_or_ps(at_position, _mm_shuffle_ps(one, one, _MM_SHUFFLE(0, 1, 1, 1))));  // position, the first weight: 1
            _mm_store_ps(line + 4, _mm_movelh_ps(_mm_setzero_ps(), at_normal));                              // the second: 0, the bones: 0, normal
            _mm_store_ps(line + 8, _mm_movelh_ps(_mm_unpacklo_ps(z, white), pair));                          // normal, color, texture coordinate
            _mm_store_ps(line + 12, at_tangent);
            continue;
        }
        store3(reinterpret_cast<float*>(position), at_position);
        if (weights > 0) {
            static const float full[4] = {1.0f, 0, 0, 0};
            if (weights >= 4) _mm_storeu_ps(reinterpret_cast<float*>(weight), _mm_loadu_ps(full));
            else for (int w = 0; w < weights; ++w) reinterpret_cast<float*>(weight)[w] = full[w];
        }
        *reinterpret_cast<std::uint32_t*>(index) = 0;
        store3(reinterpret_cast<float*>(normal), at_normal);
        _mm_storeu_ps(reinterpret_cast<float*>(tangent), at_tangent);
        _mm_storel_epi64(reinterpret_cast<__m128i*>(uv), _mm_loadl_epi64(reinterpret_cast<const __m128i*>(vertex.uv)));
        position += position_size;
        normal += normal_size;
        uv += uv_size[0];
        weight += weight_size;
        index += index_size;
        tangent += tangent_size;
    }
    if (whole) { position += count * position_size; normal += count * normal_size; uv += count * uv_size[0]; }
    const std::int32_t end = first + count;
    at<std::int32_t>(builder, 0x98) = end;
    if (end > at<std::int32_t>(builder, 0x90)) at<std::int32_t>(builder, 0x90) = end;
    at<unsigned char*>(builder, 0xa8) = position;
    at<unsigned char*>(builder, 0xac) = normal;
    at<unsigned char*>(builder, 0xb0) = uv;
    for (int i = 1; i < 4; ++i) at<unsigned char*>(builder, 0xb0 + 4 * i) += count * uv_size[i];
    at<unsigned char*>(builder, 0xc0) += count * color_size;
}

using CacheReady = bool(__thiscall*)(void* cache);
using CacheOpen = int(__thiscall*)(void* cache, const void* mesh, char vertices);
inline CacheReady cache_ready = nullptr;
inline CacheOpen cache_open = nullptr;
inline const float* shape_scale = nullptr;           // 256 floats, by a byte of the model
inline const unsigned char* shape_vectors = nullptr; // by the model's byte offsets

constexpr int shapes_ahead = 8;
struct ShapeKey { // mstudioflex_t
    std::int32_t weight;
    float start, full, full_end, end;
    std::int32_t count_and_unused, changes;
    std::int16_t packed, unused;
};
static_assert(sizeof(ShapeKey) == 32, "mstudioflex_t");

// StudioRender.dll+0x50860: adds the facial shapes that are on to the vertices they move.
inline void __fastcall apply_shapes(void* renderer, void*, const void* mesh) {
    void* const cache = &at<unsigned char>(renderer, shape_cache);
    if (cache_ready(cache)) return;
    const Mesh source = mesh_vertices(mesh);
    cache_open(cache, mesh, 1);
    const int shapes = at<int>(mesh, 16);
    const auto keys = reinterpret_cast<const ShapeKey*>(static_cast<const unsigned char*>(mesh) + at<int>(mesh, 20));
    const auto weights = &at<float>(renderer, shape_weights);
    const auto table = at<CacheEntry*>(renderer, cache_table);
    const auto stamp = at<const std::uint32_t>(renderer, cache_stamp);
    const auto shaped = &at<Shaped>(renderer, cache_vertices);
    auto& used = at<std::uint32_t>(renderer, shape_cache);
    for (int k = 0; k < shapes; ++k) {
        const ShapeKey& key = keys[k];
        float w = weights[key.weight];
        if (w <= key.start || w >= key.end) continue;
        if (w < key.full) w = (w - key.start) / (key.full - key.start);
        else if (w > key.full_end) w = (key.end - w) / (key.end - key.full_end);
        else w = 1.0f;
        if (w > -0.001 && w < 0.001) continue;
        const int count = static_cast<std::int16_t>(key.count_and_unused);
        const auto changes = reinterpret_cast<const unsigned char*>(&key) + key.changes;
        const int size = key.packed ? 8 : 20;
        for (int i = 0; i < count; ++i) {
            const unsigned char* change = changes + i * size;
            const int number = *reinterpret_cast<const std::int16_t*>(change);
            if (i + shapes_ahead < count) { // the model's vertices are not in the processor's cache yet
                const int next = *reinterpret_cast<const std::int16_t*>(change + shapes_ahead * size);
                _mm_prefetch(reinterpret_cast<const char*>(source.vertices + next) + 12, _MM_HINT_T0);
                _mm_prefetch(reinterpret_cast<const char*>(source.vertices + next) + 35, _MM_HINT_T0);
                _mm_prefetch(reinterpret_cast<const char*>(source.tangents + 4 * next), _MM_HINT_T0);
                _mm_prefetch(reinterpret_cast<const char*>(table + next), _MM_HINT_T0);
            }
            CacheEntry& entry = table[number];
            const bool known = entry.stamp == stamp;
            if (!known) {
                entry.stamp = stamp;
                entry.vertex = static_cast<std::uint16_t>(used++);
            }
            Shaped& s = shaped[entry.vertex];
            __m128 low, high; // position x y z, normal x | normal y z, tangent x y
            float last;       // tangent z
            if (known) {
                low = _mm_loadu_ps(s.position);
                high = _mm_loadu_ps(s.normal + 1);
                last = s.tangent[2];
            } else {
                const Vertex& v = source.vertices[number];
                const float* t = source.tangents + 4 * number;
                low = _mm_loadu_ps(v.position);
                high = _mm_castpd_ps(_mm_loadh_pd(_mm_castps_pd(_mm_castsi128_ps(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(v.normal + 1)))),
                                                  reinterpret_cast<const double*>(t)));
                last = t[2];
                s.tangent[3] = t[3];
            }
            __m128 move, turn; // of the position, of normal and tangent
            float turn_by;
            if (key.packed) {
                const auto offsets = reinterpret_cast<const std::uint16_t*>(change);
                move = _mm_mul_ps(load3(reinterpret_cast<const float*>(shape_vectors + offsets[1])), _mm_set1_ps(w * shape_scale[change[6]] * 8.0f));
                turn = load3(reinterpret_cast<const float*>(shape_vectors + offsets[2]));
                turn_by = w * shape_scale[change[7]];
            } else {
                move = _mm_mul_ps(load3(reinterpret_cast<const float*>(change + 4)), _mm_set1_ps(w));
                turn = load3(reinterpret_cast<const float*>(shape_vectors + *reinterpret_cast<const std::uint16_t*>(change + 16)));
                turn_by = w * shape_scale[change[18]];
            }
            turn = _mm_mul_ps(turn, _mm_set1_ps(turn_by + turn_by)); // x y z 0
            const __m128 z_and_x = _mm_shuffle_ps(move, turn, _MM_SHUFFLE(0, 0, 2, 2)); // move z z, turn x x
            low = _mm_add_ps(low, _mm_shuffle_ps(move, z_and_x, _MM_SHUFFLE(2, 0, 1, 0)));
            high = _mm_add_ps(high, _mm_shuffle_ps(turn, turn, _MM_SHUFFLE(1, 0, 2, 1)));
            _mm_storeu_ps(s.position, low);
            _mm_storeu_ps(s.normal + 1, high);
            s.tangent[2] = last + _mm_cvtss_f32(_mm_movehl_ps(turn, turn));
        }
    }
}

// --- cables and ropes ---

// CBeamSegDraw: a mesh builder and the end of the ribbon drawn so far.
struct RopePoint { float position[3], color[3], along, width, alpha; };
static_assert(sizeof(RopePoint) == 36, "BeamSeg_t");
constexpr std::size_t rope_normal = 0xc4, rope_points = 0xd0, rope_done = 0xd4, rope_last = 0xd8;
constexpr std::uint32_t view_origin = 0x618f7c, normalize_pointer = 0x2be4ec;
inline const float* rope_eye = nullptr;

inline __m128 cross(__m128 a, __m128 b) { // a.y * b.z - a.z * b.y, ...
    return _mm_sub_ps(_mm_mul_ps(_mm_shuffle_ps(a, a, _MM_SHUFFLE(3, 0, 2, 1)), _mm_shuffle_ps(b, b, _MM_SHUFFLE(3, 1, 0, 2))),
                      _mm_mul_ps(_mm_shuffle_ps(a, a, _MM_SHUFFLE(3, 1, 0, 2)), _mm_shuffle_ps(b, b, _MM_SHUFFLE(3, 0, 2, 1))));
}
inline __m128 quickly_normalized(__m128 v) { // as client_normalize
    const __m128 square = _mm_mul_ps(v, v);
    const __m128 sum = _mm_add_ss(_mm_add_ss(_mm_add_ss(square, all<1>(square)), all<2>(square)), _mm_set_ss(tiny));
    const __m128 guess = _mm_rsqrt_ss(sum);
    const __m128 factor = _mm_mul_ss(_mm_mul_ss(_mm_set_ss(0.5f), guess),
                                     _mm_sub_ss(_mm_set_ss(3.0f), _mm_mul_ss(_mm_mul_ss(sum, guess), guess)));
    return _mm_mul_ps(v, all<0>(factor));
}
// The two vertices across the ribbon at `last`.
inline void rope_pair(void* rope, const RopePoint& last, __m128 across, __m128 up) {
    const auto byte = [](float v) { return _mm_cvtsd_ss(_mm_setzero_ps(), _mm_set_sd(static_cast<double>(v) * 255.0 + 8388608.0)); };
    const __m128 bytes = _mm_movelh_ps(_mm_unpacklo_ps(byte(last.color[2]), byte(last.color[1])), _mm_unpacklo_ps(byte(last.color[0]), byte(last.alpha)));
    const __m128i low = _mm_and_si128(_mm_castps_si128(bytes), _mm_set1_epi32(255));
    const __m128i packed = _mm_packs_epi32(low, low);
    const int color = _mm_cvtsi128_si32(_mm_packus_epi16(packed, packed));
    const int first = at<int>(rope, 0x98);
    const __m128 center = load3(last.position);
    const __m128 half[2] = {_mm_set1_ps(last.width * 0.5f), _mm_set1_ps(last.width * -0.5f)};
    const auto stride = [&](std::size_t o) { return at<int>(rope, o); };
    const auto field = [&](std::size_t o) -> unsigned char*& { return at<unsigned char*>(rope, o); };
    const auto start = field(0xa8);
    if (stride(0) == whole_vertex && !(reinterpret_cast<std::uintptr_t>(start) & 15) && field_at(rope, 0x10, field(0xc0), start, 12) &&
        field_at(rope, 0x18, field(0xb0), start, 16) && field_at(rope, 0x1c, field(0xb4), start, 24) && field_at(rope, 0x20, field(0xb8), start, 32) &&
        field_at(rope, 0x28, field(0x6c) + whole_vertex * first, start, 40) && field_at(rope, 0x2c, field(0x70) + whole_vertex * first, start, 52)) {
        const __m128 paint = _mm_castsi128_ps(_mm_slli_si128(_mm_cvtsi32_si128(color), 12));
        const __m128 across_z = _mm_movehl_ps(across, across);
        const __m128 last_part = _mm_or_ps(_mm_move_ss(_mm_setzero_ps(), across_z), _mm_castsi128_ps(_mm_slli_si128(_mm_castps_si128(up), 4)));
        for (int side = 0; side < 2; ++side) {
            const auto line = reinterpret_cast<float*>(start + whole_vertex * side);
            const float u = static_cast<float>(side);
            _mm_store_ps(line, _mm_or_ps(_mm_add_ps(_mm_mul_ps(across, half[side]), center), paint));
            _mm_store_ps(line + 4, _mm_setr_ps(u, last.along, u, last.along));
            _mm_store_ps(line + 8, _mm_movelh_ps(_mm_setzero_ps(), across));
            _mm_store_ps(line + 12, last_part);
        }
        for (std::size_t o : {0xa8u, 0xb0u, 0xb4u, 0xb8u, 0xc0u}) field(o) += 2 * whole_vertex;
        field(0xac) += 2 * stride(0xc);
        field(0xbc) += 2 * stride(0x24);
    } else for (int side = 0; side < 2; ++side) {
        store3(reinterpret_cast<float*>(field(0xa8)), _mm_add_ps(_mm_mul_ps(across, half[side]), center));
        *reinterpret_cast<int*>(field(0xc0)) = color;
        const __m128i uv = _mm_castps_si128(_mm_setr_ps(static_cast<float>(side), last.along, 0, 0));
        _mm_storel_epi64(reinterpret_cast<__m128i*>(field(0xb0)), uv);
        _mm_storel_epi64(reinterpret_cast<__m128i*>(field(0xb4)), uv);
        store3(reinterpret_cast<float*>(field(0x6c) + stride(0x28) * (first + side)), across);
        store3(reinterpret_cast<float*>(field(0x70) + stride(0x2c) * (first + side)), up);
        field(0xa8) += stride(0); field(0xac) += stride(0xc); field(0xb0) += stride(0x18); field(0xb4) += stride(0x1c);
        field(0xb8) += stride(0x20); field(0xbc) += stride(0x24); field(0xc0) += stride(0x10);
    }
    at<int>(rope, 0x98) = first + 2;
    if (first + 2 > at<int>(rope, 0x90)) at<int>(rope, 0x90) = first + 2;
}
// client.dll+0x814e0 (CBeamSegDraw::NextSeg) with +0x81850, its last step.
inline void __fastcall rope_segment(void* rope, void*, const RopePoint* next) {
    RopePoint& last = at<RopePoint>(rope, rope_last);
    const int done = at<int>(rope, rope_done);
    const __m128 eye = load3(rope_eye);
    if (done > 0) {
        const __m128 position = load3(last.position), to_eye = _mm_sub_ps(position, eye);
        const __m128 normal = quickly_normalized(cross(_mm_sub_ps(position, load3(next->position)), to_eye));
        __m128 across = normal;
        if (done > 1) across = quickly_normalized(_mm_mul_ps(_mm_add_ps(normal, load3(&at<float>(rope, rope_normal))), _mm_set1_ps(0.5f)));
        store3(&at<float>(rope, rope_normal), normal);
        rope_pair(rope, last, across, quickly_normalized(cross(to_eye, across)));
    }
    last = *next;
    at<int>(rope, rope_done) = done + 1;
    if (done + 1 == at<int>(rope, rope_points)) {
        const __m128 across = load3(&at<float>(rope, rope_normal));
        rope_pair(rope, last, across, quickly_normalized(cross(_mm_sub_ps(load3(last.position), eye), across)));
    }
}

// --- shader constants ---

// shaderapidx9.dll+0x1d100: sets `count` constants of four floats, unless the card has them.
inline int __fastcall set_vertex_constants(void* api, void*, int first, const float* values, int count, char force) {
    const auto known = at<float*>(api, 0x156c) + 4 * first;
    if (!force) {
        __m128i different = _mm_setzero_si128();
        int i = 0;
        for (; i < count; ++i) {
            different = _mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(values + 4 * i)),
                                      _mm_loadu_si128(reinterpret_cast<const __m128i*>(known + 4 * i)));
            if (_mm_movemask_epi8(_mm_cmpeq_epi32(different, _mm_setzero_si128())) != 0xffff) break;
        }
        if (i >= count) return 0;
    }
    void* const device = at<void*>(api, 0x1c);
    using Set = long(__stdcall*)(void*, unsigned, const float*, unsigned);
    at<Set>(*static_cast<void**>(device), 0x178)(device, static_cast<unsigned>(first), values, static_cast<unsigned>(count));
    for (int i = 0; i < count; ++i) _mm_storeu_ps(known + 4 * i, _mm_loadu_ps(values + 4 * i));
    return 16 * count;
}
// shaderapidx9.dll+0x31c50 (D3DXMatrixTranspose)
inline float* __stdcall transpose(float* out, const float* in) {
    __m128 a = _mm_loadu_ps(in), b = _mm_loadu_ps(in + 4), c = _mm_loadu_ps(in + 8), d = _mm_loadu_ps(in + 12);
    _MM_TRANSPOSE4_PS(a, b, c, d);
    _mm_storeu_ps(out, a);
    _mm_storeu_ps(out + 4, b);
    _mm_storeu_ps(out + 8, c);
    _mm_storeu_ps(out + 12, d);
    return out;
}
// shaderapidx9.dll+0x35e1f (ID3DXMatrixStack::LoadMatrix)
inline long __stdcall load_matrix(void* stack, const float* matrix) {
    float* const top = at<float*>(stack, 8) + 16 * at<int>(stack, 12);
    for (int i = 0; i < 16; i += 4) _mm_storeu_ps(top + i, _mm_loadu_ps(matrix + i));
    return 0;
}

// --- what is in view ---

// engine.dll: the frustum and the level's tree.
constexpr std::uint32_t main_frustum = 0xa6cf48, area_frustums_off = 0x1198874, no_culling = 0xac1f98, area_visible = 0x118b13c,
                        area_ready = 0x118b3cc, area_variable = 0x11987ec, area_frustums = 0x118b3d0, surface_groups = 0xa6b304, group_heads = 0xa6c01c,
                        level_model = 0xb42aec;
struct Plane { float normal[3], distance; unsigned char axis, signs, unused[2]; };
static_assert(sizeof(Plane) == 20, "cplane_t");
struct Node { // mnode_t; a leaf has its surfaces' numbers where a node has its children
    std::int16_t area, unused; std::int32_t contents, seen; float center[3], half[3], unused2;
    const Plane* plane; const Node* children[2]; std::uint16_t first_surface, surfaces; std::uint32_t unused3[2];
};
static_assert(sizeof(Node) == 64 && offsetof(Node, plane) == 0x28 && offsetof(Node, first_surface) == 0x34, "mnode_t");
inline std::uintptr_t view_engine = 0;
template <class T> const T& engine_value(std::uint32_t rva) { return *reinterpret_cast<const T*>(view_engine + rva); }

// engine.dll+0x78440 (R_CullBox): is the box behind one of the four planes?
inline int __cdecl cull_box(const float* low, const float* high, const Plane* planes) {
    alignas(16) static const std::uint32_t signs[8][4] = {{0, 0, 0}, {~0u, 0, 0}, {0, ~0u, 0}, {~0u, ~0u, 0}, {0, 0, ~0u}, {~0u, 0, ~0u}, {0, ~0u, ~0u}, {~0u, ~0u, ~0u}};
    const __m128 near_corner = load3(low), far_corner = load3(high);
    for (int i = 0; i < 4; ++i) {
        const Plane& p = planes[i];
        if (p.axis < 3) {
            if (!(p.distance <= low[p.axis]) && !(p.distance < high[p.axis])) return 1;
            continue;
        }
        const __m128 mask = _mm_load_ps(reinterpret_cast<const float*>(signs[p.signs & 7])), normal = load3(p.normal);
        const __m128 a = _mm_mul_ps(normal, _mm_or_ps(_mm_and_ps(mask, near_corner), _mm_andnot_ps(mask, far_corner)));
        const __m128 b = _mm_mul_ps(normal, _mm_or_ps(_mm_and_ps(mask, far_corner), _mm_andnot_ps(mask, near_corner)));
        const __m128 xy = _mm_unpacklo_ps(a, b), z = _mm_unpackhi_ps(a, b);
        const __m128 sums = _mm_add_ps(_mm_add_ps(z, _mm_movehl_ps(xy, xy)), xy);
        if ((_mm_movemask_ps(_mm_cmplt_ps(sums, _mm_set1_ps(p.distance))) & 3) == 3) return 1;
    }
    return 0;
}

using CullNode = char(__cdecl*)(const Node*, std::uint32_t*);
inline CullNode native_cull_node = nullptr;
// What the walk through the level's tree reads next. The tree is far larger than the processor's
// first cache, and nearly half of the walk's time was waiting for memory.
inline void fetch_ahead(const Node* node) {
    const auto model = engine_value<const unsigned char*>(level_model);
    if (!model) return;
    const auto surfaces = at<const char*>(model, 0x120);
    if (node->contents < 0) {
        _mm_prefetch(reinterpret_cast<const char*>(node->children[0]), _MM_HINT_T0);
        _mm_prefetch(reinterpret_cast<const char*>(node->children[1]), _MM_HINT_T0);
        _mm_prefetch(reinterpret_cast<const char*>(node->plane), _MM_HINT_T0);
        if (node->surfaces) _mm_prefetch(surfaces + 32 * node->first_surface, _MM_HINT_T0);
        return;
    }
    const auto leaf = reinterpret_cast<const std::int32_t*>(&node->children);
    const std::int32_t* list = at<const std::int32_t*>(model, 0x134) + leaf[0];
    const int count = leaf[1] < 24 ? leaf[1] : 24;
    for (int i = 0; i < count; ++i) _mm_prefetch(surfaces + 32 * list[i], _MM_HINT_T0);
}
// engine.dll+0xd4b50: is the node out of view (1)? `flags`: the planes left to check; a part of
// the level seen through an opening has a frustum of its own.
inline char __cdecl cull_node(const Node* node, std::uint32_t* flags) {
    const float* f = &engine_value<float>(main_frustum);
    if (!engine_value<char>(area_frustums_off) && node->area > 0 && !engine_value<char>(no_culling)) {
        if (!((&engine_value<unsigned char>(area_visible))[node->area >> 3] & 1 << (node->area & 7))) return 1;
        if (!(engine_value<unsigned char>(area_ready) & 1)) return native_cull_node(node, flags); // it makes its variable first
        void* const variable = engine_value<void*>(area_variable);
        using IsCommand = char(__thiscall*)(void*);
        if (!at<IsCommand>(*static_cast<void**>(variable), 4)(variable) && at<int>(variable, 0x2c)) {
            if (static_cast<std::int32_t>(*flags) >= 0) *flags = 0x8000000fu;
            f = &engine_value<float>(area_frustums + 212 * static_cast<std::uint32_t>(node->area));
        }
    }
    fetch_ahead(node);
    __m128 nx = _mm_loadu_ps(f), ny = _mm_loadu_ps(f + 5), nz = _mm_loadu_ps(f + 10), distance = _mm_loadu_ps(f + 15);
    _MM_TRANSPOSE4_PS(nx, ny, nz, distance);
    __m128 hx = _mm_loadu_ps(f + 30), hy = _mm_loadu_ps(f + 33), hz = _mm_loadu_ps(f + 36), unused = load3(f + 39);
    _MM_TRANSPOSE4_PS(hx, hy, hz, unused);
    const auto dot = [](const float* v, __m128 x, __m128 y, __m128 z) {
        return _mm_add_ps(_mm_add_ps(_mm_mul_ps(z, _mm_set1_ps(v[2])), _mm_mul_ps(y, _mm_set1_ps(v[1]))), _mm_mul_ps(x, _mm_set1_ps(v[0])));
    };
    const __m128 away = _mm_sub_ps(dot(node->center, nx, ny, nz), distance), size = dot(node->half, hx, hy, hz), zero = _mm_setzero_ps();
    const std::uint32_t asked = *flags;
    if (static_cast<std::uint32_t>(_mm_movemask_ps(_mm_cmplt_ps(_mm_add_ps(size, away), zero))) & asked) return 1;
    *flags = (asked & 0x80000000u) | (static_cast<std::uint32_t>(_mm_movemask_ps(_mm_cmplt_ps(_mm_sub_ps(away, size), zero))) & asked);
    return 0;
}

// Before engine.dll+0x7de00 draws the surfaces that the walk put into groups: it needs one cache
// line of each surface's own data, in the order of the groups.
inline void* native_draw_groups = nullptr;
inline void __cdecl fetch_groups(int kind) {
    const auto model = engine_value<const unsigned char*>(level_model);
    const auto heads = engine_value<const unsigned char*>(group_heads);
    const int groups = engine_value<int>(surface_groups);
    if (!model || !heads) return;
    const auto links = at<const unsigned char*>(model, 0x120);
    const auto surfaces = at<const char*>(model, 0x11c);
    int left = 1500; // 96 KB
    for (int g = 0; g < groups; ++g)
        for (int s = at<int>(heads, static_cast<std::size_t>(68 * g + 4 * kind)); s >= 0 && left > 0; s = at<int>(links, static_cast<std::size_t>(32 * s + 12)), --left)
            _mm_prefetch(surfaces + 152 * s + 0x24, _MM_HINT_T1);
}
__declspec(naked) inline void draw_groups() {
    __asm {
        push    eax
        push    ecx
        push    edx
        push    dword ptr [esp + 16]
        call    fetch_groups
        add     esp, 4
        pop     edx
        pop     ecx
        pop     eax
        jmp     dword ptr [native_draw_groups]
    }
}

// --- the Unofficial Patch's checks of memory ---

// Its Vampire.exe asks Windows about 100 times per frame whether an address in the game's DLLs can
// be read. The answers for the memory of loaded DLLs are kept until Windows' clock moves on (at
// most 16 ms) or a DLL is unloaded: the patch asks to find out whether a DLL is still there.
struct MemoryAnswers {
    static constexpr unsigned size = 64;
    std::uintptr_t pages[size] = {};
    std::uint32_t rounds[size] = {};
    MEMORY_BASIC_INFORMATION answers[size] = {};
    std::uint32_t round = 1;
    DWORD clock = 0;
    LONG unloads = 0;
};
inline volatile LONG dll_unloads = 0;
inline void* unload_watch = nullptr;
inline void CALLBACK dll_changed(ULONG reason, const void*, void*) {
    if (reason == 2) InterlockedIncrement(&dll_unloads); // LDR_DLL_NOTIFICATION_REASON_UNLOADED, before its memory goes
}
inline bool watch_unloads() {
    if (unload_watch) return true;
    using Register = LONG(NTAPI*)(ULONG, void(CALLBACK*)(ULONG, const void*, void*), void*, void**);
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto add = ntdll ? reinterpret_cast<Register>(GetProcAddress(ntdll, "LdrRegisterDllNotification")) : nullptr;
    return add && add(0, &dll_changed, nullptr, &unload_watch) >= 0 && unload_watch;
}
inline MemoryAnswers memory_answers;
using Query = SIZE_T(WINAPI*)(LPCVOID, PMEMORY_BASIC_INFORMATION, SIZE_T);
inline Query native_query = nullptr;
inline DWORD query_thread = 0;
inline SIZE_T WINAPI remembered_query(LPCVOID address, PMEMORY_BASIC_INFORMATION out, SIZE_T size) {
    const std::uintptr_t page = reinterpret_cast<std::uintptr_t>(address) >> 12;
    if (!out || size != sizeof *out || GetCurrentThreadId() != query_thread) return native_query(address, out, size);
    const unsigned i = static_cast<unsigned>(page ^ page >> 6) % MemoryAnswers::size;
    MemoryAnswers& m = memory_answers;
    if (const DWORD now = GetTickCount(); now != m.clock || m.unloads != dll_unloads) {
        if (!++m.round) m = {};
        m.clock = now;
        m.unloads = dll_unloads;
    }
    if (m.rounds[i] == m.round && m.pages[i] == page) { *out = m.answers[i]; return size; }
    const SIZE_T got = native_query(address, out, size);
    if (got == size && out->Type == MEM_IMAGE && out->State == MEM_COMMIT) { m.pages[i] = page; m.rounds[i] = m.round; m.answers[i] = *out; }
    return got;
}

// --- traces against the level ---

struct Trace { std::uint32_t words[21]; }; // trace_t
struct WorldState {
    std::uint32_t map, changes, nodes, model;
    bool operator==(const WorldState& o) const { return map == o.map && changes == o.changes && nodes == o.nodes && model == o.model; }
};
struct Question {
    std::uint32_t words[13]; // the ray's start, way, offset and size, its two flags, the mask
    bool operator==(const Question& o) const { return !std::memcmp(words, o.words, sizeof words); }
};
inline bool make_question(const unsigned char* ray, std::uint32_t mask, Question& q) {
    const auto floats = reinterpret_cast<const std::uint32_t*>(ray);
    for (int i = 0; i < 3; ++i) {
        q.words[i] = floats[i];          // start
        q.words[3 + i] = floats[3 + i];  // way
        q.words[6 + i] = floats[6 + i];  // offset of the start
        q.words[9 + i] = floats[9 + i];  // size
    }
    // The two flags (is it a line, does it move) are above the bits that a content mask uses here.
    if (mask & 0xc0000000u) return false;
    q.words[12] = mask | (ray[48] ? 0x40000000u : 0) | (ray[49] ? 0x80000000u : 0);
    return true;
}
class TraceMemory {
public:
    static constexpr unsigned sets = 1024, ways = 4;
    unsigned long long asked = 0, answered = 0;
    void forget() { ++round_; if (!round_) { std::memset(uses_, 0, sizeof uses_); round_ = 1; } }
    void set_world(const WorldState& now) { if (!(now == world_)) { world_ = now; forget(); } }
    static unsigned place(const Question& q) {
        std::uint32_t h = 0x9e3779b9u;
        for (std::uint32_t w : q.words) { h = (h ^ w) * 0x85ebca6bu; h ^= h >> 15; }
        return h % sets;
    }
    const Trace* find(const Question& q, unsigned set) {
        ++asked;
        for (unsigned w = 0; w < ways; ++w)
            if (uses_[set][w] == round_ && questions_[set][w] == q) { ++answered; last_[set] = static_cast<unsigned char>(w); return &answers_[set][w]; }
        return nullptr;
    }
    void keep(const Question& q, unsigned set, const Trace& t) {
        unsigned w = 0;
        while (w < ways && uses_[set][w] == round_) ++w;
        if (w == ways) w = (last_[set] + 1) % ways;
        questions_[set][w] = q;
        answers_[set][w] = t;
        uses_[set][w] = round_;
        last_[set] = static_cast<unsigned char>(w);
    }
private:
    std::uint32_t round_ = 1;
    WorldState world_ = {};
    std::uint32_t uses_[sets][ways] = {};
    unsigned char last_[sets] = {};
    Question questions_[sets][ways] = {};
    Trace answers_[sets][ways] = {};
};
inline TraceMemory trace_memory;

using TraceRay = void(__fastcall*)(void* self, void*, const unsigned char* ray, std::uint32_t mask, void* filter, Trace* out);
inline TraceRay native_trace_ray = nullptr;
inline std::uintptr_t trace_engine = 0;
inline DWORD trace_thread = 0;
constexpr std::uint32_t trace_slot = 0x1748b4, draw_traces = 0xa57194, map_sum = 0x19bf60, map_changes = 0x9afc8c, map_nodes = 0x54abf4,
                        world_model = 0xb42aec;
constexpr int world_only = 1;

inline void __fastcall remembered_trace_ray(void* self, void* edx, const unsigned char* ray, std::uint32_t mask, void* filter, Trace* out) {
    using Kind = int(__thiscall*)(void*);
    const auto dword = [](std::uint32_t rva) { return *reinterpret_cast<const std::uint32_t*>(trace_engine + rva); };
    Question q;
    const auto drawn = reinterpret_cast<const unsigned char*>(static_cast<std::uintptr_t>(dword(draw_traces)));
    if (!filter || GetCurrentThreadId() != trace_thread || !drawn || at<int>(drawn, 0x2c) ||
        at<Kind>(*static_cast<void**>(filter), 4)(filter) != world_only || !make_question(ray, mask, q))
        return native_trace_ray(self, edx, ray, mask, filter, out);
    trace_memory.set_world({dword(map_sum), dword(map_changes), dword(map_nodes), dword(world_model)});
    const unsigned set = TraceMemory::place(q);
    if (const Trace* known = trace_memory.find(q, set)) {
        ++at<int>(self, 4); // the engine's count of traces
        *out = *known;
        return;
    }
    native_trace_ray(self, edx, ray, mask, filter, out);
    trace_memory.keep(q, set, *out);
}

// --- installation ---

inline bool replace(HMODULE module, const Function& f, std::size_t size, void* with, void** original = nullptr) {
    unsigned char expected[16];
    const auto site = reinterpret_cast<unsigned char*>(module) + f.rva;
    if (code_check::goes_to(site, 0xe9, with) && (!original || *original)) return true; // still in place after an engine restart
    if (size < 5 || size > sizeof expected || !code_check::matches(module, f)) return false;
    std::memcpy(expected, site, size);
    void* trampoline = nullptr;
    return host->hook_function(host->context, site, expected, size, with, original ? original : &trampoline) == BLSE_HOOK_OK;
}

inline void install_models() {
    int faces = 0, vectors = 0, ropes = 0;
    if (const HMODULE studio = GetModuleHandleW(L"StudioRender.dll")) {
        const auto base = reinterpret_cast<std::uintptr_t>(studio);
        const Function helpers[] = {{0x6050, 0x3d, 0x554ae3dau}, {0x6090, 0x98, 0x23c0356fu}, {0x6130, 0x3a, 0x8ec5eb0du}};
        const Function normalize = {0xd4b0, 0x43, 0x3e32949au};
        // Its answer is used by the copy below without a call: only if nobody changed it.
        const bool same_normalize = (code_check::matches(studio, normalize) ||
                                     code_check::goes_to(reinterpret_cast<const void*>(base + normalize.rva), 0xe9, reinterpret_cast<void*>(&studio_normalize))) &&
                                    at<const std::uintptr_t>(reinterpret_cast<const void*>(base), 0x7f77c) == base + normalize.rva;
        if (code_check::all_match(studio, helpers)) {
            cache_ready = reinterpret_cast<CacheReady>(base + 0x6050);
            cache_open = reinterpret_cast<CacheOpen>(base + 0x6090);
            shape_scale = reinterpret_cast<const float*>(base + 0x6c530);
            shape_vectors = reinterpret_cast<const unsigned char*>(base + 0x6e008);
            faces += replace(studio, {0x50860, 0x402, 0x9639cc36u}, 5, reinterpret_cast<void*>(&apply_shapes));
        }
        const Function advance[] = {{0x18650, 0x64, 0x96fd7cf4u}, {0x186f0, 0x28, 0x6162aff5u}};
        if (same_normalize && code_check::all_match(studio, advance))
            faces += replace(studio, {0x1b430, 0x245, 0xff3c5164u}, 7, reinterpret_cast<void*>(&copy_shaped_vertices));
        vectors += replace(studio, normalize, 6, reinterpret_cast<void*>(&studio_normalize));
        vectors += replace(studio, {0xeba0, 0x192, 0xa064c18eu}, 8, reinterpret_cast<void*>(&studio_concat));
        vectors += replace(studio, {0xf150, 0x3d, 0x813c7f17u}, 8, reinterpret_cast<void*>(&vector_ma));
    }
    const HMODULE client_dll = GetModuleHandleW(L"client.dll");
    if (client_dll && supported(client_dll)) {
        vectors += replace(client_dll, {0x108a50, 0x18a, 0x357bcefdu}, 8, reinterpret_cast<void*>(&client_concat));
        vectors += replace(client_dll, {0x108fd0, 0x3d, 0x813c7f17u}, 8, reinterpret_cast<void*>(&vector_ma));
        vectors += replace(client_dll, {0x1077e0, 0x8b, 0x7b1b6626u}, 6, reinterpret_cast<void*>(&client_normalize));
        vectors += replace(client_dll, {0x10a980, 0x213, 0x706a0105u}, 7, reinterpret_cast<void*>(&curve_point));
    }
    if (client_dll && supported(client_dll)) {
        const auto base = reinterpret_cast<std::uintptr_t>(client_dll);
        const Function parts[] = {{0x81850, 0x33d, 0xdd80f34cu}, {0x817f0, 0x2b, 0x3fc050c8u}, {0x81820, 0x2b, 0xa02ec500u}, {0x5230, 0x8c, 0xa33c1c89u},
                                  {0x31a20, 0x1b, 0xb17df76cu}, {0x4afc0, 0x89, 0xe63a95e0u}, {0x41e00, 0x22, 0x282b1e8cu}, {0x198d30, 6, 0xb88ea580u},
                                  {0x45630, 0x3b, 0x57c836a1u}, {0x39080, 0x19, 0x04ff5f2fu}};
        rope_eye = reinterpret_cast<const float*>(base + view_origin);
        if (at<const std::uintptr_t>(reinterpret_cast<const void*>(base), normalize_pointer) == base + 0x1077e0 && code_check::all_match(client_dll, parts))
            ropes += replace(client_dll, {0x814e0, 0x30c, 0x7f981847u}, 8, reinterpret_cast<void*>(&rope_segment));
    }
    char line[160];
    sprintf_s(line, "Fast models: %d of 2 functions for faces, %d of 7 for bones and vectors and %d of 1 for cables replaced.", faces, vectors, ropes);
    host->log(line);
}
inline void install_constants() {
    int done = 0;
    if (const HMODULE api = GetModuleHandleW(L"shaderapidx9.dll")) {
        done += replace(api, {0x1d100, 0x74, 0x998f81cbu}, 6, reinterpret_cast<void*>(&set_vertex_constants));
        done += replace(api, {0x31c50, 0x6d, 0xe76254f5u}, 7, reinterpret_cast<void*>(&transpose));
        done += replace(api, {0x35e1f, 0x1f, 0x1aeec9abu}, 5, reinterpret_cast<void*>(&load_matrix));
    }
    char line[96];
    sprintf_s(line, "Fast shader constants: %d of 3 functions replaced.", done);
    host->log(line);
}
inline void install_traces() {
    const HMODULE engine = GetModuleHandleW(L"engine.dll");
    trace_memory.forget();
    if (!engine || !build_check::known(engine, build_check::engine_profile, client_log) || !code_check::matches(engine, {0x6a5c0, 0x332, 0x2f60519fu})) {
        host->log("Remembered traces: off, engine.dll's code differs.");
        return;
    }
    const auto base = reinterpret_cast<std::uintptr_t>(engine);
    void* before = nullptr;
    trace_engine = base;
    trace_thread = GetCurrentThreadId();
    native_trace_ray = reinterpret_cast<TraceRay>(base + 0x6a5c0); // before the hook: it is live as soon as it is written
    if (*reinterpret_cast<const std::uintptr_t*>(base + trace_slot) == reinterpret_cast<std::uintptr_t>(&remembered_trace_ray)) return; // still in place
    if (!BLSE_HOST_HAS(host, hook_pointer) || !host->hook_pointer || *reinterpret_cast<const std::uintptr_t*>(base + trace_slot) != base + 0x6a5c0 ||
        host->hook_pointer(host->context, reinterpret_cast<void**>(base + trace_slot), reinterpret_cast<void*>(&remembered_trace_ray), &before) != BLSE_HOOK_OK) {
        host->log("Remembered traces: off, another plugin changed the engine's traces.");
        return;
    }
    host->log("Remembered traces: a ray against the level that was sent before gets the same answer without the search.");
}
inline void install_view() {
    const HMODULE engine = GetModuleHandleW(L"engine.dll");
    int done = 0;
    if (engine && build_check::known(engine, build_check::engine_profile, client_log)) {
        // The walk's last part is left out: another plugin may take the call there.
        const Function box_side = {0xaecc0, 0x31f, 0x6b1922e6u}, node = {0xd4b50, 0x2b3, 0x437d3032u}, walk = {0x80f60, 0x36f, 0xc70512b2u}, draw = {0x7de00, 0x699, 0xba2546a6u};
        view_engine = reinterpret_cast<std::uintptr_t>(engine);
        if (code_check::matches(engine, box_side)) done += replace(engine, {0x78440, 0x67, 0xd3e3bd86u}, 5, reinterpret_cast<void*>(&cull_box));
        if (code_check::matches(engine, walk)) done += replace(engine, node, 5, reinterpret_cast<void*>(&cull_node), reinterpret_cast<void**>(&native_cull_node));
        done += replace(engine, draw, 6, reinterpret_cast<void*>(&draw_groups), &native_draw_groups);
    }
    char line[96];
    sprintf_s(line, "Fast view: %d of 3 functions replaced.", done);
    host->log(line);
}
inline void** import_slot(HMODULE module, const char* name) {
    __try {
        const auto base = reinterpret_cast<unsigned char*>(module);
        const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
        const auto& table = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (!table.VirtualAddress) return nullptr;
        for (auto d = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + table.VirtualAddress); d->Name; ++d) {
            if (_stricmp(reinterpret_cast<const char*>(base + d->Name), "kernel32.dll") || !d->OriginalFirstThunk) continue;
            const auto names = reinterpret_cast<const IMAGE_THUNK_DATA32*>(base + d->OriginalFirstThunk);
            const auto slots = reinterpret_cast<void**>(base + d->FirstThunk);
            for (int i = 0; names[i].u1.AddressOfData; ++i)
                if (!(names[i].u1.Ordinal & IMAGE_ORDINAL_FLAG32) &&
                    !std::strcmp(reinterpret_cast<const char*>(reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names[i].u1.AddressOfData)->Name), name))
                    return slots + i;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return nullptr;
}
inline void install_queries() {
    if (native_query) return; // Vampire.exe stays loaded when the engine restarts
    void** const slot = import_slot(GetModuleHandleW(nullptr), "VirtualQuery");
    if (!slot || !BLSE_HOST_HAS(host, hook_pointer) || !host->hook_pointer) return;
    if (!watch_unloads()) { host->log("Fast memory checks: off, Windows does not tell when a DLL is unloaded."); return; }
    native_query = reinterpret_cast<Query>(*slot);
    query_thread = GetCurrentThreadId();
    void* before = nullptr;
    if (host->hook_pointer(host->context, slot, reinterpret_cast<void*>(&remembered_query), &before) != BLSE_HOOK_OK) { native_query = nullptr; return; }
    host->log("Fast memory checks: Vampire.exe's questions about the game's DLLs are asked once per clock tick.");
}
inline void install_screen() {
    if (!perf_math::detect_cpu().sse2) return;
    if (enabled("fast_models", "1")) install_models();
    if (enabled("fast_shader_constants", "1")) install_constants();
    if (enabled("remember_traces", "1")) install_traces();
    if (enabled("fast_view", "1")) install_view();
    if (enabled("fast_memory_checks", "1")) install_queries();
}
} // namespace perf_render
#endif
