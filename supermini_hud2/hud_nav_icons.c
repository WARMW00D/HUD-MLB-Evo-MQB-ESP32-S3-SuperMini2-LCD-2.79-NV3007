#include "hud_nav_icons.h"
#include "hud_config.h"
#include <string.h>
#include <math.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif
enum { NAV_ICON_W = 128, NAV_ICON_H = 112, PATH_MAX_POINTS = 48 };
enum { NONE, STRAIGHT, SLIGHT, TURN, SHARP, UTURN, EXIT, FLAG, RING, RING_AHEAD };
#define PI 3.14159265358979323846f

typedef struct { float x, y; } Point;
typedef struct {
    uint8_t *pixels;
    int w, h, stride, x, y;
    float sx, sy;
    lv_color_t color;
    bool mirror, route;
} Surface;

typedef struct {
    uint8_t route, sector;
    uint16_t branches;
    bool mirror, circle;
} Maneuver;

typedef struct {
    uint8_t pixels[NAV_ICON_W * NAV_ICON_H * LV_IMG_PX_SIZE_ALPHA_BYTE];
} Sprite;

static Sprite *sprite;
static lv_img_dsc_t image;
static lv_area_t last_bounds;
static Maneuver last;

enum { HUD_NAV_COURSES = 7, HUD_NAV_NO_COURSE = 255, HUD_NAV_OFFROAD = 0x06 };

static uint8_t hud_nav_course(uint8_t raw)
{
    if (raw == 255) return HUD_NAV_NO_COURSE;
    int angle = raw <= 127 ? raw : (int)raw - 256;
    int magnitude = angle < 0 ? -angle : angle;
    if (magnitude <= 12) return 0;
    return (magnitude <= 46 ? 1 : magnitude <= 90 ? 2 : 3) + (angle < 0 ? 3 : 0);
}

static unsigned sector(uint8_t angle)
{
    return ((angle + 8u) >> 4) & 15;
}

static bool has_maneuver(uint8_t main)
{
    return main != 0 && main != 1 && main != 0x09 && main != 0x0A;
}

static uint8_t exit_course(uint8_t main, uint8_t course)
{
    if (main == 0x0F || main == 0x10 || !course || course == HUD_NAV_NO_COURSE)
        return (main == 0x0F || main == 0x13) ? 4 : 1;
    return course;
}

static Maneuver select_maneuver(const HudData *d)
{
    static const uint8_t turns[] = {STRAIGHT, SLIGHT, TURN, SHARP};
    Maneuver m = {0};
    uint8_t course = hud_nav_course(d->man_dir);
    if (!has_maneuver(d->man_main)) return m;
    switch (d->man_main) {
    case 0x03: m.route = FLAG; return m;
    case 0x19:
        m.route = UTURN;
        m.mirror = d->man_dir > 128;
        return m;
    case 0x0D: case 0x1C:
        if (d->man_dir == 128) {
            m.route = UTURN;
            return m;
        }
        break;
    case 0x0B: course = 0; break;
    case 0x0F: case 0x10: case 0x13: case 0x14:
        course = exit_course(d->man_main, course);
        m.route = EXIT;
        break;
    case 0x15: case 0x16: case 0x1A: case 0x1B: case 0x1D: {
        if (d->man_main != 0x1D && d->man_dir == HUD_NAV_NO_COURSE) return m;
        m.circle = true;
        m.mirror = HUD_LEFT_HAND_TRAFFIC || d->man_main == 0x16 || d->man_main == 0x1B;
        unsigned active = sector(d->man_dir);
        unsigned reference = m.mirror ? (16u - active) & 15 : active;
        m.route = d->man_main == 0x1D ? RING_AHEAD : RING;
        m.sector = reference;
        for (unsigned i = 0; i < LV_MIN(d->man_side_n, sizeof d->man_side); ++i) {
            if (d->man_side[i] == 255) continue;
            unsigned side = sector(d->man_side[i]);
            if (side != 8 && (d->man_main == 0x1D || side != active))
                m.branches |= 1u << side;
        }
        return m;
    }
    default: break;
    }
    if (course == HUD_NAV_NO_COURSE) return m;
    m.mirror = course >= 4;
    if (!m.route) m.route = turns[m.mirror ? course - 3 : course];
    if (d->man_main != HUD_NAV_OFFROAD) {
        for (unsigned i = 0; i < LV_MIN(d->man_side_n, sizeof d->man_side); ++i) {
            uint8_t side = hud_nav_course(d->man_side[i]);
            if (side < HUD_NAV_COURSES && side != course) m.branches |= 1u << side;
        }
    }
    return m;
}

bool hud_nav_icon_init(void)
{
    if (sprite) return true;
#ifdef ESP_PLATFORM
    sprite = heap_caps_malloc(sizeof *sprite, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!sprite) return false;
#else
    static Sprite storage;
    sprite = &storage;
#endif
    image.header.cf = LV_IMG_CF_TRUE_COLOR_ALPHA;
    image.header.w = NAV_ICON_W;
    image.header.h = NAV_ICON_H;
    image.data_size = sizeof sprite->pixels;
    image.data = sprite->pixels;
    return true;
}

/* Four subpixel scanlines per row, with fractional coverage in X. */
static void polygon(Surface *s, const Point *points, int n)
{
    Point p[2 * PATH_MAX_POINTS];
    float top = s->h, bottom = 0;
    for (int i = 0; i < n; ++i) {
        float x = points[i].x * s->sx;
        p[i].x = s->x + (s->mirror ? NAV_ICON_W * s->sx - x : x);
        p[i].y = s->y + points[i].y * s->sy;
        top = fminf(top, p[i].y);
        bottom = fmaxf(bottom, p[i].y);
    }
    const lv_color_t gray = lv_color_hex(0x505050);
    for (int y = LV_MAX(0, (int)floorf(top)); y < LV_MIN(s->h, (int)ceilf(bottom)); ++y) {
        float coverage[HUD_NAV_LANE_CANVAS_W] = {0};
        int left = s->w, right = 0;
        for (int sample = 0; sample < 4; ++sample) {
            float scan = y + (sample + .5f) * .25f;
            float hits[2 * PATH_MAX_POINTS];
            int count = 0;
            for (int i = 0, j = n - 1; i < n; j = i++) {
                Point a = p[j], b = p[i];
                if ((a.y > scan) == (b.y > scan)) continue;
                float x = a.x + (b.x - a.x) * (scan - a.y) / (b.y - a.y);
                int k = count++;
                while (k > 0 && hits[k - 1] > x) { hits[k] = hits[k - 1]; --k; }
                hits[k] = x;
            }
            for (int i = 0; i + 1 < count; i += 2) {
                float a = fmaxf(0, hits[i]), b = fminf(s->w, hits[i + 1]);
                int x0 = (int)floorf(a), x1 = (int)ceilf(b);
                if (x1 <= x0) continue;
                left = LV_MIN(left, x0);
                right = LV_MAX(right, x1);
                for (int x = x0; x < x1; ++x)
                    coverage[x] += fminf(x + 1, b) - fmaxf(x, a);
            }
        }
        for (int x = left; x < right; ++x) {
            unsigned opacity = LV_MIN(255, (unsigned)(coverage[x] * 63.75f + .5f));
            if (!opacity) continue;
            uint8_t *px = s->pixels + (y * s->stride + x) * LV_IMG_PX_SIZE_ALPHA_BYTE;
            uint8_t *alpha = px + LV_IMG_PX_SIZE_ALPHA_BYTE - 1;
            lv_color_t color = s->color;
            if (s->route) {
                unsigned bg = (*alpha * (255 - opacity) + 127) / 255;
                color = lv_color_mix(s->color, gray, (opacity * 255 + (opacity + bg) / 2) / (opacity + bg));
                opacity += bg;
            } else if (*alpha > opacity) continue;
            memcpy(px, &color, sizeof color);
            *alpha = opacity;
        }
    }
}

static Point unit(Point a, Point b)
{
    float x = b.x - a.x, y = b.y - a.y;
    float len = hypotf(x, y);
    return (Point){ x / len, y / len };
}

static Point offset(Point p, Point d, float k)
{
    return (Point){p.x + d.x * k, p.y + d.y * k};
}

static int cubic(Point *p, Point a, Point b, Point c, Point d)
{
    for (int i = 1; i <= 8; ++i) {
        float t = i / 8.0f, u = 1 - t;
        *p++ = (Point){u*u*u*a.x + 3*u*u*t*b.x + 3*u*t*t*c.x + t*t*t*d.x,
                       u*u*u*a.y + 3*u*u*t*b.y + 3*u*t*t*c.y + t*t*t*d.y};
    }
    return 8;
}

static void ribbon(Surface *s, const Point *p, int n, float start, float end, Point tip, float wing)
{
    Point poly[2 * PATH_MAX_POINTS];
    float length = 0, distance = 0;
    for (int i = 1; i < n; ++i) length += hypotf(p[i].x - p[i-1].x, p[i].y - p[i-1].y);
    for (int i = 0; i < n; ++i) {
        if (i) distance += hypotf(p[i].x - p[i-1].x, p[i].y - p[i-1].y);
        Point d = i == n - 1 && wing > 0 ? unit(p[i], tip)
            : unit(p[LV_MAX(0, i - 1)], p[LV_MIN(i + 1, n - 1)]);
        Point normal = {-d.y, d.x};
        float w = start + (end - start) * distance / length;
        poly[i] = offset(p[i], normal, w);
        poly[2*n-1-i] = offset(p[i], normal, -w);
    }
    if (wing > 0) {
        Point d = unit(p[n-1], tip), normal = {-d.y, d.x};
        memmove(&poly[n+3], &poly[n], (size_t)n * sizeof *poly);
        poly[n] = offset(p[n-1], normal, end * wing);
        poly[n+1] = tip;
        poly[n+2] = offset(p[n-1], normal, -end * wing);
        polygon(s, poly, 2*n+3);
    } else polygon(s, poly, 2*n);
}

static void rectangle(Surface *s, int x, int y, int w, int h)
{
    polygon(s, (Point[]){{x,y}, {x+w,y}, {x+w,y+h}, {x,y+h}}, 4);
}

/* The geometry below follows the Waveshare maneuver layout. */
static void plain(Surface *s, uint8_t shape)
{
    Point p[12], tip;
    int n = 0;
    float start = 10, end = 5, wing = 1.9f;
    switch (shape) {
    case STRAIGHT:
        p[n++] = (Point){64,101}; p[n++] = (Point){64,30}; tip = (Point){64,9}; end = 4.8f; wing = 2;
        break;
    case SLIGHT:
        p[n++] = (Point){70,101}; p[n++] = (Point){70,71};
        n += cubic(p+n, p[n-1], (Point){70,57}, (Point){54,43}, (Point){35,29}); tip = (Point){22,18};
        break;
    case TURN:
        p[n++] = (Point){64,101}; p[n++] = (Point){64,51};
        n += cubic(p+n, p[n-1], (Point){64,42}, (Point){59,39}, (Point){49,39});
        p[n++] = (Point){26,39}; tip = (Point){6,39}; start = 10.5f; end = 5.3f; wing = 2;
        break;
    case SHARP:
        p[n++] = (Point){70,101}; p[n++] = (Point){70,56};
        n += cubic(p+n, p[n-1], (Point){70,24}, (Point){43,26}, (Point){31,41});
        p[n++] = (Point){23,50}; tip = (Point){10,65};
        break;
    case UTURN:
        p[n++] = (Point){81,102}; p[n++] = (Point){79,44};
        n += cubic(p+n, p[n-1], (Point){79,19}, (Point){37,17}, (Point){30,43});
        p[n++] = (Point){25,61}; tip = (Point){20,79}; start = 10.5f; end = 6; wing = 1.8f;
        break;
    case EXIT:
        p[n++] = (Point){76,101}; p[n++] = (Point){74,70};
        n += cubic(p+n, p[n-1], (Point){72,53}, (Point){55,39}, (Point){35,32}); tip = (Point){17,26}; end = 5.4f;
        break;
    case FLAG:
        rectangle(s,43,16,6,83);
        for (int y = 0; y < 3; ++y)
            for (int x = (y & 1); x < 4; x += 2) rectangle(s,49+9*x,16+9*y,9,9);
        return;
    default: return;
    }
    ribbon(s, p, n, start, end, tip, wing);
}

static Point ring_point(float angle, float r)
{
    return (Point){64 - 34*r*sinf(angle), 51 - 23*r*cosf(angle)};
}

static void ring_base(Surface *s)
{
    /* Split the annulus into halves so the polygon scan keeps the hole open. */
    for (int half = 0; half < 2; ++half) {
        Point p[50];
        for (int i = 0; i <= 24; ++i) {
            float angle = PI * (half + i / 24.0f);
            p[i] = ring_point(angle, 1.15f);
            p[49-i] = ring_point(angle, .85f);
        }
        polygon(s, p, 50);
    }
}

static void ring_arrow(Surface *s, unsigned exit, bool ahead)
{
    if (ahead) {
        ribbon(s, (Point[]){{64,103},{64,89}}, 2, 7.5f, 4.2f, (Point){64,72}, 2.15f);
        return;
    }
    float angle = exit * PI / 8;
    float sweep = (exit > 8 ? exit - 8 : exit + 8) * PI / 8;
    float trim = fminf(.43f, .37f * sweep);
    float first = PI + trim, last = PI + sweep - trim;
    Point p[PATH_MAX_POINTS], at_exit = ring_point(angle, 1);
    Point d = unit((Point){64,51}, at_exit);
    Point neck = exit == 8 ? (Point){73,91} : offset(at_exit, d, 10);
    Point tip = exit == 8 ? (Point){73,107} : offset(at_exit, d, 22);
    float x = exit == 8 ? 56 : 64;
    int n = 0;
    p[n++] = (Point){x,103}; p[n++] = (Point){x,85};
    n += cubic(p+n, p[n-1], (Point){x,76}, ring_point(first-.15f,1), ring_point(first,1));
    for (int i = 1; i <= 24; ++i) p[n++] = ring_point(first + (last-first)*i/24, 1);
    n += cubic(p+n, p[n-1], ring_point(last+.14f,1), exit == 8 ? (Point){73,79} : ring_point(angle,1.2f), neck);
    ribbon(s, p, n, 7.5f, 3.7f, tip, 2.15f);
}

static void branches_draw(Surface *s, Maneuver m)
{
    if (m.circle) ring_base(s);
    for (unsigned i = 0; i < (m.circle ? 16 : HUD_NAV_COURSES); ++i) {
        if (!(m.branches & (1u << i))) continue;
        if (m.circle) {
            Point start = ring_point(i * PI / 8, .99f);
            Point p[] = {start, offset(start, unit((Point){64,51}, start), 16)};
            ribbon(s, p, 2, 4.3f, 3.2f, (Point){0}, 0);
        } else {
            unsigned course = i >= 4 ? i - 3 : i;
            s->mirror = i >= 4;
            if (course == 0) {
                ribbon(s, (Point[]){{64,73},{64,31}}, 2, 5, 3.1f, (Point){64,16}, 1.8f);
            } else {
                const Point tips[] = {{24,21},{11,48},{22,78}};
                Point tip = tips[course - 1], end = {tip.x+10, tip.y+(course == 1 ? 8 : 0)};
                Point p[9] = {{64,74}};
                cubic(p+1, p[0], (Point){60,53}, (Point){end.x+12,end.y}, end);
                ribbon(s, p, 9, 4.5f, 3, tip, 1.65f);
            }
        }
    }
}

static void draw_maneuver(Surface *s, Maneuver m)
{
    if (m.branches || m.circle) {
        lv_color_t color = s->color;
        s->color = lv_color_hex(0x505050);
        branches_draw(s, m);
        s->color = color;
        s->route = true;
    }
    s->mirror = m.mirror;
    if (m.circle) ring_arrow(s, m.sector, m.route == RING_AHEAD);
    else plain(s, m.route);
}

static lv_area_t sprite_bounds(const uint8_t *pixels, int width, int height)
{
    lv_area_t bounds = {width, height, -1, -1};
    for (int i = 0; i < width * height; ++i) {
        if (!pixels[(i + 1) * LV_IMG_PX_SIZE_ALPHA_BYTE - 1]) continue;
        int x = i % width, y = i / width;
        bounds.x1 = LV_MIN(bounds.x1, x);
        bounds.x2 = LV_MAX(bounds.x2, x);
        bounds.y1 = LV_MIN(bounds.y1, y);
        bounds.y2 = LV_MAX(bounds.y2, y);
    }
    return bounds;
}

const lv_img_dsc_t *hud_nav_icon(const HudData *d, lv_area_t *bounds, bool *changed)
{
    *changed = false;
    Maneuver m = select_maneuver(d);
    if (!m.route || !sprite) return NULL;

    if (m.route != last.route || m.sector != last.sector || m.branches != last.branches ||
        m.mirror != last.mirror || m.circle != last.circle) {
        memset(sprite, 0, sizeof *sprite);
        Surface surface = { sprite->pixels, NAV_ICON_W, NAV_ICON_H, NAV_ICON_W, 0, 0, 1, 1,
                            lv_color_white(), false, false };
        draw_maneuver(&surface, m);
        last_bounds = sprite_bounds(sprite->pixels, NAV_ICON_W, NAV_ICON_H);
        last = m;
        *changed = true;
    }
    if (last_bounds.x1 > last_bounds.x2 || last_bounds.y1 > last_bounds.y2) return NULL;
    *bounds = last_bounds;
    return &image;
}

bool hud_nav_rect_clear(const lv_area_t *area)
{
    lv_area_t overlap;
    if (!last.route || !_lv_area_intersect(&overlap, area, &last_bounds)) return true;
    for (int y = overlap.y1; y <= overlap.y2; ++y)
        for (int x = overlap.x1; x <= overlap.x2; ++x) {
            unsigned i = (y * NAV_ICON_W + x) * LV_IMG_PX_SIZE_ALPHA_BYTE;
            if (sprite->pixels[i + LV_IMG_PX_SIZE_ALPHA_BYTE - 1]) return false;
        }
    return true;
}

const lv_img_dsc_t *hud_nav_next_icon(uint8_t main, uint8_t dir, lv_area_t *bounds, bool *changed)
{
    static uint8_t pixels[NAV_SMALL_W * NAV_SMALL_H * LV_IMG_PX_SIZE_ALPHA_BYTE];
    static const lv_img_dsc_t icon = {
        .header = {.cf = LV_IMG_CF_TRUE_COLOR_ALPHA, .w = NAV_SMALL_W, .h = NAV_SMALL_H},
        .data_size = sizeof pixels, .data = pixels,
    };
    static uint8_t last_main, last_dir;
    static lv_area_t last_next_bounds;
    *changed = false;
    if (main == 0x0B) return NULL;
    Maneuver m = select_maneuver(&(HudData){.man_main = main, .man_dir = dir});
    if (!m.route) return NULL;
    if (last_main != main || last_dir != dir) {
        memset(pixels, 0, sizeof pixels);
        if (m.circle || m.route == FLAG) {
            // These are standalone symbols with no lane-guidance equivalent.
            const float scale = (float)NAV_SMALL_H / NAV_ICON_H;
            Surface surface = { pixels, NAV_SMALL_W, NAV_SMALL_H, NAV_SMALL_W,
                                (NAV_SMALL_W - (int)(NAV_ICON_W * scale)) / 2, 0, scale, scale,
                                lv_color_white(), false, false };
            draw_maneuver(&surface, m);
        } else {
            uint8_t direction = dir;
            if (m.route == UTURN) direction = m.mirror ? 0x90 : 0x80;
            if (m.route == EXIT && (main == 0x0F || main == 0x10 || hud_nav_course(dir) == 0 || dir == HUD_NAV_NO_COURSE))
                direction = m.mirror ? 0xE0 : 0x20;
            hud_nav_draw_lane(pixels, NAV_SMALL_W, NAV_SMALL_H, NAV_SMALL_W / 2, direction, lv_color_white());
        }
        last_next_bounds = sprite_bounds(pixels, NAV_SMALL_W, NAV_SMALL_H);
        last_main = main;
        last_dir = dir;
        *changed = true;
    }
    *bounds = last_next_bounds;
    return &icon;
}

void hud_nav_draw_lane(uint8_t *pixels, int width, int height, int center, uint8_t dir, lv_color_t color)
{
    unsigned angle = sector(dir);
    if (angle >= 7 && angle <= 9) {
        Surface surface = { pixels, width, height, width, center - 13, (height - NAV_SMALL_H) / 2,
                            26.0f / NAV_ICON_W, (float)NAV_SMALL_H / NAV_ICON_H, color, angle == 9, false };
        plain(&surface, UTURN);
        return;
    }
    /* Layout of the original 38x23 lane arrow, in its 192x116 design coordinates. */
    float theta = angle * PI / 8;
    Point d = {-sinf(theta), -cosf(theta)};
    Point bend = {96, 60}, p[3] = {{96,112}};
    if (angle == 6 || angle == 10) {
        bend = (Point){angle == 6 ? 120 : 72,34};
        p[0].x = bend.x;
    }
    p[1] = bend;
    float length = angle == 6 || angle == 10 ? 66 : 58;
    if (d.y < 0) length = fminf(length, (4 - bend.y) / d.y);
    Point tip = angle == 0 ? (Point){96,8} : offset(bend, d, length);
    p[2] = offset(tip, d, -22);
    Surface surface = { pixels, width, height, width, center - NAV_SMALL_W / 2, (height - NAV_SMALL_H) / 2,
                        (float)NAV_SMALL_W / 192, (float)NAV_SMALL_H / 116, color, false, false };
    ribbon(&surface, p, 3, 7.5f, 7.5f, tip, 2.4f);
}
