#define NOMINMAX

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <thread>

#undef min
#undef max
#include "pmalloc_job.hpp" // pmalloc::ext::job::Tp
#include "strfast.hpp"     // str::string, str::ct, str::checkVT100

namespace {

struct Vec3 {
    float x, y, z;
};

constexpr Vec3 kVerts[8] = {
    {-1.f, -1.f, -1.f},
    { 1.f, -1.f, -1.f},
    { 1.f,  1.f, -1.f},
    {-1.f,  1.f, -1.f},
    {-1.f, -1.f,  1.f},
    { 1.f, -1.f,  1.f},
    { 1.f,  1.f,  1.f},
    {-1.f,  1.f,  1.f},
};

// 12 треугольников (6 граней) + базовая нормаль грани
struct Tri {
    int v0, v1, v2;
    Vec3 n;
    uint8_t r, g, b;
};

constexpr Tri kTris[12] = {
    // +Z (передняя)
    {4, 5, 6, { 0.f,  0.f,  1.f}, 255,  40, 140},
    {4, 6, 7, { 0.f,  0.f,  1.f}, 255,  40, 140},
    // -Z (задняя)
    {1, 0, 3, { 0.f,  0.f, -1.f},  80, 160, 255},
    {1, 3, 2, { 0.f,  0.f, -1.f},  80, 160, 255},
    // +X (правая)
    {5, 1, 2, { 1.f,  0.f,  0.f},  70, 230, 160},
    {5, 2, 6, { 1.f,  0.f,  0.f},  70, 230, 160},
    // -X (левая)
    {0, 4, 7, {-1.f,  0.f,  0.f}, 255, 170,  50},
    {0, 7, 3, {-1.f,  0.f,  0.f}, 255, 170,  50},
    // +Y (верхняя)
    {7, 6, 2, { 0.f,  1.f,  0.f}, 180, 120, 255},
    {7, 2, 3, { 0.f,  1.f,  0.f}, 180, 120, 255},
    // -Y (нижняя)
    {0, 1, 5, { 0.f, -1.f,  0.f}, 120, 130, 150},
    {0, 5, 4, { 0.f, -1.f,  0.f}, 120, 130, 150},
};

inline Vec3 rot_xyz(Vec3 v, float ax, float ay, float az) noexcept {
    // X
    float cx = std::cos(ax), sx = std::sin(ax);
    float y1 = v.y * cx - v.z * sx;
    float z1 = v.y * sx + v.z * cx;
    float x1 = v.x;
    // Y
    float cy = std::cos(ay), sy = std::sin(ay);
    float x2 = x1 * cy + z1 * sy;
    float z2 = -x1 * sy + z1 * cy;
    float y2 = y1;
    // Z
    float cz = std::cos(az), sz = std::sin(az);
    float x3 = x2 * cz - y2 * sz;
    float y3 = x2 * sz + y2 * cz;
    return {x3, y3, z2};
}

inline float edge_fn(float ax, float ay, float bx, float by, float px, float py) noexcept {
    return (px - ax) * (by - ay) - (py - ay) * (bx - ax);
}

// Яркость 0..1 -> символ. Шкалу можно заменить на свою.
inline char shade_char(float lum) noexcept {
    static constexpr char ramp[] = " .:-=+*#%@"; // 10 символов, индексы 0..9
    int i = static_cast<int>(lum * 9.99f);
    i = i < 0 ? 0 : (i > 9 ? 9 : i);
    return ramp[i];
}

struct TermBuffer {
    int w;
    int h;
    float* zbuf;
    uint8_t* rgb;
    float* lum;

    TermBuffer(int width, int height) : w(width), h(height) {
        const size_t n = static_cast<size_t>(w) * static_cast<size_t>(h);
        zbuf = static_cast<float*>(pmalloc::pm_malloc(sizeof(float) * n));
        rgb  = static_cast<uint8_t*>(pmalloc::pm_malloc(3 * n));
        lum  = static_cast<float*>(pmalloc::pm_malloc(sizeof(float) * n));
    }

    ~TermBuffer() {
        pmalloc::pm_free(zbuf);
        pmalloc::pm_free(rgb);
        pmalloc::pm_free(lum);
    }

    TermBuffer(const TermBuffer&) = delete;
    TermBuffer& operator=(const TermBuffer&) = delete;

    void clear() noexcept {
        const size_t n = static_cast<size_t>(w) * static_cast<size_t>(h);
        for (size_t i = 0; i < n; ++i) {
            zbuf[i] = std::numeric_limits<float>::infinity();
            lum[i]  = 0.f;
        }
        std::memset(rgb, 0, 3 * n);
    }
};

struct PreparedTri {
    float x0, y0, x1, y1, x2, y2;
    float inv_z0, inv_z1, inv_z2;
    float min_y, max_y;
    int x_start, x_end;
    float inv_area;
    float ndotl;
    uint8_t r, g, b;
};

// Растеризует куб в fb и собирает текст кадра в frame.
// Вывод в консоль НЕ делает: им занимается main, чтобы замер был честным.
void render_frame(TermBuffer& fb,
                  pmalloc::ext::job::Tp& pool,
                  str::string& frame,
                  float ax, float ay, float az,
                  bool use_color) {
    Vec3 tv[8];
    struct Proj { float sx, sy, inv_z; bool ok; } pv[8];

    const float cam_dist = 3.4f;
    const float aspect = (static_cast<float>(fb.w) / static_cast<float>(std::max(1, fb.h))) * 0.5f;
    const float fov = 1.6f;

    for (int i = 0; i < 8; ++i) {
        tv[i] = rot_xyz(kVerts[i], ax, ay, az);
        const float z = tv[i].z + cam_dist;
        if (z <= 0.1f) {
            pv[i] = {0.f, 0.f, 0.f, false};
            continue;
        }
        const float inv_z = 1.f / z;
        const float ndc_x = (tv[i].x * fov * inv_z) / aspect;
        const float ndc_y = (tv[i].y * fov * inv_z);
        const float sx = (ndc_x * 0.5f + 0.5f) * static_cast<float>(fb.w - 1);
        const float sy = (-ndc_y * 0.5f + 0.5f) * static_cast<float>(fb.h - 1);
        pv[i] = {sx, sy, inv_z, true};
    }

    const Vec3 light{-0.45f, 0.65f, -0.61f};

    // Готовим видимые треугольники 1 раз на кадр, а не в каждой строке
    PreparedTri vis[12];
    int vis_count = 0;
    for (int t = 0; t < 12; ++t) {
        const Tri& tri = kTris[t];
        if (!pv[tri.v0].ok || !pv[tri.v1].ok || !pv[tri.v2].ok) continue;

        const Vec3 rn = rot_xyz(tri.n, ax, ay, az);
        if (rn.z >= 0.f) continue;

        const float x0 = pv[tri.v0].sx, y0 = pv[tri.v0].sy;
        const float x1 = pv[tri.v1].sx, y1 = pv[tri.v1].sy;
        const float x2 = pv[tri.v2].sx, y2 = pv[tri.v2].sy;

        const float area = edge_fn(x0, y0, x1, y1, x2, y2);
        if (area >= 0.f) continue;

        const int x_start = std::max(0, static_cast<int>(std::floor(std::min({x0, x1, x2}))));
        const int x_end   = std::min(fb.w - 1, static_cast<int>(std::ceil(std::max({x0, x1, x2}))));
        if (x_start > x_end) continue;

        const float ndotl = std::max(0.15f, rn.x * light.x + rn.y * light.y + rn.z * light.z);
        vis[vis_count++] = {
            x0, y0, x1, y1, x2, y2,
            pv[tri.v0].inv_z, pv[tri.v1].inv_z, pv[tri.v2].inv_z,
            std::min({y0, y1, y2}), std::max({y0, y1, y2}),
            x_start, x_end,
            1.f / area,
            ndotl,
            static_cast<uint8_t>(std::min(255.f, tri.r * ndotl)),
            static_cast<uint8_t>(std::min(255.f, tri.g * ndotl)),
            static_cast<uint8_t>(std::min(255.f, tri.b * ndotl)),
        };
    }

    // Каждый поток чистит и растеризует свои строки
    pool.parallel_for(0, static_cast<size_t>(fb.h), [&](size_t row_idx) noexcept {
        const int y = static_cast<int>(row_idx);
        const float py = static_cast<float>(y) + 0.5f;
        const size_t row_off = row_idx * static_cast<size_t>(fb.w);

        float* zrow = fb.zbuf + row_off;
        float* lrow = fb.lum  + row_off;
        uint8_t* crow = fb.rgb + row_off * 3;

        for (int x = 0; x < fb.w; ++x) {
            zrow[x] = std::numeric_limits<float>::infinity();
            lrow[x] = 0.f;
        }
        std::memset(crow, 0, static_cast<size_t>(fb.w) * 3);

        for (int t = 0; t < vis_count; ++t) {
            const PreparedTri& tr = vis[t];
            if (py < tr.min_y || py > tr.max_y) continue;

            for (int x = tr.x_start; x <= tr.x_end; ++x) {
                const float px = static_cast<float>(x) + 0.5f;
                const float w0 = edge_fn(tr.x1, tr.y1, tr.x2, tr.y2, px, py) * tr.inv_area;
                const float w1 = edge_fn(tr.x2, tr.y2, tr.x0, tr.y0, px, py) * tr.inv_area;
                const float w2 = 1.f - w0 - w1;

                if (w0 >= 0.f && w1 >= 0.f && w2 >= 0.f) {
                    const float z = 1.f / (w0 * tr.inv_z0 + w1 * tr.inv_z1 + w2 * tr.inv_z2);
                    if (z < zrow[x]) {
                        zrow[x] = z;
                        lrow[x] = tr.ndotl;
                        crow[x * 3 + 0] = tr.r;
                        crow[x * 3 + 1] = tr.g;
                        crow[x * 3 + 2] = tr.b;
                    }
                }
            }
        }
    }, /*grain=*/1);

    // Переиспользуем буфер кадра без реаллокаций
    frame.clear();
    frame += "\x1b[H";

    // Код цвета пишем только когда он изменился относительно предыдущей клетки.
    // Пустые клетки (пробел) цвета не требуют, поэтому сброс для них не нужен.
    int last_r = -1, last_g = -1, last_b = -1;
    char ansi_tmp[32];

    for (int y = 0; y < fb.h; ++y) {
        for (int x = 0; x < fb.w; ++x) {
            const size_t idx = static_cast<size_t>(y) * static_cast<size_t>(fb.w) + static_cast<size_t>(x);
            if (!std::isfinite(fb.zbuf[idx])) {
                frame += ' ';
                continue;
            }
            const char ch = shade_char(fb.lum[idx]);
            if (use_color) {
                const uint8_t r = fb.rgb[idx * 3 + 0];
                const uint8_t g = fb.rgb[idx * 3 + 1];
                const uint8_t b = fb.rgb[idx * 3 + 2];
                if (r != last_r || g != last_g || b != last_b) {
                    char* p = ansi_tmp;
                    std::memcpy(p, "\x1b[38;2;", 7);
                    p += 7;
                    p = str::detail::write_u8(p, r);
                    *p++ = ';';
                    p = str::detail::write_u8(p, g);
                    *p++ = ';';
                    p = str::detail::write_u8(p, b);
                    *p++ = 'm';
                    frame.append(ansi_tmp, static_cast<size_t>(p - ansi_tmp));
                    last_r = r;
                    last_g = g;
                    last_b = b;
                }
            }
            frame += ch;
        }
        frame += '\n';
    }
    if (use_color) frame += "\x1b[0m";
}

} // namespace

int main(int argc, char** argv) {
    int width  = 100;
    int height = 38;
    int frames = 11300;

    if (argc >= 2) width  = std::max(20, std::atoi(argv[1]));
    if (argc >= 3) height = std::max(10, std::atoi(argv[2]));
    if (argc >= 4) frames = std::max(1,  std::atoi(argv[3]));

    const bool use_color = str::checkVT100();
    TermBuffer fb(width, height);
    pmalloc::ext::job::Tp pool(16);

    // Буфер кадра создаётся один раз; запас с учётом цветовых кодов
    str::string frame;
    frame.reserve(static_cast<size_t>(width) * static_cast<size_t>(height) * 24);

    std::printf("\x1b[2J\x1b[?25l");
    std::fflush(stdout);

    using Clock = std::chrono::steady_clock;
    double render_sec = 0.0; // растеризация + сборка строки
    const auto t0 = Clock::now();

    for (int f = 0; f < frames; ++f) {
        const float t = static_cast<float>(f) * 0.045f;

        const auto r0 = Clock::now();
        render_frame(fb, pool, frame, t * 0.8f, t * 1.3f, t * 0.5f, use_color);
        render_sec += std::chrono::duration<double>(Clock::now() - r0).count();

        std::fwrite(frame.c_str(), 1, frame.size(), stdout);
        std::fflush(stdout);
        // std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
    int name = 0;
    const double sec = std::chrono::duration<double>(Clock::now() - t0).count();

    std::printf("\x1b[?25h\x1b[0m\n[done] %d frames in %.2fs (%.1f fps, %dx%d)\n"
                "       render only: %.3f ms/frame, output: %.3f ms/frame\n",
                frames, sec, frames / sec, width, height,
                render_sec * 1000.0 / frames,
                (sec - render_sec) * 1000.0 / frames);
    return 0;
}
