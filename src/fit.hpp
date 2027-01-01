#pragma once
#include "art.hpp"
#include <cmath>
#include <functional>
#include <random>

namespace art {
struct Shape { float x, y, w, h, angle; Color color; bool ellipse = false; };

// Fits rotated squares to the picture, then keeps revisiting each one to improve it.
// Edges count for more, so eyes and outlines get more of the budget.
inline std::vector<Shape> fit(std::vector<Color> const& target, std::vector<bool> const& solid, int W, int H,
                              int maxShapes, int passes, std::function<void(int)> progress = {}) {
    std::mt19937 rng(1);
    auto rnd = [&](float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); };
    int P = W * H;
    std::vector<float> weight(P, 1.f), error(P, 0.f);
    std::vector<char> visible(P, 0);
    auto lum = [&](int x, int y) {
        int i = std::clamp(y, 0, H - 1) * W + std::clamp(x, 0, W - 1);
        return .3f * target[i].r + .6f * target[i].g + .1f * target[i].b;
    };
    int count = 0;
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        int i = y * W + x;
        if (!solid[i]) continue;
        weight[i] = 1.f + std::min(3.f, std::hypot(lum(x + 1, y) - lum(x - 1, y), lum(x, y + 1) - lum(x, y - 1)) / 20.f);
        count++;
    }
    if (!count) return {};

    auto raster = [&](Shape const& s, auto&& f) {
        float c = std::cos(s.angle), n = std::sin(s.angle), hw = s.w / 2, hh = s.h / 2;
        float ex = std::abs(c) * hw + std::abs(n) * hh, ey = std::abs(n) * hw + std::abs(c) * hh;
        for (int y = std::max(0, int(s.y - ey)); y <= std::min(H - 1, int(s.y + ey)); y++)
            for (int x = std::max(0, int(s.x - ex)); x <= std::min(W - 1, int(s.x + ex)); x++) {
                float dx = x + .5f - s.x, dy = y + .5f - s.y;
                if (std::abs(dx * c + dy * n) <= hw && std::abs(dy * c - dx * n) <= hh) f(y * W + x);
            }
    };

    // calls f(y, x0, x1) for each row of the pixels whose centres are inside s
    auto spans = [&](Shape const& s, auto&& f) {
        float c = std::cos(s.angle), n = std::sin(s.angle), hw = s.w / 2, hh = s.h / 2;
        float ey = std::abs(n) * hw + std::abs(c) * hh;
        for (int y = std::max(0, int(s.y - ey)); y <= std::min(H - 1, int(s.y + ey)); y++) {
            float dy = y + .5f - s.y, lo = -1e9f, hi = 1e9f;
            // keep lo..hi inside |dx * a + b| <= half
            auto clip = [&](float a, float b, float half) {
                if (std::abs(a) < 1e-6f) { if (std::abs(b) > half) hi = -1e9f; return; }
                float p = (-half - b) / a, q = (half - b) / a;
                lo = std::max(lo, std::min(p, q)); hi = std::min(hi, std::max(p, q));
            };
            clip(c, dy * n, hw);
            clip(-n, dy * c, hh);
            if (s.ellipse && lo <= hi) {
                // solve the rotated ellipse equation for this row
                float a = hw * hw, b = hh * hh;
                float A = c * c / a + n * n / b, B = 2 * c * n * dy * (1 / a - 1 / b);
                float C = dy * dy * (n * n / a + c * c / b) - 1, D = B * B - 4 * A * C;
                if (D < 0) continue;
                lo = (-B - std::sqrt(D)) / (2 * A); hi = (-B + std::sqrt(D)) / (2 * A);
            }
            if (lo > hi) continue;
            int x0 = std::max(0, static_cast<int>(std::ceil(s.x + lo - .5f)));
            int x1 = std::min(W - 1, static_cast<int>(std::floor(s.x + hi - .5f)));
            if (x0 <= x1) f(y, x0, x1);
        }
    };

    // running totals along each row, so scoring a square costs O(height) instead of O(area)
    struct Sum { double w, r, g, b, sq, err; int seen, good, bad; };
    std::vector<Sum> pre((W + 1) * H);
    auto prepare = [&] {
        for (int y = 0; y < H; y++) {
            Sum t {};
            pre[y * (W + 1)] = t;
            for (int x = 0; x < W; x++) {
                int i = y * W + x;
                if (!solid[i]) t.bad++;
                else {
                    t.good++;
                    if (visible[i]) {
                        double wt = weight[i], r = target[i].r, g = target[i].g, b = target[i].b;
                        t.w += wt; t.r += wt * r; t.g += wt * g; t.b += wt * b;
                        t.sq += wt * (2 * r * r + 4 * g * g + 3 * b * b);
                        t.err += error[i]; t.seen++;
                    }
                }
                pre[y * (W + 1) + x + 1] = t;
            }
        }
    };
    // how much the error drops if s is painted here (higher is better)
    auto score = [&](Shape& s) {
        double w = 0, r = 0, g = 0, b = 0, sq = 0, err = 0;
        int seen = 0, good = 0, bad = 0;
        spans(s, [&](int y, int x0, int x1) {
            Sum const& l = pre[y * (W + 1) + x0];
            Sum const& h = pre[y * (W + 1) + x1 + 1];
            w += h.w - l.w; r += h.r - l.r; g += h.g - l.g; b += h.b - l.b;
            sq += h.sq - l.sq; err += h.err - l.err;
            seen += h.seen - l.seen; good += h.good - l.good; bad += h.bad - l.bad;
        });
        if (!seen || bad > std::min(12, good / 50)) return -1e30f;
        s.color = { float(r / w), float(g / w), float(b / w) };
        return static_cast<float>(err - (sq - (2 * r * r + 4 * g * g + 3 * b * b) / w) - bad * 60000.0);
    };
    auto paint = [&](Shape const& s) {
        spans(s, [&](int y, int x0, int x1) {
            for (int i = y * W + x0; i <= y * W + x1; i++)
                if (solid[i]) error[i] = weight[i] * dist(target[i], s.color);
        });
    };
    auto reset = [&] {
        for (int i = 0; i < P; i++) { visible[i] = solid[i]; if (solid[i]) error[i] = weight[i] * 120000.f; }
    };

    std::vector<double> total(P);
    auto random = [&](double sum, float limit) {
        int i = std::lower_bound(total.begin(), total.end(), rnd(0, 1) * sum) - total.begin();
        i = std::min(i, P - 1);
        return Shape { i % W + .5f, i / W + .5f, std::exp(rnd(0, std::log(limit))),
                       std::exp(rnd(0, std::log(limit))), rnd(0, 3.14159f), {}, rnd(0, 1) < .5f };
    };
    auto sumError = [&] {
        double sum = 0;
        for (int i = 0; i < P; i++) total[i] = sum += visible[i] ? error[i] : 0.f;
        return sum;
    };
    auto climb = [&](Shape& best, float& bestScore, int steps) {
        for (int k = 0; k < steps; k++) {
            Shape s = best;
            switch (k % 5) {
                case 4: s.ellipse = !s.ellipse; break;
                case 0: s.x += rnd(-3, 3); s.y += rnd(-3, 3); break;
                case 1: s.w = std::max(1.f, s.w * rnd(.75f, 1.33f)); break;
                case 2: s.h = std::max(1.f, s.h * rnd(.75f, 1.33f)); break;
                default: s.angle += rnd(-.3f, .3f);
            }
            float v = score(s);
            if (v > bestScore) { best = s; bestScore = v; }
        }
    };
    auto search = [&](double sum, float limit, int tries, int steps) {
        Shape best {}; float bestScore = -1e30f;
        for (int k = 0; k < tries; k++) {
            Shape s = random(sum, limit);
            float v = score(s);
            if (v > bestScore) { best = s; bestScore = v; }
        }
        climb(best, bestScore, steps);
        return std::make_pair(best, bestScore);
    };

    std::vector<Shape> out;
    reset();
    int misses = 0;
    while (static_cast<int>(out.size()) < maxShapes && misses < 100) {
        double sum = sumError();
        if (sum <= 0) break;
        prepare();
        float limit = out.size() < 20 ? static_cast<float>(W) : std::max(10.f, 4.f * W / std::sqrt(static_cast<float>(out.size())));
        auto [best, gain] = search(sum, limit, 120, 200);
        if (gain <= 0) { misses++; continue; }
        misses = 0;
        score(best);
        paint(best);
        out.push_back(best);
        if (progress && out.size() % 50 == 0) progress(static_cast<int>(out.size() * 30 / maxShapes));
    }

    // refinement: improve or relocate every square with all the others in place
    int n = static_cast<int>(out.size());
    std::vector<int> above(P);
    auto cover = [&](Shape const& s, int d) {
        spans(s, [&](int y, int x0, int x1) {
            for (int i = y * W + x0; i <= y * W + x1; i++) above[i] += d;
        });
    };
    for (int pass = 0; pass < passes; pass++) {
        // error holds only the squares below k, above counts the squares on top of k
        reset();
        std::fill(above.begin(), above.end(), 0);
        for (auto const& s : out) cover(s, 1);
        for (int k = 0; k < n; k++) {
            cover(out[k], -1);
            for (int i = 0; i < P; i++) visible[i] = solid[i] && !above[i];
            prepare();
            Shape current = out[k];
            float currentScore = score(current);
            climb(current, currentScore, 160);
            auto [fresh, freshScore] = search(sumError(), std::max(10.f, W / 8.f), 30, 60);
            if (freshScore > currentScore) out[k] = fresh;
            else if (currentScore > -1e30f) out[k] = current;
            paint(out[k]);
            if (progress && k % 50 == 0) progress(30 + (pass * n + k) * 70 / (passes * n));
        }
    }
    return out;
}
}
