#pragma once
#include "art.hpp"
#include <cmath>
#include <functional>
#include <random>

namespace art {
struct Shape { float x, y, w, h, angle; Color color; };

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

    std::vector<int> inside;
    // how much the error drops if s is painted here (higher is better)
    auto score = [&](Shape& s) {
        inside.clear();
        float r = 0, g = 0, b = 0, total = 0;
        int good = 0, bad = 0;
        raster(s, [&](int i) {
            if (!solid[i]) { bad++; return; }
            good++;
            if (!visible[i]) return;
            inside.push_back(i);
            r += weight[i] * target[i].r; g += weight[i] * target[i].g; b += weight[i] * target[i].b;
            total += weight[i];
        });
        if (inside.empty() || bad > std::min(12, good / 50)) return -1e30f;
        s.color = { r / total, g / total, b / total };
        float gain = 0;
        for (int i : inside) gain += error[i] - weight[i] * dist(target[i], s.color);
        return gain - bad * 60000.f;
    };
    auto set = [&](int i, Color c) { error[i] = weight[i] * dist(target[i], c); };
    auto reset = [&] {
        for (int i = 0; i < P; i++) { visible[i] = solid[i]; if (solid[i]) error[i] = weight[i] * 120000.f; }
    };

    std::vector<double> total(P);
    auto random = [&](double sum, float limit) {
        int i = std::lower_bound(total.begin(), total.end(), rnd(0, 1) * sum) - total.begin();
        i = std::min(i, P - 1);
        return Shape { i % W + .5f, i / W + .5f, std::exp(rnd(0, std::log(limit))),
                       std::exp(rnd(0, std::log(limit))), rnd(0, 3.14159f), {} };
    };
    auto sumError = [&] {
        double sum = 0;
        for (int i = 0; i < P; i++) total[i] = sum += visible[i] ? error[i] : 0.f;
        return sum;
    };
    auto climb = [&](Shape& best, float& bestScore, int steps) {
        for (int k = 0; k < steps; k++) {
            Shape s = best;
            switch (k % 4) {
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
        float limit = out.size() < 20 ? static_cast<float>(W) : std::max(10.f, 4.f * W / std::sqrt(static_cast<float>(out.size())));
        auto [best, gain] = search(sum, limit, 120, 200);
        if (gain <= 0) { misses++; continue; }
        misses = 0;
        score(best);
        for (int i : inside) set(i, best.color);
        out.push_back(best);
        if (progress && out.size() % 50 == 0) progress(static_cast<int>(out.size() * 30 / maxShapes));
    }

    // refinement: improve or relocate every square with all the others in place
    int n = static_cast<int>(out.size());
    for (int pass = 0; pass < passes; pass++) {
        for (int k = 0; k < n; k++) {
            reset();
            for (int j = 0; j < k; j++) raster(out[j], [&](int i) { if (solid[i]) set(i, out[j].color); });
            for (int j = k + 1; j < n; j++) raster(out[j], [&](int i) { visible[i] = 0; });
            Shape current = out[k];
            float currentScore = score(current);
            climb(current, currentScore, 160);
            auto [fresh, freshScore] = search(sumError(), std::max(10.f, W / 8.f), 30, 60);
            if (freshScore > currentScore) out[k] = fresh;
            else if (currentScore > -1e30f) out[k] = current;
            if (progress && k % 50 == 0) progress(30 + (pass * n + k) * 70 / (passes * n));
        }
    }
    return out;
}
}
