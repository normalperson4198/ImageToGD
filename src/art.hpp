#pragma once
#include <algorithm>
#include <string>
#include <vector>

namespace art {
struct Color { float r, g, b; };
struct Rect { int x, y, w, h, color, z; };

inline float dist(Color a, Color b) {
    float r = a.r - b.r, g = a.g - b.g, bl = a.b - b.b;
    return 2 * r * r + 4 * g * g + 3 * bl * bl;
}

// k-means: reduces the picture to at most k colors. Transparent pixels stay -1.
inline std::vector<int> quantize(std::vector<Color> const& px, std::vector<bool> const& solid, int k, std::vector<Color>& palette) {
    std::vector<int> out(px.size(), -1);
    std::vector<float> nearest(px.size(), 1e30f);
    size_t first = std::find(solid.begin(), solid.end(), true) - solid.begin();
    if (first == px.size()) return out;
    palette = { px[first] };
    while (static_cast<int>(palette.size()) < k) {
        size_t best = first; float bestD = 0;
        for (size_t i = 0; i < px.size(); i++) {
            if (!solid[i]) continue;
            nearest[i] = std::min(nearest[i], dist(px[i], palette.back()));
            if (nearest[i] > bestD) { bestD = nearest[i]; best = i; }
        }
        if (bestD < 100) break;
        palette.push_back(px[best]);
    }
    for (int round = 0; round < 10; round++) {
        std::vector<Color> sum(palette.size(), {0, 0, 0});
        std::vector<int> n(palette.size(), 0);
        for (size_t i = 0; i < px.size(); i++) {
            if (!solid[i]) continue;
            int c = 0;
            for (int j = 1; j < static_cast<int>(palette.size()); j++)
                if (dist(px[i], palette[j]) < dist(px[i], palette[c])) c = j;
            out[i] = c;
            sum[c].r += px[i].r; sum[c].g += px[i].g; sum[c].b += px[i].b; n[c]++;
        }
        for (size_t j = 0; j < palette.size(); j++)
            if (n[j]) palette[j] = { sum[j].r / n[j], sum[j].g / n[j], sum[j].b / n[j] };
    }
    return out;
}

// Covers the picture with rectangles. With overlap on, colors are painted back to front,
// so a rectangle may run underneath colors that get drawn on top of it later.
inline std::vector<Rect> cover(std::vector<int> const& grid, int w, int h, int colors, bool overlap) {
    std::vector<int> area(colors, 0), order(colors), rank(colors);
    for (int c : grid) if (c >= 0) area[c]++;
    for (int i = 0; i < colors; i++) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return area[a] > area[b]; });
    for (int i = 0; i < colors; i++) rank[order[i]] = i;

    std::vector<Rect> rects;
    for (int z = 0; z < colors; z++) {
        int color = order[z];
        std::vector<bool> done(grid.size(), false);
        auto need = [&](int i) { return grid[i] == color && !done[i]; };
        auto allowed = [&](int i) {
            if (overlap) return grid[i] >= 0 && rank[grid[i]] >= z;
            return need(i);
        };
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                if (!need(y * w + x)) continue;
                Rect best { x, y, 1, 1, color, z };
                int bestGain = 0, maxW = w - x;
                for (int yy = y; yy < h && maxW > 0; yy++) {
                    int run = 0;
                    while (run < maxW && allowed(yy * w + x + run)) run++;
                    maxW = run;
                    if (!maxW) break;
                    // trim columns on the right that would add nothing new
                    int gain = 0, used = 0;
                    std::vector<int> col(maxW, 0);
                    for (int r = y; r <= yy; r++)
                        for (int c = 0; c < maxW; c++) col[c] += need(r * w + x + c);
                    for (int c = 0; c < maxW; c++)
                        if (col[c]) { gain += col[c]; used = c + 1; }
                    if (gain > bestGain) { bestGain = gain; best.w = used; best.h = yy - y + 1; }
                }
                for (int r = y; r < y + best.h; r++)
                    for (int c = x; c < x + best.w; c++)
                        if (grid[r * w + c] == color) done[r * w + c] = true;
                rects.push_back(best);
            }
        }
    }
    return rects;
}
}
