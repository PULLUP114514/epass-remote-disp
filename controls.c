#include "controls.h"
#include "hid.h"
#include "media_ui.h"
#include <stdio.h>
#include <stdlib.h>

enum cast_page { CAST_SCREEN, CAST_MENU, CAST_GROUPS, CAST_CHARS, CAST_MOVE_X, CAST_MOVE_Y };
enum { MENU_INPUT, MENU_X, MENU_Y, MENU_TOUCH, MENU_RETURN, MENU_DISCONNECT, MENU_EXIT, MENU_COUNT };
enum { WIFI_MENU_REFRESH = MENU_DISCONNECT + 1, WIFI_MENU_EXIT, WIFI_MENU_COUNT };
enum { MENU_WIDTH = 172, RIGHT_MARGIN = 14, POPUP_WIDTH = MENU_WIDTH + RIGHT_MARGIN };
enum { POPUP_HEIGHT = 34 * MEDIA_PICKER_ROWS + 4, SIDE_HOLD_MS = 600 };

struct cast_controls {
    hal_display_t *drm;
    int width;
    hal_input_t input;
    cast_hid_t hid;
    enum cast_page page;
    int selected, group;
    bool uppercase, touch_enabled, video, ignore_touch;
    bool side_down, dirty;
    uint32_t side_at;
    cast_action_t action;

    hal_buffer_t popup[2];
    bool popup_mounted, popup_failed;
    lv_display_t *display;
    media_ui_t ui;
    media_picker_t picker;
    lv_font_t *font;
};

static void flush_popup(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    (void)area;
    /* DIRECT 模式在最后一个脏区完成后才交换缓冲。同步提交后，
     * LVGL 才能复用上一帧，避免清空透明区域时被屏幕扫到。 */
    if (lv_display_flush_is_last(display)) {
        cast_controls_t *c = lv_display_get_user_data(display);
        hal_buffer_t *frame = &c->popup[pixels == c->popup[1].vaddr];
        if (hal_display_mount_layer(c->drm, HAL_DISPLAY_LAYER_TOP,
                                    c->width - frame->width, media_px(&c->ui, 112), frame) < 0)
            c->popup_failed = true;
        else
            c->popup_mounted = true;
    }
    lv_display_flush_ready(display);
}

static bool close_popup(cast_controls_t *c)
{
    if (c->display) lv_display_delete(c->display);
    if (c->font) lv_freetype_font_delete(c->font);
    c->display = NULL;
    c->font = NULL;

    int layer = HAL_DISPLAY_LAYER_TOP;
    if (c->popup_mounted && hal_display_disable_layer_sync(c->drm, layer) < 0)
        return false;
    c->popup_mounted = c->popup_failed = false;
    for (int i = 0; i < 2; ++i) {
        if (c->popup[i].fb_id) hal_display_free_buffer(c->drm, layer, &c->popup[i]);
        c->popup[i] = (hal_buffer_t){0};
    }
    return true;
}

static bool create_popup(cast_controls_t *c)
{
    int layer = HAL_DISPLAY_LAYER_TOP;
    if (c->popup_mounted && !close_popup(c)) return false;
    c->ui.width = c->width;
    int width = media_px(&c->ui, POPUP_WIDTH), height = media_px(&c->ui, POPUP_HEIGHT);
    if (!c->drm->layer[layer].used &&
        hal_display_init_layer(c->drm, layer, width, height, HAL_DISPLAY_LAYER_MODE_ARGB8888) < 0)
        return false;
    for (int i = 0; i < 2; ++i) {
        hal_buffer_t buffer = {0};
        if (hal_display_allocate_buffer(c->drm, layer, &buffer) < 0) return false;
        c->popup[i] = buffer;
    }
    if (c->popup[0].pitch != c->popup[1].pitch || c->popup[0].size != c->popup[1].size)
        return false;
    c->display = lv_display_create(width, height);
    if (!c->display) return false;
    lv_display_set_color_format(c->display, LV_COLOR_FORMAT_ARGB8888);
    lv_display_set_buffers_with_stride(c->display, c->popup[0].vaddr, c->popup[1].vaddr,
                                       c->popup[0].size, c->popup[0].pitch, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_user_data(c->display, c);
    lv_display_set_flush_cb(c->display, flush_popup);
    lv_display_set_default(c->display);
    media_ui_init(&c->ui, c->width);
    c->font = media_font(media_px(&c->ui, 15));
    if (!c->font) return false;

    lv_obj_t *root = lv_screen_active();
    /* 默认主题也会给底层填色，悬浮面板外要露出投屏画面。 */
    lv_obj_remove_style_all(lv_layer_bottom());
    lv_obj_set_style_bg_opa(root, LV_OPA_TRANSP, 0);
    media_picker_init(&c->picker, &c->ui, root, c->font);
    return true;
}

static int item_count(const cast_controls_t *c)
{
    switch (c->page) {
    case CAST_MENU: return c->hid.fd < 0 ? WIFI_MENU_COUNT : MENU_COUNT;
    case CAST_GROUPS: return media_keyboard_group_count();
    case CAST_CHARS: return media_keyboard_char_count(c->group);
    case CAST_MOVE_X:
    case CAST_MOVE_Y: return 3;
    default: return 0;
    }
}

static const char *item_label(void *context, int index, char *buffer, size_t size)
{
    const cast_controls_t *c = context;
    static const char *const menu[] = {
        "输入字符", "移动鼠标 X 轴", "移动鼠标 Y 轴", NULL, "收起菜单", "断开连接", "退出 USB 副屏"
    };
    switch (c->page) {
    case CAST_MENU:
        if (c->hid.fd < 0 && index >= WIFI_MENU_REFRESH) {
            static const char *const wifi_menu[] = {
                "刷新配对码", "退出无线副屏"
            };
            return wifi_menu[index - WIFI_MENU_REFRESH];
        }
        if (index == MENU_TOUCH) return c->touch_enabled ? "允许触控输入：开" : "允许触控输入：关";
        return menu[index];
    case CAST_GROUPS:
        return media_keyboard_group_label(index, c->uppercase, buffer, size);
    case CAST_CHARS:
        snprintf(buffer, size, "%c", media_keyboard_char(c->group, index, c->uppercase));
        return buffer;
    case CAST_MOVE_X:
    case CAST_MOVE_Y:
        if (index == 0) return menu[c->page == CAST_MOVE_X ? MENU_X : MENU_Y];
        if (index == 2) return "轻触或长按返回";
        return c->page == CAST_MOVE_X ? "上滑左移 · 下滑右移" : "上滑上移 · 下滑下移";
    default: return "";
    }
}

static bool draw_popup(cast_controls_t *c)
{
    if (c->page == CAST_SCREEN) return close_popup(c);
    if (!c->display && !create_popup(c)) return false;
    int width = c->page == CAST_GROUPS || c->page == CAST_CHARS ? 97 : MENU_WIDTH;
    media_picker_show(&c->picker, &c->ui, MENU_WIDTH, 0, width,
                      item_count(c), c->selected, item_label, c);
    lv_refr_now(c->display);
    return !c->popup_failed;
}

static void go(cast_controls_t *c, enum cast_page page, int selected)
{
    c->page = page;
    c->selected = selected;
    c->picker.first = 0;
    c->dirty = true;
}

static void handle_menu(cast_controls_t *c, hal_key_t key)
{
    int i = c->selected;
    if (key == HAL_KEY_UP || key == HAL_KEY_DOWN) {
        c->selected = LV_CLAMP(0, i + (key == HAL_KEY_DOWN ? 1 : -1), item_count(c) - 1);
        c->dirty |= c->selected != i;
    } else if (key == HAL_KEY_CANCEL) {
        if (c->page == CAST_MENU) go(c, CAST_SCREEN, 0);
        else if (c->page == CAST_GROUPS) go(c, CAST_MENU, MENU_INPUT);
        else go(c, CAST_GROUPS, c->group);
    } else if (c->page == CAST_MENU && c->hid.fd < 0 && i >= WIFI_MENU_REFRESH) {
        if (i == WIFI_MENU_REFRESH) { c->action = CAST_REFRESH_CODE; go(c, CAST_SCREEN, 0); }
        else if (i == WIFI_MENU_EXIT) c->action = CAST_EXIT;
    } else if (c->page == CAST_MENU) {
        switch (i) {
        case MENU_INPUT: go(c, CAST_GROUPS, c->group); break;
        case MENU_X: go(c, CAST_MOVE_X, 0); break;
        case MENU_Y: go(c, CAST_MOVE_Y, 0); break;
        case MENU_TOUCH: c->touch_enabled = !c->touch_enabled; c->dirty = true; break;
        case MENU_RETURN: go(c, CAST_SCREEN, 0); break;
        case MENU_DISCONNECT:
            c->action = CAST_DISCONNECT;
            go(c, CAST_SCREEN, 0);
            break;
        case MENU_EXIT: c->action = CAST_EXIT; break;
        }
    } else if (c->page == CAST_GROUPS) {
        static const char keys[] = {'\n', ' ', '\b', '\t'};
        c->group = i;
        if (i == MEDIA_KEYBOARD_CASE) {
            c->uppercase = !c->uppercase;
            c->group = MEDIA_KEYBOARD_FIRST_GROUP;
            go(c, CAST_GROUPS, c->group);
        } else if (i >= MEDIA_KEYBOARD_FIRST_GROUP) go(c, CAST_CHARS, 0);
        else if (c->video) cast_hid_key(&c->hid, keys[i]);
    } else if (c->video) {
        cast_hid_key(&c->hid, media_keyboard_char(c->group, i, c->uppercase));
    }
}

static void handle_touch(cast_controls_t *c, hal_key_t key)
{
    if (c->page == CAST_SCREEN) {
        if (!c->video || !c->touch_enabled) return;
        if (key == HAL_KEY_UP || key == HAL_KEY_DOWN)
            cast_hid_move(&c->hid, 0, 0, key == HAL_KEY_UP ? 1 : -1);
        else cast_hid_click(&c->hid, key == HAL_KEY_CONFIRM ? HID_MOUSE_LEFT : HID_MOUSE_RIGHT);
    } else if (c->page == CAST_MOVE_X || c->page == CAST_MOVE_Y) {
        bool horizontal = c->page == CAST_MOVE_X;
        if (key == HAL_KEY_UP || key == HAL_KEY_DOWN) {
            int delta = key == HAL_KEY_DOWN ? 8 : -8;
            if (c->video) cast_hid_move(&c->hid, horizontal ? delta : 0, horizontal ? 0 : delta, 0);
        } else go(c, CAST_MENU, horizontal ? MENU_X : MENU_Y);
    } else handle_menu(c, key);
}

static void ignore_current_touch(cast_controls_t *c)
{
    int position;
    unsigned progress;
    c->ignore_touch |= hal_input_slider_feedback(&c->input, &position, &progress);
}

static void handle_side(cast_controls_t *c, bool pressed, uint32_t now)
{
    if (pressed) {
        c->side_down = true;
        c->side_at = now;
    } else if (c->side_down) {
        c->side_down = false;
        if (now - c->side_at >= SIDE_HOLD_MS) return;
        cast_hid_discard(&c->hid);
        ignore_current_touch(c);
        if (c->page == CAST_SCREEN) go(c, CAST_MENU, c->hid.fd < 0 && !c->video ? MENU_RETURN : MENU_INPUT);
        else go(c, CAST_SCREEN, 0);
    }
}

cast_controls_t *cast_controls_create(hal_display_t *drm, int hid_fd)
{
    cast_controls_t *c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    if (hal_display_display_size(drm, &c->width, NULL) < 0) {
        free(c);
        return NULL;
    }
    c->drm = drm;
    c->hid.fd = hid_fd;
    c->touch_enabled = true;
    hal_input_init_with_side_button(&c->input);
    c->input.suppress_scroll_after_hold = true;
    return c;
}

cast_action_t cast_controls_update(cast_controls_t *c, bool video, bool session_changed, uint32_t now)
{
    if (session_changed || video != c->video) {
        cast_hid_discard(&c->hid);
        ignore_current_touch(c);
        c->video = video;
    }
    c->action = CAST_CONTINUE;
    hal_input_event_t event;
    while (hal_input_next_event(&c->input, &event)) {
        if (event.from_slider) {
            if (event.pressed && !c->ignore_touch && c->action == CAST_CONTINUE) handle_touch(c, event.key);
        } else if (!event.repeat && event.key == HAL_KEY_CANCEL && c->action == CAST_CONTINUE) {
            handle_side(c, event.pressed, now);
        }
    }
    if (c->ignore_touch) {
        int position;
        unsigned progress;
        c->ignore_touch = hal_input_slider_feedback(&c->input, &position, &progress);
    }
    if (c->action != CAST_CONTINUE) cast_hid_discard(&c->hid);
    cast_hid_flush(&c->hid);
    if (c->dirty) {
        c->dirty = false;
        if (!draw_popup(c)) {
            fprintf(stderr, "USB display: unable to show controls\n");
            c->page = CAST_SCREEN;
            close_popup(c);
        }
    }
    return c->action;
}

void cast_controls_destroy(cast_controls_t *c)
{
    cast_hid_discard(&c->hid);
    cast_hid_flush(&c->hid);
    close_popup(c);
    hal_input_destroy(&c->input);
    free(c);
}
