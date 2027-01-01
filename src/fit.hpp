#pragma once
#include "art.hpp"
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <random>
#include <thread>

namespace art {
// A unit square or circle, stretched to w x h and turned by angle.
// Image coordinates (y points down), angle in radians, clockwise.
struct Shape { float x, y, w, h, angle; Color color; bool ellipse; };

struct Options {
    bool ellipses = true;
    int passes = 8;   // upper limit of refinement passes
    int threads = 0;  // 0 = pick from the hardware
};

// A tiny thread pool: run(n, f) calls f(0..n-1) and returns when all calls are done.
class Pool {
    std::vector<std::thread> m_workers;
    std::mutex m_mutex;
    std::condition_variable m_wake, m_done;
    std::function<void(int)> m_job;
    int m_next = 0, m_count = 0, m_left = 0;
    bool m_quit = false;

    void work(std::unique_lock<std::mutex>& lock) {
        while (m_next < m_count) {
            int i = m_next++;
            lock.unlock();
            m_job(i);
            lock.lock();
            if (--m_left == 0) m_done.notify_all();
        }
    }

public:
    explicit Pool(int threads) {
        for (int t = 1; t < threads; t++)
            m_workers.emplace_back([this] {
                std::unique_lock<std::mutex> lock(m_mutex);
                while (!m_quit) {
                    work(lock);
                    m_wake.wait(lock, [this] { return m_quit || m_next < m_count; });
                }
            });
    }
    ~Pool() {
        { std::lock_guard<std::mutex> lock(m_mutex); m_quit = true; }
        m_wake.notify_all();
        for (auto& w : m_workers) w.join();
    }
    void run(int n, std::function<void(int)> job) {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_job = std::move(job);
        m_next = 0; m_count = n; m_left = n;
        m_wake.notify_all();
        work(lock);
        m_done.wait(lock, [this] { return m_left == 0; });
    }
};

class Fitter {
    static constexpr float PI = 3.14159265f;
    static constexpr float NONE = -1e30f;
    // smallest error drop worth one more object (about 4 pixels that are clearly wrong)
    static constexpr float MIN_GAIN = 4000.f;

    struct Sum { double w, r, g, b, sq, err; int seen, good, bad; };
    struct Found { Shape shape {}; float gain = NONE; };

    std::vector<Color> const& m_target;
    std::vector<bool> const& m_solid;
    int W, H, P;
    Options m_opt;
    std::vector<float> m_weight, m_error;
    std::vector<char> m_visible;
    std::vector<Sum> m_pre;
    std::vector<double> m_total;
    double m_sum = 0;

    // calls f(y, x0, x1) for each row of the pixels whose centres are inside s
    template <class F>
    void spans(Shape const& s, F&& f) const {
        float ax = std::cos(s.angle) * s.w, ay = std::sin(s.angle) * s.w;
        float bx = -std::sin(s.angle) * s.h, by = std::cos(s.angle) * s.h;
        float det = ax * by - bx * ay;
        if (std::abs(det) < .25f) return;
        float ux = by / det, uy = -bx / det, vx = -ay / det, vy = ax / det;
        float ey = (std::abs(ay) + std::abs(by)) / 2;
        int last = std::min(H - 1, static_cast<int>(s.y + ey));
        for (int y = std::max(0, static_cast<int>(s.y - ey)); y <= last; y++) {
            float dy = y + .5f - s.y, u = uy * dy, v = vy * dy, lo = -1e9f, hi = 1e9f;
            // keep lo..hi inside a * dx + b <= limit
            auto below = [&](float a, float b, float limit) {
                if (std::abs(a) < 1e-7f) { if (b > limit) hi = -1e9f; return; }
                float edge = (limit - b) / a;
                if (a > 0) hi = std::min(hi, edge); else lo = std::max(lo, edge);
            };
            if (s.ellipse) {
                float A = ux * ux + vx * vx, B = 2 * (u * ux + v * vx), C = u * u + v * v - .25f;
                float D = B * B - 4 * A * C;
                if (D < 0) continue;
                float root = std::sqrt(D);
                lo = (-B - root) / (2 * A); hi = (-B + root) / (2 * A);
            } else {
                below(ux, u, .5f); below(-ux, -u, .5f);
                below(vx, v, .5f); below(-vx, -v, .5f);
            }
            if (lo > hi) continue;
            int x0 = std::max(0, static_cast<int>(std::ceil(s.x + lo - .5f)));
            int x1 = std::min(W - 1, static_cast<int>(std::floor(s.x + hi - .5f)));
            if (x0 <= x1) f(y, x0, x1);
        }
    }

    // running totals along each row, so scoring a shape costs O(height) instead of O(area)
    void prepare() {
        for (int y = 0; y < H; y++) {
            Sum t {};
            m_pre[y * (W + 1)] = t;
            for (int x = 0; x < W; x++) {
                int i = y * W + x;
                if (!m_solid[i]) t.bad++;
                else {
                    t.good++;
                    if (m_visible[i]) {
                        double wt = m_weight[i], r = m_target[i].r, g = m_target[i].g, b = m_target[i].b;
                        t.w += wt; t.r += wt * r; t.g += wt * g; t.b += wt * b;
                        t.sq += wt * (2 * r * r + 4 * g * g + 3 * b * b);
                        t.err += m_error[i]; t.seen++;
                    }
                }
                m_pre[y * (W + 1) + x + 1] = t;
            }
        }
        double sum = 0;
        for (int i = 0; i < P; i++) m_total[i] = sum += m_visible[i] ? m_error[i] : 0.f;
        m_sum = sum;
    }

    // how much the error drops if s is painted here (higher is better); also picks its color
    float score(Shape& s) const {
        double w = 0, r = 0, g = 0, b = 0, sq = 0, err = 0;
        int seen = 0, good = 0, bad = 0;
        spans(s, [&](int y, int x0, int x1) {
            Sum const& l = m_pre[y * (W + 1) + x0];
            Sum const& h = m_pre[y * (W + 1) + x1 + 1];
            w += h.w - l.w; r += h.r - l.r; g += h.g - l.g; b += h.b - l.b;
            sq += h.sq - l.sq; err += h.err - l.err;
            seen += h.seen - l.seen; good += h.good - l.good; bad += h.bad - l.bad;
        });
        if (!seen || bad > std::min(12, good / 50)) return NONE;
        s.color = { float(r / w), float(g / w), float(b / w) };
        return static_cast<float>(err - (sq - (2 * r * r + 4 * g * g + 3 * b * b) / w) - bad * 60000.0);
    }

    void paint(Shape const& s) {
        spans(s, [&](int y, int x0, int x1) {
            for (int i = y * W + x0; i <= y * W + x1; i++)
                if (m_solid[i]) m_error[i] = m_weight[i] * dist(m_target[i], s.color);
        });
    }

    void clearCanvas() {
        for (int i = 0; i < P; i++) {
            m_visible[i] = m_solid[i];
            if (m_solid[i]) m_error[i] = m_weight[i] * 120000.f;
        }
    }

    using Rng = std::minstd_rand;
    static float rnd(Rng& rng, float a, float b) {
        return a + (b - a) * (rng() - 1) * (1.f / 2147483646.f);
    }

    // a random shape centred on a pixel that is still wrong
    Shape random(Rng& rng, float limit) const {
        int i = std::lower_bound(m_total.begin(), m_total.end(), rnd(rng, 0, 1) * m_sum) - m_total.begin();
        i = std::min(i, P - 1);
        float w = std::exp(rnd(rng, 0, std::log(limit))), h = std::exp(rnd(rng, 0, std::log(limit)));
        bool ellipse = m_opt.ellipses && rnd(rng, 0, 1) < .5f;
        return { i % W + .5f, i / W + .5f, w, h, rnd(rng, -PI, PI), {}, ellipse };
    }

    // one small random change
    Shape mutate(Shape s, Rng& rng) const {
        float reach = 1.f + std::min(s.w, s.h) * .15f;
        float c = std::cos(s.angle), n = std::sin(s.angle);
        switch (static_cast<int>(rnd(rng, 0.f, 8.999f))) {
            case 0: s.x += rnd(rng, -reach, reach); s.y += rnd(rng, -reach, reach); break;
            case 1: s.w = std::max(1.f, s.w * rnd(rng, .75f, 1.33f)); break;
            case 2: s.h = std::max(1.f, s.h * rnd(rng, .75f, 1.33f)); break;
            case 3: s.angle += rnd(rng, -.35f, .35f); break;
            // drag one side and keep the opposite side where it is
            case 4: {
                float d = std::max(1.f - s.w, rnd(rng, -3.f, 3.f)), side = rnd(rng, 0, 1) < .5f ? -.5f : .5f;
                s.w += d; s.x += side * d * c; s.y += side * d * n; break;
            }
            case 5: {
                float d = std::max(1.f - s.h, rnd(rng, -3.f, 3.f)), side = rnd(rng, 0, 1) < .5f ? -.5f : .5f;
                s.h += d; s.x -= side * d * n; s.y += side * d * c; break;
            }
            case 6: s.angle += rnd(rng, 0, 1) < .5f ? PI / 2 : PI / 4; break;
            case 7: s.ellipse = m_opt.ellipses && !s.ellipse; break;
            default: s.angle += rnd(rng, -.08f, .08f);
        }
        return s;
    }

    void climb(Found& best, Rng& rng, int patience, int limit) const {
        for (int k = 0, fails = 0; k < limit && fails < patience; k++) {
            Shape s = mutate(best.shape, rng);
            float v = score(s);
            if (v > best.gain) { best = { s, v }; fails = 0; } else fails++;
        }
    }

    Found search(uint32_t seed, float limit, int tries, int patience) const {
        Rng rng(seed * 2654435761u % 2147483647u + 1);
        Found best;
        for (int k = 0; k < tries; k++) {
            Shape s = random(rng, limit);
            float v = score(s);
            if (v > best.gain) best = { s, v };
        }
        if (best.gain > NONE) climb(best, rng, patience, 400);
        return best;
    }

    double canvasError() const {
        double sum = 0;
        for (int i = 0; i < P; i++) if (m_solid[i]) sum += m_error[i];
        return sum;
    }

public:
    Fitter(std::vector<Color> const& target, std::vector<bool> const& solid, int width, int height, Options opt)
        : m_target(target), m_solid(solid), W(width), H(height), P(width * height), m_opt(opt),
          m_weight(P, 1.f), m_error(P, 0.f), m_visible(P, 0), m_pre((W + 1) * H), m_total(P) {}

    // Returns shapes back to front. progress gets 0..100; stop is polled to abort early.
    std::vector<Shape> run(int maxShapes, std::function<void(int)> progress, std::atomic_bool const* stop) {
        auto lum = [&](int x, int y) {
            int i = std::clamp(y, 0, H - 1) * W + std::clamp(x, 0, W - 1);
            return .3f * m_target[i].r + .6f * m_target[i].g + .1f * m_target[i].b;
        };
        // edges count for more, so eyes and outlines get more of the budget
        int count = 0;
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            int i = y * W + x;
            if (!m_solid[i]) continue;
            m_weight[i] = 1.f + std::min(3.f, std::hypot(lum(x + 1, y) - lum(x - 1, y), lum(x, y + 1) - lum(x, y - 1)) / 20.f);
            count++;
        }
        std::vector<Shape> out;
        if (!count) return out;

        // leave one core for the game
        int threads = m_opt.threads ? m_opt.threads
            : std::clamp(static_cast<int>(std::thread::hardware_concurrency()) - 1, 1, 8);
        Pool pool(threads);
        auto stopped = [&] { return stop && stop->load(); };
        // the number of searches is fixed, so the result does not depend on the core count
        constexpr int LANES = 8;
        uint32_t seed = 1;

        clearCanvas();
        for (int misses = 0; static_cast<int>(out.size()) < maxShapes && misses < 20 && !stopped();) {
            prepare();
            if (m_sum <= 0) break;
            float limit = out.size() < 20 ? static_cast<float>(W)
                : std::max(12.f, 4.f * W / std::sqrt(static_cast<float>(out.size())));
            Found found[LANES];
            pool.run(LANES, [&](int t) { found[t] = search(seed + t, limit, 40, 45); });
            seed += LANES;
            Found best = found[0];
            for (auto const& f : found) if (f.gain > best.gain) best = f;
            if (best.gain < MIN_GAIN) { misses++; continue; }
            misses = 0;
            paint(best.shape);
            out.push_back(best.shape);
            if (progress && out.size() % 25 == 0) progress(static_cast<int>(out.size() * 40 / maxShapes));
        }

        // refinement: improve or relocate every shape with all the others in place
        int n = static_cast<int>(out.size());
        std::vector<int> above(P);
        auto cover = [&](Shape const& s, int d) {
            spans(s, [&](int y, int x0, int x1) {
                for (int i = y * W + x0; i <= y * W + x1; i++) above[i] += d;
            });
        };
        double previous = canvasError();
        for (int pass = 0; pass < m_opt.passes && !stopped(); pass++) {
            auto before = out;
            // m_error holds only the shapes below k, above counts the shapes on top of k
            clearCanvas();
            std::fill(above.begin(), above.end(), 0);
            for (auto const& s : out) cover(s, 1);
            for (int k = 0; k < n; k++) {
                cover(out[k], -1);
                if (!stopped()) {
                    for (int i = 0; i < P; i++) m_visible[i] = m_solid[i] && !above[i];
                    prepare();
                    Found found[LANES];
                    for (auto& f : found) { f.shape = out[k]; f.gain = score(f.shape); }
                    Found current = found[0];
                    pool.run(LANES, [&](int t) {
                        if (t < 6) {
                            Rng rng((seed + t) * 2654435761u % 2147483647u + 1);
                            climb(found[t], rng, 35, 120);
                        } else if (m_sum > 0) {
                            found[t] = search(seed + t, std::max(12.f, W / 8.f), 40, 30);
                        }
                    });
                    seed += LANES;
                    for (auto const& f : found) if (f.gain > current.gain) current = f;
                    if (current.gain > NONE) out[k] = current.shape;
                }
                paint(out[k]);
                if (progress && k % 25 == 0) progress(40 + (pass * n + k) * 60 / (m_opt.passes * n));
            }
            double now = canvasError();
            if (now > previous) { out = std::move(before); break; }
            bool settled = previous - now < previous * .004;
            previous = now;
            if (settled) break;
        }

        // drop shapes that are completely hidden, and give the rest their best color
        std::vector<int> top(P, -1);
        for (int k = 0; k < static_cast<int>(out.size()); k++)
            spans(out[k], [&](int y, int x0, int x1) {
                for (int i = y * W + x0; i <= y * W + x1; i++) top[i] = k;
            });
        std::vector<double> total(out.size() * 4, 0.0);
        for (int i = 0; i < P; i++) {
            if (top[i] < 0 || !m_solid[i]) continue;
            auto* t = &total[top[i] * 4];
            t[0] += m_weight[i]; t[1] += m_weight[i] * m_target[i].r;
            t[2] += m_weight[i] * m_target[i].g; t[3] += m_weight[i] * m_target[i].b;
        }
        std::vector<Shape> visible;
        for (size_t k = 0; k < out.size(); k++) {
            auto* t = &total[k * 4];
            if (t[0] <= 0) continue;
            out[k].color = { float(t[1] / t[0]), float(t[2] / t[0]), float(t[3] / t[0]) };
            visible.push_back(out[k]);
        }
        return visible;
    }
};
}
