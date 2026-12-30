// Adapted from beamiter/forge, vendor/welcome_scene.rs and vendor/landscapes.rs.
// Copyright (c) 2026 beamiter. See LICENSE-MIT.
#include "wallpaper.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <numbers>
#include <utility>

namespace temper {
namespace {
using namespace std::numbers;
using std::clamp;
using std::max;
using std::min;
using std::string_view;

constexpr double tau = 2 * pi;
struct Theme {
    string_view id, title, aliases;
};
constexpr Theme themes[] = {
    {"aura", "Aura · 光晕", "光晕"},
    {"winter", "Winter · 冬雪", "冬雪 冬日 冬季"},
    {"christmas", "Christmas · 圣诞", "圣诞 圣诞节"},
    {"rain", "Rain · 雨夜", "雨夜 雨幕"},
    {"aurora", "Aurora · 极光", "极光 北极光"},
    {"sakura", "Sakura · 樱花", "樱花"},
    {"ocean", "Ocean · 深海", "深海 海洋"},
    {"meteors", "Meteors · 流星雨", "流星雨 流星"},
    {"daylight", "Daylight · 日光", "日光 昼夜"},
    {"dunes", "Dunes · 沙丘", "沙丘"},
    {"fireflies", "Fireflies · 萤火虫", "萤火虫 萤火"},
    {"orbit", "Orbit · 星轨", "星轨 轨道"},
};

int local_minute() {
    auto t = std::time(nullptr);
    std::tm local{};
    localtime_r(&t, &local);
    return local.tm_hour * 60 + local.tm_min;
}

// Stable indices let the same particles survive resize, pause and resume.
double sample(uint32_t index) {
    uint32_t x = index * 0x9e3779b9u;
    uint32_t hash = (x ^ (x >> 16)) * 0x85ebca6bu;
    return (hash >> 8) / 16777216.;
}
double wrap(double value, double period) {
    return value - period * floor(value / period);
}
double smooth(double u) {
    u = clamp(u, 0., 1.);
    return u * u * (3 - 2 * u);
}

struct Point {
    double x, y;
};
struct Color {
    double r, g, b;
    constexpr Color(unsigned rgb)
        : r((rgb >> 16) / 255.), g(((rgb >> 8) & 255) / 255.), b((rgb & 255) / 255.) {}
};
Color mix(Color a, Color b, double t) {
    a.r += t * (b.r - a.r);
    a.g += t * (b.g - a.g);
    a.b += t * (b.b - a.b);
    return a;
}
constexpr Color ice = 0xd7f6ff, gold = 0xffe29e, teal = 0x5fffe0, pink = 0xffa9dc;

struct Scene {
    cairo_t *cr;
    string_view id;
    double w, h, s, t;
    Point mouse;
    bool hover;
    int minute;

    int count(int n) const { return int(ceil(n * clamp(w * h / (960 * 540), .25, 1.))); }

    Point breeze(double x, double y, double z) const {
        if (!hover)
            return {x, y};
        double dx = x - mouse.x, dy = y - mouse.y;
        double u = 1 - (dx * dx + dy * dy) / (132 * 132 * s * s);
        if (u <= 0)
            return {x, y};
        double a = u * u * u * (.7 + z * 1.7);
        return {x + (dx + dy * .24) * a, y + (dy - dx * .24) * a};
    }

    void ink(Color c, double alpha = 1.) { cairo_set_source_rgba(cr, c.r, c.g, c.b, alpha); }
    void gradient(cairo_pattern_t *p, Color a, Color b, double start, double end) {
        cairo_pattern_add_color_stop_rgba(p, 0, a.r, a.g, a.b, start);
        cairo_pattern_add_color_stop_rgba(p, 1, b.r, b.g, b.b, end);
        cairo_set_source(cr, p);
        cairo_pattern_destroy(p);
    }
    void path(std::initializer_list<Point> points) {
        for (auto [x, y] : points)
            cairo_line_to(cr, x, y);
        cairo_close_path(cr);
    }
    void polygon(std::initializer_list<Point> points, Color c, double alpha = 1.) {
        ink(c, alpha);
        path(points);
        cairo_fill(cr);
    }
    void line(Point a, Point b, double width, Color c, double alpha = 1.) {
        ink(c, alpha);
        cairo_set_line_width(cr, width);
        cairo_move_to(cr, a.x, a.y);
        cairo_line_to(cr, b.x, b.y);
        cairo_stroke(cr);
    }
    void dot(Point p, double radius, Color c, double alpha = 1.) {
        ink(c, alpha);
        cairo_arc(cr, p.x, p.y, radius, 0, tau);
        cairo_fill(cr);
    }
    void glow(Point p, double radius, Color c, double alpha) {
        gradient(cairo_pattern_create_radial(p.x, p.y, 0, p.x, p.y, radius), c, c, alpha, 0);
        cairo_rectangle(cr, p.x - radius, p.y - radius, radius * 2, radius * 2);
        cairo_fill(cr);
    }
    void band(double y, double bottom, Color a, Color b, double start = 1., double end = 1.) {
        gradient(cairo_pattern_create_linear(0, y, 0, bottom), a, b, start, end);
        cairo_rectangle(cr, 0, y, w, bottom - y);
        cairo_fill(cr);
    }
    void sky(Color top, Color horizon, Color water, double shore) {
        band(0, shore * h + 1, top, horizon);
        band(shore * h, h, mix(horizon, water, .44), water);
    }
    void stars(double strength, double limit) {
        if (strength <= 0)
            return;
        for (int i = 0; i < 120; ++i) {
            double r = .35 + sample(i + 222) * .98;
            dot({sample(i + 81) * w, sample(i + 441) * limit * h}, s * r, ice, (.2 + .45 * r) * strength);
        }
    }
    void ridge(double y, double amp, double bottom, Color c, int seed) {
        cairo_move_to(cr, 0, h * bottom);
        for (int i = 0; i <= 48; ++i) {
            double z = i * tau / 48 + seed;
            double v = .52 * cos(2 * z) + .22 * sin(5.3 * z) + .48 * sample(i + seed * 19);
            cairo_line_to(cr, i * w / 48, (y - amp * v) * h);
        }
        cairo_line_to(cr, w, h * bottom);
        ink(c);
        cairo_fill(cr);
    }
    void ripples(double shore, Color c) {
        for (int i = 0; i < count(24); ++i) {
            double z = sample(i + 41), l = s * (2 + 24 * z) * sample(i + 52);
            auto [x, y] =
                breeze(w * sample(i + 276) + 9 * s * sin(t * .35 + i), h * (shore + z * (1 - shore)), .18);
            line({x - l, y}, {x + l, y}, (.75 + z) * s, c, .18 + .11 * sin(t * 1.4 + i));
        }
    }

    void seasonal(bool festive, bool background);
    void deer();
    void city(bool background);
    void polar(bool background);
    void spring(bool background);
    void reef(bool background);
    void cosmos(bool background);
    void daylight(bool background);
    void dunes(bool background);
    void forest(bool background);
    void orbit(bool background);
    void aura();

    void layer(bool background) {
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        if (id == "rain")
            city(background);
        else if (id == "aurora")
            polar(background);
        else if (id == "sakura")
            spring(background);
        else if (id == "ocean")
            reef(background);
        else if (id == "meteors")
            cosmos(background);
        else if (id == "daylight")
            daylight(background);
        else if (id == "dunes")
            dunes(background);
        else if (id == "fireflies")
            forest(background);
        else if (id == "orbit")
            orbit(background);
        else
            seasonal(id == "christmas", background);
    }
};

void Scene::seasonal(bool festive, bool background) {
    Color light = festive ? gold : ice;
    double ground = h - 44 * s;
    if (background) {
        ink(festive ? 0x071a27 : 0x0e1837);
        cairo_paint(cr);
        glow({.12 * w, .76 * h}, max(h, .65 * w), festive ? 0x259e8d : 0x49a6df, .76);
        glow({.85 * w, .76 * h}, max(h, .65 * w), festive ? 0xf4924f : 0x9075ec, .6);
        glow({.15 * w, .19 * h}, 112 * s, light, .31);
        dot({.15 * w, .19 * h}, 24 * s, light);
        stars(.73, .44);
        for (auto [u, v] : {Point{.44, .39}, {.71, .49}, {.22, .54}, {.92, .39}, {.05, .45}}) {
            double x = w * u, y = h * v, a = .32 * w;
            polygon({{x - a, h}, {x, y}, {x + a, h}}, festive ? 0x1c4f55 : 0x3d578d);
            polygon({{x - .24 * a, h}, {x, y}, {x + a, h}}, festive ? 0x143946 : 0x293d6b);
            polygon({{x, y}, {x - .21 * a, y + .21 * (h - y)}, {x - .04 * a, y + .15 * (h - y)}}, 0xc5e1fc,
                    .56);
            polygon({{x, y}, {x - .04 * a, y + .15 * (h - y)}, {x + .13 * a, y + .13 * (h - y)}}, 0xc5e1fc,
                    .28);
        }
        band(.48 * h, ground, 0x8fcdee, 0x8fcdee, 0, .38);
        int n = int(clamp(w / (27 * s), 16., 90.));
        for (int i = 0; i <= n; ++i) {
            double x = i * w / n, a = (55 + 105 * sample(i + 17)) * s;
            polygon({{x - .32 * a, h}, {x, ground - a}, {x + .32 * a, h}}, festive ? 0x103b3e : 0x1d365e);
        }
        for (auto [u, size] :
             {Point{.23, 124}, {.033, 195}, {.93, 192}, {.995, 258}, {.83, 116}, {.12, 232}}) {
            double x = u * w, a = size * s;
            bool decorated = festive && u == .12;
            for (int i = 0; i < 4; ++i) {
                double y = ground - a + i * .19 * a, r = (.09 + i * .043) * a, b = y + .43 * a;
                polygon({{x - r, b}, {x, y}, {x + r, b}}, decorated ? 0x0d5045
                                                          : festive ? 0x072a2f
                                                                    : 0x0e2345);
                polygon({{x - r, b}, {x, y}, {x - .57 * r, b - .05 * a}}, 0xacdcf4, .32);
                if (!decorated)
                    for (int k : {-1, 1})
                        polygon(
                            {{x + k * r, b}, {x + k * .36 * r, b - .28 * a}, {x + k * .48 * r, b - .13 * a}},
                            ice, .55);
            }
            if (decorated) {
                glow({x, ground - a}, 32 * s, gold, .7);
                for (int i = 0; i < 5; ++i)
                    line({x, ground - a},
                         {x + 9 * s * sin(i * tau / 5), ground - a - 9 * s * cos(i * tau / 5)}, 3.6 * s,
                         gold);
            }
        }
        cairo_save(cr);
        double unit = min(s, w / 580);
        cairo_translate(cr, .855 * w, h - 53 * s + 10 * unit);
        cairo_scale(cr, unit, unit);
        ink(0x352841);
        cairo_rectangle(cr, -38, -35, 76, 51);
        cairo_rectangle(cr, 19, -78, 9, 32);
        cairo_fill(cr);
        polygon({{-38, -35}, {-14, -66}, {10, -35}}, 0x352841);
        polygon({{-14, -66}, {22, -66}, {46, -34}, {10, -34}}, 0xb1d5ed);
        line({-43, -32}, {-14, -66}, 5, ice);
        line({-14, -66}, {12, -33}, 5, ice);
        for (double u : {-27., -12., 20.}) {
            glow({u + 4, -16}, 23, 0xff9d3b, .62);
            line({u + 4, -22}, {u + 4, -10}, 8, gold);
            line({u, -17}, {u + 8, -17}, 1, 0x352841);
        }
        cairo_restore(cr);
        Color snow = festive ? 0x7baeb3 : 0x97b6e1;
        polygon({{0, ground - 24 * s}, {w, h}, {0, h}}, snow);
        polygon({{0, h}, {w, ground - 18 * s}, {w, h}}, snow);
        polygon({{0, h}, {w, ground + 8 * s}, {w, h}}, ice, .78);
        return;
    }
    if (festive) {
        double a = 232 * s;
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < i + 2; ++j) {
                double dx = (double(j) / (i + 1) - .5) * 1.34;
                Point p{.12 * w + dx * (.09 + i * .043) * a, ground + (-.69 + i * .19 - dx * dx * .14) * a};
                Color c = (i + j) % 3 ? light : Color(0xff5756);
                dot(p, 2.8 * s, c);
                glow(p, 12 * s, c, .35 + .22 * sin(2 * t + i + j));
            }
        deer();
    }
    for (int i = 1; i <= count(92); ++i) {
        double z = sample(i + 211), a = t * (.43 + z * .22) + i;
        auto [x, y] = breeze(sample(i) * w + (sin(a) * 17 + sin(a * .57) * 9) * s,
                             wrap(sample(i + 531) * (h + 24) + t * (12 + 34 * z) * s, h + 24) - 12, z);
        if (i % 14)
            dot({x, y}, (.75 + z * 1.65) * s, 0xe8f8ff, .31 + .65 * z);
        else
            for (int k = 0; k < 6; ++k) {
                double dx = cos(.6 * a + k * tau / 6), dy = sin(.6 * a + k * tau / 6), r = (5 + z * 4) * s;
                auto p = [&](double u, double v) {
                    return Point{x + r * (dx * u - dy * v), y + r * (dy * u + dx * v)};
                };
                line({x, y}, p(1, 0), 1.2 * s, ice, .75);
                for (double d : {-.23, .23})
                    line(p(.49, 0), p(.74, d), s, ice, .75);
            }
    }
}

void Scene::deer() {
    double gait = t * tau * 1.12, bob = cos(gait * 2) * 1.25;
    cairo_save(cr);
    cairo_translate(cr, wrap(w * .18 + t * 46 * s, w + 108 * s) - 54 * s, h - 16 * s);
    cairo_scale(cr, s, s);
    line({-33, 2}, {33, 2}, 5, 0x1c415d, .29);
    cairo_translate(cr, 0, bob);
    constexpr Color fur = 0xc37240, dark = 0x65382b, cream = 0xffe3b4, red = 0xec313d;
    for (auto [hip, phase] : {Point{-13, pi}, {14, .35}, {-13, 0}, {14, pi + .35}}) {
        double foot = hip + sin(gait + phase) * 8.2, lift = 5 * max(0., cos(gait + phase));
        Point knee{hip + (foot - hip) * .45 + (hip > 0 ? 2 : -3), -11 - .45 * lift};
        line({hip, -22}, knee, 5.5, dark);
        line(knee, {foot, -3 - lift - bob}, 3.8, dark);
        line({foot, -3 - lift - bob}, {foot + 2, -2 - lift - bob}, 4, 0x2c1f24);
    }
    line({-20, -28}, {-28, -33 + sin(gait) * 2}, 6, cream);
    line({-12, -26}, {11, -26}, 23, fur);
    line({10, -24}, {22, -43}, 15, fur);
    line({16, -23}, {22, -35}, 7, cream);
    for (double dx : {-15., -7., 1.})
        dot({dx, -30 + fabs(dx + 7) * .3}, 1.8, cream);
    line({15, -38}, {-3, -42 + sin(gait) * 2}, 5, red);
    line({12, -41}, {25, -34}, 6, red);
    dot({24, -30}, 3, gold);
    for (auto [base, sign] : {Point{20, -1}, {27, 1}}) {
        double tip = base + 8 * sign;
        line({base, -51}, {tip, -62}, 3, cream);
        line({tip, -62}, {tip, -69}, 3, cream);
        line({tip, -62}, {tip + 6 * sign, -65}, 3, cream);
        line({base + 4 * sign, -56.5}, {base + 3 * sign, -63}, 2.5, cream);
    }
    line({19, -50}, {10, -55}, 6, fur);
    dot({25, -48}, 11.5, fur);
    line({29, -44}, {37, -44}, 11, cream);
    dot({29, -51}, 2.35, 0x21181f);
    dot({29.5, -52}, .8, 0xffffff);
    glow({41, -46}, 14, red, .63);
    dot({41, -46}, 4.5, red);
    cairo_restore(cr);
}

void Scene::city(bool background) {
    if (background) {
        sky(0x0c0d2b, 0x6d5ca9, 0x091032, .79);
        glow({.17 * w, .56 * h}, .66 * h, teal, .42);
        glow({.76 * w, .56 * h}, .66 * h, pink, .42);
        for (int row : {0, 1}) {
            int n = row ? 27 : 42;
            double dx = w / n;
            for (int i = 0; i < n; ++i) {
                int seed = i + 386 + row * 93;
                double x = dx * i, y = h * (.67 - .34 * sample(seed) + .09 * row);
                Color lamp = seed % 5 == 0 ? pink : seed % 5 == 1 ? gold : teal;
                gradient(cairo_pattern_create_linear(0, y, 0, .79 * h), row ? 0x101839 : 0x2a3465, 0x0b1331,
                         1, 1);
                cairo_rectangle(cr, x - .5, y, dx + 1, .79 * h - y);
                cairo_fill(cr);
                if (seed % 4 == 0) {
                    Point tip{x + .5 * dx, y - .062 * h};
                    line(tip, {tip.x, y}, 1.5 * s, 0x101839);
                    dot(tip, 1.45 * s, lamp);
                    glow(tip, 10 * s, lamp, .9);
                }
                for (int j = 0; j < (row ? 8 : 3); ++j) {
                    int k = j + 13 * seed;
                    double a = x + dx * (.13 + .22 * (k % 4)),
                           b = y + (.77 * h - y) * (.12 + sample(k) * .86);
                    line({a, b}, {a + dx * .095, b}, 1.8 * s, lamp, .22 + .6 * sample(k + 161));
                }
                if (row && seed % 3) {
                    line({x + .13 * dx, y}, {x + .13 * dx, y + .09 * h}, 2 * s, lamp);
                    glow({x, y}, 29 * s, lamp, .43);
                    gradient(cairo_pattern_create_linear(0, .79 * h, 0, h), lamp, lamp, .37, 0);
                    cairo_rectangle(cr, x, .79 * h, .47 * dx, .21 * h);
                    cairo_fill(cr);
                }
            }
        }
        for (int i = 0; i < 36; ++i) {
            Point p{sample(i + 40) * w, h * (.64 + .16 * sample(i + 298))};
            double r = (3 + sample(i + 999) * 13) * s;
            Color c = i % 3 == 0 ? teal : i % 3 == 1 ? gold : pink;
            glow(p, 2.6 * r, c, .51);
            dot(p, r, c, .31);
        }
        return;
    }
    ripples(.8, ice);
    for (int i = 0; i < count(70); ++i) {
        double z = sample(i + 526);
        bool drop = i % 4 == 0;
        double v =
            wrap(sample(i + 291) * (h + 70) + t * (drop ? 9 + 34 * z : 190 + 280 * z) * s, h + 70) - 35;
        auto [x, y] = breeze(sample(i + 444) * w + (.5 * h - v) * (drop ? .012 : .124), v, z);
        if (drop) {
            double r = (1.45 + 3.2 * z) * s;
            line({x, y - 4 * r}, {x, y}, .7 * r, ice, .19);
            dot({x, y}, r, 0x051136, .65);
            dot({x - .31 * r, y - .34 * r}, .28 * r, ice, .87);
            line({x - .34 * r, y + .62 * r}, {x + .34 * r, y + .5 * r}, s, ice, .66);
        } else {
            double l = (7 + 28 * z) * s;
            line({x, y}, {x + .124 * l, y - l}, (.65 + .62 * z) * s, ice, .12 + .29 * z);
        }
    }
}

void Scene::polar(bool background) {
    if (background) {
        sky(0x040c29, 0x217188, 0x040f27, .78);
        stars(.92, .62);
        glow({.32 * w, .35 * h}, .62 * h, 0x32ffb9, .31);
        glow({.94 * w, .38 * h}, .61 * h, 0x8e70fe, .55);
        ridge(.62, .125, .78, 0x2c5a7d, 31);
        ridge(.69, .09, .78, 0x0d274a, 98);
        ridge(.743, .041, .78, 0x05162e, 13);
        for (int i = 0; i < 16; ++i) {
            double x = w * (.78 + sample(910 + i) * .15);
            dot({x, h * .773}, s, gold);
            line({x, h * .79}, {x, h * (.794 + sample(i + 387) * .024)}, s, gold, .48);
        }
        return;
    }
    ripples(.792, teal);
    int n = int(clamp(w / 10, 30., 176.));
    for (int j : {0, 1}) {
        double phase = t * .23 + j * 3.1 + (hover ? (mouse.x / w - .5) * 1.15 : 0);
        auto hem = [&](double u) {
            return h * (.23 + .08 * j + .085 * sin(u * 6.5 + phase + .6 * sin(u * 11 + phase)) +
                        .021 * cos(u * 25 - phase * 1.8));
        };
        for (int i = 0; i < n; ++i) {
            double u = double(i) / n, x = w * u, b = x + w / n + .7, y = hem(u), v = hem(u + 1. / n);
            double a = .5 + .5 * sin(u * 17 + phase * 2), d = h * (.15 + .12 * a + .08 * sample(i + 812));
            double tilt = .06 * min(w, h) * min(1., u * 7);
            Color c = mix(0x3dffb1, 0xa979ff, min(1., u + .22 * a));
            double strength = (.35 + .42 * a) * (j ? .58 : 1.);
            gradient(cairo_pattern_create_linear(0, y - d, 0, y), c, c, 0, strength);
            path({{x + tilt, y - d}, {b + tilt, v - d}, {b, v}, {x, y}});
            cairo_fill(cr);
            gradient(cairo_pattern_create_linear(0, y, 0, y + .19 * d), c, c, strength, 0);
            path({{x, y}, {b, v}, {b, v + .19 * d}, {x, y + .19 * d}});
            cairo_fill(cr);
            if (!j) {
                gradient(cairo_pattern_create_linear(0, .79 * h, 0, h), c, c, .1 + .21 * a, 0);
                cairo_rectangle(cr, x, .79 * h, b - x, .21 * h);
                cairo_fill(cr);
            }
        }
    }
}

void Scene::spring(bool background) {
    if (background) {
        sky(0x5a4483, 0xffb1af, 0x4e3877, .748);
        Point sun{.817 * w, .445 * h};
        glow(sun, .43 * h, 0xffb684, .83);
        dot(sun, .081 * h, 0xffebbf);
        ridge(.596, .086, .748, 0xac739e, 5);
        ridge(.689, .068, .748, 0x684a7d, 4);
        band(.6 * h, .75 * h, pink, pink, 0, .53);
        ridge(.73, .042, .75, 0x463261, 3);
        for (int i = 0; i < 47; ++i) {
            double x = sun.x + s * (sample(i + 314) - .5) * 81, y = h * (.75 + sample(i + 591) * .25);
            line({x, y}, {x + s * sample(i + 168) * 40, y}, 1.8 * s, gold, .45);
        }
        Point branch[] = {{-.02, .36},  {.054, .223}, {.136, .179}, {.18, .1},
                          {.293, .054}, {.372, .083}, {.459, .042}};
        for (int i = 0; i < 6; ++i) {
            double x = branch[i + 1].x * w, y = branch[i + 1].y * h;
            line({branch[i].x * w, branch[i].y * h}, {x, y}, s * (23 - 3.9 * i), 0x371d43);
            for (int k = i * 3; k < i * 3 + 3; ++k) {
                double u = x + .11 * w * (sample(k + 381) - .28), v = y + .27 * h * (sample(k + 439) - .47);
                line({x, y}, {u, v}, s * (2 + sample(k + 626) * 4), 0x371d43);
                for (int j = k * 7; j < k * 7 + 7; ++j) {
                    double a = sample(j + 291), r = s * (5 + sample(j + 555) * 9);
                    double cx = u + (x - u) * a + s * 58 * (sample(j + 378) - .5),
                           cy = v + (y - v) * a + s * 54 * (sample(j + 448) - .5);
                    auto c = mix(0xe57da7, 0xffebeb, sample(j + 993));
                    for (int l = 0; l < 5; ++l) {
                        double b = l * tau / 5 + j;
                        dot({cx + .61 * r * cos(b), cy + .61 * r * sin(b)}, .53 * r, c);
                    }
                    dot({cx, cy}, r * .255, gold);
                }
            }
        }
        return;
    }
    ripples(.76, gold);
    for (int i = 0; i < count(42); ++i) {
        double z = sample(i + 863), a = i + t * (.65 + z), r = s * (2 + z * 5);
        auto [x, y] =
            breeze(wrap(sample(i + 789) * w + t * s * (20 + z * 25) + s * sin(a) * 29, w + 20) - 10,
                   wrap(sample(i + 443) * h + t * s * (20 + z * 36) + s * cos(a) * 12, h + 20) - 10, z);
        double dx = r * cos(a), dy = r * sin(a), k = .15 + .48 * fabs(sin(a * 1.6));
        polygon({{x - dx, y - dy}, {x + dy * k, y - dx * k}, {x + dx, y + dy}, {x - dy * k, y + dx * k}},
                mix(pink, 0xfff0ee, sample(i + 474)), .9);
    }
}

void Scene::reef(bool background) {
    if (background) {
        band(0, h, 0x1497ae, 0x020b31);
        glow({w * .32, 0}, .7 * h, teal, .45);
        for (int i = 0; i < 22; ++i) {
            double x = sample(i + 948) * w, d = (.01 + sample(i + 266) * .082) * w,
                   e = x + (x - w * .34) * .7 - h * .12;
            gradient(cairo_pattern_create_linear(0, 0, 0, .87 * h), ice, teal, .035 + sample(i + 177) * .15,
                     0);
            path({{x, 0}, {x + d, 0}, {e + 2 * d, .87 * h}, {e, .87 * h}});
            cairo_fill(cr);
        }
        ridge(.8, .114, 1, 0x0c3c62, 4);
        ridge(.88, .095, 1, 0x062346, 75);
        for (int i = 0; i < 23; ++i) {
            double x = w * sample(i + 328),
                   a = h * (.06 + .225 * sample(i + 673)) * (.45 + fabs(x / w - .5) * 1.35);
            Color c = i % 4 ? 0x0d5369 : 0x4b6599;
            Point p{x, .985 * h};
            for (int j = 0; j < 7; ++j) {
                int k = i * 11 + j;
                double side = j % 2 ? -1 : 1, r = s * (8 - .9 * j);
                Point tip{p.x + (sample(k + 883) - .5) * a * .21, p.y - a * .14};
                Point arm{p.x + side * a * (.07 + sample(k + 548) * .127), p.y - a * .115};
                line(p, tip, r, c);
                line(p, arm, .57 * r, c);
                line(arm, {arm.x + side * a * .013, arm.y - a * .09}, .54 * r, c);
                p = tip;
            }
        }
        ridge(.945, .05, 1, 0x031330, 78);
        return;
    }
    for (int i = 0; i < count(41); ++i) {
        double z = sample(i + 683), r = s * (.6 + z * z * 3);
        auto p = breeze(w * sample(i + 488) + 15 * s * cos(i + t * .51),
                        h - wrap(h * sample(i + 183) + t * s * (9 + z * 26), h), z);
        dot(p, r, teal, .2 + z * .27);
        dot({p.x - .28 * r, p.y - .4 * r}, .31 * r, ice, .72);
    }
    for (int j : {0, 1})
        for (int i = j * 14; i < j * 14 + count(j ? 10 : 14); ++i) {
            double a = sample(i + 183),
                   d = wrap(w * 1.36 * (j ? .44 : .27) + t * s * (j ? 30 : 43) - a * w * .28, w * 1.36);
            auto [x, y] = breeze(j ? w - d : d,
                                 h * ((j ? .32 : .58) + (sample(i + 652) - .5) * (.09 + a * .24)) +
                                     s * 8 * sin(t * 1.5 + i),
                                 .6);
            double r = (6 + sample(i + 728) * 10) * s, dx = j ? -r : r,
                   tail = x - dx * (1.23 + .22 * sin(t * 5 + i));
            Color c = j ? 0x03395d : 0x54cdc9;
            polygon({{x + dx, y}, {x, y + .37 * r}, {x - .87 * dx, y}, {x, y - .38 * r}}, c, .75);
            polygon({{x - .6 * dx, y}, {tail, y - .34 * r}, {tail, y + .34 * r}}, c, .75);
        }
}

void Scene::cosmos(bool background) {
    if (background) {
        sky(0x0a0829, 0x7449a1, 0x11143d, .89);
        for (int i = 0; i < 9; ++i) {
            double u = i * .136;
            glow({w * u, h * (.68 - .63 * u + .035 * sin(u * 10))}, .31 * h, i % 2 ? 0xec70ce : 0x5e88fd, .4);
        }
        stars(1, .8);
        for (int i = 0; i < 225; ++i) {
            double u = sample(i + 298), v = .68 - .63 * u + (sample(i + 654) + sample(i + 747) - 1) * .19;
            dot({w * u, h * v}, s * (.32 + sample(i + 334) * .68), ice, .22 + .59 * sample(i + 67));
        }
        ridge(.78, .11, 1, 0x302961, 7);
        ridge(.845, .14, 1, 0x171941, 16);
        ridge(.91, .13, 1, 0x090e29, 13);
        return;
    }
    for (int i = 0; i < count(10); ++i) {
        auto [x, y] = breeze(w * sample(i + 263), .72 * h * sample(i + 345), .45);
        double r = (2.3 + 1.8 * sin(t * 1.25 + i)) * s;
        line({x - r, y}, {x + r, y}, s, ice, .74);
        line({x, y - r * 1.35}, {x, y + r * 1.35}, s, ice, .74);
    }
    for (int i = 0; i < count(4); ++i) {
        double a = t / (4 + sample(i + 517) * 3.5) + i * .29, u = wrap(a, 1) * 2;
        if (u >= 1)
            continue;
        int k = i + int(wrap(floor(a), 10000000)) * 83;
        auto [x, y] = breeze(w * (sample(k + 50) * .86 + .38 - u * .54),
                             h * (.03 + sample(k + 60) * .32 + u * .25), .12);
        double strength = sin(pi * u), l = s * (96 + 142 * sample(k + 95)) * strength,
               b = y - l * .46 * h / w;
        Color c = i % 3 == 1 ? pink : ice;
        gradient(cairo_pattern_create_linear(x + l, b, x, y), c, c, 0, strength);
        path({{x + l, b - .3}, {x + l, b + .3}, {x, y + 1.4 * s}, {x, y - 1.4 * s}});
        cairo_fill(cr);
        glow({x, y}, 17 * s, c, .64 * strength);
        dot({x, y}, 2.2 * s, ice, strength);
    }
}

void Scene::daylight(bool background) {
    struct Palette {
        double hour;
        Color zenith, horizon;
        double night;
    };
    constexpr Palette keys[] = {{5, 0x070f30, 0x42477e, 1},    {6.5, 0x5f65ab, 0xffa787, .18},
                                {9, 0x2084d0, 0xbceafc, 0},    {14, 0x1d6dc1, 0xa1def7, 0},
                                {17, 0x5666b1, 0xffbe83, .08}, {18.5, 0x402e7a, 0xf47773, .43},
                                {20, 0x070f30, 0x42477e, 1},   {24, 0x070f30, 0x42477e, 1}};
    double hour = minute / 60.;
    Palette p{0, 0x070f30, 0x42477e, 1};
    for (auto k : keys) {
        if (hour <= k.hour) {
            double u = smooth((hour - p.hour) / (k.hour - p.hour));
            p.zenith = mix(p.zenith, k.zenith, u);
            p.horizon = mix(p.horizon, k.horizon, u);
            p.night += (k.night - p.night) * u;
            break;
        }
        p = k;
    }
    if (background) {
        sky(p.zenith, p.horizon, mix(p.zenith, 0x0e1b3e, .68), .76);
        stars(p.night, .62);
        double angle = (hour - 12) * pi / 12;
        for (int side : {-1, 1}) {
            double strength = smooth(.5 + side * cos(angle) * 3);
            if (!strength)
                continue;
            Point body{w * (.5 + side * sin(angle) * .36), h * (.55 - side * cos(angle) * .4)};
            Color color = side > 0 ? Color(0xfff3c3) : ice;
            double r = min(h, w * .85) * (side > 0 ? .057 : .042);
            glow(body, 5.5 * r, color, .57 * strength);
            dot(body, r, color, strength);
            for (int i = 0; i < 44; ++i) {
                double z = sample(i + 338), spread = min(w, h * 1.7) * (.045 + .15 * z);
                double x = body.x + (sample(i + 432) - .5) * spread, y = h * (.765 + z * .228);
                double l = r * (.075 + .32 * sample(i + 482));
                line({x - l, y}, {x + l, y}, (1 + z) * s, color, strength * (.58 - z * .39));
            }
        }
        for (int i = 0; i < 3; ++i)
            ridge(.555 + .085 * i, .12 - .038 * i, .76, mix(p.horizon, 0x06132e, .47 + .21 * i), 5 + i * 8);
        return;
    }
    ripples(.768, ice);
    if (p.night > 0)
        for (int i = 0; i < count(16); ++i)
            dot({w * sample(i + 81), sample(i + 441) * h * .62}, s * (1.2 + .9 * sin(t + i)), ice,
                p.night * .59);
    for (int i = 0; i < count(10); ++i) {
        auto [x, y] = breeze(wrap(w * .24 + t * s * 21, w + 280 * s) - i * 24 * s,
                             h * .32 + s * ((i % 2 ? -6 : 9) * i + 13 * sin(i + t * .65)), .85);
        for (int d : {-1, 1})
            line({x, y}, {x + d * s * (9 - i * .38), y - s * (3 + 3.6 * sin(t * 3.2 + i))}, 1.8 * s, 0x151e3b,
                 .75);
    }
}

void Scene::dunes(bool background) {
    if (background) {
        band(0, .34 * h + 1, 0x2b1c41, 0xcc5e56);
        band(.34 * h, .66 * h, 0xcc5e56, 0xffbd70);
        Point sun{.79 * w, .275 * h};
        glow(sun, .55 * h, 0xffa058, .6);
        glow(sun, .133 * min(h, w), gold, .78);
        dot(sun, .078 * min(h, w), 0xffecb7);
        for (int i = 0; i < 24; ++i) {
            double x = w * sample(i + 827), y = h * (.18 + .28 * sample(i + 451)),
                   l = w * (.012 + .117 * sample(i + 714));
            polygon({{x - l, y}, {x + l, y}, {x, y + s * (1 + sample(i) * 3)}}, 0xffcc91, .22);
        }
        ridge(.513, .046, 1, 0xcc6d5d, 7);
        constexpr Color lit[] = {0xf9a164, 0xf2844c, 0xdd6443, 0xb64a3c, 0x7e363d};
        constexpr Color dark[] = {0xa84a55, 0x843851, 0x602b48, 0x40213e, 0x261932};
        for (int j = 0; j < 5; ++j) {
            auto p = cairo_pattern_create_linear(0, 0, w, 0);
            cairo_move_to(cr, 0, h);
            for (int i = 0; i <= 96; ++i) {
                double u = i / 96., a = u * 6.6 + j * 2.3, b = .05 + .013 * j;
                double y = h * (.56 + .097 * j + b * (sin(a) + .25 * sin(2 * a + .5)));
                double k = clamp(.46 + b * 6.6 * (cos(a) + .5 * cos(2 * a + .5)), 0., 1.);
                Color c = mix(dark[j], lit[j], k);
                cairo_pattern_add_color_stop_rgb(p, u, c.r, c.g, c.b);
                cairo_line_to(cr, u * w, y);
            }
            cairo_line_to(cr, w, h);
            cairo_set_source(cr, p);
            cairo_pattern_destroy(p);
            cairo_fill_preserve(cr);
            ink(gold, .17);
            cairo_set_line_width(cr, s * (.8 + .26 * j));
            cairo_stroke(cr);
        }
        band(.54 * h, h, 0x240f2b, 0x240f2b, 0, .45);
        return;
    }
    for (int i = 0; i < count(28); ++i) {
        double z = sample(i + 75), a = t * (.38 + .23 * z) + i;
        double u = wrap(sample(i + 31) * (w + 52 * s) + t * s * (18 + 41 * z), w + 52 * s) - 26 * s;
        auto [x, y] =
            breeze(u, h * (.48 + .5 * sample(i + 649)) + s * (5 * sin(a) + 10 * cos(u / w * 7 + a)), z);
        double l = (1 + 10 * z * z) * s;
        line({x - l, y + .1 * l}, {x, y}, s * (.58 + .65 * z), gold, (.25 + .16 * sin(a)) * z + .063);
    }
}

void Scene::forest(bool background) {
    if (background) {
        sky(0x051829, 0x519f84, 0x05232b, .71);
        stars(.42, .36);
        glow({.74 * w, .18 * h}, .34 * h, 0xa4f4d8, .55);
        dot({.74 * w, .18 * h}, min(h, w) * .041, 0xdcfddb);
        for (int i = 0; i < 9; ++i) {
            double x = .74 * w + (sample(81 + i) - .5) * w * .5, dx = (x - .74 * w) * 1.25 - .19 * w,
                   r = (.008 + sample(234 + i) * .048) * w;
            gradient(cairo_pattern_create_linear(0, 0, 0, .82 * h), 0xb0fac6, 0xaffdcd, 0, .13);
            path({{x, 0}, {x + r, 0}, {x + dx + 1.8 * r, .82 * h}, {x + dx, .82 * h}});
            cairo_fill(cr);
        }
        for (int j = 0; j < 3; ++j) {
            Color c = j == 0 ? 0x1d5b57 : j == 1 ? 0x0d3f41 : 0x05262e;
            int n = j == 0 ? 38 : j == 1 ? 22 : 12;
            double b = (.72 + j * .12) * h;
            for (int i = 0; i < n; ++i) {
                int k = i + j * 51;
                double u = (i + sample(k + 33)) / n, side = fabs(u - .5) * 2;
                if (side < j * .31)
                    continue;
                double x = u * w,
                       a = (.10 + .18 * sample(k + 283) + side * side * side * (.50 + .23 * j)) * h;
                double r = min(.095 * a, .115 * w);
                auto tree = mix(c, 0x041420, .27 * sample(k + 451));
                line({x, b - .72 * a}, {x, b + h * .04}, .16 * r, tree);
                for (int l = 0; l < 5; ++l) {
                    double y = b - a * (1 - l * .138), d = r * (.35 + l * .17);
                    polygon({{x - d, y + .35 * a}, {x, y}, {x + d, y + .32 * a}}, tree);
                }
            }
            band(b - h * .24, b + 1, 0x70d5a4, 0x70d5a4, 0, .41 - .16 * j);
            ridge(.688 + .11 * j, .042, 1, c, 11 + j * 9);
        }
        for (int i = 0; i < 96; ++i) {
            double x = sample(i + 174) * w, y = (.92 + .08 * sample(247 + i)) * h,
                   a = s * (5 + 42 * sample(i + 134));
            polygon({{x - s * 2.8, y + a}, {x + a * (sample(i + 773) - .5), y - a}, {x + s * 2.8, y + a}},
                    0x082e31, .86);
        }
        return;
    }
    for (int i = 0; i < count(22); ++i) {
        double z = sample(i + 132), a = t * (.24 + z * .18) + i;
        auto p = breeze(w * (.035 + sample(i + 244) * .93) + s * (sin(a) * 17 + sin(a * 2.6) * 6),
                        h * (.28 + sample(i + 715) * .64) + s * cos(a * 1.41) * 15, z);
        double pulse = .17 + .83 * pow(.5 + .5 * sin(a * 3.2), 2);
        glow(p, s * (8 + 14 * z), i % 3 ? 0xffe55b : 0xaaff71, .64 * pulse);
        dot(p, s * (.86 + 1.24 * z), 0xfdffb6, sqrt(pulse));
    }
}

void Scene::orbit(bool background) {
    Point center{.78 * w, .29 * h};
    double r = min(w * .156, h * .176);
    auto at = [&](double x, double y) {
        return Point{center.x + r * (x * cos(.35) + y * sin(.35)),
                     center.y + r * (y * cos(.35) - x * sin(.35))};
    };
    auto hidden = [&](Point p) { return hypot(p.x - center.x, p.y - center.y) < r; };
    if (background) {
        band(0, h, 0x060b27, 0x3a3167);
        glow(center, h * .62, 0x7348c7, .57);
        glow({w * .13, h * .72}, h * .66, 0x307bbf, .35);
        stars(.94, .9);
        Point moon{w * .16, h * .65};
        glow(moon, r * .624, 0x8cccfd, .38);
        dot(moon, r * .26, ice);
        dot({moon.x - .023 * r, moon.y + .021 * r}, r * .26, 0x232c5d);
        for (int half : {1, 0}) {
            if (!half) {
                dot(center, r + 1.1 * s, 0xcfbeff);
                auto a = at(0, -1), b = at(0, 1);
                auto pattern = cairo_pattern_create_linear(a.x, a.y, b.x, b.y);
                for (int i = 0; i <= 64; ++i) {
                    double y = i / 32. - 1;
                    auto c = mix(0xedb8f3, 0x271e5e,
                                 clamp(.5 + y * .49 + .047 * sin(y * 21) + .017 * cos(y * 73), 0., 1.));
                    cairo_pattern_add_color_stop_rgb(pattern, i / 64., c.r, c.g, c.b);
                }
                cairo_set_source(cr, pattern);
                cairo_pattern_destroy(pattern);
                cairo_arc(cr, center.x, center.y, r, 0, tau);
                cairo_fill(cr);
                glow(at(-.28, -.51), .76 * r, 0xffd5db, .45);
            }
            for (auto [a, b] : {Point{1.54, .022}, {1.73, .082}, {1.84, .027}, {2.01, .011}}) {
                for (int i = 0; i <= 64; ++i) {
                    double q = pi * (half + i / 64.);
                    auto p = at(a * cos(q), a * .265 * sin(q));
                    cairo_line_to(cr, p.x, p.y);
                }
                ink(a == 1.84 ? 0xffe2e2 : 0xc49eef, .73);
                cairo_set_line_width(cr, b * r);
                cairo_stroke(cr);
            }
        }
        ridge(.86, .115, 1, 0x2a2857, 17);
        ridge(.91, .108, 1, 0x17193f, 22);
        ridge(.98, .083, 1, 0x0b132e, 4);
        return;
    }
    for (int i = 0; i < count(18); ++i) {
        auto p = breeze(w * sample(i + 741), h * .78 * sample(i + 928), .65);
        double a = .5 + .5 * sin(t * .74 + i);
        if (!hidden(p))
            dot(p, s * (.6 + a), ice, .21 + a * .69);
    }
    for (int j = 0; j < 3; ++j) {
        double a = t * (.12 - j * .023) + 1.6 + j * 2.1;
        Color c = j == 0 ? ice : j == 1 ? gold : pink;
        auto pos = [&](double u) { return at((2.18 + j * .38) * cos(u), (.66 + j * .16) * sin(u)); };
        auto p = pos(a);
        if (sin(a) >= 0 || !hidden(p)) {
            glow(p, s * 14, c, .65);
            dot(p, s * 2.4, c);
        }
        for (int k = 0; k < count(5); ++k) {
            double u = a - (k + 1) * .024;
            auto q = pos(u);
            if (sin(u) >= 0 || !hidden(p))
                line(p, q, s * 1.12, c, .55 - .047 * k);
            p = q;
        }
    }
}

void Scene::aura() {
    double pulse = .5 - .5 * cos(t * tau / 6.4), drift = wrap(t, 38.4) * tau / 38.4;
    double cx = w * .5 + (hover ? clamp((mouse.x - w * .5) * .1, -72., 72.) : 0);
    double cy = h * .48 + (hover ? clamp((mouse.y - h * .5) * .12, -54., 54.) : 0);
    double rx = min(clamp(w * .38, 372., 510.), w * .465), ry = min(clamp(h * .39, 238., 336.), h * .436);
    double radius = min(rx, ry * 1.48) * (.77 + .16 * pulse);

    // The large, soft glows need far fewer pixels than the thin orbit lines.
    double scale = min(1., 256 / max(w, h));
    auto light = cairo_image_surface_create(CAIRO_FORMAT_RGB24, int(ceil(w * scale)), int(ceil(h * scale)));
    cairo_surface_set_device_scale(light, scale, scale);
    auto target = std::exchange(cr, cairo_create(light));
    ink(0x101226);
    cairo_paint(cr);
    struct Light {
        double dx, dy;
        Color color;
        double strength;
    };
    for (auto [dx, dy, c, k] : {Light{-.65, -.52, 0x30ceff, .85},
                                {-.53, .55, 0x4866ff, 1},
                                {.61, -.53, 0xa268ff, 1},
                                {.62, .52, 0xf75da4, .74}}) {
        double a = drift + 2 * dx + 3 * dy;
        glow({cx + rx * (dx + .082 * sin(a)), cy + ry * (dy + .13 * cos(a))}, radius, c,
             (.36 + .15 * pulse + .063 * cos(a)) * k);
    }
    if (hover) {
        glow(mouse, 148 * s, 0x73b9ff, .21 + .094 * pulse);
        glow(mouse, 65 * s, 0xd899ff, .22);
    }
    cairo_destroy(cr);
    cr = target;
    cairo_set_source_surface(cr, light, 0, 0);
    cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
    cairo_paint(cr);
    cairo_surface_destroy(light);
    int n = max(56, count(136));
    for (int j : {0, 1}) {
        double tilt = .13 * (1 - 2 * j) + .038 * sin(drift);
        auto point = [&](double a) {
            double z = .93 + .061 * pulse + j * .035 + .018 * sin(3 * a + drift);
            return Point{cx + rx * z * cos(a), cy + ry * z * (sin(a) + tilt * cos(a))};
        };
        auto last = point(0);
        for (int i = 1; i <= n; ++i) {
            double a = tau * i / n, b = .5 + .5 * cos(2 * a - 2 * drift + j * pi);
            auto next = point(a);
            line(last, next, 1.25 * s, mix(0x5dd7ff, 0xef8fff, .5 + .5 * cos(a - .42)),
                 (.063 + .28 * b * b) * (.75 + .25 * pulse) * (1 - .55 * j));
            last = next;
        }
        auto p = point(drift * 2 + j * pi);
        glow(p, 26 * s, j ? 0x91e0ff : 0xecc2ff, .4);
        dot(p, 2.8 * s, ice, .96);
    }
    for (int i = 1; i <= count(72); ++i)
        dot({sample(i) * w, sample(i + 223) * h}, (.6 + sample(i + 90) * .85) * s, ice,
            .4 + .21 * sin(3 * drift + i * 2.4));
}

// Retain just the last landscape on this rendering thread. Oversize windows
// fall back to direct drawing, so memory usage stays bounded during resizes.
struct Background {
    cairo_surface_t *surface{};
    std::string theme;
    double width{}, height{};
    int minute{};

    ~Background() {
        if (surface)
            cairo_surface_destroy(surface);
    }

    void draw(Scene &scene) {
        if (scene.w * scene.h > 4096 * 2160) {
            scene.layer(true);
            return;
        }
        if (!surface || scene.w != width || scene.h != height || theme != scene.id ||
            minute != scene.minute) {
            if (surface)
                cairo_surface_destroy(surface);
            width = scene.w;
            height = scene.h;
            theme = scene.id;
            minute = scene.minute;
            surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24, int(width), int(height));
            auto context = cairo_create(surface);
            auto copy = scene;
            copy.cr = context;
            copy.layer(true);
            auto status = cairo_status(context);
            cairo_destroy(context);
            if (status != CAIRO_STATUS_SUCCESS) {
                cairo_surface_destroy(surface);
                surface = nullptr;
                scene.layer(true);
                return;
            }
        }
        cairo_set_source_surface(scene.cr, surface, 0, 0);
        cairo_pattern_set_extend(cairo_get_source(scene.cr), CAIRO_EXTEND_PAD);
        cairo_paint(scene.cr);
    }
};

} // namespace

std::vector<std::string> wallpaper_names() {
    std::vector<std::string> result;
    for (auto theme : themes)
        result.emplace_back(theme.id);
    return result;
}

std::string wallpaper_title(string_view name) {
    for (auto theme : themes)
        if (theme.id == name)
            return std::string(theme.title);
    return {};
}

bool wallpaper_matches(string_view name, string_view query) {
    std::string q(query);
    for (char &c : q)
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
    for (auto theme : themes)
        if (theme.id == name)
            return theme.id.find(q) != string_view::npos || theme.aliases.find(q) != string_view::npos;
    return false;
}

void draw_wallpaper(cairo_t *cr, string_view theme, int width, int height, double seconds, double px,
                    double py) {
    if (!cr || width <= 0 || height <= 0)
        return;
    double w = width, h = height;
    Scene scene{cr,
                theme,
                w,
                h,
                clamp(min(h, w * .72) / 600, .5, 1.7),
                seconds,
                {px, py},
                px >= 0 && py >= 0 && px < w && py < h,
                theme == "daylight" ? local_minute() : 0};
    cairo_save(cr);
    cairo_new_path(cr);
    cairo_rectangle(cr, 0, 0, w, h);
    cairo_clip(cr);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    if (theme == "aura")
        scene.aura();
    else {
        static thread_local Background background;
        background.draw(scene);
        scene.layer(false);
    }
    cairo_restore(cr);
}

} // namespace temper
