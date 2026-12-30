/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* co_loader.c - the clang offload bundle reader and the ELF code object loader.
 *
 * Layer 1 of docs/design/m16-hip-route-b.md, section 3.4. Our own loader, not
 * amdhsaloader: the seven steps of the design and nothing else. It needs no global
 * offset table, no procedure linkage table, no lazy binding, no symbol versioning,
 * no DT_NEEDED and no initialiser array, because a linked gfx1013 code object has
 * none of them (measured: the dynamic table of the spike's object holds SYMTAB,
 * SYMENT, STRTAB, STRSZ, GNU_HASH, HASH and NULL, plus RELA when there are
 * relocations).
 *
 * The loader runs against bc250hsa_allocator, so tests/host/test_loader.c loads the
 * committed code objects on a machine with no BC-250 adapter.
 */
#include <stdlib.h>

#include "co_internal.h"
#include "internal.h"

/* --------------------------------------------------------------------------
 * The target alias
 *
 * A process-wide setting, because the loader has no device handle in the host test and
 * the choice belongs to the runtime that loads the objects, not to one module. It is
 * written once, before the first load, and read on every load.
 * ------------------------------------------------------------------------ */

static volatile long g_target_alias = 0;

void bc250hsa_target_alias_set(uint32_t flags)
{
    g_target_alias = (long)(flags & BC250HSA_TARGET_ALIAS_GFX1010);
}

uint32_t bc250hsa_target_alias_get(void)
{
    return (uint32_t)g_target_alias;
}

/* --------------------------------------------------------------------------
 * The offload bundle
 * ------------------------------------------------------------------------ */

static int read_u64(const uint8_t* base, size_t base_bytes, size_t offset, uint64_t* out)
{
    if (offset + 8u > base_bytes) {
        return 0;
    }
    memcpy(out, base + offset, 8);
    return 1;
}

/* The target identifier inside a bundle entry name. The name is
 * "<kind>-<triple>-<target id>", the triple is "amdgcn-amd-amdhsa-" with an empty
 * environment, and a target id may carry feature suffixes after a colon. A reader
 * cannot split on '-', because "gfx10-1-generic" holds two of them. */
static int bundle_target(const char* id, uint32_t id_bytes, const char** target,
                         uint32_t* target_bytes)
{
    static const char kTriple[] = "amdgcn-amd-amdhsa";
    const uint32_t    triple_bytes = (uint32_t)(sizeof(kTriple) - 1u);
    uint32_t          i;

    if (id_bytes <= triple_bytes) {
        return 0;
    }
    for (i = 0; i + triple_bytes <= id_bytes; i++) {
        if (memcmp(id + i, kTriple, triple_bytes) == 0) {
            uint32_t at = i + triple_bytes;
            uint32_t end;
            while (at < id_bytes && id[at] == '-') {
                at++;
            }
            if (at >= id_bytes) {
                return 0;
            }
            end = at;
            while (end < id_bytes && id[end] != ':') {
                end++;
            }
            *target = id + at;
            *target_bytes = end - at;
            return 1;
        }
    }
    return 0;
}

static int id_starts_with_hip(const char* id, uint32_t id_bytes)
{
    static const char kHip[] = "hip-";
    static const char kHipV4[] = "hipv4-";
    if (id_bytes >= 4u && memcmp(id, kHip, 4) == 0) {
        return 1;
    }
    if (id_bytes >= 6u && memcmp(id, kHipV4, 6) == 0) {
        return 1;
    }
    return 0;
}

static int text_is(const char* text, uint32_t text_bytes, const char* wanted)
{
    const size_t wanted_bytes = strlen(wanted);
    return wanted_bytes == (size_t)text_bytes && memcmp(text, wanted, wanted_bytes) == 0;
}

bc250hsa_status bc250hsa_unbundle(const void* fatbin, size_t fatbin_bytes,
                                  const char* target_id, const void** image,
                                  size_t* image_bytes)
{
    const uint8_t* base = (const uint8_t*)fatbin;
    uint64_t       entry_count = 0;
    size_t         at;
    uint64_t       index;
    const uint8_t* best = NULL;
    uint64_t       best_bytes = 0;
    int            best_is_exact = 0;

    if (fatbin == NULL || image == NULL || image_bytes == NULL) {
        return BC250HSA_EINVAL;
    }
    if (target_id == NULL) {
        target_id = "gfx1013";
    }
    *image = NULL;
    *image_bytes = 0;

    if (fatbin_bytes >= 4u && memcmp(base, BC250HSA_BUNDLE_COMPRESSED_MAGIC, 4) == 0) {
        bc250hsa_log(BC250HSA_LOG_ERROR,
                     "compressed offload bundle (CCOB); rebuild without --offload-compress");
        return BC250HSA_ECOMPRESSEDBUNDLE;
    }
    if (fatbin_bytes < BC250HSA_BUNDLE_MAGIC_BYTES + 8u ||
        memcmp(base, BC250HSA_BUNDLE_MAGIC, BC250HSA_BUNDLE_MAGIC_BYTES) != 0) {
        return BC250HSA_EBADBUNDLE;
    }
    if (!read_u64(base, fatbin_bytes, BC250HSA_BUNDLE_MAGIC_BYTES, &entry_count)) {
        return BC250HSA_EBADBUNDLE;
    }
    /* One entry costs 24 header bytes at least, so a count that cannot fit is a
     * malformed header rather than a very large bundle. */
    if (entry_count > fatbin_bytes / 24u) {
        return BC250HSA_EBADBUNDLE;
    }

    at = BC250HSA_BUNDLE_MAGIC_BYTES + 8u;
    for (index = 0; index < entry_count; index++) {
        uint64_t    offset = 0;
        uint64_t    size = 0;
        uint64_t    id_bytes = 0;
        const char* id;
        const char* target;
        uint32_t    target_bytes;
        int         exact;

        if (!read_u64(base, fatbin_bytes, at + 0u, &offset) ||
            !read_u64(base, fatbin_bytes, at + 8u, &size) ||
            !read_u64(base, fatbin_bytes, at + 16u, &id_bytes)) {
            return BC250HSA_EBADBUNDLE;
        }
        at += 24u;
        if (id_bytes > 0xFFFFu || at + id_bytes > fatbin_bytes) {
            return BC250HSA_EBADBUNDLE;
        }
        id = (const char*)(base + at);
        at += (size_t)id_bytes;

        /* Trap 1 of the design: the host entry has size 0. Trap 2: it has the same
         * offset as the device entry, so nothing may key an entry by its offset.
         * Trap 3: its identifier names a fixed placeholder host triple even on a
         * Windows compile, so nothing may match on the host triple. */
        if (size == 0u) {
            continue;
        }
        if (offset > fatbin_bytes || size > fatbin_bytes - offset) {
            return BC250HSA_EBADBUNDLE;
        }
        if (!id_starts_with_hip(id, (uint32_t)id_bytes)) {
            continue;
        }
        if (!bundle_target(id, (uint32_t)id_bytes, &target, &target_bytes)) {
            continue;
        }
        exact = text_is(target, target_bytes, target_id);
        if (!exact && !text_is(target, target_bytes, "gfx10-1-generic")) {
            continue;
        }
        if (size < 4u || memcmp(base + offset, "\177ELF", 4) != 0) {
            return BC250HSA_EBADBUNDLE;
        }
        if (best == NULL || (exact && !best_is_exact)) {
            best = base + offset;
            best_bytes = size;
            best_is_exact = exact;
        }
    }
    if (best == NULL) {
        return BC250HSA_ENOTFOUND;
    }
    *image = best;
    *image_bytes = (size_t)best_bytes;
    return BC250HSA_OK;
}

/* --------------------------------------------------------------------------
 * The ELF code object
 * ------------------------------------------------------------------------ */

typedef struct elf_view {
    const uint8_t*             bytes;
    size_t                     byte_count;
    const bc250hsa_elf64_ehdr* eh;
} elf_view;

static int in_file(const elf_view* v, uint64_t offset, uint64_t length)
{
    return offset <= v->byte_count && length <= (uint64_t)v->byte_count - offset;
}

static const bc250hsa_elf64_phdr* phdr_at(const elf_view* v, uint32_t index)
{
    const uint64_t offset = v->eh->e_phoff + (uint64_t)index * v->eh->e_phentsize;
    if (!in_file(v, offset, sizeof(bc250hsa_elf64_phdr))) {
        return NULL;
    }
    return (const bc250hsa_elf64_phdr*)(v->bytes + offset);
}

static const bc250hsa_elf64_shdr* shdr_at(const elf_view* v, uint32_t index)
{
    const uint64_t offset = v->eh->e_shoff + (uint64_t)index * v->eh->e_shentsize;
    if (!in_file(v, offset, sizeof(bc250hsa_elf64_shdr))) {
        return NULL;
    }
    return (const bc250hsa_elf64_shdr*)(v->bytes + offset);
}

static bc250hsa_status check_header(const elf_view* v, int gfx1103)
{
    const bc250hsa_elf64_ehdr* eh = v->eh;
    uint32_t                   mach;

    if (memcmp(eh->e_ident, "\177ELF", 4) != 0 ||
        eh->e_ident[BC250HSA_EI_CLASS] != BC250HSA_ELFCLASS64 ||
        eh->e_ident[BC250HSA_EI_DATA] != BC250HSA_ELFDATA2LSB ||
        eh->e_ident[BC250HSA_EI_OSABI] != BC250HSA_ELFOSABI_AMDGPU_HSA ||
        eh->e_machine != BC250HSA_EM_AMDGPU) {
        return BC250HSA_EBADELF;
    }
    if (eh->e_phentsize != (uint16_t)sizeof(bc250hsa_elf64_phdr) ||
        (eh->e_shnum != 0u && eh->e_shentsize != (uint16_t)sizeof(bc250hsa_elf64_shdr))) {
        return BC250HSA_EBADELF;
    }
    if (eh->e_ident[BC250HSA_EI_ABIVERSION] != BC250HSA_ELFABIVERSION_AMDGPU_HSA_V5 &&
        eh->e_ident[BC250HSA_EI_ABIVERSION] != BC250HSA_ELFABIVERSION_AMDGPU_HSA_V6) {
        return BC250HSA_EBADABIVERSION;
    }
    if (gfx1103) {
        return eh->e_flags == 0x44u && !bc250hsa_target_alias_get() &&
               eh->e_ident[BC250HSA_EI_ABIVERSION] == BC250HSA_ELFABIVERSION_AMDGPU_HSA_V5
                   ? BC250HSA_OK : BC250HSA_EWRONGTARGET;
    }
    mach = eh->e_flags & BC250HSA_EF_AMDGPU_MACH;
    if (mach == BC250HSA_EF_AMDGPU_MACH_AMDGCN_GFX1010 &&
        (bc250hsa_target_alias_get() & BC250HSA_TARGET_ALIAS_GFX1010) != 0u) {
        bc250hsa_log(BC250HSA_LOG_INFO, "code object for gfx1010 loads on gfx1013 under the alias");
        return BC250HSA_OK;
    }
    if (mach != BC250HSA_EF_AMDGPU_MACH_AMDGCN_GFX1013 &&
        mach != BC250HSA_EF_AMDGPU_MACH_AMDGCN_GFX10_1_GENERIC) {
        bc250hsa_log(BC250HSA_LOG_ERROR, "code object e_flags mach 0x%03x is not gfx1013", mach);
        return BC250HSA_EWRONGTARGET;
    }
    return BC250HSA_OK;
}

/* The one NT_AMDGPU_METADATA note, from the section headers when they exist and from
 * the PT_NOTE segment otherwise. */
static bc250hsa_status find_metadata(const elf_view* v, const uint8_t** note,
                                     size_t* note_bytes)
{
    static const char kOwner[] = BC250HSA_NOTE_OWNER_AMDGPU;
    uint32_t          pass;

    *note = NULL;
    *note_bytes = 0;
    for (pass = 0; pass < 2u; pass++) {
        uint64_t area_offset = 0;
        uint64_t area_bytes = 0;
        uint32_t index;
        uint32_t count = (pass == 0u) ? v->eh->e_shnum : v->eh->e_phnum;

        for (index = 0; index < count; index++) {
            uint64_t at;

            if (pass == 0u) {
                const bc250hsa_elf64_shdr* sh = shdr_at(v, index);
                if (sh == NULL || sh->sh_type != BC250HSA_SHT_NOTE) {
                    continue;
                }
                area_offset = sh->sh_offset;
                area_bytes = sh->sh_size;
            } else {
                const bc250hsa_elf64_phdr* ph = phdr_at(v, index);
                if (ph == NULL || ph->p_type != BC250HSA_PT_NOTE) {
                    continue;
                }
                area_offset = ph->p_offset;
                area_bytes = ph->p_filesz;
            }
            if (!in_file(v, area_offset, area_bytes)) {
                return BC250HSA_EBADELF;
            }
            at = 0;
            while (at + 12u <= area_bytes) {
                uint32_t name_bytes;
                uint32_t desc_bytes;
                uint32_t type;
                uint64_t name_at;
                uint64_t desc_at;

                memcpy(&name_bytes, v->bytes + area_offset + at + 0u, 4);
                memcpy(&desc_bytes, v->bytes + area_offset + at + 4u, 4);
                memcpy(&type, v->bytes + area_offset + at + 8u, 4);
                name_at = at + 12u;
                desc_at = name_at + bc250hsa_align_up_u64(name_bytes, 4u);
                if (desc_at + desc_bytes > area_bytes) {
                    break;
                }
                if (type == BC250HSA_NT_AMDGPU_METADATA &&
                    name_bytes >= sizeof(kOwner) - 1u &&
                    memcmp(v->bytes + area_offset + name_at, kOwner, sizeof(kOwner) - 1u) == 0) {
                    *note = v->bytes + area_offset + desc_at;
                    *note_bytes = desc_bytes;
                    return BC250HSA_OK;
                }
                at = desc_at + bc250hsa_align_up_u64(desc_bytes, 4u);
            }
        }
        if (*note != NULL) {
            break;
        }
    }
    return BC250HSA_EBADMETADATA;
}

static void module_free_contents(struct bc250hsa_module* mod)
{
    uint32_t i;

    if (mod->kernels != NULL) {
        for (i = 0; i < mod->kernel_count; i++) {
            free(mod->kernels[i].name);
            free(mod->kernels[i].symbol);
            free(mod->kernels[i].args);
        }
        free(mod->kernels);
        mod->kernels = NULL;
    }
    free(mod->dynsym);
    mod->dynsym = NULL;
    free(mod->dynstr);
    mod->dynstr = NULL;
    if (mod->image.opaque != NULL || mod->image.va != 0u) {
        if (mod->alloc.free != NULL) {
            mod->alloc.free(mod->alloc.ctx, &mod->image);
        }
        memset(&mod->image, 0, sizeof(mod->image));
    }
}

static bc250hsa_status copy_dynsym(const elf_view* v, struct bc250hsa_module* mod)
{
    uint32_t index;

    for (index = 0; index < v->eh->e_shnum; index++) {
        const bc250hsa_elf64_shdr* sh = shdr_at(v, index);
        const bc250hsa_elf64_shdr* str;

        if (sh == NULL || sh->sh_type != BC250HSA_SHT_DYNSYM) {
            continue;
        }
        if (sh->sh_entsize != sizeof(bc250hsa_elf64_sym) || !in_file(v, sh->sh_offset, sh->sh_size)) {
            return BC250HSA_EBADELF;
        }
        if (sh->sh_link >= v->eh->e_shnum) {
            return BC250HSA_EBADELF;
        }
        str = shdr_at(v, sh->sh_link);
        if (str == NULL || str->sh_type != BC250HSA_SHT_STRTAB ||
            !in_file(v, str->sh_offset, str->sh_size)) {
            return BC250HSA_EBADELF;
        }
        mod->dynsym = (uint8_t*)malloc((size_t)sh->sh_size);
        mod->dynstr = (char*)malloc((size_t)str->sh_size + 1u);
        if (mod->dynsym == NULL || mod->dynstr == NULL) {
            return BC250HSA_ENOMEM;
        }
        memcpy(mod->dynsym, v->bytes + sh->sh_offset, (size_t)sh->sh_size);
        memcpy(mod->dynstr, v->bytes + str->sh_offset, (size_t)str->sh_size);
        mod->dynstr[str->sh_size] = '\0';
        mod->dynsym_bytes = (size_t)sh->sh_size;
        mod->dynstr_bytes = (size_t)str->sh_size + 1u;
        return BC250HSA_OK;
    }
    return BC250HSA_EBADELF;
}

static int lookup_dynsym(const struct bc250hsa_module* mod, const char* name,
                         uint64_t* value, uint64_t* bytes)
{
    const size_t count = mod->dynsym_bytes / sizeof(bc250hsa_elf64_sym);
    size_t       i;

    for (i = 0; i < count; i++) {
        bc250hsa_elf64_sym sym;
        memcpy(&sym, mod->dynsym + i * sizeof(sym), sizeof(sym));
        if (sym.st_name == 0u || (size_t)sym.st_name >= mod->dynstr_bytes) {
            continue;
        }
        if (strcmp(mod->dynstr + sym.st_name, name) == 0) {
            *value = sym.st_value;
            *bytes = sym.st_size;
            return 1;
        }
    }
    return 0;
}

/* Symbol `index` of the symbol table that the relocation section `rela` links to. */
static int rela_symbol(const elf_view* v, const bc250hsa_elf64_shdr* rela, uint32_t index,
                       bc250hsa_elf64_sym* out)
{
    const bc250hsa_elf64_shdr* tab;

    if (index == 0u || rela->sh_link >= v->eh->e_shnum) {
        return 0;
    }
    tab = shdr_at(v, rela->sh_link);
    if (tab == NULL || tab->sh_type != BC250HSA_SHT_DYNSYM ||
        tab->sh_entsize != sizeof(bc250hsa_elf64_sym) || !in_file(v, tab->sh_offset, tab->sh_size) ||
        (uint64_t)index >= tab->sh_size / sizeof(bc250hsa_elf64_sym)) {
        return 0;
    }
    memcpy(out, v->bytes + tab->sh_offset + (uint64_t)index * sizeof(*out), sizeof(*out));
    return 1;
}

static bc250hsa_status apply_relocations(const elf_view* v, struct bc250hsa_module* mod,
                                        uint64_t bias)
{
    uint8_t* host = (uint8_t*)mod->image.host;
    uint32_t index;

    for (index = 0; index < v->eh->e_shnum; index++) {
        const bc250hsa_elf64_shdr* sh = shdr_at(v, index);
        uint64_t                   count;
        uint64_t                   i;

        if (sh == NULL || sh->sh_type != BC250HSA_SHT_RELA) {
            continue;
        }
        if (sh->sh_entsize != sizeof(bc250hsa_elf64_rela) ||
            !in_file(v, sh->sh_offset, sh->sh_size)) {
            return BC250HSA_EBADELF;
        }
        count = sh->sh_size / sizeof(bc250hsa_elf64_rela);
        for (i = 0; i < count; i++) {
            bc250hsa_elf64_rela rel;
            uint64_t            value;
            uint64_t            where;
            uint32_t            type;
            uint32_t            sym_index;

            memcpy(&rel, v->bytes + sh->sh_offset + i * sizeof(rel), sizeof(rel));
            type = BC250HSA_ELF64_R_TYPE(rel.r_info);
            sym_index = BC250HSA_ELF64_R_SYM(rel.r_info);
            if (type == BC250HSA_R_AMDGPU_RELATIVE64) {
                /* A RELATIVE64 record that names a symbol is an unresolved external
                 * from a -fgpu-rdc build with no device link step. */
                if (sym_index != 0u) {
                    bc250hsa_log(BC250HSA_LOG_ERROR,
                                 "relocation names symbol %u: the object is not device linked",
                                 sym_index);
                    return BC250HSA_EBADRELOC;
                }
                value = bias + (uint64_t)rel.r_addend;   /* B + A */
            } else if (type == BC250HSA_R_AMDGPU_ABS64) {
                bc250hsa_elf64_sym sym;
                /* S + A. Only a symbol that the object defines itself: there is no
                 * other object to take an undefined one from. */
                if (!rela_symbol(v, sh, sym_index, &sym) || sym.st_shndx == BC250HSA_SHN_UNDEF) {
                    bc250hsa_log(BC250HSA_LOG_ERROR,
                                 "R_AMDGPU_ABS64 names symbol %u, which the object does not define",
                                 sym_index);
                    return BC250HSA_EBADRELOC;
                }
                if (sym.st_value < mod->lowest_vaddr ||
                    sym.st_value - mod->lowest_vaddr > mod->image.bytes) {
                    return BC250HSA_EBADRELOC;
                }
                value = bias + sym.st_value + (uint64_t)rel.r_addend;
            } else {
                bc250hsa_log(BC250HSA_LOG_ERROR,
                             "relocation type %u is not R_AMDGPU_RELATIVE64 or R_AMDGPU_ABS64",
                             type);
                return BC250HSA_EBADRELOC;
            }
            if (rel.r_offset < mod->lowest_vaddr) {
                return BC250HSA_EBADRELOC;
            }
            where = rel.r_offset - mod->lowest_vaddr;
            if (where + 8u > mod->image.bytes) {
                return BC250HSA_EBADRELOC;
            }
            memcpy(host + where, &value, 8);
        }
    }
    return BC250HSA_OK;
}

/* A boolean is valid for other metadata fields, but not for either
 * integer in the Phoenix version pair. */
static int gfx1103_version_part(bc250hsa_mp_reader* r, uint64_t expected)
{
    bc250hsa_mp_value v;
    uint64_t value;
    return bc250hsa_mp_next(r, &v) &&
           (v.kind == BC250HSA_MP_UINT || v.kind == BC250HSA_MP_INT) &&
           bc250hsa_mp_as_u64(&v, &value) && value == expected;
}

/* Check the target before allocating executable memory. V5 has metadata
 * version 1.2. The trial object has no feature suffix or feature bits. */
static int gfx1103_note(const uint8_t* note, size_t bytes)
{
    bc250hsa_mp_reader r;
    bc250hsa_mp_value root, key, v;
    uint32_t i;
    int target = 0, version = 0;

    bc250hsa_mp_init(&r, note, bytes);
    if (!bc250hsa_mp_next(&r, &root) || root.kind != BC250HSA_MP_MAP) { return 0; }
    for (i = 0; i < root.as.count; ++i) {
        if (!bc250hsa_mp_next(&r, &key) || key.kind != BC250HSA_MP_STR) { return 0; }
        if (bc250hsa_mp_str_is(&key, "amdhsa.target")) {
            if (target || !bc250hsa_mp_next(&r, &v) || v.kind != BC250HSA_MP_STR ||
                !bc250hsa_mp_str_is(&v, "amdgcn-amd-amdhsa--gfx1103")) { return 0; }
            target = 1;
        } else if (bc250hsa_mp_str_is(&key, "amdhsa.version")) {
            if (version || !bc250hsa_mp_next(&r, &v) || v.kind != BC250HSA_MP_ARRAY ||
                v.as.count != 2u || !gfx1103_version_part(&r, 1u) || !gfx1103_version_part(&r, 2u)) {
                return 0;
            }
            version = 1;
        } else if (!bc250hsa_mp_skip(&r)) {
            return 0;
        }
    }
    return target && version && !r.failed && r.at == r.end;
}

static int trial_kernel(const bc250hsa_kernel* k)
{
    uint32_t i;
    if (!k->name || strcmp(k->name, "vadd") || k->arg_count != 4u ||
        k->explicit_arg_count != 4u || !k->args || k->kernarg_bytes != 28u ||
        k->wave_size != 32u || k->uses_dynamic_stack || k->group_segment_bytes ||
        k->private_segment_bytes || k->user_sgpr_count != 2u ||
        k->kernel_code_properties != (BC250HSA_KCP_WAVEFRONT_SIZE32 | BC250HSA_KCP_KERNARG_SEGMENT_PTR)) {
        return 0;
    }
    for (i = 0; i < 4u; ++i) {
        if (k->args[i].offset != i * 8u || k->args[i].size != (i == 3u ? 4u : 8u) ||
            (i < 3u && k->args[i].address_space != BC250HSA_AS_GLOBAL) ||
            k->args[i].kind != (i == 3u ? BC250HSA_ARG_BY_VALUE : BC250HSA_ARG_GLOBAL_BUFFER)) {
            return 0;
        }
    }
    return 1;
}

static bc250hsa_status load_image(int gfx1103, const bc250hsa_allocator* alloc, const void* image,
                                  size_t image_bytes, struct bc250hsa_module** out)
{
    elf_view                v;
    struct bc250hsa_module* mod;
    bc250hsa_status         status;
    uint64_t                lowest = UINT64_MAX;
    uint64_t                highest = 0;
    uint64_t                span;
    uint64_t                bias;
    uint32_t                index;
    const uint8_t*          note = NULL;
    size_t                  note_bytes = 0;
    int                      any_load = 0;

    if (alloc == NULL || alloc->alloc == NULL || alloc->free == NULL || image == NULL ||
        out == NULL) {
        return BC250HSA_EINVAL;
    }
    *out = NULL;
    if (image_bytes < sizeof(bc250hsa_elf64_ehdr)) {
        return BC250HSA_EBADELF;
    }
    v.bytes = (const uint8_t*)image;
    v.byte_count = image_bytes;
    v.eh = (const bc250hsa_elf64_ehdr*)image;
    status = check_header(&v, gfx1103);
    if (gfx1103 && status == BC250HSA_OK) {
        status = find_metadata(&v, &note, &note_bytes);
        if (status == BC250HSA_OK && !gfx1103_note(note, note_bytes)) {
            return BC250HSA_EBADMETADATA;
        }
    }
    if (status != BC250HSA_OK) {
        return status;
    }

    for (index = 0; index < v.eh->e_phnum; index++) {
        const bc250hsa_elf64_phdr* ph = phdr_at(&v, index);
        uint64_t                    segment_end;
        if (ph == NULL) {
            return BC250HSA_EBADELF;
        }
        if (ph->p_type != BC250HSA_PT_LOAD) {
            continue;
        }
        if (!in_file(&v, ph->p_offset, ph->p_filesz) || ph->p_filesz > ph->p_memsz ||
            ph->p_memsz > UINT64_MAX - ph->p_vaddr) {
            return BC250HSA_EBADELF;
        }
        segment_end = ph->p_vaddr + ph->p_memsz;
        if (ph->p_vaddr < lowest) {
            lowest = ph->p_vaddr;
        }
        if (segment_end > highest) {
            highest = segment_end;
        }
        any_load = 1;
    }
    if (!any_load || highest <= lowest) {
        return BC250HSA_EBADELF;
    }
    span = highest - lowest;
    if (span > UINT64_MAX - 4095u) {
        return BC250HSA_EBADELF;
    }
    span = bc250hsa_align_up_u64(span, 4096u);
    if ((uint64_t)(size_t)span != span) {
        return BC250HSA_EBADELF;
    }

    mod = (struct bc250hsa_module*)calloc(1, sizeof(*mod));
    if (mod == NULL) {
        return BC250HSA_ENOMEM;
    }
    mod->alloc = *alloc;
    mod->lowest_vaddr = lowest;

    status = alloc->alloc(alloc->ctx, span, 4096u, BC250HSA_MEM_EXEC, &mod->image);
    if (status != BC250HSA_OK) {
        free(mod);
        return status;
    }
    if (mod->image.host == NULL || mod->image.bytes < span) {
        module_free_contents(mod);
        free(mod);
        return BC250HSA_ENOMEM;
    }
    /* Step 4: copy p_filesz and zero the rest of p_memsz. The zero fill is not
     * optional: .bss and .relro_padding have p_filesz 0 and a non-zero p_memsz. */
    memset(mod->image.host, 0, (size_t)span);
    for (index = 0; index < v.eh->e_phnum; index++) {
        const bc250hsa_elf64_phdr* ph = phdr_at(&v, index);
        uint64_t                    offset;
        if (ph == NULL || ph->p_type != BC250HSA_PT_LOAD || ph->p_filesz == 0u) {
            continue;
        }
        if (ph->p_vaddr < lowest) {
            status = BC250HSA_EBADELF;
            goto failed;
        }
        offset = ph->p_vaddr - lowest;
        if (offset > span || ph->p_filesz > span - offset) {
            status = BC250HSA_EBADELF;
            goto failed;
        }
        memcpy((uint8_t*)mod->image.host + offset, v.bytes + ph->p_offset,
               (size_t)ph->p_filesz);
    }

    bias = mod->image.va - lowest;
    status = apply_relocations(&v, mod, bias);
    if (status != BC250HSA_OK) {
        goto failed;
    }
    status = find_metadata(&v, &note, &note_bytes);
    if (status != BC250HSA_OK) {
        goto failed;
    }
    status = bc250hsa_metadata_parse(note, note_bytes, mod);
    if (status != BC250HSA_OK) {
        goto failed;
    }
    status = copy_dynsym(&v, mod);
    if (status != BC250HSA_OK) {
        goto failed;
    }

    for (index = 0; index < mod->kernel_count; index++) {
        bc250hsa_kernel_internal* k = &mod->kernels[index];
        uint64_t                  symbol_value = 0;
        uint64_t                  symbol_bytes = 0;
        uint64_t                  where;

        if (!lookup_dynsym(mod, k->symbol, &symbol_value, &symbol_bytes)) {
            bc250hsa_log(BC250HSA_LOG_ERROR, "kernel descriptor symbol %s is not in .dynsym",
                         k->symbol);
            status = BC250HSA_ENOTFOUND;
            goto failed;
        }
        if (symbol_bytes != 64u || symbol_value < lowest) {
            status = BC250HSA_EBADELF;
            goto failed;
        }
        where = symbol_value - lowest;
        if (where + 64u > mod->image.bytes) {
            status = BC250HSA_EBADELF;
            goto failed;
        }
        status = bc250hsa_descriptor_read((const uint8_t*)mod->image.host + where, 64u, k);
        if (status != BC250HSA_OK) {
            goto failed;
        }
        k->pub.descriptor_va = mod->image.va + where;
        k->pub.entry_va = k->pub.descriptor_va + k->descriptor.kernel_code_entry_byte_offset;
        if (k->pub.entry_va < mod->image.va ||
            k->pub.entry_va >= mod->image.va + mod->image.bytes) {
            status = BC250HSA_EBADELF;
            goto failed;
        }
        /* COMPUTE_PGM_LO takes the entry address shifted right by 8, so the low
         * eight bits are not in the register at all. */
        if ((k->pub.entry_va & 0xFFu) != 0u) {
            status = BC250HSA_EBADELF;
            goto failed;
        }
    }

    if (gfx1103) {
        if (mod->kernel_count != 1u || !trial_kernel(&mod->kernels[0].pub)) {
            status = BC250HSA_EUNSUPPORTED;
            goto failed;
        }
        mod->kernels[0].pub.reserved = 0x44u;
    }
    bc250hsa_count_add(BC250HSA_C_MODULES_LOADED, 1u);
    *out = mod;
    return BC250HSA_OK;

failed:
    module_free_contents(mod);
    free(mod);
    return status;
}

bc250hsa_status bc250hsa_module_load_alloc(const bc250hsa_allocator* alloc, const void* image,
                                           size_t image_bytes, struct bc250hsa_module** out)
{
    return load_image(0, alloc, image, image_bytes, out);
}

bc250hsa_status bc250hsa_load_gfx1103(const bc250hsa_allocator* alloc, const void* image,
                                       size_t image_bytes, struct bc250hsa_module** out)
{
    return load_image(1, alloc, image, image_bytes, out);
}

void bc250hsa_module_unload(struct bc250hsa_module* mod)
{
    if (mod == NULL) {
        return;
    }
    if (mod->detach) { mod->detach(mod); }
    module_free_contents(mod);
    free(mod);
}

uint32_t bc250hsa_module_kernel_count(const struct bc250hsa_module* mod)
{
    return (mod == NULL) ? 0u : mod->kernel_count;
}

const bc250hsa_kernel* bc250hsa_module_kernel_at(const struct bc250hsa_module* mod,
                                                 uint32_t index)
{
    if (mod == NULL || index >= mod->kernel_count) {
        return NULL;
    }
    return &mod->kernels[index].pub;
}

const bc250hsa_kernel* bc250hsa_module_kernel_by_name(const struct bc250hsa_module* mod,
                                                      const char* name)
{
    uint32_t i;

    if (mod == NULL || name == NULL) {
        return NULL;
    }
    for (i = 0; i < mod->kernel_count; i++) {
        if (mod->kernels[i].name != NULL && strcmp(mod->kernels[i].name, name) == 0) {
            return &mod->kernels[i].pub;
        }
    }
    return NULL;
}

bc250hsa_status bc250hsa_module_symbol(const struct bc250hsa_module* mod, const char* name,
                                       uint64_t* va, uint64_t* bytes)
{
    uint64_t value = 0;
    uint64_t size = 0;

    if (mod == NULL || name == NULL || va == NULL || bytes == NULL) {
        return BC250HSA_EINVAL;
    }
    if (!lookup_dynsym(mod, name, &value, &size)) {
        return BC250HSA_ENOTFOUND;
    }
    if (value < mod->lowest_vaddr) {
        return BC250HSA_EBADELF;
    }
    *va = mod->image.va + (value - mod->lowest_vaddr);
    *bytes = size;
    return BC250HSA_OK;
}

bc250hsa_status bc250hsa_module_range(const struct bc250hsa_module* mod, uint64_t* va,
                                      uint64_t* bytes)
{
    if (mod == NULL || va == NULL || bytes == NULL) {
        return BC250HSA_EINVAL;
    }
    *va = mod->image.va;
    *bytes = mod->image.bytes;
    return BC250HSA_OK;
}
