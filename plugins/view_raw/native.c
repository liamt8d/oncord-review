// SPDX-License-Identifier: GPL-3.0-or-later
// A Vencord-style modal for ViewRaw inside Phoenix's overlay list.
// Python writes native-view-raw.txt (plugins/view_raw/plugin.py):
//   open<TAB>serial<TAB>title<TAB>subtitle
//   button<TAB>label<TAB>command
//   section<TAB>label
//   line<TAB>text
// Button clicks write "!ViewRaw<TAB><command>" to native-requests.txt.

#include "../../preload/native/dialog.h"

#define VR "ViewRaw"
#define VR_WIDTH 720.0f
#define VR_HEIGHT 0.88f
#define VR_MAX_LINES 300
#define VR_LINE_CHARS 4000
#define VR_MAX_TOKS 4
#define VR_MAX_BUTTONS 4

enum {
    VR_KIND_LINE,
    VR_KIND_CONTENT,
    VR_KIND_SECTION,
};

enum {
    VR_C_TEXT,
    VR_C_PUNCT,
    VR_C_KEY,
    VR_C_STR,
    VR_C_NUM,
    VR_C_BOOL,
    VR_C_NULL,
    VR_C_FAINT,
};

struct vr_tok {
    uint8_t color;
    const char *text;
};

struct vr_line {
    uint8_t kind;
    uint8_t ntoks;
    struct vr_tok tok[VR_MAX_TOKS];
};

struct vr_data {
    struct nf_data file;
    const char *serial, *title, *sub, *place;
    size_t nbuttons, nlines;
    struct {
        const char *label, *command;
    } button[VR_MAX_BUTTONS];
    struct vr_line line[VR_MAX_LINES];
};

// Pre-fits a segment once at parse time using heap buffers so full messages and long JSON values
// aren't cut at 240 chars or pushed onto the stack. If nbsp is set, converts leading ASCII spaces
// into NBSP so gpui keeps indentation visually without changing Copy Raw JSON.
static const char *vr_keep_seg(const char *src, size_t len, int nbsp) {
    size_t cap = VR_LINE_CHARS * 4 + 8;
    char *tmp = malloc(cap);
    char *fitted = malloc(cap);
    char *out = nbsp ? malloc(cap) : NULL;
    if (!tmp || !fitted || (nbsp && !out)) {
        free(tmp);
        free(fitted);
        free(out);
        return keep(" ");
    }
    if (len >= cap) len = cap - 1;
    memcpy(tmp, src, len);
    tmp[len] = 0;

    panel_fit(fitted, cap, tmp, VR_LINE_CHARS);
    free(tmp);
    const char *res;
    if (!nbsp) {
        res = keep(fitted[0] ? fitted : " ");
    } else {
        size_t i = 0, o = 0;
        while (fitted[i] == ' ' && o + 2 < cap - 1) {
            out[o++] = '\xc2';
            out[o++] = '\xa0';
            i++;
        }
        while (fitted[i] && o < cap - 1) out[o++] = fitted[i++];
        out[o] = 0;
        res = keep(o ? out : " ");
    }
    free(fitted);
    free(out);
    return res;
}

static void vr_push_tok(struct vr_line *ln, uint8_t color, const char *s, size_t len, int nbsp) {
    if (!len || ln->ntoks >= VR_MAX_TOKS) return;
    ln->tok[ln->ntoks].color = color;
    ln->tok[ln->ntoks].text = vr_keep_seg(s, len, nbsp);
    ln->ntoks++;
}

static uint8_t vr_val_color(const char *v, size_t len) {
    if (!len) return VR_C_TEXT;
    if (v[0] == '"') return VR_C_STR;
    if ((v[0] >= '0' && v[0] <= '9') || v[0] == '-') return VR_C_NUM;
    if ((len == 4 && !memcmp(v, "true", 4)) || (len == 5 && !memcmp(v, "false", 5))) return VR_C_BOOL;
    if (len == 4 && !memcmp(v, "null", 4)) return VR_C_NULL;
    return VR_C_PUNCT;
}

static const char *vr_scan_string(const char *p) {
    if (*p != '"') return p;
    p++;
    while (*p) {
        if (*p == '\\' && p[1]) p += 2;
        else if (*p == '"') return p + 1;
        else p++;
    }
    return p;
}

static void vr_tokenize_json(struct vr_line *ln, const char *src) {
    ln->kind = VR_KIND_LINE;
    ln->ntoks = 0;

    const char *p = src;
    while (*p == ' ') p++;
    size_t indent = (size_t)(p - src);
    size_t total = strlen(src);

    if (!*p) {
        vr_push_tok(ln, VR_C_TEXT, " ", 1, 0);
        return;
    }
    if (!strncmp(p, "... (", 5)) {
        vr_push_tok(ln, VR_C_FAINT, src, total, 1);
        return;
    }

    if (*p == '"') {
        const char *endq = vr_scan_string(p);
        if (*endq == ':') {
            // "key": value[,]
            const char *colon = endq;
            const char *after = colon + 1;
            while (*after == ' ') after++;
            vr_push_tok(ln, VR_C_KEY, src, indent + (size_t)(endq - p), 1);
            if (after > colon + 1) vr_push_tok(ln, VR_C_PUNCT, ":\xc2\xa0", 3, 0);
            else vr_push_tok(ln, VR_C_PUNCT, ":", 1, 0);

            size_t vlen = strlen(after);
            int has_comma = vlen && after[vlen - 1] == ',';
            if (has_comma) vlen--;
            if (vlen) vr_push_tok(ln, vr_val_color(after, vlen), after, vlen, 0);
            if (has_comma) vr_push_tok(ln, VR_C_PUNCT, ",", 1, 0);
            return;
        }
        // Array string item: "value"[,]
        size_t slen = strlen(p);
        int has_comma = slen && p[slen - 1] == ',';
        if (has_comma) slen--;
        vr_push_tok(ln, VR_C_STR, src, indent + slen, 1);
        if (has_comma) vr_push_tok(ln, VR_C_PUNCT, ",", 1, 0);
        return;
    }

    // Bare value (number, true, false, null) or punctuation ({, }, [, ], ],)
    size_t vlen = strlen(p);
    int has_comma = vlen && p[vlen - 1] == ',';
    if (has_comma) vlen--;
    uint8_t col = vr_val_color(p, vlen);
    if (col == VR_C_PUNCT) {
        vr_push_tok(ln, VR_C_PUNCT, src, total, 1);
    } else {
        vr_push_tok(ln, col, src, indent + vlen, 1);
        if (has_comma) vr_push_tok(ln, VR_C_PUNCT, ",", 1, 0);
    }
}

static uint32_t vr_color(uint8_t c, uint32_t strong, uint32_t faint) {
    switch (c) {
    case VR_C_KEY: return 0x9cdcfeff;    // light blue
    case VR_C_STR: return 0xa6e3a1ff;    // soft green
    case VR_C_NUM: return 0xfab387ff;    // warm peach
    case VR_C_BOOL: return 0xcba6f7ff;   // soft purple
    case VR_C_NULL: return 0x89b4faff;   // muted blue
    case VR_C_PUNCT: return 0xa6adc8ff;  // subtle gray
    case VR_C_FAINT: return faint;
    default: return strong;
    }
}

static struct nf_data *vr_parse(FILE *f, const struct nf_data *was) {
    (void)was;
    struct vr_data *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    d->serial = d->title = d->sub = d->place = "";
    int in_content = 0;
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, f)) > 0) {
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        if (!strncmp(line, "line\t", 5) && d->nlines < VR_MAX_LINES) {
            struct vr_line *ln = &d->line[d->nlines++];
            if (in_content) {
                ln->kind = VR_KIND_CONTENT;
                ln->ntoks = 0;
                vr_push_tok(ln, VR_C_TEXT, line + 5, strlen(line + 5), 1);
            } else {
                vr_tokenize_json(ln, line + 5);
            }
            continue;
        }
        if (!strncmp(line, "section\t", 8) && d->nlines < VR_MAX_LINES) {
            struct vr_line *ln = &d->line[d->nlines++];
            ln->kind = VR_KIND_SECTION;
            ln->ntoks = 0;
            vr_push_tok(ln, VR_C_FAINT, line + 8, strlen(line + 8), 0);
            in_content = !strcmp(line + 8, "CONTENT");
            continue;
        }
        if (!strncmp(line, "button\t", 7) && d->nbuttons < VR_MAX_BUTTONS) {
            char *label = line + 7, *cmd = strchr(label, '\t');
            if (cmd) *cmd++ = 0;
            d->button[d->nbuttons].label = keep(label);
            d->button[d->nbuttons++].command = cmd ? keep(cmd) : "";
            continue;
        }
        if (!strncmp(line, "open\t", 5)) {
            char *serial = line + 5;
            char *title = strchr(serial, '\t');
            if (!title) continue;
            *title++ = 0;
            char *sub = strchr(title, '\t');
            if (sub) *sub++ = 0;
            d->serial = keep(serial);
            d->title = keep(title);
            d->sub = sub ? keep(sub) : "";
            char place[96];
            snprintf(place, sizeof place, "oncord-view-raw-%s", d->serial);
            d->place = keep(place);
        }
    }
    free(line);
    return &d->file;
}

static char vr_path[512], vr_active[512];
static struct nf_file vr_file = {.parse = vr_parse, .path = vr_path};
static const char *vr_seen;
static struct vr_data vr_now;
static int vr_open;

static void *vr_fast_text(const char *already_kept, int text_style, uint32_t rgba) {
    buf t;
    text(t, already_kept);
    void *n = ((text_style_fn)at(TEXT_STYLE))(NEW(), (uint16_t)text_style);
    return ((text_set_fn)at(TEXT_SET))(((text_color_fn)at(TEXT_COLOR))(n, rgba), t);
}

static void vr_close(void) {
    if (!vr_open) return;
    vr_open = 0;
    dl_own_window(0);
}

static void vr_tick(void) {
    nf_enter();
    const struct vr_data *d = (const struct vr_data *)nf_get(&vr_file);
    if (d && d->serial != vr_seen) {
        vr_seen = d->serial;
        if (d->serial[0] && native_on(VR)) {
            vr_now = *d;
            vr_open = 1;
            dl_own_window(1);
            LOG(VR ": opened %s (%zu lines)\n", d->title, d->nlines);
        }
    }
    nf_leave();
    if (vr_open && !native_on(VR)) vr_close();
}

static void vr_clicked(uint32_t button) {
    uint32_t i = button - DL_MSG;
    if (!vr_open || cp_not_real) return;
    if (i == DL_CLOSE || i == DL_BESIDE) vr_close();
    else if (i < vr_now.nbuttons && vr_now.button[i].command[0]) panel_request(VR, vr_now.button[i].command);
}

static void *vr_head(const struct vr_data *d, void *style) {
    uint32_t strong = *(uint32_t *)((uint8_t *)style + STYLE_TITLE), faint = (strong & ~0xffu) | 0xb0;
    void *head = DO(ITEMS_CENTER, GAP(ROW(NEW()), ZOOMED(12)));
    void *words = ADD(GAP(COL(NEW()), ZOOMED(2)), vr_fast_text(d->title, 5, strong));
    if (d->sub[0]) words = ADD(words, vr_fast_text(d->sub, 15, faint));
    head = ADD(head, F(MIN_W, DO(OVERFLOW_HIDDEN, DO(FLEX_1, words)), 0));
    return ADD_FIXED(head, DO(FLEX_NONE, dl_button(DL_CLOSE, "oncord-view-raw-x", "", BARE, icon_named("XSmall", 0xffff), style)));
}

static void *vr_foot(const struct vr_data *d, void *style) {
    static const char *const ids[VR_MAX_BUTTONS] = {
        "oncord-view-raw-0",
        "oncord-view-raw-1",
        "oncord-view-raw-2",
        "oncord-view-raw-3",
    };
    void *row = GAP(DO(FLEX_WRAP, ROW(NEW())), ZOOMED(8));
    for (size_t i = 0; i < d->nbuttons; i++)
        row = ADD_FIXED(row, DO(FLEX_NONE, dl_button((unsigned)i, ids[i], d->button[i].label, i ? GREY : BLUE, 0xffff, style)));
    return row;
}

static int vr_box(uint8_t *box, const struct vr_data *d, void *style) {
    uint32_t strong = *(uint32_t *)((uint8_t *)style + STYLE_TITLE), faint = (strong & ~0xffu) | 0xb0;
    uint8_t *s = dl_div(box);
    if (!s) return -1;
    s[BX_DISPLAY] = 1, s[BX_DIRECTION] = 1, s[BX_ALIGN] = 6;
    bx_fill(s, dl_surface(style));
    bx_len(s, BX_SIZE, VR_WIDTH);
    cr_put(s, DL_S_MAX_SIZE, 2, 0.94f);
    cr_put(s, DL_S_MAX_SIZE + 8, 2, VR_HEIGHT);
    bx_sides(s, BX_RADIUS, 12);
    bx_sides(s, BX_PADDING, 24);
    bx_len(s, BX_GAP + 8, 16);

    void *head = vr_head(d, style);
    cr_put(cr_node_style(&head), CR_S_SHRINK, 1, 0);
    if (dl_push(box, "oncord-view-raw-head", head, vr_clicked)) return -1;

    buf code_box, any;
    CALL_OUT((div_new_fn)at(DIV_NEW), code_box, (void *)(base + B->div_location));
    uint8_t *inter = *(uint8_t **)(code_box + DL_DIV_INTER);
    if (!inter || !(s = *(uint8_t **)(inter + DL_INTER_STYLE)) || inter[BX_ID_AT] != 0xff) return -1;
    inter[BX_ID_AT] = 2;   // ElementId::Name: gpui keeps a scroll position per message opened
    smol_static(inter + BX_ID_AT + 8, (struct rstr){d->place, strlen(d->place)});
    s[BX_DISPLAY] = 1, s[BX_DIRECTION] = 1;
    bx_fill(s, 0x00000040);
    bx_sides(s, BX_RADIUS, 8);
    bx_sides(s, BX_PADDING, 16);
    s[DL_S_OVERFLOW + 1] = 3;
    cr_put(s, CR_S_SHRINK, 1, 1);
    cr_put(s, DL_S_MIN_SIZE + 8, 0, 0);

    void *lines = GAP(COL(NEW()), ZOOMED(2));
    for (size_t i = 0; i < d->nlines; i++) {
        const struct vr_line *ln = &d->line[i];
        if (!ln->ntoks) continue;
        if (ln->kind == VR_KIND_SECTION) {
            if (i) lines = ADD_FIXED(lines, DO(FLEX_NONE, F(SIZE, NEW(), ZOOMED(8))));
            lines = ADD(lines, vr_fast_text(ln->tok[0].text, 12, faint));
        } else if (ln->ntoks == 1) {
            lines = ADD(lines, vr_fast_text(ln->tok[0].text, 15, vr_color(ln->tok[0].color, strong, faint)));
        } else {
            void *row = DO(FLEX_WRAP, ROW(NEW()));
            for (size_t k = 0; k < ln->ntoks; k++)
                row = ADD_FIXED(row, vr_fast_text(ln->tok[k].text, 15, vr_color(ln->tok[k].color, strong, faint)));
            lines = ADD(lines, row);
        }
    }
    lines = ADD_FIXED(lines, DO(FLEX_NONE, F(SIZE, NEW(), ZOOMED(8))));
    if (dl_push(code_box, "oncord-view-raw-code", lines, vr_clicked)) return -1;
    CALL_OUT((into_any_fn)at(DIV_INTO_ANY), any, code_box);
    ((push_fn)at(CHILDREN_PUSH))(box + DL_DIV_CHILDREN, any);

    if (d->nbuttons) {
        void *foot = vr_foot(d, style);
        cr_put(cr_node_style(&foot), CR_S_SHRINK, 1, 0);
        if (dl_push(box, "oncord-view-raw-foot", foot, vr_clicked)) return -1;
    }
    return 0;
}

static void vr_list(struct ov_vec *v, void *window, void **cx) {
    (void)window;
    static int started;
    if (!cx) return;
    rd_view(DL_VIEW, cx);
    rd_start();
    if (!started && dl_can_draw()) {   // tells the proxy that this Phoenix shows ViewRaw modals
        FILE *f = fopen(vr_active, "w");
        if (f) {
            fprintf(f, "%d\n", (int)getpid());
            fclose(f);
        }
        started = 1;
    }
    if (!vr_open || !dl_can_draw()) return;
    void *style = theme_style(cx[0]);
    buf box;
    if (vr_box(box, &vr_now, style) || dl_show_box(v, box, style, vr_clicked)) vr_close();
}

static int vr_event(void *window, uint8_t *event, void *app) {
    (void)window;
    (void)app;
    if (!vr_open || *(uint32_t *)event != CP_TAG_KEY_DOWN) return 0;
    const char *key = *(const char **)(event + CP_KEY_PTR);
    if (*(size_t *)(event + CP_KEY_LEN) == 6 && !memcmp(key, "escape", 6)) vr_close();
    return CP_SWALLOW;
}

static void vr_install(const struct native_build *b) {
    path_of(vr_path, sizeof vr_path, "native-view-raw.txt");
    path_of(vr_active, sizeof vr_active, "native-view-raw-active");
    nf_enter();
    const struct vr_data *d = (const struct vr_data *)nf_get(&vr_file);
    vr_seen = d ? d->serial : NULL;
    nf_leave();
    if (dl_add(b, VR) || ov_on_list(b, DL_OVERLAYS, vr_list) || cp_install(b, vr_event)) {
        fprintf(stderr, "[oncord] " VR ": no modal, falling back to local message\n");
        return;
    }
    rd_on_tick(vr_tick);
    LOG(VR ": modal ready\n");
}

NATIVE_PLUGIN(view_raw, "ViewRaw", DL_BUILDS, DL_NFN, CP_NDATA, vr_install);
#undef NATIVE_PLUGINS
#define NATIVE_PLUGINS (&view_raw)
