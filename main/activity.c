// Активности (с 0.13): уведомления и таймеры wb-svg-panel 1.96+.
//
// Источник правды - сервер (/api/activity): экран показывает готовый
// список в общем порядке (события по времени, ниже таймеры, ближний -
// последним) и шлёт действия по id. Перечитывает список по retained
// ревизии wb-svg-panel/activity/rev и раз в 30 с на случай потери MQTT.
//
// Вкладка с колокольчиком - первая в шапке: бейдж цветом максимального
// уровня и чип ближайшего таймера с убывающей кромкой. warning и alarm
// дают строку под шапкой, панель под ней ужимается; alarm, кроме того,
// сам открывает список и раскрывает строку с кнопками и кадром камеры.
//
// Всё, что трогает LVGL, - под ui_lock (задача сети) или в таймере LVGL.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"
#include "lvgl.h"

#include "app.h"
#include "ui_priv.h"

#ifndef ACTIVITY_SIM
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
static const char *TAG = "activity";
#define ACT_ALLOC(n) heap_caps_calloc(1, (n), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#else
#define ACT_ALLOC(n) calloc(1, (n))
#endif

#define ACT_PAGE 99          // «страница» камер списка для camera_page_visible
#define ACT_MAX 24
#define ACT_CAMS 4
#define STRIP_H 40
// Цвета уровней фиксированы для всех тем: по ним уровень узнают издали.
#define C_INFO 0x3D7FD9
#define C_WARN 0xE39A12
#define C_RED 0xE5484D
#define C_TIMER 0x38C6B4

typedef struct {
    char id[40];
    bool timer, done, paused;
    int sev;                 // 1 info, 2 warning, 3 alarm
    char title[84], text[244], source[64], camera[44], snapshot[96], stream[128];
    double t, snoozed, end, left_paused;
    int duration, nacts;
    char acts[3][36];
} act_item_t;

typedef struct {
    act_item_t items[ACT_MAX];
    int n, max, count;
    long rev;
    double now;
} act_view_t;

static act_view_t *s_v, *s_tmp;
static double s_skew;
static bool s_loaded;
static char s_exp[40];
static uint32_t s_seen[48];
static int s_nseen;

static lv_obj_t *s_scr, *s_content, *s_tab, *s_badge, *s_chip, *s_chip_lbl;
static lv_obj_t *s_page, *s_list, *s_strip_box, *s_strip, *s_strip_lbl, *s_strip_ic, *s_strip_n;
static lv_obj_t *s_setup;
static bool s_shown;

typedef struct { char name[44]; lv_obj_t *holder; camera_t *cam; } act_cam_t;
static act_cam_t s_cams[ACT_CAMS];

// Кнопки строк: что сделать и с чем. Пересоздаются с каждой отрисовкой.
typedef struct { char op; int item; int arg; } act_btn_t;
static act_btn_t s_btns[40];
static int s_nbtns;

static void post(const char *path, const char *body);
static void rebuild(void);

// ------------------------------------------------------------ время и формат
static double now_s(void) { return (double)time(NULL) + s_skew; }

static double left_of(const act_item_t *i)
{
    if (i->done) return 0;
    if (i->paused) return i->left_paused > 0 ? i->left_paused : 0;
    double l = i->end - now_s();
    return l > 0 ? l : 0;
}

static void fmt_left(char *b, size_t n, double sec)
{
    int s = (int)ceil(sec > 0 ? sec : 0);
    if (s >= 3600) snprintf(b, n, "%d:%02d:%02d", s / 3600, s % 3600 / 60, s % 60);
    else snprintf(b, n, "%d:%02d", s / 60, s % 60);
}

static void fmt_dur(char *b, size_t n, int s)
{
    int h = s / 3600, m = s % 3600 / 60, c = s % 60;
    if (h) snprintf(b, n, m ? "%d ч %d мин" : "%d ч", h, m);
    else if (m) snprintf(b, n, c ? "%d мин %d с" : "%d мин", m, c);
    else snprintf(b, n, "%d с", c);
}

static void fmt_clock(char *b, size_t n, double t, bool sec)
{
    time_t v = (time_t)(t - s_skew);
    struct tm tmv;
    localtime_r(&v, &tmv);
    if (sec) snprintf(b, n, "%02d:%02d:%02d", tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    else snprintf(b, n, "%d:%02d", tmv.tm_hour, tmv.tm_min);
}

static bool snoozed(const act_item_t *i) { return i->snoozed > 0 && i->snoozed > now_s(); }
static bool is_alarm(const act_item_t *i) { return i->timer ? i->done : i->sev == 3; }
static bool is_attn(const act_item_t *i) { return !snoozed(i) && (is_alarm(i) || (!i->timer && i->sev == 2)); }

// Ближайший идущий таймер: его показывают чип и плитка часов.
static const act_item_t *nearest(int *running)
{
    const act_item_t *best = NULL;
    int n = 0;
    for (int k = 0; s_v && k < s_v->n; k++) {
        const act_item_t *i = &s_v->items[k];
        if (!i->timer || i->done) continue;
        n++;
        if (!best || left_of(i) < left_of(best)) best = i;
    }
    if (running) *running = n;
    return best;
}

bool activity_timer(float *frac, char *text, size_t n)
{
    const act_item_t *t = nearest(NULL);
    if (!t) return false;
    double l = left_of(t);
    if (frac) *frac = t->duration > 0 ? (float)(l / t->duration) : 0;
    if (text) {
        char b[16];
        fmt_left(b, sizeof(b), l);
        snprintf(text, n, t->title[0] ? "%s · %s" : "%s", b, t->title);
    }
    return true;
}

// ------------------------------------------------------------ кромка
// Скруглённый прямоугольник от середины верха по часовой; рисуется доля f.
void activity_rim(int x, int y, int w, int h, int r, float sw, float f, uint32_t c, uint32_t track)
{
    d_border(x, y, w, h, r, (int)sw, track, LV_OPA_40);
    if (f <= 0.001f) return;
    if (f > 1) f = 1;
    float i = sw / 2, rr = r - i;
    if (rr < 1) rr = 1;
    float x0 = x + i, y0 = y + i, x1 = x + w - i, y1 = y + h - i;
    float lw = (x1 - x0) - 2 * rr, lh = (y1 - y0) - 2 * rr, q = (float)M_PI * rr / 2;
    float rem = f * (2 * lw + 2 * lh + 4 * q);
    float cx = (x0 + x1) / 2;
    // Отрезки по порядку: правая половина верха, угол, правый край, ...
    struct { char k; float ax, ay, bx, by, a; } seg[] = {
        {'l', cx, y0, x1 - rr, y0, 0}, {'a', x1 - rr, y0 + rr, 0, 0, 270},
        {'l', x1, y0 + rr, x1, y1 - rr, 0}, {'a', x1 - rr, y1 - rr, 0, 0, 0},
        {'l', x1 - rr, y1, x0 + rr, y1, 0}, {'a', x0 + rr, y1 - rr, 0, 0, 90},
        {'l', x0, y1 - rr, x0, y0 + rr, 0}, {'a', x0 + rr, y0 + rr, 0, 0, 180},
        {'l', x0 + rr, y0, cx, y0, 0},
    };
    for (size_t k = 0; k < sizeof(seg) / sizeof(seg[0]) && rem > 0.5f; k++) {
        if (seg[k].k == 'l') {
            float len = fabsf(seg[k].bx - seg[k].ax) + fabsf(seg[k].by - seg[k].ay);
            float p = len > 0 ? fminf(1, rem / len) : 1;
            d_line(seg[k].ax, seg[k].ay, seg[k].ax + (seg[k].bx - seg[k].ax) * p,
                   seg[k].ay + (seg[k].by - seg[k].ay) * p, sw, c, LV_OPA_COVER);
            rem -= len;
        } else {
            float p = fminf(1, rem / q);
            d_arc(seg[k].ax, seg[k].ay, rr - sw / 2, sw, seg[k].a, seg[k].a + 90 * p, c, LV_OPA_COVER);
            rem -= q;
        }
    }
}

// ------------------------------------------------------------ разбор
static void copy_str(char *dst, size_t n, const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItem(o, key);
    snprintf(dst, n, "%s", cJSON_IsString(v) ? v->valuestring : "");
}

static double num(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItem(o, key);
    return cJSON_IsNumber(v) ? v->valuedouble : 0;
}

static uint32_t key_hash(const act_item_t *i)
{
    char b[64];
    snprintf(b, sizeof(b), "%s:%s", i->id, i->timer ? (i->done ? "done" : "run") : "");
    uint32_t h = 2166136261u;
    for (const char *p = b; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
    if (!i->timer) h ^= (uint32_t)(int64_t)i->t;
    return h;
}

static bool parse(const char *json, act_view_t *v)
{
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    memset(v, 0, sizeof(*v));
    v->rev = (long)num(root, "rev");
    v->now = num(root, "now");
    v->count = (int)num(root, "count");
    const cJSON *mx = cJSON_GetObjectItem(root, "max");
    const char *m = cJSON_IsString(mx) ? mx->valuestring : "none";
    v->max = !strcmp(m, "alarm") ? 3 : !strcmp(m, "warning") ? 2 : !strcmp(m, "info") ? 1 : 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItem(root, "items")) {
        if (v->n >= ACT_MAX) break;
        act_item_t *i = &v->items[v->n++];
        copy_str(i->id, sizeof(i->id), it, "id");
        const cJSON *kind = cJSON_GetObjectItem(it, "kind");
        i->timer = cJSON_IsString(kind) && !strcmp(kind->valuestring, "timer");
        i->t = num(it, "t");
        if (i->timer) {
            copy_str(i->title, sizeof(i->title), it, "name");
            i->duration = (int)num(it, "duration");
            i->end = num(it, "end");
            i->done = cJSON_IsTrue(cJSON_GetObjectItem(it, "done"));
            const cJSON *pl = cJSON_GetObjectItem(it, "paused_left");
            i->paused = cJSON_IsNumber(pl);
            i->left_paused = i->paused ? pl->valuedouble : 0;
            i->sev = 3;
            continue;
        }
        const cJSON *sv = cJSON_GetObjectItem(it, "severity");
        const char *s = cJSON_IsString(sv) ? sv->valuestring : "info";
        i->sev = !strcmp(s, "alarm") ? 3 : !strcmp(s, "warning") ? 2 : 1;
        copy_str(i->title, sizeof(i->title), it, "title");
        copy_str(i->text, sizeof(i->text), it, "text");
        copy_str(i->source, sizeof(i->source), it, "source");
        copy_str(i->camera, sizeof(i->camera), it, "camera");
        copy_str(i->snapshot, sizeof(i->snapshot), it, "snapshot");
        copy_str(i->stream, sizeof(i->stream), it, "stream");
        i->snoozed = num(it, "snoozed_until");
        const cJSON *a;
        cJSON_ArrayForEach(a, cJSON_GetObjectItem(it, "actions")) {
            if (i->nacts >= 3) break;
            copy_str(i->acts[i->nacts++], sizeof(i->acts[0]), a, "label");
        }
    }
    cJSON_Delete(root);
    return true;
}

static bool seen(uint32_t h)
{
    for (int k = 0; k < s_nseen; k++) if (s_seen[k] == h) return true;
    if (s_nseen < (int)(sizeof(s_seen) / sizeof(s_seen[0]))) s_seen[s_nseen++] = h;
    else { memmove(s_seen, s_seen + 1, sizeof(s_seen) - sizeof(s_seen[0])); s_seen[s_nseen - 1] = h; }
    return false;
}

// Под ui_lock: новый список на экран.
static void apply_view(void)
{
    act_view_t *t = s_v;
    s_v = s_tmp;
    s_tmp = t;
    if (s_v->now > 0) s_skew = s_v->now - (double)time(NULL);
    const char *alarm = NULL;
    for (int k = 0; k < s_v->n; k++) {
        act_item_t *i = &s_v->items[k];
        // Тревога раскрывается сама один раз: уже виденную (в том числе до
        // перезагрузки экрана) не навязываем, иначе её не закрыть.
        if (!seen(key_hash(i)) && s_loaded && is_attn(i) && is_alarm(i)) alarm = i->id;
    }
    s_loaded = true;
    if (alarm) {
        snprintf(s_exp, sizeof(s_exp), "%s", alarm);
        tiles_wake();
        activity_show(alarm);
    } else {
        rebuild();
    }
}

bool activity_load_json(const char *json)
{
    if (!s_v || !json || !parse(json, s_tmp)) return false;
    apply_view();
    return true;
}

// ------------------------------------------------------------ рисование
static void stopwatch(int cx, int cy, int r, uint32_t c)
{
    d_arc(cx, cy + 1, r - 2, 2, 0, 360, c, LV_OPA_COVER);
    d_line(cx, cy + 1, cx, cy - r / 2 + 1, 2, c, LV_OPA_COVER);
    d_line(cx - 3, cy - r - 2, cx + 3, cy - r - 2, 2, c, LV_OPA_COVER);
}

static void icon_draw_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_target(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    gfx_begin(lv_event_get_layer(e));
    stopwatch((a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2, 9, 0xFFFFFF);
}

static const act_item_t *item_of(lv_obj_t *o)
{
    int k = (int)(intptr_t)lv_obj_get_user_data(o);
    return s_v && k >= 0 && k < s_v->n ? &s_v->items[k] : NULL;
}

static void rim_draw_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_target(e);
    const act_item_t *i = o == s_chip ? nearest(NULL) : item_of(o);
    if (!i || !i->timer) return;
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    gfx_begin(lv_event_get_layer(e));
    int w = lv_area_get_width(&a), h = lv_area_get_height(&a);
    float f = i->duration > 0 ? (float)(left_of(i) / i->duration) : 0;
    activity_rim(a.x1, a.y1, w, h, o == s_chip ? h / 2 : 16, 3, f,
                 i->done ? C_RED : C_TIMER, i->done ? C_RED : TH(TEXT_DIM));
}

// ------------------------------------------------------------ вкладка и строка
static void badge_style(void)
{
    static const uint32_t BG[] = {0x4A4F5C, C_INFO, C_WARN, C_RED};
    static const uint32_t FG[] = {0xC9CDD6, 0xFFFFFF, 0x2B1E04, 0xFFFFFF};
    int m = s_v ? s_v->max : 0;
    lv_obj_set_style_bg_color(s_badge, lv_color_hex(BG[m]), 0);
    lv_obj_set_style_text_color(s_badge, lv_color_hex(FG[m]), 0);
    char b[8];
    snprintf(b, sizeof(b), "%d", s_v ? s_v->count : 0);
    lv_label_set_text(s_badge, b);
}

static void chip_update(void)
{
    int n = 0;
    const act_item_t *t = nearest(&n);
    if (!t) { lv_obj_add_flag(s_chip, LV_OBJ_FLAG_HIDDEN); return; }
    char b[40], l[16];
    fmt_left(l, sizeof(l), left_of(t));
    if (n > 1) snprintf(b, sizeof(b), "%s +%d", l, n - 1);
    else snprintf(b, sizeof(b), "%s", l);
    lv_label_set_text(s_chip_lbl, b);
    lv_obj_remove_flag(s_chip, LV_OBJ_FLAG_HIDDEN);
    lv_obj_invalidate(s_chip);
}

static void content_shift(bool on)
{
    // Строка - продолжение шапки: панель под ней ужимается, а не прячется.
    // Масштаб целого контейнера на железе не замерен; при тормозах вместо
    // него можно просто сдвигать (ACT_STRIP_SCALE 0).
#ifndef ACT_STRIP_SCALE
#define ACT_STRIP_SCALE 1
#endif
    if (ACT_STRIP_SCALE) {
        lv_obj_set_style_transform_pivot_x(s_content, 240, 0);
        lv_obj_set_style_transform_pivot_y(s_content, 0, 0);
        lv_obj_set_style_transform_scale(s_content, on ? 256 * (424 - STRIP_H) / 424 : 256, 0);
    }
    lv_obj_set_style_translate_y(s_content, on ? STRIP_H : 0, 0);
}

static void strip_update(void)
{
    const act_item_t *top = NULL, *al = NULL;
    int n = 0;
    for (int k = 0; s_v && k < s_v->n; k++) {
        const act_item_t *i = &s_v->items[k];
        if (!is_attn(i)) continue;
        n++;
        double ti = i->timer ? i->end : i->t;
        if (!top || ti > (top->timer ? top->end : top->t)) top = i;
        if (is_alarm(i) && (!al || ti > (al->timer ? al->end : al->t))) al = i;
    }
    if (al) top = al;
    bool show = top && !s_shown;
    if (!show) {
        lv_obj_add_flag(s_strip_box, LV_OBJ_FLAG_HIDDEN);
        content_shift(false);
        return;
    }
    lv_obj_set_style_bg_color(s_strip, lv_color_hex(al ? C_RED : 0xF2B33D), 0);
    uint32_t ink = al ? 0xFFFFFF : 0x2B1E04;
    lv_obj_set_style_text_color(s_strip_lbl, lv_color_hex(ink), 0);
    lv_obj_set_style_text_color(s_strip_ic, lv_color_hex(ink), 0);
    lv_obj_set_style_text_color(s_strip_n, lv_color_hex(ink), 0);
    lv_label_set_text(s_strip_ic, al ? "!!" : "!");
    char b[400];
    if (top->timer) snprintf(b, sizeof(b), "Время вышло: %s", top->title[0] ? top->title : "таймер");
    else if (top->text[0]) snprintf(b, sizeof(b), "%s — %s", top->title, top->text);
    else snprintf(b, sizeof(b), "%s", top->title);
    lv_label_set_text(s_strip_lbl, b);
    if (n > 1) {
        char c[24];
        snprintf(c, sizeof(c), "+%d  " LV_SYMBOL_RIGHT, n - 1);
        lv_label_set_text(s_strip_n, c);
    } else {
        lv_label_set_text(s_strip_n, LV_SYMBOL_RIGHT);
    }
    lv_obj_set_user_data(s_strip, (void *)(intptr_t)(top - s_v->items));
    lv_obj_remove_flag(s_strip_box, LV_OBJ_FLAG_HIDDEN);
    content_shift(true);
}

// ------------------------------------------------------------ список
static void btn_cb(lv_event_t *e)
{
    act_btn_t *b = lv_event_get_user_data(e);
    if (!s_v || b->item < 0 || b->item >= s_v->n) return;
    const act_item_t *i = &s_v->items[b->item];
    char path[96], body[96];
    bool timer = b->op == 'p' || b->op == 'r' || b->op == '+' || b->op == 'x';
    snprintf(path, sizeof(path), "api/%s/%s", timer ? "timer" : "activity", i->id);
    switch (b->op) {
    case 'd': snprintf(body, sizeof(body), "{\"op\":\"dismiss\"}"); break;
    case 's': snprintf(body, sizeof(body), "{\"op\":\"snooze\",\"min\":%d}", b->arg); break;
    case 'a': snprintf(body, sizeof(body), "{\"op\":\"action\",\"n\":%d}", b->arg); break;
    case 'p': snprintf(body, sizeof(body), "{\"op\":\"pause\"}"); break;
    case 'r': snprintf(body, sizeof(body), "{\"op\":\"resume\"}"); break;
    case '+': snprintf(body, sizeof(body), "{\"op\":\"add\",\"sec\":%d}", b->arg); break;
    case 'x': snprintf(body, sizeof(body), "{\"op\":\"stop\"}"); break;
    default: return;
    }
    post(path, body);
}

static void add_btn(lv_obj_t *parent, const char *text, char op, int item, int arg, bool primary)
{
    if (s_nbtns >= (int)(sizeof(s_btns) / sizeof(s_btns[0]))) return;
    act_btn_t *b = &s_btns[s_nbtns++];
    b->op = op;
    b->item = item;
    b->arg = arg;
    lv_obj_t *o = lv_button_create(parent);
    lv_obj_set_height(o, 44);
    lv_obj_set_style_pad_hor(o, 16, 0);
    lv_obj_set_style_radius(o, 22, 0);
    lv_obj_set_style_shadow_width(o, 0, 0);
    if (primary) lv_obj_set_style_bg_color(o, lv_color_hex(0x1E9E8E), 0);
    else if (op == 'a') {
        lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(o, 2, 0);
        lv_obj_set_style_border_color(o, lv_color_hex(0x7DB6FF), 0);
    } else th_bind(o, LV_STYLE_BG_COLOR, 0, TH_BUTTON);
    lv_obj_t *l = op == 'a' ? ui_label(o, f18, 0x7DB6FF, text)
                            : th_label(o, f18, primary ? TH_TEXT_ON_ACC : TH_TEXT, text);
    if (primary) lv_obj_set_style_text_color(l, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(l);
    lv_obj_add_event_cb(o, btn_cb, LV_EVENT_CLICKED, b);
}

static void row_cb(lv_event_t *e)
{
    const act_item_t *i = item_of(lv_event_get_current_target(e));
    if (!i) return;
    if (!strcmp(s_exp, i->id)) s_exp[0] = 0;
    else snprintf(s_exp, sizeof(s_exp), "%s", i->id);
    rebuild();
}

static void cam_click_cb(lv_event_t *e)
{
    act_cam_t *c = lv_event_get_user_data(e);
    if (c->cam) camera_open(c->cam);
}

// Камера строки - постоянный объект: при перестройке списка он переезжает
// в новую строку, а не создаётся заново (кадры и задача камеры - общие).
static lv_obj_t *cam_holder(const act_item_t *i)
{
    act_cam_t *free_slot = NULL;
    for (int k = 0; k < ACT_CAMS; k++) {
        if (s_cams[k].holder && !strcmp(s_cams[k].name, i->camera)) return s_cams[k].holder;
        if (!s_cams[k].holder && !free_slot) free_slot = &s_cams[k];
    }
    if (!free_slot || !i->snapshot[0]) return NULL;
    lv_obj_t *h = lv_obj_create(s_page);
    lv_obj_set_size(h, 436, 220);
    lv_obj_set_style_pad_all(h, 0, 0);
    lv_obj_set_style_border_width(h, 0, 0);
    lv_obj_set_style_radius(h, 12, 0);
    th_bind(h, LV_STYLE_BG_COLOR, 0, TH_TILE_BG);
    lv_obj_remove_flag(h, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_clip_corner(h, true, 0);
    free_slot->cam = camera_tile_create(h, i->source[0] ? i->source : i->camera, i->snapshot,
                                        i->stream, ACT_PAGE, 436, 220, 1.0f);
    if (!free_slot->cam) { lv_obj_delete(h); return NULL; }
    snprintf(free_slot->name, sizeof(free_slot->name), "%s", i->camera);
    free_slot->holder = h;
    lv_obj_add_event_cb(h, cam_click_cb, LV_EVENT_CLICKED, free_slot);
    return h;
}

static lv_obj_t *plain(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    return o;
}

static void build_row(int k)
{
    const act_item_t *i = &s_v->items[k];
    bool exp = !strcmp(s_exp, i->id), sz = snoozed(i);
    lv_obj_t *row = lv_obj_create(s_list);
    lv_obj_set_width(row, LV_PCT(100));
    lv_obj_set_height(row, LV_SIZE_CONTENT);
    th_bind(row, LV_STYLE_BG_COLOR, 0, TH_PANEL_SURFACE);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_radius(row, 16, 0);
    lv_obj_set_style_pad_all(row, 12, 0);
    lv_obj_set_style_pad_row(row, 6, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_user_data(row, (void *)(intptr_t)k);
    lv_obj_add_event_cb(row, row_cb, LV_EVENT_CLICKED, NULL);
    if (sz) lv_obj_set_style_opa(row, LV_OPA_60, 0);
    if (i->timer) lv_obj_add_event_cb(row, rim_draw_cb, LV_EVENT_DRAW_POST, NULL);

    lv_obj_t *top = plain(row);
    lv_obj_set_size(top, LV_PCT(100), 36);
    lv_obj_t *ic = lv_obj_create(top);
    lv_obj_set_size(ic, 36, 36);
    lv_obj_set_style_radius(ic, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(ic, 0, 0);
    lv_obj_set_style_pad_all(ic, 0, 0);
    lv_obj_remove_flag(ic, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(ic, LV_OBJ_FLAG_SCROLLABLE);
    uint32_t col = i->timer ? (i->done ? C_RED : C_TIMER) : i->sev == 3 ? C_RED : i->sev == 2 ? C_WARN : C_INFO;
    lv_obj_set_style_bg_color(ic, lv_color_hex(col), 0);
    if (i->timer) {
        lv_obj_add_event_cb(ic, icon_draw_cb, LV_EVENT_DRAW_POST, NULL);
    } else {
        lv_obj_t *g = ui_label(ic, i->sev == 3 ? &lv_font_montserrat_20 : f22, 0xFFFFFF,
                               i->sev == 3 ? LV_SYMBOL_BELL : i->sev == 2 ? "!" : "i");
        lv_obj_center(g);
    }
    char b[64];
    if (i->timer) {
        fmt_left(b, sizeof(b), left_of(i));
        lv_obj_t *rem = ui_label(top, f28b, i->done ? C_RED : C_TIMER, b);
        lv_obj_align(rem, LV_ALIGN_RIGHT_MID, 0, 0);
        lv_obj_set_user_data(rem, (void *)(intptr_t)(k + 1));
    } else {
        if (sz) {
            char h[12];
            fmt_clock(h, sizeof(h), i->snoozed, false);
            snprintf(b, sizeof(b), "отложено до %s", h);
        } else {
            fmt_clock(b, sizeof(b), i->t, true);
        }
        lv_obj_t *tm = th_label(top, f14, TH_TEXT_DIM, b);
        lv_obj_align(tm, LV_ALIGN_RIGHT_MID, 0, 0);
    }
    char title[120];
    snprintf(title, sizeof(title), i->timer && i->done ? "%s — время вышло" : "%s",
             i->title[0] ? i->title : (i->timer ? "Таймер" : ""));
    lv_obj_t *tt = th_label(top, f22, TH_TEXT, title);
    lv_obj_set_width(tt, i->timer ? 270 : 250);
    // LONG_DOT режет только по заданной высоте - иначе заголовок переносится.
    lv_obj_set_height(tt, lv_font_get_line_height(f22));
    lv_label_set_long_mode(tt, LV_LABEL_LONG_DOT);
    lv_obj_align(tt, LV_ALIGN_LEFT_MID, 48, 0);

    char tx[260];
    if (i->timer) {
        char d[24], h[12];
        fmt_dur(d, sizeof(d), i->duration);
        fmt_clock(h, sizeof(h), i->end, false);
        if (i->done) snprintf(tx, sizeof(tx), "%s · закончился в %s", d, h);
        else if (i->paused) snprintf(tx, sizeof(tx), "пауза · из %s", d);
        else snprintf(tx, sizeof(tx), "из %s · до %s", d, h);
    } else {
        snprintf(tx, sizeof(tx), "%s", i->text);
    }
    if (tx[0]) {
        lv_obj_t *l = th_label(row, f18, TH_TEXT_DIM, tx);
        lv_obj_set_width(l, LV_PCT(100));
        lv_obj_set_style_pad_left(l, 48, 0);
        lv_label_set_long_mode(l, exp ? LV_LABEL_LONG_WRAP : LV_LABEL_LONG_DOT);
        if (!exp) lv_obj_set_height(l, f18->line_height);
    }
    if (!exp) return;
    if (i->camera[0]) {
        lv_obj_t *h = cam_holder(i);
        if (h) {
            lv_obj_set_parent(h, row);
            lv_obj_remove_flag(h, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (i->source[0]) {
        lv_obj_t *l = th_label(row, f14, TH_TEXT_DIM, i->source);
        lv_obj_set_style_pad_left(l, 48, 0);
    }
    lv_obj_t *acts = plain(row);
    lv_obj_set_size(acts, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(acts, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_gap(acts, 8, 0);
    lv_obj_set_style_pad_top(acts, 4, 0);
    if (i->timer) {
        if (!i->done) add_btn(acts, i->paused ? "Продолжить" : "Пауза", i->paused ? 'r' : 'p', k, 0, false);
        add_btn(acts, "+1 мин", '+', k, 60, false);
        if (i->done) add_btn(acts, "+5 мин", '+', k, 300, false);
        add_btn(acts, "Стоп", 'x', k, 0, true);
        return;
    }
    for (int n = 0; n < i->nacts; n++) add_btn(acts, i->acts[n], 'a', k, n, false);
    if (sz) add_btn(acts, "Вернуть", 's', k, 0, false);
    else if (i->sev > 1) {
        add_btn(acts, "Отложить 5 мин", 's', k, 5, false);
        add_btn(acts, "30 мин", 's', k, 30, false);
    }
    add_btn(acts, "Закрыть", 'd', k, 0, true);
}

static void rebuild(void)
{
    if (!s_list || !s_v) return;
    badge_style();
    chip_update();
    strip_update();
    // Камеры уезжают на страницу до удаления строк: их объекты живут дольше.
    for (int k = 0; k < ACT_CAMS; k++) {
        if (!s_cams[k].holder) continue;
        lv_obj_set_parent(s_cams[k].holder, s_page);
        lv_obj_add_flag(s_cams[k].holder, LV_OBJ_FLAG_HIDDEN);
    }
    int32_t scroll = lv_obj_get_scroll_y(s_list);
    lv_obj_clean(s_list);
    s_nbtns = 0;
    if (!s_v->n) {
        lv_obj_t *l = th_label(s_list, f18, TH_TEXT_DIM, "Нет активностей");
        lv_obj_set_width(l, LV_PCT(100));
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_pad_top(l, 150, 0);
    }
    for (int k = 0; k < s_v->n; k++) build_row(k);
    // Место под плавающую кнопку «+ Таймер», чтобы она не закрывала кнопки строк.
    lv_obj_t *pad = plain(s_list);
    lv_obj_set_size(pad, 10, 56);
    lv_obj_update_layout(s_list);
    lv_obj_scroll_to_y(s_list, scroll, LV_ANIM_OFF);
}

static void scroll_to_item(const char *id)
{
    lv_obj_update_layout(s_list);
    for (int k = 0; k < (int)lv_obj_get_child_count(s_list); k++) {
        lv_obj_t *row = lv_obj_get_child(s_list, k);
        const act_item_t *i = item_of(row);
        if (row && i && lv_obj_has_flag(row, LV_OBJ_FLAG_CLICKABLE) && !strcmp(i->id, id)) {
            lv_obj_scroll_to_view(row, LV_ANIM_ON);
            return;
        }
    }
}

// ------------------------------------------------------------ показ
void activity_show(const char *id)
{
    if (!s_page) return;
    s_shown = true;
    if (id && id[0]) snprintf(s_exp, sizeof(s_exp), "%s", id);
    lv_obj_remove_flag(s_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_bg_opa(s_tab, LV_OPA_COVER, 0);
    tiles_tabs_select(-1);
    rebuild();
    camera_page_visible(ACT_PAGE);
    if (id && id[0]) scroll_to_item(id);
    else lv_obj_scroll_to_y(s_list, LV_COORD_MAX, LV_ANIM_OFF);   // свежее и таймеры - внизу
}

void activity_hide(void)
{
    if (!s_page || !s_shown) return;
    s_shown = false;
    lv_obj_add_flag(s_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_bg_opa(s_tab, LV_OPA_TRANSP, 0);
    strip_update();
}

static void act_tab_cb(lv_event_t *e) { (void)e; activity_show(NULL); }

static void strip_cb(lv_event_t *e)
{
    (void)e;
    const act_item_t *i = item_of(s_strip);
    activity_show(i ? i->id : NULL);
}

// ------------------------------------------------------------ установка таймера
static lv_obj_t *s_roll[3], *s_start_lbl, *s_tnames;
static char s_name[24];
static const int PRESETS[] = {60, 180, 300, 600, 900, 1200, 1800, 3600};
static const char *const NAMES[] = {"Чай", "Яйца", "Паста", "Духовка", "Стирка"};

static int setup_sec(void)
{
    return lv_roller_get_selected(s_roll[0]) * 3600 + lv_roller_get_selected(s_roll[1]) * 60 +
           lv_roller_get_selected(s_roll[2]);
}

static void setup_upd(void)
{
    char b[32], l[16];
    fmt_left(l, sizeof(l), setup_sec());
    snprintf(b, sizeof(b), "Старт · %s", l);
    lv_label_set_text(s_start_lbl, b);
}

static void setup_close(void)
{
    if (s_setup) lv_obj_delete(s_setup);
    s_setup = NULL;
}

static void setup_close_cb(lv_event_t *e) { (void)e; setup_close(); }
static void roll_cb(lv_event_t *e) { (void)e; setup_upd(); }

static void preset_cb(lv_event_t *e)
{
    int s = (int)(intptr_t)lv_event_get_user_data(e);
    lv_roller_set_selected(s_roll[0], s / 3600, LV_ANIM_ON);
    lv_roller_set_selected(s_roll[1], s % 3600 / 60, LV_ANIM_ON);
    lv_roller_set_selected(s_roll[2], s % 60, LV_ANIM_ON);
    setup_upd();
}

static void name_cb(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_current_target(e);
    const char *n = NAMES[(int)(intptr_t)lv_event_get_user_data(e)];
    bool on = strcmp(s_name, n) != 0;
    snprintf(s_name, sizeof(s_name), "%s", on ? n : "");
    for (int k = 0; k < (int)lv_obj_get_child_count(s_tnames); k++) {
        lv_obj_t *c = lv_obj_get_child(s_tnames, k);
        bool sel = c == b && on;
        if (sel) lv_obj_set_style_bg_color(c, lv_color_hex(0x1E9E8E), 0);
        else th_bind(c, LV_STYLE_BG_COLOR, 0, TH_BUTTON);
    }
}

static void start_cb(lv_event_t *e)
{
    (void)e;
    int s = setup_sec();
    if (s <= 0) return;
    char body[96];
    snprintf(body, sizeof(body), "{\"name\":\"%s\",\"duration\":%d}", s_name, s);
    setup_close();
    post("api/timer", body);
}

static lv_obj_t *chip_btn(lv_obj_t *parent, const char *text, int w, int h)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_radius(b, h / 2 < 14 ? h / 2 : 14, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    th_bind(b, LV_STYLE_BG_COLOR, 0, TH_BUTTON);
    lv_obj_t *l = th_label(b, f18, TH_TEXT, text);
    lv_obj_center(l);
    return b;
}

void activity_setup_open(void)
{
    setup_close();
    s_name[0] = 0;
    s_setup = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_setup, 480, 480);
    lv_obj_set_pos(s_setup, 0, 0);
    th_bind(s_setup, LV_STYLE_BG_COLOR, 0, TH_PANEL_BG);
    lv_obj_set_style_bg_opa(s_setup, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_setup, 0, 0);
    lv_obj_set_style_radius(s_setup, 0, 0);
    lv_obj_set_style_pad_all(s_setup, 0, 0);
    lv_obj_remove_flag(s_setup, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *back = lv_button_create(s_setup);
    lv_obj_set_size(back, 44, 44);
    lv_obj_set_pos(back, 10, 8);
    lv_obj_set_style_radius(back, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_shadow_width(back, 0, 0);
    th_bind(back, LV_STYLE_BG_COLOR, 0, TH_PANEL_SURFACE);
    lv_obj_t *bl = th_label(back, &lv_font_montserrat_20, TH_TEXT, LV_SYMBOL_LEFT);
    lv_obj_center(bl);
    lv_obj_add_event_cb(back, setup_close_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *tt = th_label(s_setup, f22, TH_TEXT, "Новый таймер");
    lv_obj_set_pos(tt, 66, 19);

    // Барабаны слева, заготовки - в свободном месте справа, до края экрана.
    static const char *const UNITS[] = {"ч", "мин", "с"};
    static char opts_h[80], opts_ms[200];
    if (!opts_h[0]) {
        for (int k = 0; k < 24; k++) snprintf(opts_h + strlen(opts_h), sizeof(opts_h) - strlen(opts_h), k ? "\n%d" : "%d", k);
        for (int k = 0; k < 60; k++) snprintf(opts_ms + strlen(opts_ms), sizeof(opts_ms) - strlen(opts_ms), k ? "\n%02d" : "%02d", k);
    }
    for (int k = 0; k < 3; k++) {
        lv_obj_t *r = lv_roller_create(s_setup);
        lv_roller_set_options(r, k ? opts_ms : opts_h, k ? LV_ROLLER_MODE_INFINITE : LV_ROLLER_MODE_NORMAL);
        lv_roller_set_visible_row_count(r, 5);
        lv_obj_set_width(r, 82);
        lv_obj_set_pos(r, 12 + k * 90, 74);
        lv_obj_set_style_text_font(r, f28b, 0);
        lv_obj_set_style_text_font(r, f28b, LV_PART_SELECTED);
        th_bind(r, LV_STYLE_BG_COLOR, 0, TH_PANEL_BG);
        th_bind(r, LV_STYLE_TEXT_COLOR, 0, TH_TEXT_DIM);
        th_bind(r, LV_STYLE_BG_COLOR, LV_PART_SELECTED, TH_PANEL_SURFACE_ON);
        th_bind(r, LV_STYLE_TEXT_COLOR, LV_PART_SELECTED, TH_TEXT);
        lv_obj_set_style_border_width(r, 0, 0);
        lv_obj_set_style_radius(r, 12, LV_PART_SELECTED);
        lv_roller_set_selected(r, k == 1 ? 5 : 0, LV_ANIM_OFF);
        lv_obj_add_event_cb(r, roll_cb, LV_EVENT_VALUE_CHANGED, NULL);
        s_roll[k] = r;
        lv_obj_t *u = th_label(s_setup, f14, TH_TEXT_DIM, UNITS[k]);
        lv_obj_set_width(u, 82);
        lv_obj_set_style_text_align(u, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(u, 12 + k * 90, 52);
    }
    for (int k = 0; k < 8; k++) {
        int s = PRESETS[k];
        char b[24];
        if (s < 3600) snprintf(b, sizeof(b), "%d мин", s / 60);
        else snprintf(b, sizeof(b), "1 ч");
        lv_obj_t *p = chip_btn(s_setup, b, 82, 46);
        lv_obj_set_pos(p, 286 + (k % 2) * 92, 74 + (k / 2) * 54);
        lv_obj_add_event_cb(p, preset_cb, LV_EVENT_CLICKED, (void *)(intptr_t)s);
    }
    lv_obj_t *st = lv_button_create(s_setup);
    lv_obj_set_size(st, 174, 56);
    lv_obj_set_pos(st, 286, 296);
    lv_obj_set_style_radius(st, 16, 0);
    lv_obj_set_style_shadow_width(st, 0, 0);
    lv_obj_set_style_bg_color(st, lv_color_hex(0x1E9E8E), 0);
    s_start_lbl = ui_label(st, f22, 0xFFFFFF, "");
    lv_obj_center(s_start_lbl);
    lv_obj_add_event_cb(st, start_cb, LV_EVENT_CLICKED, NULL);

    s_tnames = plain(s_setup);
    lv_obj_set_size(s_tnames, 456, 110);
    lv_obj_set_pos(s_tnames, 12, 368);
    lv_obj_set_flex_flow(s_tnames, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_gap(s_tnames, 8, 0);
    for (int k = 0; k < (int)(sizeof(NAMES) / sizeof(NAMES[0])); k++) {
        lv_obj_t *b = chip_btn(s_tnames, NAMES[k], LV_SIZE_CONTENT, 44);
        lv_obj_set_style_pad_hor(b, 18, 0);
        lv_obj_add_event_cb(b, name_cb, LV_EVENT_CLICKED, (void *)(intptr_t)k);
    }
    setup_upd();
}

// Касание часов: идёт таймер - к его строке, нет - установка.
void activity_clock_tap(void)
{
    const act_item_t *t = nearest(NULL);
    if (t) activity_show(t->id);
    else activity_setup_open();
}

static void add_cb(lv_event_t *e) { (void)e; activity_setup_open(); }

// ------------------------------------------------------------ сборка
void activity_build(lv_obj_t *scr, lv_obj_t *tabbar, lv_obj_t *content)
{
    if (!s_v) {
        s_v = ACT_ALLOC(sizeof(act_view_t));
        s_tmp = ACT_ALLOC(sizeof(act_view_t));
        if (!s_v || !s_tmp) return;
    }
    s_scr = scr;
    s_content = content;

    // Вкладка: колокольчик, бейдж, чип таймера. Первая в шапке.
    s_tab = lv_button_create(tabbar);
    lv_obj_set_height(s_tab, 36);
    lv_obj_set_width(s_tab, LV_SIZE_CONTENT);
    lv_obj_set_ext_click_area(s_tab, 12);
    lv_obj_set_style_pad_hor(s_tab, 10, 0);
    lv_obj_set_style_pad_ver(s_tab, 0, 0);
    lv_obj_set_style_pad_column(s_tab, 6, 0);
    lv_obj_set_style_radius(s_tab, 18, 0);
    lv_obj_set_style_shadow_width(s_tab, 0, 0);
    th_bind(s_tab, LV_STYLE_BG_COLOR, 0, TH_PANEL_SURFACE_ON);
    lv_obj_set_style_bg_opa(s_tab, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(s_tab, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_tab, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_event_cb(s_tab, act_tab_cb, LV_EVENT_CLICKED, NULL);
    th_label(s_tab, &lv_font_montserrat_20, TH_TEXT, LV_SYMBOL_BELL);
    s_badge = lv_label_create(s_tab);
    lv_obj_set_style_text_font(s_badge, f14, 0);
    lv_obj_set_style_bg_opa(s_badge, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_badge, 11, 0);
    lv_obj_set_style_pad_hor(s_badge, 6, 0);
    lv_obj_set_style_pad_ver(s_badge, 2, 0);
    lv_obj_set_style_min_width(s_badge, 22, 0);
    lv_obj_set_style_text_align(s_badge, LV_TEXT_ALIGN_CENTER, 0);
    s_chip = plain(s_tab);
    lv_obj_set_size(s_chip, LV_SIZE_CONTENT, 28);
    lv_obj_set_style_pad_hor(s_chip, 10, 0);
    lv_obj_set_style_radius(s_chip, 14, 0);
    lv_obj_set_style_bg_color(s_chip, lv_color_hex(C_TIMER), 0);
    lv_obj_set_style_bg_opa(s_chip, LV_OPA_10, 0);
    s_chip_lbl = ui_label(s_chip, f18, C_TIMER, "");
    lv_obj_center(s_chip_lbl);
    lv_obj_add_event_cb(s_chip, rim_draw_cb, LV_EVENT_DRAW_POST, NULL);
    lv_obj_add_flag(s_chip, LV_OBJ_FLAG_HIDDEN);

    // Строка под шапкой: в обрезающем контейнере, чтобы скруглены были
    // только нижние углы - продолжение шапки.
    s_strip_box = plain(scr);
    lv_obj_set_size(s_strip_box, 480, STRIP_H);
    lv_obj_set_pos(s_strip_box, 0, 56);
    s_strip = lv_obj_create(s_strip_box);
    lv_obj_set_size(s_strip, 480, STRIP_H + 16);
    lv_obj_set_pos(s_strip, 0, -16);
    lv_obj_set_style_radius(s_strip, 14, 0);
    lv_obj_set_style_border_width(s_strip, 0, 0);
    lv_obj_set_style_pad_all(s_strip, 0, 0);
    lv_obj_remove_flag(s_strip, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_strip, strip_cb, LV_EVENT_CLICKED, NULL);
    s_strip_ic = ui_label(s_strip, f22, 0xFFFFFF, "!");
    lv_obj_align(s_strip_ic, LV_ALIGN_LEFT_MID, 16, 8);
    s_strip_lbl = ui_label(s_strip, f18, 0xFFFFFF, "");
    lv_obj_set_width(s_strip_lbl, 360);
    lv_label_set_long_mode(s_strip_lbl, LV_LABEL_LONG_DOT);
    lv_obj_align(s_strip_lbl, LV_ALIGN_LEFT_MID, 44, 8);
    s_strip_n = ui_label(s_strip, &lv_font_montserrat_20, 0xFFFFFF, LV_SYMBOL_RIGHT);
    lv_obj_align(s_strip_n, LV_ALIGN_RIGHT_MID, -16, 8);
    lv_obj_add_flag(s_strip_box, LV_OBJ_FLAG_HIDDEN);

    // Страница списка поверх панели, на месте содержимого.
    s_page = lv_obj_create(scr);
    lv_obj_set_size(s_page, 480, 424);
    lv_obj_set_pos(s_page, 0, 56);
    th_bind(s_page, LV_STYLE_BG_COLOR, 0, TH_PANEL_BG);
    lv_obj_set_style_bg_opa(s_page, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page, 0, 0);
    lv_obj_set_style_radius(s_page, 0, 0);
    lv_obj_set_style_pad_all(s_page, 0, 0);
    lv_obj_remove_flag(s_page, LV_OBJ_FLAG_SCROLLABLE);
    s_list = lv_obj_create(s_page);
    lv_obj_set_size(s_list, 480, 424);
    lv_obj_set_style_bg_opa(s_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_list, 0, 0);
    lv_obj_set_style_pad_hor(s_list, 10, 0);
    lv_obj_set_style_pad_ver(s_list, 8, 0);
    lv_obj_set_style_pad_row(s_list, 8, 0);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_t *add = lv_button_create(s_page);
    lv_obj_set_size(add, 156, 50);
    lv_obj_align(add, LV_ALIGN_BOTTOM_RIGHT, -14, -12);
    lv_obj_set_style_radius(add, 25, 0);
    lv_obj_set_style_bg_color(add, lv_color_hex(0x1E9E8E), 0);
    lv_obj_t *al = ui_label(add, f22, 0xFFFFFF, "+ Таймер");
    lv_obj_center(al);
    lv_obj_add_event_cb(add, add_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_flag(s_page, LV_OBJ_FLAG_HIDDEN);
    rebuild();
}

// Раз в секунду из refresh (таймер LVGL): остатки, кромки, строка.
void activity_tick(void)
{
    if (!s_list || !s_v) return;
    bool due = false;
    for (int k = 0; k < s_v->n; k++) {
        act_item_t *i = &s_v->items[k];
        if (i->timer && !i->done && !i->paused && i->end <= now_s()) due = true;
        if (!i->timer && i->snoozed > 0 && i->snoozed <= now_s()) due = true;
    }
    if (due) activity_poke();
    chip_update();
    if (!s_shown) return;
    // Остатки - метки с user_data = номер строки + 1; перестраивать не нужно.
    for (int r = 0; r < (int)lv_obj_get_child_count(s_list); r++) {
        lv_obj_t *row = lv_obj_get_child(s_list, r);
        const act_item_t *i = item_of(row);
        if (!i || !i->timer || !lv_obj_get_child_count(row)) continue;
        lv_obj_t *top = lv_obj_get_child(row, 0);
        for (int c = 0; c < (int)lv_obj_get_child_count(top); c++) {
            lv_obj_t *l = lv_obj_get_child(top, c);
            if ((intptr_t)lv_obj_get_user_data(l) == (i - s_v->items) + 1) {
                char b[16];
                fmt_left(b, sizeof(b), left_of(i));
                lv_label_set_text(l, b);
            }
        }
        lv_obj_invalidate(row);
    }
}

void activity_on_rev(const char *value)
{
    long rev = atol(value ? value : "0");
    if (!s_v || rev != s_v->rev) activity_poke();
}

// ------------------------------------------------------------ сеть
#ifndef ACTIVITY_SIM
typedef struct { char path[96]; char body[112]; } act_req_t;
static QueueHandle_t s_q;

static char *http_call(const char *url, const char *body, int *status)
{
    esp_http_client_config_t cfg = {.url = url, .timeout_ms = 8000, .buffer_size = 2048,
                                    .method = body ? HTTP_METHOD_POST : HTTP_METHOD_GET};
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    char *buf = NULL;
    *status = 0;
    if (!c) return NULL;
    int blen = body ? (int)strlen(body) : 0;
    if (body) esp_http_client_set_header(c, "Content-Type", "application/json");
    if (esp_http_client_open(c, blen) == ESP_OK &&
        (!blen || esp_http_client_write(c, body, blen) == blen)) {
        esp_http_client_fetch_headers(c);
        *status = esp_http_client_get_status_code(c);
        size_t cap = 24 * 1024, len = 0;
        buf = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        while (buf) {
            if (len + 1024 + 1 > cap) {
                // Список с потолком в 60 событий укладывается с запасом.
                if (cap >= 96 * 1024) { free(buf); buf = NULL; break; }
                char *next = heap_caps_realloc(buf, cap * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (!next) { free(buf); buf = NULL; break; }
                buf = next;
                cap *= 2;
            }
            int got = esp_http_client_read(c, buf + len, 1024);
            if (got < 0) { free(buf); buf = NULL; break; }
            if (!got) break;
            len += got;
        }
        if (buf) buf[len] = 0;
    }
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    return buf;
}

static void act_task(void *arg)
{
    (void)arg;
    for (;;) {
        act_req_t r = {0};
        xQueueReceive(s_q, &r, pdMS_TO_TICKS(30000));
        net_status_t ns;
        net_get_status(&ns);
        if (!g_cfg.panel_url[0] || !ns.sta_connected) continue;
        char url[256];
        snprintf(url, sizeof(url), "%s%s", g_cfg.panel_url, r.path[0] ? r.path : "api/activity");
        int st = 0;
        char *body = http_call(url, r.path[0] ? r.body : NULL, &st);
        if (st != 200) ESP_LOGW(TAG, "%s: HTTP %d", r.path[0] ? r.path : "список", st);
        // Ответ на действие - уже список после него: перечитывать не нужно.
        if (body && st == 200 && parse(body, s_tmp) && ui_lock(1000)) {
            apply_view();
            ui_unlock();
        }
        free(body);
    }
}

void activity_start(void)
{
    if (s_q) return;
    s_q = xQueueCreate(6, sizeof(act_req_t));
    xTaskCreatePinnedToCore(act_task, "activity", 6144, NULL, 3, NULL, 0);
    activity_poke();
}

void activity_poke(void)
{
    act_req_t r = {0};
    if (s_q) xQueueSend(s_q, &r, 0);
}

static void post(const char *path, const char *body)
{
    act_req_t r = {0};
    snprintf(r.path, sizeof(r.path), "%s", path);
    snprintf(r.body, sizeof(r.body), "%s", body);
    if (s_q && xQueueSend(s_q, &r, 0) != pdTRUE) ESP_LOGW(TAG, "очередь действий полна");
}
#else
void activity_start(void) {}
void activity_poke(void) {}
static void post(const char *path, const char *body) { printf("POST %s %s\n", path, body); }
#endif
