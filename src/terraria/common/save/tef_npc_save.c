/* 世界 NPC 记录和住房使用运行时编号，读档时按伴生存档中的身份重映射。 */
#include "internal/terraria/save/tef_npc_save.h"

#include <stdlib.h>
#include <string.h>

#include "internal/log.h"
#include "internal/terraria/save/tef_world_save.h"
#include "patchlib/method.h"
#include "patchlib/struct/array.h"
#include "terraria/content/npc_manager.h"

enum {
    NPC_REVISION = TEF_SAVE_TAG(TEF_SAVE_SEG_NPCS, 0, 0x101),
    NPC_MAP = TEF_SAVE_TAG(TEF_SAVE_SEG_NPCS, 0, 0x100),
    NPC_ID = TEF_SAVE_TAG(TEF_SAVE_SEG_NPCS, 1, 1),
    NPC_LOADER = TEF_SAVE_TAG(TEF_SAVE_SEG_NPCS, 1, 2),
    NPC_MOD = TEF_SAVE_TAG(TEF_SAVE_SEG_NPCS, 1, 3),
    NPC_NAME = TEF_SAVE_TAG(TEF_SAVE_SEG_NPCS, 1, 4),
    NPC_SECTION = 4,
    ROOM_SECTION = 7,
    MAX_SECTION_BYTES = 16 * 1024 * 1024,
};

static patch_handle_t byte_type, get_stream, get_position, set_position, read_bytes;
static patch_handle_t stream_ctor, reader_ctor;
static _Thread_local patch_handle_t filtered_reader;

void tef_npc_save_write_seg(tef_save_wbuf_t *seg) {
    uint32_t revision;
    if (tef_world_save_current_revision(&revision))
        tef_save_wb_tlv_u32(seg, NPC_REVISION, revision);
    tefstd_vector_t *registry = terraria_npc_manager_get_npcs();
    const size_t array = tef_save_wb_begin_array(seg, NPC_MAP);
    for (size_t i = 0; i < tefstd_vector_size(registry); ++i) {
        const terraria_npc_handle_t *npc = *(terraria_npc_handle_t **)tefstd_vector_at(registry, i);
        if (!npc || npc->runtime_id < terraria_npc_id_get_count())
            continue;
        const size_t elem = tef_save_wb_begin_elem(seg);
        tef_save_wb_tlv_u32(seg, NPC_ID, (uint32_t)npc->runtime_id);
        tef_save_wb_tlv_str(seg, NPC_LOADER, npc->parent_modloader_id);
        tef_save_wb_tlv_str(seg, NPC_MOD, npc->parent_id);
        tef_save_wb_tlv_str(seg, NPC_NAME, npc->internal_name);
        tef_save_wb_end(seg, elem);
    }
    tef_save_wb_end_array(seg, array);
}

static const char *identity_part(const tef_save_tlv_t *field) {
    if (field->type != TEF_SAVE_T_STR || field->vlen < 5)
        return NULL;
    const char *value = tef_save_rd_str(field);
    return *value && memchr(value, 0, field->vlen - 4) ? value : NULL;
}

static int resolve_id(int id, tef_save_rd_t map) {
    if (id < terraria_npc_id_get_count())
        return id;

    tef_save_tlv_t array;
    while (tef_save_rd_next(&map, &array)) {
        tef_save_rd_t elems;
        uint32_t count;
        if (array.tag != NPC_MAP || !tef_save_rd_array_begin(&array, &elems, &count))
            continue;
        tef_save_tlv_t elem;
        while (count-- && tef_save_rd_next(&elems, &elem)) {
            tef_save_rd_t fields;
            if (elem.type != TEF_SAVE_T_OBJECT || !tef_save_rd_enter(&elem, &fields))
                continue;
            const char *loader = NULL, *mod = NULL, *name = NULL;
            uint32_t saved = 0;
            tef_save_tlv_t field;
            while (tef_save_rd_next(&fields, &field)) {
                switch (field.tag) {
                    case NPC_ID: if (field.vlen == 4) saved = tef_save_rd_u32(&field); break;
                    case NPC_LOADER: loader = identity_part(&field); break;
                    case NPC_MOD: mod = identity_part(&field); break;
                    case NPC_NAME: name = identity_part(&field); break;
                }
            }
            if (saved == (uint32_t)id) {
                const terraria_npc_handle_t *npc = terraria_npc_manager_find_npc(loader, mod, name);
                return npc ? npc->runtime_id : -1;
            }
        }
    }
    /* 旧存档只保存运行时编号，无法确认该编号目前属于原先的 Mod。 */
    return -1;
}

static tef_save_rd_t matching_map(const tef_save_file_t *file, uint32_t revision) {
    for (int i = 0; i < file->seg_count; ++i) {
        if (file->segs[i].id != TEF_SAVE_SEG_NPCS)
            continue;
        const tef_save_rd_t seg = tef_save_file_seg(file, i);
        tef_save_rd_t scan = seg;
        tef_save_tlv_t field;
        while (tef_save_rd_next(&scan, &field)) {
            if (field.tag == NPC_REVISION && field.vlen == 4 && tef_save_rd_u32(&field) == revision)
                return seg;
        }
    }
    return (tef_save_rd_t){0};
}

static uint32_t read_u32(const uint8_t *bytes) {
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
           (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static void write_u32(uint8_t *bytes, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i)
        bytes[i] = (uint8_t)(value >> (i * 8));
}

/* BinaryWriter 字符串使用 7 位编码的 UTF-8 字节数。 */
static bool skip_name(const uint8_t *bytes, size_t len, size_t *pos) {
    uint32_t size = 0;
    for (unsigned shift = 0; shift <= 28 && *pos < len; shift += 7) {
        const uint8_t part = bytes[(*pos)++];
        if (shift == 28 && part > 7)
            return false;
        size |= (uint32_t)(part & 127) << shift;
        if (!(part & 128)) {
            if (size > len - *pos)
                return false;
            *pos += size;
            return true;
        }
    }
    return false;
}

static bool filter_section(uint8_t *bytes, size_t len, unsigned section, uint32_t version,
                           tef_save_rd_t map, size_t *out_len, bool *changed) {
    size_t pos = 0, out = 0;
    const bool rooms = section == ROOM_SECTION;
    /* 住房和微光状态都是带计数的列表。 */
    if (rooms || version >= 268) {
        if (len < 4)
            return false;
        const size_t stride = rooms ? 12 : 4;
        const uint32_t count = read_u32(bytes);
        if (count > (len - 4) / stride)
            return false;
        uint32_t kept = 0;
        pos = out = 4;
        for (uint32_t i = 0; i < count; ++i, pos += stride) {
            const int old = (int32_t)read_u32(bytes + pos);
            const int id = resolve_id(old, map);
            *changed |= id != old || id < 0;
            if (id < 0)
                continue;
            memmove(bytes + out, bytes + pos, stride);
            write_u32(bytes + out, (uint32_t)id);
            out += stride;
            ++kept;
        }
        write_u32(bytes, kept);
    }
    if (!rooms) {
        for (unsigned list = 0; list < 2; ++list) {
            for (;;) {
                if (pos >= len)
                    return false;
                const size_t start = pos;
                if (!bytes[pos++]) {
                    bytes[out++] = 0;
                    break;
                }
                if (len - pos < 4)
                    return false;
                const int old = (int32_t)read_u32(bytes + pos);
                pos += 4;
                if (list == 0 && !skip_name(bytes, len, &pos))
                    return false;
                const size_t fixed = list == 0 ? 17 : 8;
                if (len - pos < fixed)
                    return false;
                pos += fixed;
                if (list == 0 && version >= 213) {
                    if (pos >= len)
                        return false;
                    if (bytes[pos++] & 1) {
                        if (len - pos < 4)
                            return false;
                        pos += 4;
                    }
                }
                if (list == 0 && version >= 315) {
                    if (pos >= len)
                        return false;
                    ++pos;
                }
                const int id = resolve_id(old, map);
                if (old >= terraria_npc_id_get_count() && id < 0) {
                    *changed = true;
                    continue;
                }
                *changed |= id != old;
                memmove(bytes + out, bytes + start, pos - start);
                write_u32(bytes + out + 1, (uint32_t)id);
                out += pos - start;
            }
        }
    }
    *out_len = out;
    return pos == len;
}

static bool seek(patch_handle_t stream, int64_t offset) {
    void *args[] = {&offset};
    return patchlib_method_invoke_args(set_position, stream, NULL, args);
}

static bool read_exact(patch_handle_t reader, uint8_t *data, int count) {
    patch_handle_t array = PATCH_NULL;
    void *args[] = {&count};
    const bool success = patchlib_method_invoke_args(read_bytes, reader, &array, args) &&
        array && patchlib_array_length(array) == (size_t)count &&
        patchlib_array_copy_to_c(data, array, (size_t)count);
    patchlib_free(array);
    return success;
}

static patch_handle_t make_reader(const uint8_t *bytes, size_t len) {
    patch_handle_t array = patchlib_array_create(len, byte_type);
    patch_handle_t stream = PATCH_NULL, reader = PATCH_NULL;
    void *stream_args[] = {&array}, *reader_args[] = {&stream};
    if (array && patchlib_array_copy_from_c(array, bytes, len) &&
        patchlib_constructor_invoke(stream_ctor, &stream, stream_args) && stream)
        patchlib_constructor_invoke(reader_ctor, &reader, reader_args);
    patchlib_free(stream);
    patchlib_free(array);
    return reader;
}

static void filter_reader(void **args, unsigned section) {
    if (!args || !args[0] || filtered_reader)
        return;
    patch_handle_t reader = *(patch_handle_t *)args[0], stream = PATCH_NULL;
    int64_t start = -1;
    if (!reader || !patchlib_method_invoke_args(get_stream, reader, &stream, NULL) || !stream)
        return;
    if (!patchlib_method_invoke_args(get_position, stream, &start, NULL) || start < 0) {
        patchlib_free(stream);
        return;
    }

    uint8_t header[26 + (ROOM_SECTION + 2) * 4];
    uint8_t *bytes = NULL;
    tef_save_file_t file = {0};
    /* 4 字节版本、20 字节 FileMetadata、2 字节段数，然后是段偏移表。 */
    if (seek(stream, 0) && read_exact(reader, header, sizeof header)) {
        const uint32_t version = read_u32(header);
        const unsigned count = header[24] | (unsigned)header[25] << 8;
        const uint32_t end = read_u32(header + 26 + (section + 1) * 4);
        if (version >= 190 && memcmp(header + 4, "relogic\x02", 8) == 0 && count > section + 1 &&
            start == read_u32(header + 26 + section * 4) &&
            end > start && end - start <= MAX_SECTION_BYTES) {
            const int len = (int)(end - start);
            bytes = malloc((size_t)len);
            if (bytes && seek(stream, start) && read_exact(reader, bytes, len)) {
                tef_save_rd_t map = {0};
                char *world = tef_world_save_base_path();
                char path[1400];
                if (world && tef_save_make_path(world, path, sizeof path) &&
                    tef_save_file_open(path, &file) && file.kind == TEF_SAVE_KIND_WORLD)
                    map = matching_map(&file, read_u32(header + 12));
                free(world);
                size_t filtered_len;
                bool changed = false;
                if (filter_section(bytes, (size_t)len, section, version, map, &filtered_len, &changed) &&
                    changed)
                    filtered_reader = make_reader(bytes, filtered_len);
            }
        }
    }
    if (filtered_reader)
        *(patch_handle_t *)args[0] = filtered_reader;
    else
        seek(stream, start);
    tef_save_file_close(&file);
    free(bytes);
    patchlib_free(stream);
}

static bool load_npcs_prefix(patch_handle_t self, void **args,
                             const patch_method_signature_t *sig, void *result) {
    (void)self; (void)sig; (void)result;
    filter_reader(args, NPC_SECTION);
    return false;
}

static bool load_rooms_prefix(patch_handle_t self, void **args,
                              const patch_method_signature_t *sig, void *result) {
    (void)self; (void)sig; (void)result;
    filter_reader(args, ROOM_SECTION);
    return false;
}

static void load_postfix(patch_handle_t self, void **args, void *result,
                         const patch_method_signature_t *sig) {
    (void)self; (void)args; (void)result; (void)sig;
    patchlib_free(filtered_reader);
    filtered_reader = PATCH_NULL;
}

void tef_npc_save_init(patch_handle_t worldfile) {
    byte_type = patchlib_type_get_type("System", "Byte");
    patch_handle_t stream = patchlib_type_get_type("System.IO", "MemoryStream");
    patch_handle_t reader = patchlib_type_get_type("System.IO", "BinaryReader");
    if (!byte_type || !stream || !reader)
        return;
    const char *buffer_arg[] = {"buffer"};
    const char *input_arg[] = {"input"};
    stream_ctor = patchlib_type_get_method_by_param_names(stream, ".ctor", 1, buffer_arg);
    reader_ctor = patchlib_type_get_method_by_param_names(reader, ".ctor", 1, input_arg);
    get_stream = patchlib_type_get_method_by_param_count(reader, "get_BaseStream", 0);
    read_bytes = patchlib_type_get_method_by_param_count(reader, "ReadBytes", 1);
    get_position = patchlib_type_get_method_by_param_count(stream, "get_Position", 0);
    set_position = patchlib_type_get_method_by_param_count(stream, "set_Position", 1);
    if (!stream_ctor || !reader_ctor || !get_stream || !read_bytes || !get_position || !set_position) {
        TEKLOG_WARN("世界 NPC：读档过滤入口不可用");
        return;
    }

    patch_handle_t npcs = patchlib_type_get_method_by_param_count(worldfile, "LoadNPCs", 1);
    patch_handle_t rooms = patchlib_type_get_method_by_param_count(worldfile, "LoadTownManager", 1);
    const patch_hook_id_t npc_hook = npcs ? patchlib_install_prepost_hook(npcs, load_npcs_prefix, load_postfix) : PATCH_HOOK_INVALID_ID;
    const patch_hook_id_t room_hook = rooms ? patchlib_install_prepost_hook(rooms, load_rooms_prefix, load_postfix) : PATCH_HOOK_INVALID_ID;
    TEKLOG_INFO("世界 NPC：居民读档钩子=%d，住房读档钩子=%d", (int)npc_hook, (int)room_hook);
    patchlib_free(npcs);
    patchlib_free(rooms);
}
