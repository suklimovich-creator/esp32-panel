// Экраны:
//  - главный: часы, состояние связи, страницы плиток (вкладки, опционально свайп);
//  - «Устройство» (шестерёнка): версия, Wi-Fi и его обрывы, MQTT, яркость,
//    обновление, точка доступа, перезагрузка;
//  - «Настройка Wi-Fi»: имя и пароль точки доступа экрана и QR-код к ней;
//  - поверх всего - ход обновления прошивки.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include "esp_app_desc.h"
#include "esp_system.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "app.h"
#include "ui_priv.h"


extern const uint8_t inter_regular_start[] asm("_binary_inter_regular_ttf_start");
extern const uint8_t inter_regular_end[] asm("_binary_inter_regular_ttf_end");
extern const uint8_t inter_light_start[] asm("_binary_inter_light_ttf_start");
extern const uint8_t inter_light_end[] asm("_binary_inter_light_ttf_end");
extern const uint8_t inter_semibold_start[] asm("_binary_inter_semibold_ttf_start");
extern const uint8_t inter_semibold_end[] asm("_binary_inter_semibold_ttf_end");

lv_font_t *f14, *f18, *f22, *f28b, *f80l;

static lv_obj_t *scr_main, *scr_dev, *scr_setup;
static lv_obj_t *lbl_clock, *lbl_wifi;
static lv_obj_t *lbl_dev_info, *lbl_bright;
static lv_obj_t *lbl_setup_ap, *lbl_setup_pass, *qr, *btn_setup_back;
static lv_obj_t *ota_box, *ota_bar, *ota_lbl, *ota_pct;

// ------------------------------------------------------------ helpers
static lv_font_t *ttf(const uint8_t *s, const uint8_t *e, int px)
{
    lv_font_t *f = lv_tiny_ttf_create_data_ex(s, e - s, px, LV_FONT_KERNING_NONE, 96);
    if (f) f->fallback = &lv_font_montserrat_20;   // значки (Wi-Fi, шестерёнка)
    return f;
}

lv_obj_t *ui_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, const char *text)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, text);
    return l;
}

static lv_obj_t *screen(void)
{
    lv_obj_t *s = lv_obj_create(NULL);
    th_bind(s, LV_STYLE_BG_COLOR, 0, TH_PANEL_BG);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);
    return s;
}

// Цвета - роли палитры; -1 - цвет задаст вызывающий (сигнальные кнопки).
static lv_obj_t *button(lv_obj_t *parent, const char *text, int bg, int fg, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(parent);
    if (bg >= 0) th_bind(b, LV_STYLE_BG_COLOR, 0, bg);
    lv_obj_set_style_radius(b, 14, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_ver(b, 14, 0);
    lv_obj_set_style_pad_hor(b, 18, 0);
    lv_obj_t *l = fg >= 0 ? th_label(b, f18, fg, text) : ui_label(b, f18, 0xFFFFFF, text);
    lv_obj_center(l);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return b;
}

static void show(lv_obj_t *scr)
{
    lcd_bl_force_full(scr == scr_setup);
    if (lv_screen_active() != scr) {
        camera_main_visible(scr == scr_main);
        lv_screen_load_anim(scr, LV_SCR_LOAD_ANIM_FADE_IN, 180, 0, false);
    }
}

static void fmt_ago(char *buf, size_t size, int s)
{
    if (s < 60) snprintf(buf, size, "%d с", s);
    else if (s < 3600) snprintf(buf, size, "%d мин", s / 60);
    else if (s < 86400) snprintf(buf, size, "%d ч %d мин", s / 3600, s % 3600 / 60);
    else snprintf(buf, size, "%d дн %d ч", s / 86400, s % 86400 / 3600);
}

// ------------------------------------------------------------ main screen
static void open_device(lv_event_t *e) { show(scr_dev); }

static void build_main(void)
{
    scr_main = screen();

    // Шапка в одну строку: вкладки слева, часы, связь и шестерёнка справа.
    lv_obj_t *tabbar = lv_obj_create(scr_main);
    lv_obj_set_size(tabbar, 330, 44);
    lv_obj_set_pos(tabbar, 8, 6);
    lv_obj_set_style_bg_opa(tabbar, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(tabbar, 0, 0);
    lv_obj_set_style_pad_all(tabbar, 4, 0);
    lv_obj_set_style_pad_column(tabbar, 4, 0);
    lv_obj_set_flex_flow(tabbar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(tabbar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scroll_dir(tabbar, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(tabbar, LV_SCROLLBAR_MODE_OFF);

    lv_obj_t *gear = lv_button_create(scr_main);
    lv_obj_set_size(gear, 36, 36);
    lv_obj_align(gear, LV_ALIGN_TOP_RIGHT, -10, 10);
    th_bind(gear, LV_STYLE_BG_COLOR, 0, TH_PANEL_SURFACE);
    lv_obj_set_style_radius(gear, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_shadow_width(gear, 0, 0);
    lv_obj_set_ext_click_area(gear, 12);
    lv_obj_t *gl = th_label(gear, &lv_font_montserrat_14, TH_TEXT_DIM, LV_SYMBOL_SETTINGS);
    lv_obj_center(gl);
    lv_obj_add_event_cb(gear, open_device, LV_EVENT_CLICKED, NULL);

    lbl_wifi = th_label(scr_main, &lv_font_montserrat_14, TH_TEXT_DIM, LV_SYMBOL_WIFI);
    lv_obj_align(lbl_wifi, LV_ALIGN_TOP_RIGHT, -56, 20);
    lbl_clock = th_label(scr_main, f22, TH_TEXT, "--:--");
    lv_obj_align(lbl_clock, LV_ALIGN_TOP_RIGHT, -78, 15);

    lv_obj_t *content = lv_obj_create(scr_main);
    lv_obj_set_size(content, 480, 424);
    lv_obj_set_pos(content, 0, 56);
    lv_obj_set_style_bg_opa(content, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(content, 0, 0);
    lv_obj_set_style_radius(content, 0, 0);
    lv_obj_set_style_pad_all(content, 0, 0);
    lv_obj_remove_flag(content, LV_OBJ_FLAG_SCROLLABLE);

    layout_src_t src;
    char *json = layout_get(&src);
    layout_mark_shown(src);
    // Вкладка активностей - до вкладок раскладки, чтобы стоять первой;
    // её камеры - после tiles_build: тот начинает с camera_reset().
    activity_build(scr_main, tabbar, content);
    lv_obj_t *bell = lv_obj_get_child(tabbar, -1);
    tiles_build(content, tabbar, json);
    if (bell) lv_obj_move_to_index(bell, 0);
    free(json);
}

// ------------------------------------------------------------ device screen
static void back_main(lv_event_t *e) { show(scr_main); }
static void do_check(lv_event_t *e) { ota_check_now(); }
static void do_reboot(lv_event_t *e) { esp_restart(); }
static void do_setup(lv_event_t *e)
{
    net_start_setup_ap();
    show(scr_setup);
}

static void forget_confirmed(lv_event_t *e)
{
    settings_forget_wifi();
    esp_restart();
}

static void close_box(lv_event_t *e)
{
    // кнопка -> ряд -> карточка -> затемнение
    lv_obj_t *btn = lv_event_get_current_target(e);
    lv_obj_delete(lv_obj_get_parent(lv_obj_get_parent(lv_obj_get_parent(btn))));
}

static void do_forget(lv_event_t *e)
{
    lv_obj_t *mb = lv_obj_create(lv_layer_top());
    lv_obj_set_size(mb, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(mb, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(mb, LV_OPA_80, 0);
    lv_obj_set_style_border_width(mb, 0, 0);
    lv_obj_set_style_radius(mb, 0, 0);
    lv_obj_t *card = lv_obj_create(mb);
    lv_obj_set_size(card, 400, LV_SIZE_CONTENT);
    lv_obj_center(card);
    th_bind(card, LV_STYLE_BG_COLOR, 0, TH_PANEL_SURFACE);
    th_bind(card, LV_STYLE_BORDER_COLOR, 0, TH_PANEL_LINE);
    lv_obj_set_style_radius(card, 18, 0);
    lv_obj_set_style_pad_all(card, 22, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 14, 0);
    lv_obj_t *t = th_label(card, f18, TH_TEXT, "Забыть сеть Wi-Fi?\nЭкран перезагрузится и включит точку доступа для настройки.");
    lv_obj_set_width(t, LV_PCT(100));
    lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
    lv_obj_t *row = lv_obj_create(card);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 10, 0);
    button(row, "Отмена", TH_PANEL_LINE, TH_TEXT, NULL);
    lv_obj_add_event_cb(lv_obj_get_child(row, 0), close_box, LV_EVENT_CLICKED, NULL);
    lv_obj_t *forget = button(row, "Забыть", -1, -1, forget_confirmed);
    lv_obj_set_style_bg_color(forget, lv_color_hex(C_BAD), 0);
}

static void bright_changed(lv_event_t *e)
{
    lv_obj_t *s = lv_event_get_target(e);
    int v = lv_slider_get_value(s);
    lv_label_set_text_fmt(lbl_bright, "Яркость  %d%%", v);
    g_cfg.bright = v;
    lcd_backlight(v);
    if (lv_event_get_code(e) == LV_EVENT_RELEASED) settings_save();
}

static void build_device(void)
{
    scr_dev = screen();
    // Столбец с прокруткой: длинный текст не наезжает на ползунок и кнопки.
    lv_obj_add_flag(scr_dev, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(scr_dev, LV_DIR_VER);
    lv_obj_set_flex_flow(scr_dev, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(scr_dev, 14, 0);
    lv_obj_set_style_pad_row(scr_dev, 12, 0);

    lv_obj_t *top = lv_obj_create(scr_dev);
    lv_obj_set_size(top, LV_PCT(100), 46);
    lv_obj_set_style_bg_opa(top, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(top, 0, 0);
    lv_obj_set_style_pad_all(top, 0, 0);
    lv_obj_remove_flag(top, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *back = button(top, "←  Назад", TH_PANEL_SURFACE, TH_TEXT, back_main);
    lv_obj_set_style_pad_ver(back, 10, 0);
    lv_obj_set_ext_click_area(back, 12);
    lv_obj_align(back, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *title = th_label(top, f22, TH_TEXT, "Устройство");
    lv_obj_align(title, LV_ALIGN_RIGHT_MID, -6, 0);

    lbl_dev_info = th_label(scr_dev, f14, TH_TEXT_DIM, "");
    lv_obj_set_width(lbl_dev_info, LV_PCT(100));
    lv_obj_set_style_text_line_space(lbl_dev_info, 3, 0);
    lv_label_set_long_mode(lbl_dev_info, LV_LABEL_LONG_WRAP);

    lbl_bright = th_label(scr_dev, f14, TH_TEXT_DIM, "Яркость");
    lv_obj_t *bs = lv_slider_create(scr_dev);
    lv_obj_set_size(bs, LV_PCT(100), 28);
    lv_slider_set_range(bs, 5, 100);
    lv_slider_set_value(bs, g_cfg.bright, LV_ANIM_OFF);
    lv_label_set_text_fmt(lbl_bright, "Яркость  %d%%", g_cfg.bright);
    lv_obj_set_style_radius(bs, 14, LV_PART_MAIN);
    th_bind(bs, LV_STYLE_BG_COLOR, LV_PART_MAIN, TH_PANEL_SURFACE);
    lv_obj_set_style_bg_opa(bs, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(bs, 14, LV_PART_INDICATOR);
    th_bind(bs, LV_STYLE_BG_COLOR, LV_PART_INDICATOR, TH_TEXT);
    lv_obj_set_style_bg_opa(bs, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_shadow_width(bs, 0, LV_PART_KNOB);
    lv_obj_add_event_cb(bs, bright_changed, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(bs, bright_changed, LV_EVENT_RELEASED, NULL);

    lv_obj_t *grid = lv_obj_create(scr_dev);
    lv_obj_set_size(grid, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(grid, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(grid, 0, 0);
    lv_obj_set_style_pad_all(grid, 0, 0);
    lv_obj_set_style_pad_gap(grid, 8, 0);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_remove_flag(grid, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *b;
    b = button(grid, "Обновление", TH_PANEL_SURFACE, TH_TEXT, do_check);           lv_obj_set_width(b, 222);
    b = button(grid, "Настройка Wi-Fi", TH_PANEL_SURFACE, TH_TEXT, do_setup);      lv_obj_set_width(b, 222);
    b = button(grid, "Перезагрузить", TH_PANEL_SURFACE, TH_TEXT, do_reboot);       lv_obj_set_width(b, 222);
    b = button(grid, "Забыть Wi-Fi", TH_PANEL_SURFACE, -1, do_forget);
    lv_obj_set_style_text_color(lv_obj_get_child(b, 0), lv_color_hex(C_BAD), 0);         lv_obj_set_width(b, 222);
}

static void fill_device(const net_status_t *ns)
{
    const char *ver = esp_app_get_description()->version;
    char wifi[160], drops[160], ago[24];
    if (ns->sta_connected) {
        fmt_ago(ago, sizeof(ago), ns->online_s);
        snprintf(wifi, sizeof(wifi), "%s, %d дБм, %s, %s", g_cfg.ssid, ns->rssi, ns->ip, ago);
    } else {
        snprintf(wifi, sizeof(wifi), "%s", ns->sta_configured ? "нет связи" : "не настроен");
    }
    if (ns->disconnects == 0) {
        snprintf(drops, sizeof(drops), "не было");
    } else {
        fmt_ago(ago, sizeof(ago), ns->last_drop_ago_s);
        snprintf(drops, sizeof(drops), "%d, последний %s назад - %s",
                 ns->disconnects, ago, net_reason_text(ns->last_reason));
    }
    lv_label_set_text_fmt(lbl_dev_info,
        "%s  ·  версия %s\nWi-Fi:  %s\nОбрывы:  %s\nMQTT:  %s  ·  точка доступа: %s\n"
        "Раскладка:  %s, плиток %d; сервер: %s\nТема:  %s\nПамять:  %u КБ, минимум %u КБ\nОбновление:  %s",
        g_cfg.name, ver, wifi, drops,
        mq_connected() ? "подключён" : "нет связи",
        ns->ap_active ? ns->ap_ssid : "выкл.",
        layout_src_name(layout_shown()), tiles_count(), layout_sync_text(), theme_sync_text(),
        (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
        (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024),
        ota_state_text());
}

// ------------------------------------------------------------ setup screen
static void build_setup(void)
{
    scr_setup = screen();

    lv_obj_t *t = th_label(scr_setup, f22, TH_TEXT, "Настройка Wi-Fi");
    lv_obj_set_pos(t, 24, 22);

    lv_obj_t *steps = th_label(scr_setup, f14, TH_TEXT_DIM,
        "1. Подключите телефон к сети экрана -\n    наведите камеру на код или введите вручную.\n"
        "2. Откроется страница настройки.\n    Если нет - откройте 192.168.4.1");
    lv_obj_set_pos(steps, 24, 64);
    lv_obj_set_style_text_line_space(steps, 4, 0);

    lv_obj_t *qbg = lv_obj_create(scr_setup);
    lv_obj_set_size(qbg, 212, 212);
    lv_obj_set_pos(qbg, 24, 170);
    lv_obj_set_style_bg_color(qbg, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_radius(qbg, 16, 0);
    lv_obj_set_style_border_width(qbg, 0, 0);
    lv_obj_set_style_pad_all(qbg, 0, 0);
    lv_obj_remove_flag(qbg, LV_OBJ_FLAG_SCROLLABLE);
    qr = lv_qrcode_create(qbg);
    lv_qrcode_set_size(qr, 180);
    lv_qrcode_set_dark_color(qr, lv_color_hex(0x000000));
    lv_qrcode_set_light_color(qr, lv_color_hex(0xFFFFFF));
    lv_obj_center(qr);

    lv_obj_t *l1 = th_label(scr_setup, f14, TH_TEXT_DIM, "Сеть");
    lv_obj_set_pos(l1, 256, 182);
    lbl_setup_ap = th_label(scr_setup, f22, TH_TEXT, "");
    lv_obj_set_pos(lbl_setup_ap, 256, 204);
    lv_obj_t *l2 = th_label(scr_setup, f14, TH_TEXT_DIM, "Пароль");
    lv_obj_set_pos(l2, 256, 252);
    lbl_setup_pass = th_label(scr_setup, f22, TH_ACTIVE, "");
    lv_obj_set_pos(lbl_setup_pass, 256, 274);

    btn_setup_back = button(scr_setup, "←  Назад", TH_PANEL_SURFACE, TH_TEXT, back_main);
    lv_obj_align(btn_setup_back, LV_ALIGN_BOTTOM_RIGHT, -20, -20);
}

static void fill_setup(const net_status_t *ns)
{
    char q[96];
    snprintf(q, sizeof(q), "WIFI:T:WPA;S:%s;P:%s;;", ns->ap_ssid, ns->ap_pass);
    lv_qrcode_update(qr, q, strlen(q));
    lv_label_set_text(lbl_setup_ap, ns->ap_ssid);
    lv_label_set_text(lbl_setup_pass, ns->ap_pass);
    if (ns->sta_configured) {
        lv_obj_remove_flag(btn_setup_back, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(btn_setup_back, LV_OBJ_FLAG_HIDDEN);
    }
}

// ------------------------------------------------------------ OTA overlay
static void build_ota(void)
{
    ota_box = lv_obj_create(lv_layer_top());
    lv_obj_set_size(ota_box, LV_PCT(100), LV_PCT(100));
    th_bind(ota_box, LV_STYLE_BG_COLOR, 0, TH_PANEL_BG);
    lv_obj_set_style_bg_opa(ota_box, LV_OPA_90, 0);
    lv_obj_set_style_border_width(ota_box, 0, 0);
    lv_obj_set_style_radius(ota_box, 0, 0);
    ota_lbl = th_label(ota_box, f22, TH_TEXT, "");
    lv_obj_align(ota_lbl, LV_ALIGN_CENTER, 0, -50);
    ota_bar = lv_bar_create(ota_box);
    lv_obj_set_size(ota_bar, 360, 10);
    lv_obj_align(ota_bar, LV_ALIGN_CENTER, 0, 0);
    th_bind(ota_bar, LV_STYLE_BG_COLOR, LV_PART_MAIN, TH_PANEL_LINE);
    th_bind(ota_bar, LV_STYLE_BG_COLOR, LV_PART_INDICATOR, TH_ACTIVE);
    ota_pct = th_label(ota_box, f18, TH_TEXT_DIM, "");
    lv_obj_align(ota_pct, LV_ALIGN_CENTER, 0, 34);
    lv_obj_t *hint = th_label(ota_box, f14, TH_TEXT_DIM, "Не выключайте питание");
    lv_obj_align(hint, LV_ALIGN_CENTER, 0, 70);
    lv_obj_add_flag(ota_box, LV_OBJ_FLAG_HIDDEN);
}

void ui_ota_progress(int percent, const char *text)
{
    if (!ui_lock(300)) return;
    if (percent < 0) {
        lv_obj_add_flag(ota_box, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(ota_box, LV_OBJ_FLAG_HIDDEN);
        if (text) lv_label_set_text(ota_lbl, text);
        lv_bar_set_value(ota_bar, percent, LV_ANIM_OFF);
        lv_label_set_text_fmt(ota_pct, "%d%%", percent);
        lcd_backlight(g_cfg.bright);
    }
    ui_unlock();
}

// ------------------------------------------------------------ periodic
static void refresh(lv_timer_t *t)
{
    net_status_t ns;
    net_get_status(&ns);

    if (ns.time_valid) {
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        lv_label_set_text_fmt(lbl_clock, "%02d:%02d", tm.tm_hour, tm.tm_min);
    }
    tiles_clock_tick();
    activity_tick();

    // Значок связи: красный - нет Wi-Fi, жёлтый - нет брокера, белый - всё в порядке.
    if (!ns.sta_connected) {
        lv_obj_set_style_text_color(lbl_wifi, lv_color_hex(C_BAD), 0);
        th_bind(lbl_wifi, LV_STYLE_TEXT_COLOR, 0, TH_COUNT);   // красный - не от темы
    } else {
        th_bind(lbl_wifi, LV_STYLE_TEXT_COLOR, 0, tiles_count() && !mq_connected() ? TH_ACTIVE : TH_TEXT);
    }

    if (lv_screen_active() == scr_dev) fill_device(&ns);

    // Приглушение при бездействии убрано (0.5.1): на стене экран нужен
    // читаемым всегда. Яркость - ползунком на экране «Устройство».
}

void ui_net_changed(void)
{
    if (!scr_main || !ui_lock(500)) return;
    net_status_t ns;
    net_get_status(&ns);
    fill_setup(&ns);
    if (ns.ap_active && !ns.sta_configured) {
        show(scr_setup);
    }
    refresh(NULL);
    ui_unlock();
}

void ui_init(void)
{
    f14 = ttf(inter_regular_start, inter_regular_end, 15);
    f18 = ttf(inter_regular_start, inter_regular_end, 17);
    f22 = ttf(inter_semibold_start, inter_semibold_end, 20);
    f28b = ttf(inter_semibold_start, inter_semibold_end, 28);
    f80l = ttf(inter_light_start, inter_light_end, 84);

    lv_display_t *disp = lv_display_get_default();
    lv_theme_t *th = lv_theme_default_init(disp, lv_color_hex(C_ACC), lv_color_hex(0x5AC8FA), true, f18);
    lv_display_set_theme(disp, th);

    build_main();
    build_device();
    build_setup();
    build_ota();

    net_status_t ns;
    net_get_status(&ns);
    fill_setup(&ns);
    lv_screen_load(g_cfg.ssid[0] ? scr_main : scr_setup);
    lcd_bl_force_full(!g_cfg.ssid[0]);
    camera_main_visible(g_cfg.ssid[0] != 0);
    lv_timer_create(refresh, 1000, NULL);
    refresh(NULL);
    lcd_backlight(g_cfg.bright);
}
