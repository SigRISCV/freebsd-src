/*-
 * CrypDom U-mode Two-Level Domain Loader for FreeBSD rtld-elf (RISC-V)
 *
 * Security & correctness invariants:
 *  - Executes 100% in U-mode with ZERO privileged CSR access.
 *  - Uses a temporary mmap-backed oid_pool tagged with SETOID; each logical object
 *    domain id in [1..id_count] gets a fresh non-zero 25-bit OID via SETOID(x0)
 *    stored into oid_pool[id] via SF.C (packing (oid << 39) != 0, distinct from
 *    canonical NULL 0).
 *  - 3-pass execution prevents any mprotect()/syscall from clobbering live
 *    ShadowRegs while oid_pool is active:
 *      Pass 1: Coalesce read-only target pages into contiguous ranges (never
 *              making executable segments writable -- strict W^X) and mprotect RW.
 *      Pass 2: Pure leaf/no-call loop: create oid_pool, encrypt all global,
 *              .rodata, .got, and TLS records via SF.D/SF.C with hoisted base
 *              addressing, zero oid_pool.
 *      Pass 3: munmap(oid_pool) and restore read-only page protections.
 */

#include <sys/param.h>
#include <sys/mman.h>
#include <sys/crypdom.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "rtld.h"
#include "crypdom_loader.h"

#ifdef __riscv

#define CRYPDOM_MAX_RO_RANGES 64

struct crypdom_ro_range {
	uintptr_t start;
	uintptr_t end; /* inclusive page address */
};

static inline void
cd_sf_d_fid(uintptr_t base_tagged, uint64_t val, uint8_t fid)
{
	switch (fid & 7U) {
	case 0: __asm__ __volatile__(".insn s 0x0b, 2, %0, 0(%1)" : : "r"(val), "r"(base_tagged) : "memory"); break;
	case 1: __asm__ __volatile__(".insn s 0x0b, 2, %0, 1(%1)" : : "r"(val), "r"(base_tagged) : "memory"); break;
	case 2: __asm__ __volatile__(".insn s 0x0b, 2, %0, 2(%1)" : : "r"(val), "r"(base_tagged) : "memory"); break;
	case 3: __asm__ __volatile__(".insn s 0x0b, 2, %0, 3(%1)" : : "r"(val), "r"(base_tagged) : "memory"); break;
	case 4: __asm__ __volatile__(".insn s 0x0b, 2, %0, 4(%1)" : : "r"(val), "r"(base_tagged) : "memory"); break;
	case 5: __asm__ __volatile__(".insn s 0x0b, 2, %0, 5(%1)" : : "r"(val), "r"(base_tagged) : "memory"); break;
	case 6: __asm__ __volatile__(".insn s 0x0b, 2, %0, 6(%1)" : : "r"(val), "r"(base_tagged) : "memory"); break;
	case 7: __asm__ __volatile__(".insn s 0x0b, 2, %0, 7(%1)" : : "r"(val), "r"(base_tagged) : "memory"); break;
	}
}

static inline void
cd_sf_c_fid(uintptr_t base_tagged, uintptr_t val_tagged, uint8_t fid)
{
	switch (fid & 7U) {
	case 0: __asm__ __volatile__(".insn s 0x0b, 3, %0, 0(%1)" : : "r"(val_tagged), "r"(base_tagged) : "memory"); break;
	case 1: __asm__ __volatile__(".insn s 0x0b, 3, %0, 1(%1)" : : "r"(val_tagged), "r"(base_tagged) : "memory"); break;
	case 2: __asm__ __volatile__(".insn s 0x0b, 3, %0, 2(%1)" : : "r"(val_tagged), "r"(base_tagged) : "memory"); break;
	case 3: __asm__ __volatile__(".insn s 0x0b, 3, %0, 3(%1)" : : "r"(val_tagged), "r"(base_tagged) : "memory"); break;
	case 4: __asm__ __volatile__(".insn s 0x0b, 3, %0, 4(%1)" : : "r"(val_tagged), "r"(base_tagged) : "memory"); break;
	case 5: __asm__ __volatile__(".insn s 0x0b, 3, %0, 5(%1)" : : "r"(val_tagged), "r"(base_tagged) : "memory"); break;
	case 6: __asm__ __volatile__(".insn s 0x0b, 3, %0, 6(%1)" : : "r"(val_tagged), "r"(base_tagged) : "memory"); break;
	case 7: __asm__ __volatile__(".insn s 0x0b, 3, %0, 7(%1)" : : "r"(val_tagged), "r"(base_tagged) : "memory"); break;
	}
}

static inline uintptr_t
cd_synth_from_pool(uintptr_t pool_base, uint32_t id, uintptr_t va)
{
	uintptr_t slot, oid_zero, raw_va, out;
	uint64_t off = (uint64_t)id * 8ULL;

	__asm__ __volatile__(
	    "add   %0, %4, %5\n\t"
	    ".insn i 0x0b, 1, %1, %0, 0\n\t"
	    ".insn r 0x5b, 0, 1, %2, %6, x0\n\t"
	    "add   %3, %1, %2\n\t"
	    : "=&r"(slot), "=&r"(oid_zero), "=&r"(raw_va), "=&r"(out)
	    : "r"(pool_base), "r"(off), "r"(va)
	    : "memory");
	return (out);
}

static inline uintptr_t
cd_synth_from_pc(uintptr_t va)
{
	uintptr_t pc_reg, pc_raw, raw_va, out;

	__asm__ __volatile__(
	    "auipc %0, 0\n\t"
	    ".insn r 0x5b, 0, 1, %1, %0, x0\n\t"
	    "sub   %0, %0, %1\n\t"
	    ".insn r 0x5b, 0, 1, %2, %4, x0\n\t"
	    "add   %3, %0, %2\n\t"
	    : "=&r"(pc_reg), "=&r"(pc_raw), "=&r"(raw_va), "=&r"(out)
	    : "r"(va));
	return (out);
}

static inline uintptr_t
cd_synth_from_tp(uintptr_t va)
{
	uintptr_t tp_zero, tp_raw, raw_va, out;

	__asm__ __volatile__(
	    ".insn r 0x5b, 0, 1, %1, tp, x0\n\t"
	    "sub   %0, tp, %1\n\t"
	    ".insn r 0x5b, 0, 1, %2, %4, x0\n\t"
	    "add   %3, %0, %2\n\t"
	    : "=&r"(tp_zero), "=&r"(tp_raw), "=&r"(raw_va), "=&r"(out)
	    : "r"(va));
	return (out);
}

static inline uintptr_t
cd_make_raw(uintptr_t va)
{
	uintptr_t out;
	__asm__ __volatile__(".insn r 0x5b, 0, 1, %0, %1, x0"
	    : "=r"(out) : "r"(va));
	return (out);
}

/*
 * Pass 2: Pure leaf / zero-call domain initialization engine.
 * Keeping pool_base live inside this single noinline function with ZERO
 * external calls guarantees ShadowReg[pool_base] is never clobbered.
 */
static __attribute__((noinline)) void
crypdom_apply_records(uint64_t *oid_pool, uint64_t id_count,
    uintptr_t hdr_va, uintptr_t tls_base, int has_tls,
    const crypdom_init_record_t *recs, uint64_t rec_count)
{
	uintptr_t pool_base;
	uint64_t i;

	/* Tag oid_pool base with a fresh private OID */
	__asm__ __volatile__(".insn r 0x5b, 0, 0, %0, %1, x0"
	    : "=r"(pool_base) : "r"(oid_pool));

	/* If this module uses TLS, assign a fresh domain OID to tp */
	if (has_tls) {
		__asm__ __volatile__(".insn r 0x5b, 0, 0, tp, tp, x0" : : : "memory");
	}

	/* Populate oid_pool[1..id_count] with distinct non-zero OIDs (GPR=0, V=1) */
	for (i = 1; i <= id_count; i++) {
		uintptr_t slot, ztag;
		uint64_t off = i * 8ULL;
		__asm__ __volatile__(
		    "add   %0, %2, %3\n\t"
		    ".insn r 0x5b, 0, 0, %1, x0, x0\n\t"
		    ".insn s 0x0b, 3, %1, 0(%0)\n\t"
		    : "=&r"(slot), "=&r"(ztag)
		    : "r"(pool_base), "r"(off)
		    : "memory");
	}

	/* Process every unified initialization record */
	for (i = 0; i < rec_count; i++) {
		const crypdom_init_record_t *r = &recs[i];
		uint32_t count = (r->count == 0) ? 1U : r->count;
		uintptr_t start_va;
		uintptr_t base_tagged;

		if (r->obj_id == CRYPDOM_OBJ_TLS) {
			if (!has_tls)
				continue;
			start_va = (uintptr_t)((intptr_t)tls_base + r->rel_addr);
		} else {
			start_va = (uintptr_t)((intptr_t)hdr_va + r->rel_addr);
		}

		/* Enforce strict 8-byte alignment once per record */
		if ((start_va & 7U) != 0)
			continue;

		/* Synthesize base_tagged ONCE per record; addi +8 preserves OID */
		if (r->obj_id == CRYPDOM_OBJ_PC_GOT) {
			base_tagged = cd_synth_from_pc(start_va);
		} else if (r->obj_id == CRYPDOM_OBJ_TLS) {
			base_tagged = cd_synth_from_tp(start_va);
		} else if (r->obj_id <= id_count) {
			base_tagged = cd_synth_from_pool(pool_base,
			    r->obj_id, start_va);
		} else {
			continue;
		}

		uint8_t fid = r->fid;
		uint8_t form_r = r->form_r;
		uint32_t tgt_id = r->target_id;
		const volatile uint64_t *slot_ptr =
		    (const volatile uint64_t *)start_va;

		if (form_r == 0) {
			for (uint32_t k = 0; k < count; k++) {
				cd_sf_d_fid(base_tagged, slot_ptr[k], fid);
				base_tagged += 8U;
			}
		} else if (tgt_id == CRYPDOM_TGT_NONE) {
			uintptr_t zero_raw = cd_make_raw(0);
			for (uint32_t k = 0; k < count; k++) {
				cd_sf_c_fid(base_tagged, zero_raw, fid);
				base_tagged += 8U;
			}
		} else if (tgt_id == CRYPDOM_TGT_PC) {
			for (uint32_t k = 0; k < count; k++) {
				uint64_t raw_val = slot_ptr[k];
				uintptr_t val_tagged = (raw_val == 0)
				    ? cd_make_raw(0)
				    : cd_synth_from_pc((uintptr_t)raw_val);
				cd_sf_c_fid(base_tagged, val_tagged, fid);
				base_tagged += 8U;
			}
		} else if (tgt_id == CRYPDOM_TGT_RAW) {
			for (uint32_t k = 0; k < count; k++) {
				uint64_t raw_val = slot_ptr[k];
				if (raw_val != 0)
					cd_sf_d_fid(base_tagged, raw_val, fid);
				else
					cd_sf_c_fid(base_tagged, cd_make_raw(0), fid);
				base_tagged += 8U;
			}
		} else if (tgt_id <= id_count) {
			for (uint32_t k = 0; k < count; k++) {
				uint64_t raw_val = slot_ptr[k];
				uintptr_t val_tagged = (raw_val == 0)
				    ? cd_make_raw(0)
				    : cd_synth_from_pool(pool_base, tgt_id,
				          (uintptr_t)raw_val);
				cd_sf_c_fid(base_tagged, val_tagged, fid);
				base_tagged += 8U;
			}
		} else {
			for (uint32_t k = 0; k < count; k++) {
				cd_sf_c_fid(base_tagged,
				    cd_make_raw((uintptr_t)slot_ptr[k]), fid);
				base_tagged += 8U;
			}
		}
	}

	/* Zero oid_pool before returning to Pass 3 (no residual encrypted OIDs) */
	for (i = 0; i <= id_count; i++) {
		((volatile uint64_t *)oid_pool)[i] = 0;
	}
}

static void
crypdom_add_ro_range(struct crypdom_ro_range *ranges, size_t *nranges,
    uintptr_t p_start, uintptr_t p_end, size_t page_sz)
{
	if (*nranges > 0) {
		struct crypdom_ro_range *last = &ranges[*nranges - 1];
		if (p_start <= last->end + page_sz &&
		    p_end + page_sz >= last->start) {
			if (p_start < last->start)
				last->start = p_start;
			if (p_end > last->end)
				last->end = p_end;
			return;
		}
	}

	for (size_t i = 0; i < *nranges; i++) {
		if (p_start <= ranges[i].end + page_sz &&
		    p_end + page_sz >= ranges[i].start) {
			if (p_start < ranges[i].start)
				ranges[i].start = p_start;
			if (p_end > ranges[i].end)
				ranges[i].end = p_end;
			for (size_t j = 0; j < *nranges; j++) {
				if (j == i)
					continue;
				if (ranges[j].start <= ranges[i].end + page_sz &&
				    ranges[j].end + page_sz >= ranges[i].start) {
					if (ranges[j].start < ranges[i].start)
						ranges[i].start = ranges[j].start;
					if (ranges[j].end > ranges[i].end)
						ranges[i].end = ranges[j].end;
					ranges[j] = ranges[*nranges - 1];
					(*nranges)--;
					if (i == *nranges)
						i = j;
					j = (size_t)-1;
				}
			}
			return;
		}
	}

	if (*nranges < CRYPDOM_MAX_RO_RANGES) {
		ranges[*nranges].start = p_start;
		ranges[*nranges].end = p_end;
		(*nranges)++;
	}
}

void
crypdom_rtld_init(struct Struct_Obj_Entry *obj, Elf_Auxinfo *aux_info[])
{
	uintptr_t hdr_va = 0;
	const crypdom_header_t *hdr;
	const crypdom_init_record_t *recs;
	size_t pool_bytes, page_sz;
	uint64_t *oid_pool;
	struct crypdom_ro_range ro_ranges[CRYPDOM_MAX_RO_RANGES];
	size_t n_ro_ranges = 0;
	uintptr_t tls_base = 0;
	int has_tls = 0;

	if (aux_info != NULL && aux_info[AT_CRYPDOM_HEADER] != NULL) {
		hdr_va = (uintptr_t)aux_info[AT_CRYPDOM_HEADER]->a_un.a_ptr;
	}
	if (hdr_va == 0)
		return;

	hdr = (const crypdom_header_t *)hdr_va;
	if (hdr->magic != CRYPDOM_MAGIC || hdr->version != CRYPDOM_VERSION)
		return;

	if (hdr->record_count == 0)
		return;

	recs = (const crypdom_init_record_t *)(hdr_va + hdr->record_offset);

	if (obj != NULL && obj->tlsoffset != 0) {
		struct tcb *tcb = _tcb_get();
		size_t tls_init_off = (obj->tlsalign > 1) ?
		    (obj->tlspoffset & (obj->tlsalign - 1)) : 0;
		tls_base = (uintptr_t)((char *)tcb + obj->tlsoffset + tls_init_off);
		has_tls = 1;
	}

	page_sz = (size_t)PAGE_SIZE;

	/*
	 * Pass 1: Collect read-only target spans.
	 * Fast path: if all RO records live inside a single non-executable
	 * PT_LOAD PF_R segment, mprotect [ro_min, ro_max] once (strictly W^X
	 * compliant, collapsing ~120 per-page mprotect syscalls into 2).
	 */
	uintptr_t ro_min = ~(uintptr_t)0;
	uintptr_t ro_max = 0;
	int any_ro = 0;
	for (uint64_t i = 0; i < hdr->record_count; i++) {
		const crypdom_init_record_t *r = &recs[i];
		if ((r->flags & CRYPDOM_REC_RO) == 0 ||
		    r->obj_id == CRYPDOM_OBJ_TLS)
			continue;
		uint32_t count = (r->count == 0) ? 1U : r->count;
		uintptr_t start_va = (uintptr_t)((intptr_t)hdr_va + r->rel_addr);
		uintptr_t end_va = start_va + (uintptr_t)count * 8U - 1U;
		uintptr_t p_start = start_va & ~(page_sz - 1U);
		uintptr_t p_end = end_va & ~(page_sz - 1U);
		if (p_start < ro_min)
			ro_min = p_start;
		if (p_end > ro_max)
			ro_max = p_end;
		any_ro = 1;
	}

	if (any_ro) {
		int covered_by_seg = 0;
		if (obj != NULL && obj->phdr != NULL && obj->phsize > 0) {
			size_t nph = obj->phsize / sizeof(Elf_Phdr);
			for (size_t i = 0; i < nph; i++) {
				const Elf_Phdr *ph = &obj->phdr[i];
				if (ph->p_type != PT_LOAD)
					continue;
				if ((ph->p_flags & (PF_R | PF_W | PF_X)) != PF_R)
					continue;
				uintptr_t seg_start = ((uintptr_t)obj->relocbase +
				    ph->p_vaddr) & ~(page_sz - 1U);
				uintptr_t seg_end = (((uintptr_t)obj->relocbase +
				    ph->p_vaddr + ph->p_memsz + page_sz - 1U) &
				    ~(page_sz - 1U)) - page_sz;
				if (ro_min >= seg_start && ro_max <= seg_end) {
					ro_ranges[0].start = ro_min;
					ro_ranges[0].end = ro_max;
					n_ro_ranges = 1;
					covered_by_seg = 1;
					break;
				}
			}
		}
		if (!covered_by_seg) {
			for (uint64_t i = 0; i < hdr->record_count; i++) {
				const crypdom_init_record_t *r = &recs[i];
				if ((r->flags & CRYPDOM_REC_RO) == 0 ||
				    r->obj_id == CRYPDOM_OBJ_TLS)
					continue;
				uint32_t count = (r->count == 0) ? 1U : r->count;
				uintptr_t start_va = (uintptr_t)((intptr_t)hdr_va + r->rel_addr);
				uintptr_t end_va = start_va + (uintptr_t)count * 8U - 1U;
				crypdom_add_ro_range(ro_ranges, &n_ro_ranges,
				    start_va & ~(page_sz - 1U),
				    end_va & ~(page_sz - 1U), page_sz);
			}
		}
	}

	for (size_t i = 0; i < n_ro_ranges; i++) {
		size_t len = (ro_ranges[i].end - ro_ranges[i].start) + page_sz;
		(void)mprotect((void *)ro_ranges[i].start, len,
		    PROT_READ | PROT_WRITE);
	}

	pool_bytes = (size_t)(hdr->id_count + 1ULL) * sizeof(uint64_t);
	pool_bytes = (pool_bytes + page_sz - 1U) & ~(page_sz - 1U);
	oid_pool = (uint64_t *)mmap(NULL, pool_bytes, PROT_READ | PROT_WRITE,
	    MAP_PRIVATE | MAP_ANON, -1, 0);
	if (oid_pool != MAP_FAILED) {
		crypdom_apply_records(oid_pool, hdr->id_count, hdr_va,
		    tls_base, has_tls, recs, hdr->record_count);
		(void)munmap(oid_pool, pool_bytes);
	}

	for (size_t i = 0; i < n_ro_ranges; i++) {
		size_t len = (ro_ranges[i].end - ro_ranges[i].start) + page_sz;
		(void)mprotect((void *)ro_ranges[i].start, len, PROT_READ);
	}
}

#else

void
crypdom_rtld_init(struct Struct_Obj_Entry *obj __unused,
    Elf_Auxinfo *aux_info[] __unused)
{
}

#endif /* __riscv */
