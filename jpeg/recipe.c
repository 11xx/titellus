#include "recipe.h"

#include <string.h>

#include "brotli_read.h"
#include "brotli_write.h"
#include "memory.h"
#include "read_bits.h"

/* Which ids the components have. */
enum {
    IDS_GREY = 0, /* 1 */
    IDS_USUAL = 1, /* 1, 2 and 3 */
    IDS_RGB = 2, /* the letters */
    IDS_OTHER = 3,
};

enum {
    SENTINEL = 256, /* a symbol behind the others of each Huffman table, which stands for the code that is kept free */
    MOST_IDLE_RUNS = 4,
    MOST_TABLES = 512,
    ITEM_BYTES = 16, /* room for any few fields */
};

const uint8_t tij_profile_name[12] = "ICC_PROFILE";
const uint8_t tij_exif_name[6] = "Exif\0";
const uint8_t tij_xmp_name[29] = "http://ns.adobe.com/xap/1.0/";

static const tit_u32 kind_field = {.offset = {0U, 1U, 2U, 4U}, .bits = {0U, 0U, 1U, 2U}};
static const tit_u32 count_field = {.offset = {1U, 2U, 3U, 4U}, .bits = {0U, 0U, 0U, 0U}};
static const tit_u32 tables_field = {.offset = {4U, 2U, 10U, 26U}, .bits = {0U, 3U, 4U, 6U}};
static const tit_u32 lengths_field = {.offset = {0U, 1U, 2U, 0U}, .bits = {0U, 0U, 3U, 8U}};
static const tit_u32 symbol_field = {.offset = {0U, 4U, 8U, 1U}, .bits = {2U, 2U, 4U, 8U}};
static const tit_u32 pass_field = {.offset = {0U, 1U, 2U, 3U}, .bits = {0U, 0U, 0U, 3U}};
static const tit_u32 notes_field = {.offset = {0U, 1U, 4U, 20U}, .bits = {0U, 2U, 4U, 16U}};
static const tit_u32 step_field = {.offset = {0U, 1U, 9U, 41U}, .bits = {0U, 3U, 5U, 28U}};
static const tit_u32 idle_field = {.offset = {1U, 2U, 5U, 20U}, .bits = {0U, 2U, 4U, 8U}};
static const tit_u32 tail_field = {.offset = {0U, 1U, 257U, 65793U}, .bits = {0U, 8U, 16U, 22U}};

static bool is_app(uint32_t marker) {
    return marker >= TIJ_APP && marker < TIJ_APP + 16;
}

static uint32_t ids_of(const tij_jpeg *j) {
    if (j->component_count == 1U) {
        return (j->components[0].id == 1U) ? IDS_GREY : IDS_OTHER;
    }
    const uint8_t ids[TIJ_COMPONENTS] = {j->components[0].id, j->components[1].id, j->components[2].id};
    return (memcmp(ids, "\1\2\3", 3) == 0) ? IDS_USUAL : (memcmp(ids, "RGB", 3) == 0) ? IDS_RGB : IDS_OTHER;
}

static bool write_segments(const tij_jpeg *j, tit_bits *out) {
    if (!tit_bits_reserve(out, (size_t)j->marker_count + (size_t)(j->apps.count + j->comments.count) * 4U + 8U)) {
        return false;
    }
    tit_put(out, (j->component_count == 1U) ? 1U : 0U, 1U);
    for (uint32_t i = 0; i < j->marker_count; ++i) {
        tit_put(out, j->markers[i] - 0xC0U, 6U);
    }
    for (uint32_t i = 0; i < j->apps.count; ++i) {
        tit_put_u32(out, &kind_field, (uint32_t)j->apps.items[i].kind);
        tit_put(out, j->apps.items[i].bytes.size - 1U, 16U);
    }
    for (uint32_t i = 0; i < j->comments.count; ++i) {
        tit_put(out, j->comments.items[i].bytes.size - 1U, 16U);
    }
    return true;
}

static bool write_components(const tij_jpeg *j, tit_bits *out) {
    if (!tit_bits_reserve(out, 64U)) {
        return false;
    }
    tit_put_u32(out, &count_field, j->quant_count);
    for (uint32_t i = 0; i < j->quant_count; ++i) {
        const tij_quant *q = &j->quants[i];
        tit_put(out, (uint32_t)q->precision | (uint32_t)q->slot << 1U | (uint32_t)q->is_last << 3U, 4U);
    }
    const uint32_t ids = ids_of(j);
    tit_put(out, ids, 2U);
    if (ids == IDS_OTHER) {
        tit_put_u32(out, &count_field, j->component_count);
        for (uint32_t i = 0; i < j->component_count; ++i) {
            tit_put(out, j->components[i].id, 8U);
        }
    }
    for (uint32_t i = 0; i < j->component_count; ++i) {
        tit_put(out, j->components[i].quant, 2U);
    }
    return true;
}

static bool write_huffman(const tij_jpeg *j, tit_bits *out) {
    if (!tit_bits_reserve(out, 16U + (size_t)j->huffman_count * 400U)) {
        return false;
    }
    tit_put_u32(out, &tables_field, j->huffman_count);
    for (uint32_t i = 0; i < j->huffman_count; ++i) {
        const tij_huffman *h = &j->huffman[i];
        uint32_t count = 0;
        uint32_t longest = 0;
        for (uint32_t n = 1; n <= TIJ_CODE_LENGTHS; ++n) {
            count += h->counts[n];
            longest = (h->counts[n] != 0U) ? n : longest;
        }
        tit_put(out, (uint32_t)h->is_ac | (uint32_t)h->slot << 1U | (uint32_t)h->is_last << 3U, 4U);
        for (uint32_t n = 0; n <= TIJ_CODE_LENGTHS; ++n) {
            tit_put_u32(out, &lengths_field, h->counts[n] + ((n == longest) ? 1U : 0U));
        }
        for (uint32_t k = 0; k < count; ++k) {
            tit_put_u32(out, &symbol_field, h->symbols[k]);
        }
        tit_put_u32(out, &symbol_field, SENTINEL);
    }
    return true;
}

static bool write_scans(const tij_jpeg *j, tit_bits *out) {
    if (!tit_bits_reserve(out, 16U + (size_t)j->scan_count * 16U)) {
        return false;
    }
    for (uint32_t i = 0; i < j->scan_count; ++i) {
        const tij_scan *s = &j->scans[i];
        tit_put_u32(out, &count_field, s->count);
        tit_put(out, (uint32_t)s->first | (uint32_t)s->last << 6U | (uint32_t)s->low << 12U | (uint32_t)s->high << 16U,
                20U);
        for (uint32_t k = 0; k < s->count; ++k) {
            const tij_scan_part *p = &s->parts[k];
            tit_put(out, (uint32_t)p->component | (uint32_t)p->ac_slot << 2U | (uint32_t)p->dc_slot << 4U, 6U);
        }
        tit_put_u32(out, &pass_field, 0U);
    }
    return true;
}

/* Notes about blocks, which come by how far they are behind the one before. */
static bool write_notes(const tij_scan *s, tit_bits *out) {
    if (!tit_bits_reserve(out, ITEM_BYTES + (size_t)s->break_count * 5U + (size_t)s->idle_count * 8U)) {
        return false;
    }
    uint32_t next = 0;
    tit_put_u32(out, &notes_field, s->break_count);
    for (uint32_t i = 0; i < s->break_count; ++i) {
        tit_put_u32(out, &step_field, s->breaks[i] - next);
        next = s->breaks[i] + 1U;
    }
    next = 0;
    tit_put_u32(out, &notes_field, s->idle_count);
    for (uint32_t i = 0; i < s->idle_count; ++i) {
        tit_put_u32(out, &idle_field, s->idle[i].count);
        tit_put_u32(out, &step_field, s->idle[i].block - next);
        next = s->idle[i].block + 1U;
    }
    return true;
}

static bool write_rest(const tij_jpeg *j, tit_bits *out) {
    if (!tit_bits_reserve(out, ITEM_BYTES)) {
        return false;
    }
    if (memchr(j->markers, TIJ_INTERVAL, j->marker_count) != NULL) {
        tit_put(out, j->interval, 16U);
    }
    for (uint32_t i = 0; i < j->scan_count; ++i) {
        if (!write_notes(&j->scans[i], out)) {
            return false;
        }
    }
    const uint32_t padding = (j->padding != NULL) ? j->padding_count : 0U;
    if (!tit_bits_reserve(out, ITEM_BYTES + (size_t)j->between.count * 2U + padding / 8U)) {
        return false;
    }
    for (uint32_t i = 0; i < j->between.count; ++i) {
        tit_put(out, j->between.items[i].bytes.size, 16U);
    }
    tit_put_u32(out, &tail_field, (uint32_t)j->tail.size);
    tit_put(out, (padding > 0U) ? 1U : 0U, 1U);
    if (padding > 0U) {
        tit_put(out, padding, 24U);
        for (uint32_t i = 0; i < padding; ++i) {
            tit_put(out, j->padding[i], 1U);
        }
    }
    tit_align(out);
    return true;
}

/* The bytes that the recipe brings itself, one behind the other. */
static bool write_bytes(const tij_jpeg *j, tit_bits *out) {
    const tij_segments *const lists[3] = {&j->apps, &j->comments, &j->between};
    tit_bits joined = {0};
    bool ok = true;
    for (uint32_t k = 0; k < 3U; ++k) {
        for (uint32_t i = 0; ok && i < lists[k]->count; ++i) {
            const tij_segment *s = &lists[k]->items[i];
            if (s->kind == TIJ_APP_PLAIN) {
                ok = tit_bits_reserve(&joined, s->bytes.size);
                if (ok) {
                    memcpy(joined.data + joined.len, s->bytes.data, s->bytes.size);
                    joined.len += s->bytes.size;
                }
            }
        }
    }
    ok = ok && tit_bits_reserve(&joined, j->tail.size + 1U);
    if (ok && j->tail.size > 0U) {
        memcpy(joined.data + joined.len, j->tail.data, j->tail.size);
        joined.len += j->tail.size;
    }
    ok = ok && tij_brotli_write(joined.data, joined.len, out);
    tit_drop(joined.data);
    return ok;
}

static bool fits(const tit_u32 *field, uint32_t value) {
    for (uint32_t i = 0; i < 4U; ++i) {
        if (value >= field->offset[i] && (uint64_t)value - field->offset[i] < UINT64_C(1) << field->bits[i]) {
            return true;
        }
    }
    return false;
}

bool tij_recipe_fits(const tij_jpeg *j) {
    bool ok = fits(&tables_field, j->huffman_count) && fits(&tail_field, (uint32_t)j->tail.size) &&
              (j->padding == NULL || j->padding_count <= TIJ_MOST_PADDING);
    for (uint32_t i = 0; ok && i < j->huffman_count; ++i) {
        uint32_t last = 0; /* of the longest codes, to which the sentinel is added */
        for (uint32_t n = 1; n <= TIJ_CODE_LENGTHS; ++n) {
            last = (j->huffman[i].counts[n] != 0U) ? j->huffman[i].counts[n] : last;
        }
        ok = fits(&lengths_field, last + 1U);
    }
    for (uint32_t i = 0; ok && i < j->scan_count; ++i) {
        ok = fits(&notes_field, j->scans[i].break_count) && fits(&notes_field, j->scans[i].idle_count);
    }
    return ok;
}

bool tij_recipe_write(const tij_jpeg *j, tit_bits *out) {
    return write_segments(j, out) && write_components(j, out) && write_huffman(j, out) && write_scans(j, out) &&
           write_rest(j, out) && write_bytes(j, out);
}

/* Adds segments that have a size but no bytes yet. */
static bool add_segment(tit_guard *guard, tij_segments *list, size_t size, tij_app_kind kind) {
    if (!tij_grow(guard, (void **)&list->items, &list->room, list->count, sizeof *list->items)) {
        return false;
    }
    list->items[list->count++] = (tij_segment){.bytes = {.size = size}, .kind = kind};
    return true;
}

/* How many scans and pieces between markers there are; sizes come later. */
typedef struct marker_counts {
    uint32_t apps;
    uint32_t comments;
    uint32_t scans;
    uint32_t between;
    bool has_interval;
} marker_counts;

static titellus_status read_markers(tit_guard *guard, tit_in *in, tij_jpeg *j, marker_counts *n) {
    for (uint32_t marker = 0; marker != TIJ_END;) {
        marker = 0xC0U + tit_in_read(in, 6U);
        if (j->marker_count == TIJ_MOST_MARKERS || tit_in_failed(in)) {
            return tit_in_failed(in) ? tit_in_fault(in) : TITELLUS_DAMAGED;
        }
        if (!tij_grow(guard, (void **)&j->markers, &j->marker_room, j->marker_count, 1U)) {
            return tit_guard_status(guard);
        }
        j->markers[j->marker_count++] = (uint8_t)marker;
        n->apps += is_app(marker) ? 1U : 0U;
        n->comments += (marker == TIJ_COMMENT) ? 1U : 0U;
        n->scans += (marker == TIJ_SCAN) ? 1U : 0U;
        n->between += (marker == TIJ_BETWEEN) ? 1U : 0U;
        n->has_interval |= marker == TIJ_INTERVAL;
    }
    return (n->scans <= TIJ_MOST_SCANS) ? TITELLUS_OK : TITELLUS_UNSUPPORTED;
}

static titellus_status read_segments(tit_guard *guard, tit_in *in, tij_jpeg *j, const marker_counts *n) {
    static const uint32_t least[4] = {3U, TIJ_PROFILE_FRONT, TIJ_EXIF_FRONT, TIJ_XMP_FRONT};
    for (uint32_t i = 0; i < n->apps + n->comments; ++i) {
        const uint32_t kind = (i < n->apps) ? tit_in_read_u32(in, &kind_field) : 0U;
        const uint32_t size = tit_in_read(in, 16U) + 1U;
        if (tit_in_failed(in) || kind > TIJ_APP_XMP || size < least[kind]) {
            return tit_in_failed(in) ? tit_in_fault(in) : TITELLUS_DAMAGED;
        }
        if (!add_segment(guard, (i < n->apps) ? &j->apps : &j->comments, size, (tij_app_kind)kind)) {
            return tit_guard_status(guard);
        }
    }
    return TITELLUS_OK;
}

static bool read_components(tit_in *in, tij_jpeg *j) {
    j->quant_count = tit_in_read_u32(in, &count_field);
    if (j->quant_count >= TIJ_QUANT_TABLES) {
        return false;
    }
    for (uint32_t i = 0; i < j->quant_count; ++i) {
        j->quants[i].precision = (uint8_t)tit_in_read(in, 1U);
        j->quants[i].slot = (uint8_t)tit_in_read(in, 2U);
        j->quants[i].is_last = tit_in_flag(in);
    }
    const uint32_t ids = tit_in_read(in, 2U);
    const uint32_t count = (ids == IDS_GREY) ? 1U : (ids < IDS_OTHER) ? 3U : tit_in_read_u32(in, &count_field);
    if (count != j->component_count) {
        return false;
    }
    for (uint32_t i = 0; i < count; ++i) {
        j->components[i].id = (uint8_t)((ids == IDS_OTHER) ? tit_in_read(in, 8U)
                                        : (ids == IDS_RGB) ? (uint32_t)"RGB"[i]
                                                           : i + 1U);
    }
    for (uint32_t i = 0; i < count; ++i) {
        j->components[i].quant = (uint8_t)tit_in_read(in, 2U);
        if (j->components[i].quant >= j->quant_count) {
            return false;
        }
    }
    return true;
}

static titellus_status read_huffman(tit_guard *guard, tit_in *in, tij_jpeg *j) {
    const uint32_t tables = tit_in_read_u32(in, &tables_field);
    if (tables > MOST_TABLES) {
        return TITELLUS_DAMAGED;
    }
    for (uint32_t i = 0; i < tables; ++i) {
        if (!tij_grow(guard, (void **)&j->huffman, &j->huffman_room, j->huffman_count, sizeof *j->huffman)) {
            return tit_guard_status(guard);
        }
        tij_huffman *h = &j->huffman[j->huffman_count++];
        *h = (tij_huffman){0};
        h->is_ac = (uint8_t)tit_in_read(in, 1U);
        h->slot = (uint8_t)tit_in_read(in, 2U);
        h->is_last = tit_in_flag(in);
        uint32_t count = 0;
        uint32_t longest = 0;
        for (uint32_t n = 0; n <= TIJ_CODE_LENGTHS; ++n) {
            h->counts[n] = (uint16_t)tit_in_read_u32(in, &lengths_field);
            count += h->counts[n];
            longest = (h->counts[n] != 0U) ? n : longest;
        }
        if (count == 0U) {
            continue; /* a segment without a table */
        }
        if (count > SENTINEL + 1 || longest == 0U || h->counts[0] != 0U || tit_in_failed(in)) {
            return TITELLUS_DAMAGED;
        }
        for (uint32_t k = 0; k + 1U < count; ++k) {
            const uint32_t symbol = tit_in_read_u32(in, &symbol_field);
            if (symbol >= SENTINEL) {
                return TITELLUS_DAMAGED;
            }
            h->symbols[k] = (uint8_t)symbol;
        }
        if (tit_in_read_u32(in, &symbol_field) != SENTINEL) {
            return TITELLUS_DAMAGED;
        }
        h->counts[longest] = (uint16_t)(h->counts[longest] - 1U);
    }
    return TITELLUS_OK;
}

static titellus_status read_scans(tit_guard *guard, tit_in *in, tij_jpeg *j, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        if (!tij_grow(guard, (void **)&j->scans, &j->scan_room, j->scan_count, sizeof *j->scans)) {
            return tit_guard_status(guard);
        }
        tij_scan *s = &j->scans[j->scan_count++];
        *s = (tij_scan){.count = (uint8_t)tit_in_read_u32(in, &count_field)};
        s->first = (uint8_t)tit_in_read(in, 6U);
        s->last = (uint8_t)tit_in_read(in, 6U);
        s->low = (uint8_t)tit_in_read(in, 4U);
        s->high = (uint8_t)tit_in_read(in, 4U);
        if (s->count > j->component_count || s->first > s->last || tit_in_failed(in)) {
            return TITELLUS_DAMAGED;
        }
        for (uint32_t k = 0; k < s->count; ++k) {
            s->parts[k].component = (uint8_t)tit_in_read(in, 2U);
            s->parts[k].ac_slot = (uint8_t)tit_in_read(in, 2U);
            s->parts[k].dc_slot = (uint8_t)tit_in_read(in, 2U);
            if (s->parts[k].component >= j->component_count) {
                return TITELLUS_DAMAGED;
            }
        }
        tit_in_read_u32(in, &pass_field);
    }
    return TITELLUS_OK;
}

/* Reads by how far a block is behind the one before; false when it is beyond all blocks. */
static bool read_step(tit_in *in, uint32_t *next, uint32_t *block) {
    enum { MOST_BLOCKS = 1 << 30 };
    const uint64_t at = (uint64_t)*next + tit_in_read_u32(in, &step_field);
    if (at >= MOST_BLOCKS || tit_in_failed(in)) {
        return false;
    }
    *block = (uint32_t)at;
    *next = (uint32_t)at + 1U;
    return true;
}

static titellus_status read_notes(tit_guard *guard, tit_in *in, tij_scan *s) {
    const uint32_t breaks = tit_in_read_u32(in, &notes_field);
    for (uint32_t i = 0, next = 0; i < breaks; ++i) {
        if (!tij_grow(guard, (void **)&s->breaks, &s->break_room, s->break_count, sizeof *s->breaks)) {
            return tit_guard_status(guard);
        }
        if (!read_step(in, &next, &s->breaks[s->break_count++])) {
            return TITELLUS_DAMAGED;
        }
    }
    const uint32_t idle = tit_in_read_u32(in, &notes_field);
    for (uint32_t i = 0, next = 0; i < idle; ++i) {
        if (!tij_grow(guard, (void **)&s->idle, &s->idle_room, s->idle_count, sizeof *s->idle)) {
            return tit_guard_status(guard);
        }
        tij_idle_runs *runs = &s->idle[s->idle_count++];
        runs->count = tit_in_read_u32(in, &idle_field);
        if (runs->count > MOST_IDLE_RUNS || !read_step(in, &next, &runs->block)) {
            return TITELLUS_DAMAGED;
        }
    }
    return TITELLUS_OK;
}

static titellus_status read_padding(tit_guard *guard, tit_in *in, tij_jpeg *j) {
    if (!tit_in_flag(in)) {
        return TITELLUS_OK;
    }
    const uint32_t count = tit_in_read(in, 24U);
    if (count / 8U > (size_t)(in->end - in->at) + sizeof in->bits) {
        return TITELLUS_CUT_OFF;
    }
    j->padding = tit_guard_alloc(guard, (size_t)count + 1U, 1U);
    if (j->padding == NULL) {
        return tit_guard_status(guard);
    }
    j->padding_count = count;
    for (uint32_t i = 0; i < count; ++i) {
        j->padding[i] = (uint8_t)tit_in_read(in, 1U);
    }
    return TITELLUS_OK;
}

static titellus_status read_rest(tit_guard *guard, tit_in *in, tij_jpeg *j, const marker_counts *n) {
    j->interval = n->has_interval ? tit_in_read(in, 16U) : 0U;
    for (uint32_t i = 0; i < j->scan_count; ++i) {
        const titellus_status status = read_notes(guard, in, &j->scans[i]);
        if (status != TITELLUS_OK) {
            return status;
        }
    }
    for (uint32_t i = 0; i < n->between; ++i) {
        if (!add_segment(guard, &j->between, tit_in_read(in, 16U), TIJ_APP_PLAIN)) {
            return tit_guard_status(guard);
        }
    }
    j->tail.size = tit_in_read_u32(in, &tail_field);
    return read_padding(guard, in, j);
}

/* Takes the next bytes of what was unpacked for a segment. */
static bool lend_bytes(tij_bytes *to, const uint8_t **from, const uint8_t *end) {
    if (to->size > (size_t)(end - *from)) {
        return false;
    }
    to->data = *from;
    *from += to->size;
    return true;
}

/* Fills in the front of a segment whose content has a place of its own. */
static void put_front(uint8_t *to, const tij_segment *s, uint32_t number, uint32_t numbers) {
    const size_t size = s->bytes.size - 1U;
    to[0] = (uint8_t)((s->kind == TIJ_APP_PROFILE) ? TIJ_APP + 2 : TIJ_APP + 1);
    to[1] = (uint8_t)(size >> 8U);
    to[2] = (uint8_t)size;
    if (s->kind == TIJ_APP_PROFILE) {
        memcpy(to + 3, tij_profile_name, sizeof tij_profile_name);
        to[15] = (uint8_t)number;
        to[16] = (uint8_t)numbers;
    } else if (s->kind == TIJ_APP_EXIF) {
        memcpy(to + 3, tij_exif_name, sizeof tij_exif_name);
    } else {
        memcpy(to + 3, tij_xmp_name, sizeof tij_xmp_name);
    }
}

/* Gives all segments their bytes. */
static titellus_status fill_segments(tit_guard *guard, tij_jpeg *j, tij_recipe_store *store, const uint8_t *data,
                                     size_t size) {
    tij_segments *const lists[3] = {&j->apps, &j->comments, &j->between};
    size_t plain = j->tail.size;
    size_t placed = 0;
    uint32_t profiles = 0;
    for (uint32_t k = 0; k < 3U; ++k) {
        for (uint32_t i = 0; i < lists[k]->count; ++i) {
            const tij_segment *s = &lists[k]->items[i];
            plain += (s->kind == TIJ_APP_PLAIN) ? s->bytes.size : 0U;
            placed += (s->kind == TIJ_APP_PLAIN) ? 0U : s->bytes.size;
            profiles += (s->kind == TIJ_APP_PROFILE) ? 1U : 0U;
        }
    }
    size_t unpacked = 0;
    titellus_status status = TITELLUS_OK;
    if (size > 0U || plain > 0U) {
        status = tij_brotli_read(guard, data, size, plain, &store->plain, &unpacked);
    }
    if (status != TITELLUS_OK) {
        return status;
    }
    store->places = tit_guard_calloc(guard, placed + 1U, 1U);
    if (store->places == NULL) {
        return tit_guard_status(guard);
    }
    if (unpacked != plain) {
        return TITELLUS_DAMAGED;
    }
    const uint8_t *from = store->plain;
    const uint8_t *end = (from != NULL) ? from + unpacked : NULL;
    uint8_t *place = store->places;
    uint32_t number = 0;
    for (uint32_t k = 0; k < 3U; ++k) {
        for (uint32_t i = 0; i < lists[k]->count; ++i) {
            tij_segment *s = &lists[k]->items[i];
            if (s->kind != TIJ_APP_PLAIN) {
                number += (s->kind == TIJ_APP_PROFILE) ? 1U : 0U;
                put_front(place, s, number, profiles);
                s->bytes.data = place;
                place += s->bytes.size;
            } else if (!lend_bytes(&s->bytes, &from, end) ||
                       (k < 2U && ((size_t)s->bytes.data[1] << 8U | s->bytes.data[2]) + 1U != s->bytes.size)) {
                return TITELLUS_DAMAGED;
            }
        }
    }
    return lend_bytes(&j->tail, &from, end) ? TITELLUS_OK : TITELLUS_DAMAGED;
}

static titellus_status read_all(tit_guard *guard, const uint8_t *data, size_t size, tij_jpeg *j,
                                tij_recipe_store *store) {
    tit_in in = tit_in_open(data, size);
    marker_counts n = {0};
    j->component_count = tit_in_flag(&in) ? 1U : TIJ_COMPONENTS;
    titellus_status status = read_markers(guard, &in, j, &n);
    if (status == TITELLUS_OK) {
        status = read_segments(guard, &in, j, &n);
    }
    if (status == TITELLUS_OK && !read_components(&in, j)) {
        status = TITELLUS_DAMAGED;
    }
    if (status == TITELLUS_OK) {
        status = read_huffman(guard, &in, j);
    }
    if (status == TITELLUS_OK) {
        status = read_scans(guard, &in, j, n.scans);
    }
    if (status == TITELLUS_OK) {
        status = read_rest(guard, &in, j, &n);
    }
    if (tit_in_failed(&in) && (status == TITELLUS_OK || status == TITELLUS_DAMAGED)) {
        return tit_in_fault(&in);
    }
    if (status != TITELLUS_OK) {
        return status;
    }
    if (!tit_in_align(&in)) {
        return TITELLUS_DAMAGED;
    }
    const uint8_t *rest = tit_in_place(&in);
    return fill_segments(guard, j, store, rest, (size_t)(data + size - rest));
}

titellus_status tij_recipe_read(tit_guard *guard, const uint8_t *data, size_t size, tij_jpeg *jpeg,
                                tij_recipe_store *store) {
    *jpeg = (tij_jpeg){0};
    *store = (tij_recipe_store){0};
    return read_all(guard, data, size, jpeg, store);
}

void tij_recipe_store_close(tit_guard *guard, tij_recipe_store *store) {
    tit_guard_free(guard, store->plain);
    tit_guard_free(guard, store->places);
    *store = (tij_recipe_store){0};
}

bool tij_recipe_place(const tij_jpeg *jpeg, tij_recipe_store *store, tij_app_kind kind, const uint8_t *data,
                      size_t size) {
    const size_t front = (kind == TIJ_APP_PROFILE) ? TIJ_PROFILE_FRONT
                         : (kind == TIJ_APP_EXIF)  ? TIJ_EXIF_FRONT
                                                   : TIJ_XMP_FRONT;
    size_t at = 0;
    for (uint32_t i = 0; i < jpeg->apps.count; ++i) {
        const tij_segment *s = &jpeg->apps.items[i];
        if (s->kind != kind) {
            continue;
        }
        const size_t length = s->bytes.size - front;
        if (length > size - at || (kind != TIJ_APP_PROFILE && at > 0U)) {
            return false;
        }
        memcpy(store->places + (s->bytes.data - store->places) + front, data + at, length);
        at += length;
    }
    return at == size;
}
