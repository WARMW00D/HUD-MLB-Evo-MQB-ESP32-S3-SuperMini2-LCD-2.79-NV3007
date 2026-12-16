#ifndef HUD_NAV_ICONS_H
#define HUD_NAV_ICONS_H

#include "lvgl.h"
#include "hud_data.h"

enum { NAV_SMALL_W = 38, NAV_SMALL_H = 23, HUD_NAV_LANE_CANVAS_W = 142 };

/* Reserve the sprite before the camera database loads into PSRAM. */
bool hud_nav_icon_init(void);
const lv_img_dsc_t *hud_nav_icon(const HudData *data, lv_area_t *bounds, bool *changed);
bool hud_nav_rect_clear(const lv_area_t *area);

const lv_img_dsc_t *hud_nav_next_icon(uint8_t main, uint8_t dir, lv_area_t *bounds, bool *changed);
void hud_nav_draw_lane(uint8_t *pixels, int width, int height, int center, uint8_t dir, lv_color_t color);

#endif
