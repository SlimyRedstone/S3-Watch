#include <string.h>

#include "screens.h"
#include "images.h"
#include "fonts.h"
#include "actions.h"
#include "vars.h"
#include "styles.h"
#include "ui.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

objects_t FileExplorer_objects;

//
// Event handlers
//

lv_obj_t *FileExplorer_tick_value_change_obj;

//
// File explorer: SD card through the LVGL stdio driver ("S:" = /sdcard, sdkconfig CONFIG_LV_FS_STDIO_*)
//

#define FE_ROOT             "S:"            // paths never end with '/', see FileExplorer_open()
#define FE_TOP              50              // status bar height (main/dark/status_bar_data.hpp: 10 % of 502)
#define FE_SCREEN_W         410
#define FE_SCREEN_H         502
#define FE_KIND_DIR         '0'             // lv_file_explorer FileExplorer_kind column: '0' folder, '1'..'4' files
#define FE_KIND_EMPTY       '9'             // placeholder row: lv_table cannot have 0 rows
#define FE_NAME_OFS         5               // cell text = symbol (3 bytes) + 2 spaces + name
#define FE_RETRY_MS         1000
#define FE_LOAD_DELAY_MS    30              // "Loading..." drawn before the decode blocks the LVGL task

static lv_obj_t   *FileExplorer_explorer;
static lv_obj_t   *FileExplorer_status;       // "No SD card"
static lv_obj_t   *FileExplorer_viewer;       // picture / file info overlay, NULL when closed
static lv_timer_t *FileExplorer_retry_timer;  // card not mounted yet
static lv_timer_t *FileExplorer_load_timer;
static char        FileExplorer_path[LV_FILE_EXPLORER_PATH_MAX_LEN];       // current folder
static char        FileExplorer_pic_path[LV_FILE_EXPLORER_PATH_MAX_LEN];   // extension lowercased
static char        FileExplorer_pic_name[64];
static lv_image_header_t FileExplorer_pic_header;

typedef struct {
    char *text;
    char FileExplorer_kind;
} FileExplorer_row_t;

static bool FileExplorer_has_ext(const char *name, const char *ext) {
    const size_t n = strlen(name);
    const size_t m = strlen(ext);
    return n > m && strcasecmp(name + n - m, ext) == 0;
}

static bool FileExplorer_is_picture(const char *name) {
    return FileExplorer_has_ext(name, ".png") || FileExplorer_has_ext(name, ".jpg") ||
           FileExplorer_has_ext(name, ".jpeg") || FileExplorer_has_ext(name, ".bmp");
}

static int FileExplorer_row_cmp(const void *a, const void *b) {
    const FileExplorer_row_t *x = a;
    const FileExplorer_row_t *y = b;
    const bool xd = (x->FileExplorer_kind == FE_KIND_DIR);
    const bool yd = (y->FileExplorer_kind == FE_KIND_DIR);
    if (xd != yd) return xd ? -1 : 1;
    return strcasecmp(x->text + FE_NAME_OFS, y->text + FE_NAME_OFS);
}

// Rows as lv_file_explorer wrote them -> no ".", no ".." at the root, no .json file, folders first, then by name.
static void FileExplorer_tidy(lv_obj_t *table, bool root) {
    const uint32_t n = lv_table_get_row_count(table);
    FileExplorer_row_t *rows = (n > 0) ? lv_malloc(n * sizeof(*rows)) : NULL;
    if (rows == NULL) return;

    uint32_t count = 0;
    bool up = false;
    for (uint32_t r = 0; r < n; r++) {
        const char *text = lv_table_get_cell_value(table, r, 0);
        const char FileExplorer_kind = lv_table_get_cell_value(table, r, 1)[0];
        if (strlen(text) <= FE_NAME_OFS) continue;
        const char *name = text + FE_NAME_OFS;
        if (strcmp(name, ".") == 0) continue;
        if (strcmp(name, "..") == 0) {
            up = !root;
            continue;
        }
        if (FileExplorer_kind != FE_KIND_DIR && FileExplorer_has_ext(name, ".json")) continue;
        char *copy = lv_strdup(text);
        if (copy == NULL) continue;
        if (FileExplorer_kind != FE_KIND_DIR && FileExplorer_is_picture(name)) {
            memcpy(copy, LV_SYMBOL_IMAGE, sizeof(LV_SYMBOL_IMAGE) - 1);   // .jpeg had the plain file icon
        }
        rows[count].text = copy;
        rows[count].FileExplorer_kind = FileExplorer_kind;
        count++;
    }
    qsort(rows, count, sizeof(*rows), FileExplorer_row_cmp);

    uint32_t r = 0;
    if (up) {
        lv_table_set_cell_value(table, r, 0, LV_SYMBOL_DIRECTORY "  ..");
        lv_table_set_cell_value(table, r++, 1, "0");
    }
    for (uint32_t i = 0; i < count; i++) {
        const char FileExplorer_kind[2] = { rows[i].FileExplorer_kind, '\0' };
        lv_table_set_cell_value(table, r, 0, rows[i].text);
        lv_table_set_cell_value(table, r++, 1, FileExplorer_kind);
        lv_free(rows[i].text);
    }
    lv_free(rows);
    if (r == 0) {
        const char FileExplorer_kind[2] = { FE_KIND_EMPTY, '\0' };
        lv_table_set_cell_value(table, r, 0, LV_SYMBOL_SD_CARD "  Empty");
        lv_table_set_cell_value(table, r++, 1, FileExplorer_kind);
    }
    lv_table_set_row_count(table, r);
}

// path: "S:" or "S:/dir/sub". The folder path is kept here: lv_file_explorer's own copy (LVGL 9.2.2) keeps
// stale bytes when a path is shorter than the previous one, so its table handler is not used.
static bool FileExplorer_open(const char *path) {
    lv_fs_dir_t dir;
    if (lv_fs_dir_open(&dir, path) != LV_FS_RES_OK) return false;
    lv_fs_dir_close(&dir);
    if (path != FileExplorer_path) lv_strlcpy(FileExplorer_path, path, sizeof(FileExplorer_path));

    lv_file_explorer_open_dir(FileExplorer_explorer, FileExplorer_path);
    FileExplorer_tidy(lv_file_explorer_get_file_table(FileExplorer_explorer), strcmp(FileExplorer_path, FE_ROOT) == 0);
    const char *shown = FileExplorer_path + 2;    // after "S:"
    lv_label_set_text_fmt(lv_file_explorer_get_path_label(FileExplorer_explorer), LV_SYMBOL_SD_CARD "  %s",
                          shown[0] != '\0' ? shown : "/");
    return true;
}

static bool FileExplorer_up(void) {
    char parent[sizeof(FileExplorer_path)];
    lv_strlcpy(parent, FileExplorer_path, sizeof(parent));
    char *slash = strrchr(parent, '/');
    if (slash == NULL) return false;            // root
    *slash = '\0';
    return FileExplorer_open(parent);
}

//
// Viewer: full-screen overlay, closed by a tap or the back gesture
//

static void FileExplorer_viewer_deleted(lv_event_t *e) {
    LV_UNUSED(e);
    if (FileExplorer_load_timer != NULL) {
        lv_timer_delete(FileExplorer_load_timer);
        FileExplorer_load_timer = NULL;
    }
    FileExplorer_viewer = NULL;
}

static void FileExplorer_viewer_clicked(lv_event_t *e) {
    lv_obj_delete(lv_event_get_current_target(e));
}

static void FileExplorer_canvas_deleted(lv_event_t *e) {
    lv_draw_buf_destroy((lv_draw_buf_t *)lv_event_get_user_data(e));
}

static lv_obj_t *FileExplorer_viewer_open(void) {
    if (FileExplorer_viewer != NULL) lv_obj_delete(FileExplorer_viewer);
    lv_obj_t *v = lv_obj_create(FileExplorer_objects.main);
    lv_obj_remove_style_all(v);
    lv_obj_set_size(v, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(v, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(v, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(v, lv_color_white(), 0);
    lv_obj_remove_flag(v, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(v, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(v, FileExplorer_viewer_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(v, FileExplorer_viewer_deleted, LV_EVENT_DELETE, NULL);
    FileExplorer_viewer = v;
    return v;
}

static lv_obj_t *FileExplorer_viewer_text(lv_obj_t *v, const char *text) {
    lv_obj_t *label = lv_label_create(v);
    lv_obj_set_width(label, FE_SCREEN_W - 60);
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_20, 0);
    lv_label_set_text(label, text);
    lv_obj_center(label);
    return label;
}

static void FileExplorer_info(const char *name, const char *details) {
    lv_obj_t *v = FileExplorer_viewer_open();
    lv_obj_t *label = FileExplorer_viewer_text(v, "");
    lv_label_set_text_fmt(label, "%s\n\n%s", name, details);

    lv_obj_t *hint = lv_label_create(v);
    lv_label_set_text(hint, "Tap to close");
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(0x808080), 0);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -24);
}

// Decoded once into a canvas: the image cache is off (CONFIG_LV_CACHE_DEF_SIZE=0), a file source would be decoded
// again on every redraw.
static void FileExplorer_load_picture(lv_timer_t *t) {
    LV_UNUSED(t);
    FileExplorer_load_timer = NULL;             // repeat count 1: LVGL deletes it after this call
    lv_obj_t *v = FileExplorer_viewer;
    if (v == NULL) return;
    lv_obj_clean(v);

    const int32_t w = (int32_t)FileExplorer_pic_header.w;
    const int32_t h = (int32_t)FileExplorer_pic_header.h;
    lv_draw_buf_t *buf = lv_draw_buf_create((uint32_t)w, (uint32_t)h, LV_COLOR_FORMAT_RGB565, LV_STRIDE_AUTO);
    if (buf == NULL) {
        FileExplorer_viewer_text(v, "Out of memory.");
        return;
    }
    lv_obj_t *canvas = lv_canvas_create(v);
    lv_obj_add_event_cb(canvas, FileExplorer_canvas_deleted, LV_EVENT_DELETE, buf);
    lv_canvas_set_draw_buf(canvas, buf);
    lv_canvas_fill_bg(canvas, lv_color_black(), LV_OPA_COVER);   // transparent PNG areas

    lv_layer_t layer;
    lv_canvas_init_layer(canvas, &layer);
    lv_draw_image_dsc_t dsc;
    lv_draw_image_dsc_init(&dsc);
    dsc.src = FileExplorer_pic_path;
    const lv_area_t area = { 0, 0, w - 1, h - 1 };
    lv_draw_image(&layer, &dsc, &area);
    lv_canvas_finish_layer(canvas, &layer);
    lv_obj_center(canvas);

    lv_obj_t *caption = lv_label_create(v);
    lv_label_set_text_fmt(caption, "%s  %d x %d", FileExplorer_pic_name, (int)w, (int)h);
    lv_obj_set_style_text_font(caption, &lv_font_montserrat_14, 0);
    lv_obj_set_style_bg_color(caption, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(caption, LV_OPA_60, 0);
    lv_obj_set_style_pad_hor(caption, 8, 0);
    lv_obj_set_style_pad_ver(caption, 4, 0);
    lv_obj_set_style_radius(caption, 6, 0);
    lv_obj_align(caption, LV_ALIGN_BOTTOM_MID, 0, -16);
}

static void FileExplorer_size_text(const char *path, char *out, size_t len) {
    lv_fs_file_t f;
    uint32_t size = 0;
    if (lv_fs_open(&f, path, LV_FS_MODE_RD) != LV_FS_RES_OK) {
        lv_snprintf(out, len, "Cannot open the file.");
        return;
    }
    const bool ok = lv_fs_seek(&f, 0, LV_FS_SEEK_END) == LV_FS_RES_OK && lv_fs_tell(&f, &size) == LV_FS_RES_OK;
    lv_fs_close(&f);
    if (!ok) {
        lv_snprintf(out, len, "Cannot read the file size.");
    } else if (size < 1024) {
        lv_snprintf(out, len, "%lu bytes", (unsigned long)size);
    } else if (size < 1024UL * 1024) {
        lv_snprintf(out, len, "%lu.%lu KB", (unsigned long)(size / 1024), (unsigned long)(size % 1024 * 10 / 1024));
    } else {
        lv_snprintf(out, len, "%lu.%lu MB", (unsigned long)(size >> 20), (unsigned long)((size & 0xFFFFF) * 10 >> 20));
    }
}

static void FileExplorer_show_file(const char *path, const char *name) {
    char text[96];
    if (!FileExplorer_is_picture(name)) {
        FileExplorer_size_text(path, text, sizeof(text));
        FileExplorer_info(name, text);
        return;
    }
    // LVGL's decoders match "png" / "jpg" / "jpeg" / "bmp" case-sensitively; FAT names are case-insensitive
    lv_strlcpy(FileExplorer_pic_path, path, sizeof(FileExplorer_pic_path));
    for (char *c = strrchr(FileExplorer_pic_path, '.'); *c != '\0'; c++) *c = (char)tolower((unsigned char)*c);
    lv_image_header_t *h = &FileExplorer_pic_header;
    if (lv_image_decoder_get_info(FileExplorer_pic_path, h) != LV_RESULT_OK) {
        FileExplorer_info(name, "Cannot decode this picture.\nPNG, baseline JPEG and 16 / 24 / 32-bit BMP only.");
        return;
    }
    if (h->w > FE_SCREEN_W || h->h > FE_SCREEN_H) {
        lv_snprintf(text, sizeof(text), "%d x %d px\nToo large to preview (max %d x %d).", (int)h->w, (int)h->h,
                    FE_SCREEN_W, FE_SCREEN_H);
        FileExplorer_info(name, text);
        return;
    }
    lv_strlcpy(FileExplorer_pic_name, name, sizeof(FileExplorer_pic_name));
    FileExplorer_viewer_text(FileExplorer_viewer_open(), "Loading...");
    FileExplorer_load_timer = lv_timer_create(FileExplorer_load_picture, FE_LOAD_DELAY_MS, NULL);
    lv_timer_set_repeat_count(FileExplorer_load_timer, 1);
}

//
// Explorer
//

static void FileExplorer_table_event(lv_event_t *e) {
    lv_obj_t *table = lv_event_get_target(e);
    if (lv_event_get_code(e) == LV_EVENT_SIZE_CHANGED) {
        lv_table_set_column_width(table, 0, lv_obj_get_content_width(table));
        return;
    }
    uint32_t row;
    uint32_t col;
    lv_table_get_selected_cell(table, &row, &col);
    if (row == LV_TABLE_CELL_NONE) return;
    const char *text = lv_table_get_cell_value(table, row, 0);
    const char FileExplorer_kind = lv_table_get_cell_value(table, row, 1)[0];
    if (strlen(text) <= FE_NAME_OFS || FileExplorer_kind == FE_KIND_EMPTY) return;
    const char *name = text + FE_NAME_OFS;
    if (strcmp(name, "..") == 0) {
        FileExplorer_up();
        return;
    }
    char path[sizeof(FileExplorer_path)];
    if (lv_snprintf(path, sizeof(path), "%s/%s", FileExplorer_path, name) >= (int)sizeof(path)) {
        LV_LOG_WARN("Path too long: %s/%s", FileExplorer_path, name);
        return;
    }
    if (FileExplorer_kind == FE_KIND_DIR) {
        FileExplorer_open(path);
    } else {
        FileExplorer_show_file(path, name);
    }
}

static void FileExplorer_retry(lv_timer_t *t) {
    if (!FileExplorer_open(FE_ROOT)) return;
    lv_obj_add_flag(FileExplorer_status, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(FileExplorer_explorer, LV_OBJ_FLAG_HIDDEN);
    lv_timer_delete(t);
    FileExplorer_retry_timer = NULL;
}

static void FileExplorer_screen_deleted(lv_event_t *e) {
    LV_UNUSED(e);
    if (FileExplorer_retry_timer != NULL) {
        lv_timer_delete(FileExplorer_retry_timer);
        FileExplorer_retry_timer = NULL;
    }
    FileExplorer_explorer = NULL;
    FileExplorer_status = NULL;
}

static void FileExplorer_black(lv_obj_t *obj) {
    lv_obj_set_style_bg_color(obj, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_radius(obj, 0, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
}

static void FileExplorer_build(lv_obj_t *screen) {
    lv_obj_add_event_cb(screen, FileExplorer_screen_deleted, LV_EVENT_DELETE, NULL);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_text_color(screen, lv_color_white(), 0);

    lv_obj_t *ex = lv_file_explorer_create(screen);
    FileExplorer_explorer = ex;
    lv_obj_set_pos(ex, 0, FE_TOP);
    lv_obj_set_size(ex, LV_PCT(100), FE_SCREEN_H - FE_TOP);
#if LV_FILE_EXPLORER_QUICK_ACCESS
    lv_obj_add_flag(lv_file_explorer_get_quick_access_area(ex), LV_OBJ_FLAG_HIDDEN);   // too narrow a screen
#endif
    lv_obj_t *head    = lv_file_explorer_get_header(ex);
    lv_obj_t *browser = lv_obj_get_parent(head);
    lv_obj_t *cont    = lv_obj_get_parent(browser);
    lv_obj_t *table   = lv_file_explorer_get_file_table(ex);
    lv_obj_t *label   = lv_file_explorer_get_path_label(ex);

    lv_obj_t *dark[] = { ex, cont, browser, head, table };
    for (size_t i = 0; i < sizeof(dark) / sizeof(dark[0]); i++) FileExplorer_black(dark[i]);
    lv_obj_remove_flag(ex, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(cont, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(browser, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(browser, LV_PCT(100), LV_PCT(100));

    // Header: current folder
    lv_obj_set_height(head, 44);
    lv_obj_set_style_pad_hor(head, 16, 0);
    lv_obj_set_style_border_side(head, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(head, 1, 0);
    lv_obj_set_style_border_color(head, lv_color_hex(0x333333), 0);
    lv_obj_set_width(label, LV_PCT(100));
    lv_label_set_long_mode(label, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_18, 0);
    lv_obj_align(label, LV_ALIGN_LEFT_MID, 0, 0);

    // List
    lv_obj_set_flex_grow(table, 1);
    lv_obj_set_style_bg_opa(table, LV_OPA_TRANSP, LV_PART_ITEMS);
    lv_obj_set_style_text_color(table, lv_color_white(), LV_PART_ITEMS);
    lv_obj_set_style_text_font(table, &lv_font_montserrat_20, LV_PART_ITEMS);
    lv_obj_set_style_pad_ver(table, 12, LV_PART_ITEMS);
    lv_obj_set_style_pad_hor(table, 16, LV_PART_ITEMS);
    lv_obj_set_style_border_side(table, LV_BORDER_SIDE_BOTTOM, LV_PART_ITEMS);
    lv_obj_set_style_border_width(table, 1, LV_PART_ITEMS);
    lv_obj_set_style_border_color(table, lv_color_hex(0x262626), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(table, lv_color_hex(0x303030), LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(table, LV_OPA_COVER, LV_PART_ITEMS | LV_STATE_PRESSED);

    // Take over the table's clicks (see FileExplorer_open())
    for (uint32_t i = lv_obj_get_event_count(table); i-- > 0;) {
        if (lv_event_dsc_get_user_data(lv_obj_get_event_dsc(table, i)) == ex) lv_obj_remove_event(table, i);
    }
    lv_obj_add_event_cb(table, FileExplorer_table_event, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(table, FileExplorer_table_event, LV_EVENT_SIZE_CHANGED, NULL);
    lv_obj_update_layout(screen);
    lv_table_set_column_width(table, 0, lv_obj_get_content_width(table));

    FileExplorer_status = lv_label_create(screen);
    lv_label_set_text(FileExplorer_status, LV_SYMBOL_SD_CARD "  No SD card");
    lv_obj_set_style_text_font(FileExplorer_status, &lv_font_montserrat_20, 0);
    lv_obj_align(FileExplorer_status, LV_ALIGN_CENTER, 0, FE_TOP / 2);
    if (FileExplorer_open(FE_ROOT)) {
        lv_obj_add_flag(FileExplorer_status, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(ex, LV_OBJ_FLAG_HIDDEN);
        FileExplorer_retry_timer = lv_timer_create(FileExplorer_retry, FE_RETRY_MS, NULL);
    }
}

bool FileExplorer_ui_back(void) {
    if (FileExplorer_viewer != NULL) {
        lv_obj_delete(FileExplorer_viewer);
        return true;
    }
    return FileExplorer_explorer != NULL && FileExplorer_up();
}

//
// Screens
//

void FileExplorer_create_screen_main() {
    lv_obj_t *obj = lv_obj_create(0);
    FileExplorer_objects.main = obj;
    lv_obj_set_pos(obj, 0, 0);
    lv_obj_set_size(obj, 410, 502);
    lv_obj_set_style_bg_color(obj, lv_color_hex(0x000000), LV_PART_MAIN | LV_STATE_DEFAULT);
    FileExplorer_build(obj);

    FileExplorer_tick_screen_main();
}

void FileExplorer_tick_screen_main() {
}

typedef void (*tick_screen_func_t)();
tick_screen_func_t FileExplorer_tick_screen_funcs[] = {
    FileExplorer_tick_screen_main,
};
void FileExplorer_tick_screen(int screen_index) {
    if (screen_index >= 0 && screen_index < 1) {
        FileExplorer_tick_screen_funcs[screen_index]();
    }
}
void FileExplorer_tick_screen_by_id(enum ScreensEnum screenId) {
    FileExplorer_tick_screen(screenId - 1);
}

//
// Fonts
//

ext_font_desc_t FileExplorer_fonts[] = {
#if LV_FONT_MONTSERRAT_8
    { "MONTSERRAT_8", &lv_font_montserrat_8 },
#endif
#if LV_FONT_MONTSERRAT_10
    { "MONTSERRAT_10", &lv_font_montserrat_10 },
#endif
#if LV_FONT_MONTSERRAT_12
    { "MONTSERRAT_12", &lv_font_montserrat_12 },
#endif
#if LV_FONT_MONTSERRAT_14
    { "MONTSERRAT_14", &lv_font_montserrat_14 },
#endif
#if LV_FONT_MONTSERRAT_16
    { "MONTSERRAT_16", &lv_font_montserrat_16 },
#endif
#if LV_FONT_MONTSERRAT_18
    { "MONTSERRAT_18", &lv_font_montserrat_18 },
#endif
#if LV_FONT_MONTSERRAT_20
    { "MONTSERRAT_20", &lv_font_montserrat_20 },
#endif
#if LV_FONT_MONTSERRAT_22
    { "MONTSERRAT_22", &lv_font_montserrat_22 },
#endif
#if LV_FONT_MONTSERRAT_24
    { "MONTSERRAT_24", &lv_font_montserrat_24 },
#endif
#if LV_FONT_MONTSERRAT_26
    { "MONTSERRAT_26", &lv_font_montserrat_26 },
#endif
#if LV_FONT_MONTSERRAT_28
    { "MONTSERRAT_28", &lv_font_montserrat_28 },
#endif
#if LV_FONT_MONTSERRAT_30
    { "MONTSERRAT_30", &lv_font_montserrat_30 },
#endif
#if LV_FONT_MONTSERRAT_32
    { "MONTSERRAT_32", &lv_font_montserrat_32 },
#endif
#if LV_FONT_MONTSERRAT_34
    { "MONTSERRAT_34", &lv_font_montserrat_34 },
#endif
#if LV_FONT_MONTSERRAT_36
    { "MONTSERRAT_36", &lv_font_montserrat_36 },
#endif
#if LV_FONT_MONTSERRAT_38
    { "MONTSERRAT_38", &lv_font_montserrat_38 },
#endif
#if LV_FONT_MONTSERRAT_40
    { "MONTSERRAT_40", &lv_font_montserrat_40 },
#endif
#if LV_FONT_MONTSERRAT_42
    { "MONTSERRAT_42", &lv_font_montserrat_42 },
#endif
#if LV_FONT_MONTSERRAT_44
    { "MONTSERRAT_44", &lv_font_montserrat_44 },
#endif
#if LV_FONT_MONTSERRAT_46
    { "MONTSERRAT_46", &lv_font_montserrat_46 },
#endif
#if LV_FONT_MONTSERRAT_48
    { "MONTSERRAT_48", &lv_font_montserrat_48 },
#endif
};

//
// Color themes
//

uint32_t FileExplorer_active_theme_index = 0;

//
//
//

void FileExplorer_create_screens() {

// Set default LVGL theme
    lv_display_t *dispp = lv_display_get_default();
    lv_theme_t *theme = lv_theme_default_init(dispp, lv_palette_main(LV_PALETTE_BLUE), lv_palette_main(LV_PALETTE_RED), true, LV_FONT_DEFAULT);
    lv_display_set_theme(dispp, theme);
    
    // Initialize screens
    // Create screens
    FileExplorer_create_screen_main();
}