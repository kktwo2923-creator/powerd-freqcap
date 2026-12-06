/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "fps_probe.h"

#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Only single-buffer Surface entry points with known signatures. Do not
 * count the wrappers for intermediate stages, dequeue, or batch calls. */
static int symbol_score(const char *name)
{
    static const struct { const char *name; int score; } known[] = {
        {"_ZN7android7Surface19queueBufferInternalEP13ANativeWindowP19ANativeWindowBufferi", 100},
        {"_ZN7android7Surface16hook_queueBufferEP13ANativeWindowP19ANativeWindowBufferi", 95},
        {"_ZN7android7Surface11queueBufferEP19ANativeWindowBufferiPNS_24SurfaceQueueBufferOutputE", 91},
        {"_ZN7android7Surface11queueBufferEP19ANativeWindowBufferi", 90},
        {"_ZN7android7Surface11queueBufferERKNS_2spINS_13GraphicBufferEEERKNS1_INS_5FenceEEEPNS_24SurfaceQueueBufferOutputE", 85},
        {"_ZN7android7Surface11queueBufferERKNS_2spINS_13GraphicBufferEEERKNS_23SurfaceQueueBufferInputEPNS_24SurfaceQueueBufferOutputE", 84},
        {"_ZN7android7Surface15queueBufferImplERKNS_2spINS_13GraphicBufferEEERKNS1_INS_5FenceEEEPKNS_23SurfaceQueueBufferInputEPNS_24SurfaceQueueBufferOutputE", 80},
    };
    for (size_t i = 0; i < sizeof known / sizeof known[0]; ++i)
        if (!strcmp(name, known[i].name)) return known[i].score;
    return 0;
}

static int range(uint64_t off, uint64_t len, size_t size)
{
    return off <= size && len <= size - off;
}

static int executable_offset(const unsigned char *data, size_t len, const Elf64_Ehdr *eh,
                             uint64_t addr, uint64_t *off)
{
    if (addr & 3) return 0;
    for (size_t i = 0; i < eh->e_phnum; ++i) {
        Elf64_Phdr p;
        memcpy(&p, data + eh->e_phoff + i * sizeof p, sizeof p);
        if (p.p_type != PT_LOAD || !(p.p_flags & PF_X) || p.p_filesz > p.p_memsz ||
            !range(p.p_offset, p.p_filesz, len) || addr < p.p_vaddr) continue;
        uint64_t delta = addr - p.p_vaddr;
        if (delta > p.p_filesz || p.p_filesz - delta < 4 || ((p.p_offset + delta) & 3)) continue;
        *off = p.p_offset + delta;
        return 1;
    }
    return 0;
}

static int compare_symbols(const struct fps_symbol *a, const struct fps_symbol *b)
{
    if (a->score != b->score) return b->score - a->score;
    return (a->off > b->off) - (a->off < b->off);
}

static void add_symbol(struct fps_symbol *out, int max, int *n, const struct fps_symbol *s)
{
    int i = 0;
    while (i < *n && out[i].off != s->off) ++i;
    if (i < *n) {
        if (compare_symbols(s, &out[i]) >= 0) return;
    } else if (*n < max) {
        ++*n;
    } else {
        i = max - 1;
        if (compare_symbols(s, &out[i]) >= 0) return;
    }
    while (i > 0 && compare_symbols(s, &out[i - 1]) < 0) {
        out[i] = out[i - 1];
        --i;
    }
    out[i] = *s;
}

static int parse(const unsigned char *data, size_t size, struct fps_symbol *out, int max)
{
    Elf64_Ehdr e;
    if (size < sizeof e) goto bad;
    memcpy(&e, data, sizeof e);
    if (memcmp(e.e_ident, ELFMAG, SELFMAG) || e.e_ident[EI_VERSION] != EV_CURRENT ||
        e.e_ident[EI_DATA] != ELFDATA2LSB) goto bad;
    if (e.e_ident[EI_CLASS] != ELFCLASS64 || e.e_machine != EM_AARCH64) {
        errno = ENOTSUP;
        return -1;
    }
    if (e.e_version != EV_CURRENT || e.e_ehsize != sizeof e ||
        (e.e_type != ET_DYN && e.e_type != ET_EXEC) ||
        e.e_phentsize != sizeof(Elf64_Phdr) || !e.e_phnum || e.e_phnum == PN_XNUM ||
        !range(e.e_phoff, (uint64_t)e.e_phnum * sizeof(Elf64_Phdr), size)) goto bad;
    if (!e.e_shoff && !e.e_shnum) return 0; /* no section/symbol table */
    if (!e.e_shoff || e.e_shentsize != sizeof(Elf64_Shdr) || !e.e_shnum ||
        !range(e.e_shoff, (uint64_t)e.e_shnum * sizeof(Elf64_Shdr), size)) goto bad;

    int n = 0;
    for (size_t i = 0; i < e.e_shnum; ++i) {
        Elf64_Shdr s, str;
        memcpy(&s, data + e.e_shoff + i * sizeof s, sizeof s);
        if (s.sh_type != SHT_DYNSYM && s.sh_type != SHT_SYMTAB) continue;
        if (s.sh_link >= e.e_shnum || s.sh_entsize != sizeof(Elf64_Sym) ||
            s.sh_size % sizeof(Elf64_Sym) || !range(s.sh_offset, s.sh_size, size)) goto bad;
        memcpy(&str, data + e.e_shoff + s.sh_link * sizeof str, sizeof str);
        if (str.sh_type != SHT_STRTAB || !range(str.sh_offset, str.sh_size, size)) goto bad;
        for (size_t j = 0; j < s.sh_size / sizeof(Elf64_Sym); ++j) {
            Elf64_Sym sym;
            memcpy(&sym, data + s.sh_offset + j * sizeof sym, sizeof sym);
            if (ELF64_ST_TYPE(sym.st_info) != STT_FUNC || sym.st_shndx == SHN_UNDEF ||
                sym.st_shndx >= e.e_shnum || !sym.st_name || sym.st_name >= str.sh_size) continue;
            const char *name = (const char *)data + str.sh_offset + sym.st_name;
            const size_t avail = (size_t)(str.sh_size - sym.st_name);
            struct fps_symbol candidate = {0};
            const size_t limit = avail < sizeof candidate.name ? avail : sizeof candidate.name;
            const char *end = memchr(name, 0, limit);
            if (!end || !(candidate.score = symbol_score(name)) ||
                !executable_offset(data, size, &e, sym.st_value, &candidate.off)) continue;
            memcpy(candidate.name, name, (size_t)(end - name) + 1);
            add_symbol(out, max, &n, &candidate);
        }
    }
    return n;
bad:
    errno = ENOEXEC;
    return -1;
}

int fps_symbols(const char *path, struct fps_symbol *out, int max)
{
    if (!path || !out || max <= 0) { errno = EINVAL; return -1; }
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return -1;
    struct stat st;
    int err = 0, res = -1;
    unsigned char *data = NULL;
    if (fstat(fd, &st) < 0) { err = errno; goto end; }
    if (!S_ISREG(st.st_mode) || st.st_size < (off_t)sizeof(Elf64_Ehdr)) { err = ENOEXEC; goto end; }
    if (st.st_size > 64 * 1024 * 1024) { err = EFBIG; goto end; }
    size_t size = (size_t)st.st_size;
    data = malloc(size);
    if (!data) { err = errno; goto end; }
    for (size_t done = 0; done < size;) {
        ssize_t n = read(fd, data + done, size - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { err = n ? errno : ENOEXEC; goto end; }
        done += (size_t)n;
    }
    res = parse(data, size, out, max);
    if (res < 0) err = errno;
end:
    free(data);
    close(fd);
    if (err) errno = err;
    return res;
}
