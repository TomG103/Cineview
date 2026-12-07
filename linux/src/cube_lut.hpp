#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace cineview {

struct CubeLUT {
    bool valid = false;
    std::string title = "None (Rec.709)";
    std::string source_path;
    int size = 0; // 3D lattice dimension N (e.g. 17, 33, 65)
    std::array<float, 3> domain_min{0.0f, 0.0f, 0.0f};
    std::array<float, 3> domain_max{1.0f, 1.0f, 1.0f};
    // Stored in Adobe .cube order: b * N * N + g * N + r, 3 floats per entry
    std::vector<float> data;

    static std::string trim(const std::string& s) {
        size_t a = 0;
        while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
        size_t b = s.size();
        while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
        return s.substr(a, b - a);
    }

    static CubeLUT identity(int n = 2) {
        CubeLUT lut;
        lut.valid = true;
        lut.title = "None (Linear/Bypass)";
        lut.size = n;
        lut.data.resize(static_cast<size_t>(n) * n * n * 3);
        float denom = static_cast<float>(std::max(1, n - 1));
        for (int b = 0; b < n; ++b) {
            for (int g = 0; g < n; ++g) {
                for (int r = 0; r < n; ++r) {
                    size_t idx = (static_cast<size_t>(b) * n * n + g * n + r) * 3;
                    lut.data[idx + 0] = r / denom;
                    lut.data[idx + 1] = g / denom;
                    lut.data[idx + 2] = b / denom;
                }
            }
        }
        return lut;
    }

    static constexpr int kMaxLut3DSize = 129;
    static constexpr int kMaxLut1DSize = 65536;
    static constexpr size_t kMaxTripletFloats = static_cast<size_t>(kMaxLut3DSize) * kMaxLut3DSize * kMaxLut3DSize * 3;
    static constexpr size_t kMaxStreamBytes = 64 * 1024 * 1024;

    static bool valid_domain(const std::array<float, 3>& dmin, const std::array<float, 3>& dmax) {
        for (int c = 0; c < 3; ++c) {
            if (!std::isfinite(dmin[c]) || !std::isfinite(dmax[c])) return false;
            float span = dmax[c] - dmin[c];
            if (!std::isfinite(span) || span <= 1e-6f) return false;
        }
        return true;
    }

    static bool load_from_stream(std::istream& in, const std::string& fallback_name, CubeLUT& out) {
        out = CubeLUT{};
        out.title = fallback_name;

        int size_3d = 0;
        int size_1d = 0;
        bool saw_3d = false;
        bool saw_1d = false;
        size_t total_bytes = 0;
        std::vector<float> raw_triplets;
        std::string line;

        while (std::getline(in, line)) {
            total_bytes += line.size() + 1;
            if (total_bytes > kMaxStreamBytes) return false;

            // Strip comments (# ...)
            auto hash_pos = line.find('#');
            if (hash_pos != std::string::npos) line = line.substr(0, hash_pos);
            line = trim(line);
            if (line.empty()) continue;

            if (line.rfind("TITLE", 0) == 0) {
                std::string t = trim(line.substr(5));
                if (t.size() >= 2 && t.front() == '"' && t.back() == '"') {
                    t = t.substr(1, t.size() - 2);
                }
                if (t.size() > 256) t.resize(256);
                if (!t.empty()) out.title = t;
                continue;
            }
            if (line.rfind("LUT_3D_SIZE", 0) == 0) {
                std::istringstream iss(line.substr(11));
                if (!(iss >> size_3d) || size_3d < 2 || size_3d > kMaxLut3DSize) return false;
                saw_3d = true;
                continue;
            }
            if (line.rfind("LUT_1D_SIZE", 0) == 0) {
                std::istringstream iss(line.substr(11));
                if (!(iss >> size_1d) || size_1d < 2 || size_1d > kMaxLut1DSize) return false;
                saw_1d = true;
                continue;
            }
            if (line.rfind("DOMAIN_MIN", 0) == 0) {
                std::istringstream iss(line.substr(10));
                if (!(iss >> out.domain_min[0] >> out.domain_min[1] >> out.domain_min[2])) return false;
                continue;
            }
            if (line.rfind("DOMAIN_MAX", 0) == 0) {
                std::istringstream iss(line.substr(10));
                if (!(iss >> out.domain_max[0] >> out.domain_max[1] >> out.domain_max[2])) return false;
                continue;
            }
            if (line.rfind("LUT_1D_INPUT_RANGE", 0) == 0 ||
                line.rfind("LUT_3D_INPUT_RANGE", 0) == 0) {
                continue;
            }

            std::istringstream iss(line);
            float r, g, b;
            if (iss >> r >> g >> b) {
                if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b)) return false;
                if (raw_triplets.size() + 3 > kMaxTripletFloats) return false;
                raw_triplets.push_back(r);
                raw_triplets.push_back(g);
                raw_triplets.push_back(b);
            }
        }

        if ((saw_3d && saw_1d) || !valid_domain(out.domain_min, out.domain_max)) {
            return false;
        }

        if (size_3d >= 2 && size_3d <= kMaxLut3DSize) {
            size_t expected = static_cast<size_t>(size_3d) * size_3d * size_3d * 3;
            if (raw_triplets.size() < expected) return false;
            raw_triplets.resize(expected);
            out.size = size_3d;
            out.data = std::move(raw_triplets);
            out.valid = true;
            return true;
        }

        if (size_1d >= 2 && size_1d <= kMaxLut1DSize &&
            raw_triplets.size() >= static_cast<size_t>(size_1d) * 3) {
            // Convert 1D LUT into a 33x33x33 3D LUT so GPU 3D sampler handles both seamlessly
            constexpr int N = 33;
            out.size = N;
            out.data.resize(static_cast<size_t>(N) * N * N * 3);
            auto eval_1d = [&](float x, int ch) -> float {
                float u = std::clamp(x, 0.0f, 1.0f) * static_cast<float>(size_1d - 1);
                int i0 = static_cast<int>(std::floor(u));
                int i1 = std::min(i0 + 1, size_1d - 1);
                float t = u - i0;
                float v0 = raw_triplets[static_cast<size_t>(i0) * 3 + ch];
                float v1 = raw_triplets[static_cast<size_t>(i1) * 3 + ch];
                return v0 + (v1 - v0) * t;
            };
            for (int b = 0; b < N; ++b) {
                float fb = eval_1d(static_cast<float>(b) / (N - 1), 2);
                for (int g = 0; g < N; ++g) {
                    float fg = eval_1d(static_cast<float>(g) / (N - 1), 1);
                    for (int r = 0; r < N; ++r) {
                        float fr = eval_1d(static_cast<float>(r) / (N - 1), 0);
                        size_t idx = (static_cast<size_t>(b) * N * N + g * N + r) * 3;
                        out.data[idx + 0] = fr;
                        out.data[idx + 1] = fg;
                        out.data[idx + 2] = fb;
                    }
                }
            }
            out.valid = true;
            return true;
        }

        return false;
    }

    static bool load_from_file(const std::string& path, CubeLUT& out) {
        std::error_code ec;
        auto fsize = std::filesystem::file_size(path, ec);
        if (ec || fsize > kMaxStreamBytes) return false;
        std::ifstream ifs(path);
        if (!ifs) return false;
        std::filesystem::path p(path);
        bool ok = load_from_stream(ifs, p.stem().string(), out);
        if (ok) out.source_path = path;
        return ok;
    }

    std::array<float, 3> sample(float r, float g, float b) const {
        if (!valid || size < 2 || size > kMaxLut3DSize ||
            data.size() < static_cast<size_t>(size) * size * size * 3) {
            return {
                std::isfinite(r) ? r : 0.0f,
                std::isfinite(g) ? g : 0.0f,
                std::isfinite(b) ? b : 0.0f
            };
        }

        auto norm_ch = [&](float v, int ch) -> float {
            if (!std::isfinite(v)) return 0.0f;
            float lo = domain_min[ch];
            float hi = domain_max[ch];
            float span = hi - lo;
            if (!std::isfinite(lo) || !std::isfinite(hi) || !std::isfinite(span) || span <= 1e-6f) {
                return std::clamp(v, 0.0f, 1.0f);
            }
            float u = (v - lo) / span;
            return std::isfinite(u) ? std::clamp(u, 0.0f, 1.0f) : 0.0f;
        };

        float nr = norm_ch(r, 0) * static_cast<float>(size - 1);
        float ng = norm_ch(g, 1) * static_cast<float>(size - 1);
        float nb = norm_ch(b, 2) * static_cast<float>(size - 1);

        int r0 = std::clamp(static_cast<int>(std::floor(nr)), 0, size - 1);
        int g0 = std::clamp(static_cast<int>(std::floor(ng)), 0, size - 1);
        int b0 = std::clamp(static_cast<int>(std::floor(nb)), 0, size - 1);
        int r1 = std::clamp(r0 + 1, 0, size - 1);
        int g1 = std::clamp(g0 + 1, 0, size - 1);
        int b1 = std::clamp(b0 + 1, 0, size - 1);

        float tr = nr - r0;
        float tg = ng - g0;
        float tb = nb - b0;

        auto at = [&](int ri, int gi, int bi, int ch) -> float {
            size_t idx = (static_cast<size_t>(bi) * size * size + gi * size + ri) * 3 + ch;
            return data[idx];
        };

        std::array<float, 3> out{};
        for (int ch = 0; ch < 3; ++ch) {
            float c000 = at(r0, g0, b0, ch);
            float c100 = at(r1, g0, b0, ch);
            float c010 = at(r0, g1, b0, ch);
            float c110 = at(r1, g1, b0, ch);
            float c001 = at(r0, g0, b1, ch);
            float c101 = at(r1, g0, b1, ch);
            float c011 = at(r0, g1, b1, ch);
            float c111 = at(r1, g1, b1, ch);

            float c00 = c000 + (c100 - c000) * tr;
            float c10 = c010 + (c110 - c010) * tr;
            float c01 = c001 + (c101 - c001) * tr;
            float c11 = c011 + (c111 - c011) * tr;

            float c0 = c00 + (c10 - c00) * tg;
            float c1 = c01 + (c11 - c01) * tg;

            out[ch] = std::clamp(c0 + (c1 - c0) * tb, 0.0f, 1.0f);
        }
        return out;
    }

    void apply_rgb(float& r, float& g, float& b, float intensity = 1.0f) const {
        if (!valid || intensity <= 0.0001f) return;
        auto s = sample(r, g, b);
        float t = std::clamp(intensity, 0.0f, 1.0f);
        r = r + (s[0] - r) * t;
        g = g + (s[1] - g) * t;
        b = b + (s[2] - b) * t;
    }

    std::vector<uint8_t> to_rgba8_volume() const {
        if (!valid || size < 2) {
            auto id = identity(2);
            return id.to_rgba8_volume();
        }
        size_t count = static_cast<size_t>(size) * size * size;
        std::vector<uint8_t> vol(count * 4);
        for (size_t i = 0; i < count; ++i) {
            vol[i * 4 + 0] = static_cast<uint8_t>(std::clamp(data[i * 3 + 0], 0.0f, 1.0f) * 255.0f + 0.5f);
            vol[i * 4 + 1] = static_cast<uint8_t>(std::clamp(data[i * 3 + 1], 0.0f, 1.0f) * 255.0f + 0.5f);
            vol[i * 4 + 2] = static_cast<uint8_t>(std::clamp(data[i * 3 + 2], 0.0f, 1.0f) * 255.0f + 0.5f);
            vol[i * 4 + 3] = 255;
        }
        return vol;
    }
};

} // namespace cineview
