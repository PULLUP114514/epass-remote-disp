#include "waiting.h"
#include "media_ui.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    (void)area;
    (void)pixels;
    lv_display_flush_ready(display);
}

lv_display_t *panel_display(hal_buffer_t *buffer, hal_buffer_t *second)
{
    if (second && (second->pitch != buffer->pitch || second->size != buffer->size))
        return NULL;
    lv_display_t *display = lv_display_create(buffer->width, buffer->height);
    if (display) {
        lv_display_set_color_format(display, LV_COLOR_FORMAT_ARGB8888);
        lv_display_set_buffers_with_stride(display, buffer->vaddr, second ? second->vaddr : NULL,
                                           buffer->size, buffer->pitch, LV_DISPLAY_RENDER_MODE_DIRECT);
    }
    return display;
}

static void line(const char *text, const lv_font_t *font, lv_color_t color, int x, int y)
{
    lv_obj_t *label = lv_label_create(lv_screen_active());
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, color, 0);
    lv_label_set_text(label, text);
    lv_obj_set_pos(label, x, y);
}

int allocate_waiting_panel(hal_display_t *drm, hal_buffer_t *buffer)
{
    int layer = HAL_DISPLAY_LAYER_UI;
    int w, h;
    if (hal_display_display_size(drm, &w, &h) < 0) return -1;
    if ((!drm->layer[layer].used &&
         hal_display_init_layer(drm, layer, w, h, HAL_DISPLAY_LAYER_MODE_ARGB8888) < 0) ||
        (!buffer->fb_id && hal_display_allocate_buffer(drm, layer, buffer) < 0))
        return -1;
    return 0;
}

static void wifi_lines(const media_ui_t *ui, const lv_font_t *body,
                       const epnetwork_status_t *status, const char *pair_code)
{
    int x = media_px(ui, 22);
    char text[96];
    snprintf(text, sizeof(text), "%s：%s", status->mode == EPNETWORK_AP ? "热点" : "网络", status->ssid);
    line(text, body, ui->text, x, media_px(ui, 112));
    if (*pair_code) {
        lv_obj_t *frame = media_panel(lv_screen_active(), lv_color_white());
        lv_obj_set_size(frame, media_px(ui, 240), media_px(ui, 240));
        lv_obj_t *qr = lv_qrcode_create(frame);
        lv_qrcode_set_size(qr, media_px(ui, 204));
        lv_qrcode_set_dark_color(qr, lv_color_black());
        lv_qrcode_set_light_color(qr, lv_color_white());
        lv_obj_center(qr);
        lv_obj_align(lv_obj_get_parent(qr), LV_ALIGN_TOP_MID, 0, media_px(ui, 152));
        if (lv_qrcode_update(qr, pair_code, strlen(pair_code)) != LV_RESULT_OK)
            lv_obj_delete(lv_obj_get_parent(qr));
        else line("扫码配对", body, ui->accent, x, media_px(ui, 408));
    } else {
        line("配对码暂不可用", body, ui->muted, x, media_px(ui, 164));
    }
    if (status->mode == EPNETWORK_AP) {
        snprintf(text, sizeof(text), "热点密码：%s", status->ap_password);
        line(text, body, ui->text, x, media_px(ui, 452));
    }
    snprintf(text, sizeof(text), "地址：%s", status->url);
    line(text, body, ui->text, x, media_px(ui, 477));
    snprintf(text, sizeof(text), "手动连接令牌：%.16s", status->token);
    line(text, body, ui->muted, x, media_px(ui, 502));
    if (strlen(status->token) > 16)
        line(status->token + 16, body, ui->muted, x + media_px(ui, 106), media_px(ui, 526));
}

static int waiting_screen(hal_display_t *drm, hal_buffer_t *buffer,
                          const epnetwork_status_t *status, const char *pair_code)
{
    if (allocate_waiting_panel(drm, buffer) < 0) return -1;
    int layer = HAL_DISPLAY_LAYER_UI, w = buffer->width, h = buffer->height;
    int rc = -1;
    lv_display_t *previous = lv_display_get_default();
    lv_display_t *display = panel_display(buffer, NULL);
    if (display) {
        lv_display_set_flush_cb(display, flush);
        lv_display_set_default(display);
        media_ui_t ui = {0};
        media_ui_init(&ui, w);
        lv_font_t *title = media_font(media_px(&ui, 25));
        lv_font_t *body = media_font(media_px(&ui, 15));
        if (title && body) {
            int x = media_px(&ui, 22), y = status ? media_px(&ui, 44) : h / 2 - media_px(&ui, 69);
            line(status ? "无线副屏" : "USB 副屏", body, ui.accent, x, y);
            line(status ? "等待无线投屏" : "等待电脑投屏", title, ui.text, x, y + media_px(&ui, 27));
            if (status) {
                wifi_lines(&ui, body, status, pair_code);
            } else if (access(CAST_DRIVER_IMAGE, R_OK) == 0) {
                line("在电脑上打开 EPASS_DISPLAY 光盘", body, ui.text, x, y + media_px(&ui, 82));
                line("双击 epass-cast 启动投屏。", body, ui.text, x, y + media_px(&ui, 107));
            } else {
                line("请在电脑上启动 epass-cast。", body, ui.text, x, y + media_px(&ui, 82));
            }
            line(status ? "短按实体键打开菜单 · 刷新配对码" : "短按实体键打开菜单",
                 body, ui.muted, x, h - media_px(&ui, 44));
            lv_refr_now(display);
            rc = hal_display_mount_layer(drm, layer, 0, 0, buffer);
        }
        lv_display_delete(display);
        lv_display_set_default(previous);
        if (body) lv_freetype_font_delete(body);
        if (title) lv_freetype_font_delete(title);
    }
    if (rc < 0) {
        hal_display_free_buffer(drm, layer, buffer);
        *buffer = (hal_buffer_t){0};
    }
    return rc;
}

int show_waiting(hal_display_t *drm, hal_buffer_t *buffer)
{
    return waiting_screen(drm, buffer, NULL, NULL);
}

int show_wifi_waiting(hal_display_t *drm, hal_buffer_t *buffer,
                      const epnetwork_status_t *status, const char *pair_code)
{
    return waiting_screen(drm, buffer, status, pair_code);
}

int hide_panel(hal_display_t *drm, hal_buffer_t *buffer, int layer)
{
    if (!buffer->fb_id) return 0;
    if (hal_display_disable_layer_sync(drm, layer) < 0) return -1;
    hal_display_free_buffer(drm, layer, buffer);
    *buffer = (hal_buffer_t){0};
    return 0;
}
