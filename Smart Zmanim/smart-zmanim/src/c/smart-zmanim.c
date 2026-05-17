#include <pebble.h>
#include <math.h>
#include "libzmanim/hebrewcalendar.h"
#include "libzmanim/zmanim.h"

// Forward-declare internal libzmanim helpers we need for the
// custom "Shema MGA at 16.1°" calculation. These are exported (non-static)
// from libzmanim/zmanim.c but not in its public header.
extern hdate calcsunset(hdate date, location here, double zenith, unsigned int adjustForElevation);
extern hdate calcshma(hdate startday, hdate endday);

#define NUM_ZMANIM 12

#define STORAGE_KEY_LAT 1
#define STORAGE_KEY_LON 2
#define STORAGE_KEY_HAS_COORDS 3

typedef struct {
  const char *name;
  time_t when;       // UTC seconds; 0 if not yet computed / invalid
  char time_buf[12]; // formatted local time, e.g. "5:41 AM"
} ZmanEntry;

static char s_date_header[24];    // e.g. "Wed, May 13"
static char s_hebrew_header[28];  // e.g. "15 Iyar 5786"
static char s_label_header[48];   // e.g. "Rosh Chodesh", "Pesach", "Omer 30"

static Window *s_window;
static MenuLayer *s_menu_layer;
static TextLayer *s_status_layer;  // shown until we have a fix
static ZmanEntry s_zmanim[NUM_ZMANIM];
static bool s_have_coords = false;
static double s_lat = 0.0;
static double s_lon = 0.0;
static int s_last_compute_yday = -1;
static int s_last_next_idx = -1;

// Touch-drag scroll state. Pixel-accurate drag: every finger pixel of motion
// shifts the selection by 1/SCROLL_PX_PER_ROW of a row, the menu_layer
// animates between row jumps so it reads as smooth motion rather than a step
// per row.
#define SCROLL_PX_PER_ROW 22
static bool s_touch_dragging = false;
static int  s_touch_start_y = 0;
static int  s_touch_start_row = 0;
static int  s_touch_last_target = -1;

// ---------- helpers ----------

static long local_utc_offset(time_t now) {
  // Pebble's mktime doesn't apply a timezone, so the obvious mktime trick
  // collapses to 0. Compute the offset by comparing the broken-down fields
  // localtime() and gmtime() produce for the same instant.
  struct tm lt = *localtime(&now);
  int lt_yday = lt.tm_yday, lt_hour = lt.tm_hour, lt_min = lt.tm_min, lt_sec = lt.tm_sec;
  int lt_year = lt.tm_year;
  struct tm gt = *gmtime(&now);
  long diff = ((long)(lt_hour - gt.tm_hour) * 3600)
            + ((long)(lt_min - gt.tm_min) * 60)
            + (long)(lt_sec - gt.tm_sec);
  int day_diff;
  if (lt_year != gt.tm_year) {
    day_diff = (lt_year > gt.tm_year) ? 1 : -1;  // year boundary crossing
  } else {
    day_diff = lt_yday - gt.tm_yday;
  }
  diff += (long)day_diff * 86400;
  return diff;
}

static void format_time_12h(time_t when, char *out, size_t out_size) {
  if (when == 0) {
    snprintf(out, out_size, "--:--");
    return;
  }
  struct tm *lt = localtime(&when);
  int h = lt->tm_hour;
  int m = lt->tm_min;
  const char *suffix = (h < 12) ? "AM" : "PM";
  int h12 = h % 12;
  if (h12 == 0) h12 = 12;
  snprintf(out, out_size, "%d:%02d %s", h12, m, suffix);
}

static int day_of_year_local(time_t when) {
  struct tm *lt = localtime(&when);
  return lt->tm_yday;
}

// ---------- Hebrew date / label helpers ----------

static const char *hebrew_month_name(int month, bool leap) {
  switch (month) {
    case 1:  return "Nissan";
    case 2:  return "Iyar";
    case 3:  return "Sivan";
    case 4:  return "Tamuz";
    case 5:  return "Av";
    case 6:  return "Elul";
    case 7:  return "Tishrei";
    case 8:  return "Cheshvan";
    case 9:  return "Kislev";
    case 10: return "Tevet";
    case 11: return "Shvat";
    case 12: return leap ? "Adar I" : "Adar";
    case 13: return "Adar II";
    default: return "?";
  }
}

static const char *yomtov_label(yomtov y) {
  switch (y) {
    case PESACH_DAY1:              return "Pesach";
    case PESACH_DAY2:              return "Pesach Day 2";
    case SHVEI_SHEL_PESACH:        return "Shvi'i Shel Pesach";
    case ACHRON_SHEL_PESACH:       return "Acharon Shel Pesach";
    case SHAVOUS_DAY1:             return "Shavuos";
    case SHAVOUS_DAY2:             return "Shavuos Day 2";
    case ROSH_HASHANAH_DAY1:       return "Rosh Hashanah";
    case ROSH_HASHANAH_DAY2:       return "Rosh Hashanah Day 2";
    case YOM_KIPPUR:               return "Yom Kippur";
    case SUKKOS_DAY1:              return "Sukkos";
    case SUKKOS_DAY2:              return "Sukkos Day 2";
    case SHMEINI_ATZERES:          return "Shmini Atzeres";
    case SIMCHAS_TORAH:            return "Simchas Torah";
    case CHOL_HAMOED_PESACH_DAY1:
    case CHOL_HAMOED_PESACH_DAY2:
    case CHOL_HAMOED_PESACH_DAY3:
    case CHOL_HAMOED_PESACH_DAY4:
    case CHOL_HAMOED_PESACH_DAY5: return "Chol Hamoed Pesach";
    case CHOL_HAMOED_SUKKOS_DAY1:
    case CHOL_HAMOED_SUKKOS_DAY2:
    case CHOL_HAMOED_SUKKOS_DAY3:
    case CHOL_HAMOED_SUKKOS_DAY4:
    case CHOL_HAMOED_SUKKOS_DAY5: return "Chol Hamoed Sukkos";
    case HOSHANA_RABBAH:           return "Hoshana Rabbah";
    case PESACH_SHEINI:            return "Pesach Sheini";
    case LAG_BAOMER:               return "Lag BaOmer";
    case TU_BAV:                   return "Tu B'Av";
    case CHANUKAH_DAY1:            return "Chanukah Day 1";
    case CHANUKAH_DAY2:            return "Chanukah Day 2";
    case CHANUKAH_DAY3:            return "Chanukah Day 3";
    case CHANUKAH_DAY4:            return "Chanukah Day 4";
    case CHANUKAH_DAY5:            return "Chanukah Day 5";
    case CHANUKAH_DAY6:            return "Chanukah Day 6";
    case CHANUKAH_DAY7:            return "Chanukah Day 7";
    case CHANUKAH_DAY8:            return "Chanukah Day 8";
    case TU_BISHVAT:               return "Tu B'Shvat";
    case PURIM_KATAN:              return "Purim Katan";
    case SHUSHAN_PURIM_KATAN:      return "Shushan Purim Katan";
    case PURIM:                    return "Purim";
    case SHUSHAN_PURIM:            return "Shushan Purim";
    case SHIVA_ASAR_BTAAMUZ:       return "17 Tamuz";
    case TISHA_BAV:                return "Tisha B'Av";
    case TZOM_GEDALIA:             return "Tzom Gedaliah";
    case ASARAH_BTEVES:            return "10 Teves";
    case TAANIS_ESTER:             return "Ta'anis Esther";
    case EREV_PESACH:              return "Erev Pesach";
    case EREV_SHAVOUS:             return "Erev Shavuos";
    case EREV_ROSH_HASHANAH:       return "Erev Rosh Hashanah";
    case EREV_YOM_KIPPUR:          return "Erev Yom Kippur";
    case EREV_SUKKOS:              return "Erev Sukkos";
    default:                       return NULL;
  }
}

static const char *special_shabbos_label(yomtov s) {
  switch (s) {
    case SHKALIM:   return "Parshas Shkalim";
    case ZACHOR:    return "Parshas Zachor";
    case PARAH:     return "Parshas Parah";
    case HACHODESH: return "Parshas Hachodesh";
    default:        return NULL;
  }
}

static void append_label(const char *text) {
  if (!text) return;
  size_t cur = strlen(s_label_header);
  if (cur == 0) {
    strncpy(s_label_header, text, sizeof(s_label_header) - 1);
    s_label_header[sizeof(s_label_header) - 1] = '\0';
  } else {
    snprintf(s_label_header + cur, sizeof(s_label_header) - cur, " • %s", text);
  }
}

static void compute_hebrew_header(time_t anchor) {
  hdate hd = time_thdate(anchor, local_utc_offset(anchor));
  snprintf(s_hebrew_header, sizeof(s_hebrew_header),
    "%d %s %d", hd.day, hebrew_month_name(hd.month, hd.leap), hd.year);

  s_label_header[0] = '\0';

  yomtov yt = getyomtov(hd);
  if (yt != CHOL) {
    append_label(yomtov_label(yt));
  } else {
    if (getroshchodesh(hd) == ROSH_CHODESH) {
      append_label("Rosh Chodesh");
    }
    const char *ss = special_shabbos_label(getspecialshabbos(hd));
    if (ss) append_label(ss);
    if (getshabbosmevorchim(hd) == SHABBOS_MEVORCHIM) {
      append_label("Shabbos Mevorchim");
    }
  }

  int omer = getomer(hd);
  if (omer > 0) {
    char omer_buf[16];
    snprintf(omer_buf, sizeof(omer_buf), "Omer %d", omer);
    append_label(omer_buf);
  }
}

// ---------- zmanim computation ----------

static time_t hdate_to_time_t_or_zero(hdate h) {
  if (h.year == 0) return 0;
  return hdatetime_t(h);
}

static const char *s_zman_names[NUM_ZMANIM] = {
  "Dawn (16.1\xc2\xb0)", "Talis & Tefillin", "Sunrise",
  "Latest Shema (MGA)", "Latest Shema (GRA)", "Latest Shacharis",
  "Midday", "Earliest Mincha", "Plag Hamincha",
  "Sunset", "Nightfall (8.5\xc2\xb0)", "Nightfall (72m)"
};

static void compute_one(int idx, hdate today, location here) {
  hdate r = {0};
  switch (idx) {
    case 0:  r = getalos(today, here); break;                 // 16.1 degree alos
    case 1:  r = getmisheyakir11p5degrees(today, here); break;
    case 2:  r = getsunrise(today, here); break;
    case 3:  r = getshmamga(today, here); break;
    case 4:  r = getshmagra(today, here); break;
    case 5:  r = gettefilagra(today, here); break;
    case 6:  r = getchatzosgra(today, here); break;
    case 7:  r = getminchagedolagra(today, here); break;
    case 8:  r = getplaggra(today, here); break;
    case 9:  r = getsunset(today, here); break;
    case 10: r = gettzais8p5(today, here); break;
    case 11: r = gettzais72(today, here); break;
  }
  s_zmanim[idx].name = s_zman_names[idx];
  s_zmanim[idx].when = hdate_to_time_t_or_zero(r);
  format_time_12h(s_zmanim[idx].when, s_zmanim[idx].time_buf, sizeof(s_zmanim[idx].time_buf));
}

static void compute_all_zmanim(time_t now) {
  long offset = local_utc_offset(now);
  hdate today = time_thdate(now, offset);
  location here = (location){ .latitude = s_lat, .longitude = s_lon, .elevation = 0.0 };
  APP_LOG(APP_LOG_LEVEL_INFO,
    "compute: now=%ld off=%ld today=%d-%d-%d lat=%d lon=%d",
    (long)now, offset, today.year, today.month, today.day,
    (int)s_lat, (int)s_lon);

  // Roll the date forward if sunset has already passed: from sunset onward,
  // the next "Dawn" belongs to tomorrow.
  hdate sunset_today = getsunset(today, here);
  if (sunset_today.year != 0) {
    time_t sunset_t = hdatetime_t(sunset_today);
    if (sunset_t > 0 && now >= sunset_t) {
      APP_LOG(APP_LOG_LEVEL_INFO, "compute: past sunset, rolling to tomorrow");
      hdateaddday(&today, 1);
    }
  }

  for (int i = 0; i < NUM_ZMANIM; i++) {
    compute_one(i, today, here);
  }

  // Anchor for the header (English + Hebrew date). Prefer the first valid
  // zman so the date reflects what's actually on screen (incl. rollover).
  time_t anchor = 0;
  for (int i = 0; i < NUM_ZMANIM; i++) {
    if (s_zmanim[i].when != 0) { anchor = s_zmanim[i].when; break; }
  }
  if (anchor != 0) {
    struct tm *lt = localtime(&anchor);
    strftime(s_date_header, sizeof(s_date_header), "%a, %b %e", lt);
    compute_hebrew_header(anchor);
  } else {
    s_date_header[0] = '\0';
    s_hebrew_header[0] = '\0';
    s_label_header[0] = '\0';
  }

  s_last_compute_yday = day_of_year_local(now);
  APP_LOG(APP_LOG_LEVEL_INFO, "compute: all done");
}

static int next_upcoming_index(time_t now) {
  for (int i = 0; i < NUM_ZMANIM; i++) {
    if (s_zmanim[i].when > now) return i;
  }
  return NUM_ZMANIM - 1; // all past: park on the last one
}

static void scroll_to_next_upcoming(bool animated) {
  if (!s_have_coords) return;
  int idx = next_upcoming_index(time(NULL));
  s_last_next_idx = idx;
  MenuIndex target = { .section = 0, .row = idx };
  // For row 0 (Dawn): MenuRowAlignBottom clamps to scroll-top, keeping the
  // date header visible above the row. For later rows: MenuRowAlignTop puts
  // the upcoming zman at the top of the viewport.
  MenuRowAlign align = (idx == 0) ? MenuRowAlignBottom : MenuRowAlignTop;
  menu_layer_set_selected_index(s_menu_layer, target, align, animated);
}

static void refresh_zmanim_view(void) {
  APP_LOG(APP_LOG_LEVEL_INFO, "refresh_zmanim_view: have_coords=%d menu_layer=%p",
    s_have_coords, s_menu_layer);
  if (!s_have_coords) return;
  if (s_menu_layer == NULL) {
    APP_LOG(APP_LOG_LEVEL_WARNING, "refresh: menu_layer is NULL, deferring");
    return;
  }
  compute_all_zmanim(time(NULL));
  APP_LOG(APP_LOG_LEVEL_INFO, "refresh: compute done, updating UI");
  layer_set_hidden(text_layer_get_layer(s_status_layer), true);
  layer_set_hidden(menu_layer_get_layer(s_menu_layer), false);
  menu_layer_reload_data(s_menu_layer);
  scroll_to_next_upcoming(false);
  APP_LOG(APP_LOG_LEVEL_INFO, "refresh: done");
}

// ---------- menu callbacks ----------

static uint16_t menu_get_num_rows(MenuLayer *ml, uint16_t section, void *ctx) {
  return NUM_ZMANIM;
}

static int16_t menu_get_cell_height(MenuLayer *ml, MenuIndex *idx, void *ctx) {
  return 44;
}

static int16_t menu_get_header_height(MenuLayer *ml, uint16_t section, void *ctx) {
  // English date (22) + Hebrew date (18) = 40, + label line (18) if present.
  return (s_label_header[0] != '\0') ? 58 : 40;
}

static void menu_draw_header(GContext *gc, const Layer *cell_layer, uint16_t section, void *ctx) {
  GRect b = layer_get_bounds(cell_layer);
#ifdef PBL_COLOR
  graphics_context_set_fill_color(gc, GColorBlue);
  graphics_fill_rect(gc, b, 0, GCornerNone);
  graphics_context_set_text_color(gc, GColorWhite);
#else
  graphics_context_set_fill_color(gc, GColorBlack);
  graphics_fill_rect(gc, b, 0, GCornerNone);
  graphics_context_set_text_color(gc, GColorWhite);
#endif
  int16_t x = b.origin.x + 4;
  int16_t w = b.size.w - 8;
  int16_t y = b.origin.y;

  GRect r1 = GRect(x, y, w, 22);
  graphics_draw_text(gc, s_date_header,
    fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD),
    r1, GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);

  GRect r2 = GRect(x, y + 19, w, 20);
  graphics_draw_text(gc, s_hebrew_header,
    fonts_get_system_font(FONT_KEY_GOTHIC_14),
    r2, GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);

  if (s_label_header[0] != '\0') {
    GRect r3 = GRect(x, y + 37, w, 20);
    graphics_draw_text(gc, s_label_header,
      fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
      r3, GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
  }
}

static void menu_draw_row(GContext *gc, const Layer *cell_layer, MenuIndex *idx, void *ctx) {
  if (idx->row >= NUM_ZMANIM) return;
  ZmanEntry *z = &s_zmanim[idx->row];
  GRect b = layer_get_bounds(cell_layer);

  bool selected = menu_cell_layer_is_highlighted(cell_layer);
  GColor fg = selected ? GColorWhite : GColorBlack;
  graphics_context_set_text_color(gc, fg);

  // Time on the right, name on the left, both vertically centered-ish.
  GRect name_rect = GRect(b.origin.x + 8, b.origin.y + 4, b.size.w - 16, 22);
  graphics_draw_text(gc, z->name,
    fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD),
    name_rect, GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);

  GRect time_rect = GRect(b.origin.x + 8, b.origin.y + 22, b.size.w - 16, 22);
  graphics_draw_text(gc, z->time_buf,
    fonts_get_system_font(FONT_KEY_GOTHIC_18),
    time_rect, GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
}

// ---------- AppMessage ----------

static void inbox_received(DictionaryIterator *iter, void *ctx) {
  Tuple *lat_t = dict_find(iter, MESSAGE_KEY_LAT);
  Tuple *lon_t = dict_find(iter, MESSAGE_KEY_LON);
  Tuple *err_t = dict_find(iter, MESSAGE_KEY_LOC_ERR);

  if (err_t) {
    APP_LOG(APP_LOG_LEVEL_WARNING, "Location error from phone: %d", (int)err_t->value->int32);
    if (!s_have_coords) {
      text_layer_set_text(s_status_layer, "Location unavailable.\nOpen on the phone and grant location.");
    }
    return;
  }

  if (lat_t && lon_t) {
    s_lat = (double)lat_t->value->int32 / 1e6;
    s_lon = (double)lon_t->value->int32 / 1e6;
    s_have_coords = true;
    persist_write_data(STORAGE_KEY_LAT, &s_lat, sizeof(s_lat));
    persist_write_data(STORAGE_KEY_LON, &s_lon, sizeof(s_lon));
    persist_write_bool(STORAGE_KEY_HAS_COORDS, true);
    APP_LOG(APP_LOG_LEVEL_INFO, "Got location %d.%06d, %d.%06d",
      (int)s_lat, abs((int)((s_lat - (int)s_lat) * 1e6)),
      (int)s_lon, abs((int)((s_lon - (int)s_lon) * 1e6)));
    refresh_zmanim_view();
  }
}

static void request_location_refresh(void) {
  DictionaryIterator *iter;
  AppMessageResult r = app_message_outbox_begin(&iter);
  if (r != APP_MSG_OK) return;
  dict_write_uint8(iter, 0, 1); // any payload triggers a refetch on the JS side
  app_message_outbox_send();
}

// ---------- touch handler ----------

static void touch_handler(const TouchEvent *event, void *context) {
  if (!s_have_coords || s_menu_layer == NULL) return;

  switch (event->type) {
    case TouchEvent_Touchdown:
      s_touch_dragging = true;
      s_touch_start_y = event->y;
      s_touch_start_row = menu_layer_get_selected_index(s_menu_layer).row;
      s_touch_last_target = s_touch_start_row;
      break;

    case TouchEvent_PositionUpdate: {
      if (!s_touch_dragging) return;
      int delta = event->y - s_touch_start_y;
      // Content-follows-finger (Android-natural): finger drags up -> content
      // pulls up -> later rows come into view -> selection moves down the list.
      int target = s_touch_start_row - delta / SCROLL_PX_PER_ROW;
      if (target < 0) target = 0;
      if (target >= NUM_ZMANIM) target = NUM_ZMANIM - 1;
      if (target != s_touch_last_target) {
        s_touch_last_target = target;
        s_last_next_idx = target;  // suppress tick-handler auto-rescroll
        MenuIndex idx = { .section = 0, .row = (uint16_t)target };
        menu_layer_set_selected_index(s_menu_layer, idx, MenuRowAlignCenter, true);
      }
      break;
    }

    case TouchEvent_Liftoff:
      s_touch_dragging = false;
      break;
  }
}

// ---------- tick handler ----------

static void tick_handler(struct tm *tick_time, TimeUnits units_changed) {
  if (!s_have_coords) return;
  if (tick_time->tm_yday != s_last_compute_yday) {
    compute_all_zmanim(time(NULL));
    menu_layer_reload_data(s_menu_layer);
    scroll_to_next_upcoming(true);
    return;
  }
  // Only re-scroll on tick when the "next upcoming" actually changes
  // (a zman just passed) — leave the user's manual navigation alone otherwise.
  int idx = next_upcoming_index(time(NULL));
  if (idx != s_last_next_idx) {
    scroll_to_next_upcoming(true);
  }
}

// ---------- window lifecycle ----------

static void deferred_initial_compute(void *ctx) {
  APP_LOG(APP_LOG_LEVEL_INFO, "deferred_initial_compute: firing");
  if (s_have_coords) {
    refresh_zmanim_view();
  }
}

static void window_load(Window *window) {
  APP_LOG(APP_LOG_LEVEL_INFO, "window_load: start");
  Layer *root = window_get_root_layer(window);
  GRect bounds = layer_get_bounds(root);

  s_menu_layer = menu_layer_create(bounds);
  APP_LOG(APP_LOG_LEVEL_INFO, "window_load: menu_layer=%p", s_menu_layer);
  menu_layer_set_callbacks(s_menu_layer, NULL, (MenuLayerCallbacks){
    .get_num_rows = menu_get_num_rows,
    .get_cell_height = menu_get_cell_height,
    .get_header_height = menu_get_header_height,
    .draw_header = menu_draw_header,
    .draw_row = menu_draw_row,
  });
  menu_layer_set_click_config_onto_window(s_menu_layer, window);
#ifdef PBL_COLOR
  menu_layer_set_highlight_colors(s_menu_layer, GColorBlue, GColorWhite);
  menu_layer_set_normal_colors(s_menu_layer, GColorWhite, GColorBlack);
#endif
  layer_add_child(root, menu_layer_get_layer(s_menu_layer));

  s_status_layer = text_layer_create(GRect(8, bounds.size.h / 2 - 30, bounds.size.w - 16, 60));
  text_layer_set_text(s_status_layer, "Getting location…");
  text_layer_set_text_alignment(s_status_layer, GTextAlignmentCenter);
  text_layer_set_font(s_status_layer, fonts_get_system_font(FONT_KEY_GOTHIC_18));
  layer_add_child(root, text_layer_get_layer(s_status_layer));

  layer_set_hidden(menu_layer_get_layer(s_menu_layer), !s_have_coords);

  // Defer heavy compute so the UI gets painted first — gives us a log
  // marker we can see even if compute then crashes.
  if (s_have_coords) {
    app_timer_register(50, deferred_initial_compute, NULL);
  }
  APP_LOG(APP_LOG_LEVEL_INFO, "window_load: done");
}

static void window_unload(Window *window) {
  menu_layer_destroy(s_menu_layer);
  text_layer_destroy(s_status_layer);
}

// ---------- init / deinit ----------

static void load_persisted_coords(void) {
  if (!persist_read_bool(STORAGE_KEY_HAS_COORDS)) return;
  if (persist_read_data(STORAGE_KEY_LAT, &s_lat, sizeof(s_lat)) <= 0) return;
  if (persist_read_data(STORAGE_KEY_LON, &s_lon, sizeof(s_lon)) <= 0) return;
  s_have_coords = true;
  APP_LOG(APP_LOG_LEVEL_INFO, "Loaded persisted coords");
}

static void init(void) {
  APP_LOG(APP_LOG_LEVEL_INFO, "init: start");
  load_persisted_coords();
  APP_LOG(APP_LOG_LEVEL_INFO, "init: persisted coords loaded, have=%d", s_have_coords);

  s_window = window_create();
  window_set_window_handlers(s_window, (WindowHandlers){
    .load = window_load,
    .unload = window_unload,
  });
  window_stack_push(s_window, true);
  APP_LOG(APP_LOG_LEVEL_INFO, "init: window pushed");

  // AppMessage AFTER window push so layers exist by the time inbox can fire.
  app_message_register_inbox_received(inbox_received);
  AppMessageResult r = app_message_open(256, 64);
  APP_LOG(APP_LOG_LEVEL_INFO, "init: app_message_open r=%d", r);

  tick_timer_service_subscribe(MINUTE_UNIT, tick_handler);
  APP_LOG(APP_LOG_LEVEL_INFO, "init: tick subscribed");

  // No-op on non-touch platforms; touch_service_is_enabled() returns false there.
  touch_service_subscribe(touch_handler, NULL);

  request_location_refresh();
  APP_LOG(APP_LOG_LEVEL_INFO, "init: done");
}

static void deinit(void) {
  touch_service_unsubscribe();
  tick_timer_service_unsubscribe();
  app_message_deregister_callbacks();
  window_destroy(s_window);
}

int main(void) {
  init();
  app_event_loop();
  deinit();
}
