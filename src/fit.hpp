#pragma once
#include "art.hpp"
#include <cmath>
#include <random>

namespace art {
struct Shape { float x, y, w, h, angle; Color color; };

// Builds the picture from tilted, stretched squares, biggest improvements first.
inline std::vector<Shape> fit(std::vector<Color> const& target, std::vector<bool> const& solid, int W, int H, int maxShapes) {
    std::mt19937 rng(1);
    auto rnd = [&](float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); };
    std::vector<Color> canvas(W * H, {0, 0, 0});
    std::vector<float> error(W * H, 0.f);
    for (int i = 0; i < W * H; i++) if (solid[i]) error[i] = dist(target[i], canvas[i]);
    std::vector<int> inside;

    // returns how much the error would drop (higher is better)
    auto score = [&](Shape& s) {
        inside.clear();
        float c = std::cos(s.angle), n = std::sin(s.angle), hw = s.w / 2, hh = s.h / 2;
        float ex = std::abs(c) * hw + std::abs(n) * hh, ey = std::abs(n) * hw + std::abs(c) * hh;
        Color sum {0, 0, 0};
        int good = 0, bad = 0;
        for (int y = std::max(0, int(s.y - ey)); y <= std::min(H - 1, int(s.y + ey)); y++) {
            for (int x = std::max(0, int(s.x - ex)); x <= std::min(W - 1, int(s.x + ex)); x++) {
                float dx = x + .5f - s.x, dy = y + .5f - s.y;
                if (std::abs(dx * c + dy * n) > hw || std::abs(dy * c - dx * n) > hh) continue;
                int i = y * W + x;
                if (!solid[i]) { bad++; continue; }
                inside.push_back(i);
                sum.r += target[i].r; sum.g += target[i].g; sum.b += target[i].b; good++;
            }
        }
        if (!good || bad > good / 100) return -1.f;
        s.color = { sum.r / good, sum.g / good, sum.b / good };
        float gain = 0;
        for (int i : inside) gain += error[i] - dist(target[i], s.color);
        return gain - bad * 300000.f;
    };

    std::vector<Shape> out;
    std::vector<double> total(W * H);
    int misses = 0;
    while (static_cast<int>(out.size()) < maxShapes) {
        double sum = 0;
        for (int i = 0; i < W * H; i++) total[i] = sum += error[i];
        if (sum <= 0) break;
        Shape best {}; float bestScore = 0;
        for (int k = 0; k < 80; k++) {
            int i = std::lower_bound(total.begin(), total.end(), rnd(0, 1) * sum) - total.begin();
            i = std::min(i, W * H - 1);
            float limit = out.size() < 30 ? W / 2.f : W / 6.f;
            Shape s { i % W + .5f, i / W + .5f, std::exp(rnd(0, std::log(limit))), std::exp(rnd(0, std::log(limit))), rnd(0, 3.14159f), {} };
            float v = score(s);
            if (v > bestScore) { best = s; bestScore = v; }
        }
        if (bestScore <= 0) { if (++misses > 100) break; continue; }
        misses = 0;
        for (int k = 0; k < 150; k++) {
            Shape s = best;
            switch (k % 4) {
                case 0: s.x += rnd(-4, 4); s.y += rnd(-4, 4); break;
                case 1: s.w = std::max(1.f, s.w * rnd(.7f, 1.4f)); break;
                case 2: s.h = std::max(1.f, s.h * rnd(.7f, 1.4f)); break;
                default: s.angle += rnd(-.4f, .4f);
            }
            float v = score(s);
            if (v > bestScore) { best = s; bestScore = v; }
        }
        score(best); // refill the covered pixel list
        for (int i : inside) { canvas[i] = best.color; error[i] = dist(target[i], best.color); }
        out.push_back(best);
    }
    return out;
}
}
