/*-
 * CrypDom U-mode Two-Level Domain Loader for FreeBSD rtld-elf (RISC-V)
 *
 * Security & correctness invariants:
 *  - Executes 100% in U-mode with ZERO privileged CSR access.
 *  - Uses a temporary mmap'd oid_pool tagged with SETOID; each logical object
 *    domain id in [1..id_count] gets a fresh non-zero 25-bit OID via SETOID(x0)
 *    stored into oid_pool[id] via SF.C (packing (oid << 39) != 0, distinct from
 *    canonical NULL 0).
 *  - 3-pass execution prevents any mprotect()/syscall from clobbering live
 *    ShadowRegs while oid_pool is active:
 *      Pass 1: Temporarily mprotect read-only target pages to RW.
 *      Pass 2: Pure leaf/no-call loop: create oid_pool, encrypt all global,
 *              .rodata, .got, and TLS records via SF.D/SF.C, zero oid_pool.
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

#define CRYPDOM_MAX_RO_PAGES 256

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

/*
 * Synthesize (va, V=1, OID) directly from oid_pool[id] (or PC / TP) inside a
 * single inline asm block so the compiler cannot lose ShadowRegs via spills.
 */
static inline uintptr_t
cd_synth_from_pool(uintptr_t pool_base, uint32_t id, uintptr_t va)
{
	uintptr_t slot, oid_zero, raw_va, out;
	uint64_t off = (uint64_t)id * 8ULL;

	__asm__ __volatile__(
	    "add   %0, %4, %5\n\t"           /* slot = pool_base + id*8 (propagates pool_base OID) */
	    ".insn i 0x0b, 1, %1, %0, 0\n\t" /* lf.c oid_zero, 0(slot), 0 -> (0, V=1, OID_id) */
	    ".insn r 0x5b, 0, 1, %2, %6, x0\n\t" /* rstoid raw_va, va -> (va, V=0, 0) */
	    "add   %3, %1, %2\n\t"           /* out = oid_zero + raw_va -> (va, V=1, OID_id) */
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
	    "auipc %0, 0\n\t"                /* (pc, V=1, PC_OID) */
	    ".insn r 0x5b, 0, 1, %1, %0, x0\n\t" /* rstoid pc_raw, pc_reg */
	    "sub   %0, %0, %1\n\t"           /* (0, V=1, PC_OID) */
	    ".insn r 0x5b, 0, 1, %2, %4, x0\n\t" /* rstoid raw_va, va */
	    "add   %3, %0, %2\n\t"           /* (va, V=1, PC_OID) */
	    : "=&r"(pc_reg), "=&r"(pc_raw), "=&r"(raw_va), "=&r"(out)
	    : "r"(va));
	return (out);
}

static inline uintptr_t
cd_synth_from_tp(uintptr_t va)
{
	uintptr_t tp_zero, tp_raw, raw_va, out;

	__asm__ __volatile__(
	    ".insn r 0x5b, 0, 1, %1, tp, x0\n\t" /* rstoid tp_raw, tp */
	    "sub   %0, tp, %1\n\t"           /* (0, V=1, TP_OID) */
	    ".insn r 0x5b, 0, 1, %2, %4, x0\n\t" /* rstoid raw_va, va */
	    "add   %3, %0, %2\n\t"           /* (va, V=1, TP_OID) */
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
		    "add   %0, %2, %3\n\t"           /* slot = pool_base + i*8 */
		    ".insn r 0x5b, 0, 0, %1, x0, x0\n\t" /* setoid ztag, x0 -> (0, V=1, new_oid) */
		    ".insn s 0x0b, 3, %1, 0(%0)\n\t" /* sf.c ztag, 0(slot), 0 */
		    : "=&r"(slot), "=&r"(ztag)
		    : "r"(pool_base), "r"(off)
		    : "memory");
	}

	/* Process every unified initialization record */
	for (i = 0; i < rec_count; i++) {
		const crypdom_init_record_t *r = &recs[i];
		uint32_t count = (r->count == 0) ? 1U : r->count;
		uintptr_t start_va;

		if (r->obj_id == CRYPDOM_OBJ_TLS) {
			if (!has_tls)
				continue;
			start_va = (uintptr_t)((intptr_t)tls_base + r->rel_addr);
		} else {
			start_va = (uintptr_t)((intptr_t)hdr_va + r->rel_addr);
		}

		for (uint32_t k = 0; k < count; k++) {
			uintptr_t field_va = start_va + (uintptr_t)k * 8U;
			uint64_t raw_val;
			uintptr_t base_tagged;

			/* Enforce strict 8-byte alignment */
			if ((field_va & 7U) != 0)
				continue;

			raw_val = *(const volatile uint64_t *)field_va;

			/* Synthesize base_tagged = (field_va, V=1, owner_oid) */
			if (r->obj_id == CRYPDOM_OBJ_PC_GOT) {
				base_tagged = cd_synth_from_pc(field_va);
			} else if (r->obj_id == CRYPDOM_OBJ_TLS) {
				base_tagged = cd_synth_from_tp(field_va);
			} else if (r->obj_id <= id_count) {
				base_tagged = cd_synth_from_pool(pool_base,
				    r->obj_id, field_va);
			} else {
				continue;
			}

			if (r->form_r == 0 ||
			    (r->target_id == CRYPDOM_TGT_RAW && raw_val != 0)) {
				/* Data / __rand / non-null __raw field -> SF.D */
				cd_sf_d_fid(base_tagged, raw_val, r->fid);
			} else {
				/* Pointer field -> SF.C */
				uintptr_t val_tagged;
				if (raw_val == 0 ||
				    r->target_id == CRYPDOM_TGT_NONE ||
				    r->target_id == CRYPDOM_TGT_RAW) {
					val_tagged = cd_make_raw((uintptr_t)raw_val);
				} else if (r->target_id == CRYPDOM_TGT_PC) {
					val_tagged = cd_synth_from_pc((uintptr_t)raw_val);
				} else if (r->target_id <= id_count) {
					val_tagged = cd_synth_from_pool(pool_base,
					    r->target_id, (uintptr_t)raw_val);
				} else {
					val_tagged = cd_make_raw((uintptr_t)raw_val);
				}
				cd_sf_c_fid(base_tagged, val_tagged, r->fid);
			}
		}
	}

	/* Zero oid_pool before returning to Pass 3 (no residual encrypted OIDs) */
	for (i = 0; i <= id_count; i++) {
		((volatile uint64_t *)oid_pool)[i] = 0;
	}
}

static void
crypdom_record_ro_page(uintptr_t *pages, size_t *npages, uintptr_t page_va)
{
	for (size_t i = 0; i < *npages; i++) {
		if (pages[i] == page_va)
			return;
	}
	if (*npages < CRYPDOM_MAX_RO_PAGES) {
		pages[(*npages)++] = page_va;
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
	uintptr_t ro_pages[CRYPDOM_MAX_RO_PAGES];
	size_t n_ro_pages = 0;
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

	/* Check if obj has static TLS allocated for the main thread */
	if (obj != NULL && obj->tlsoffset != 0) {
		struct tcb *tcb = _tcb_get();
		size_t tls_init_off = (obj->tlsalign > 1) ?
		    (obj->tlspoffset & (obj->tlsalign - 1)) : 0;
		tls_base = (uintptr_t)((char *)tcb + obj->tlsoffset + tls_init_off);
		has_tls = 1;
	}

	page_sz = (size_t)PAGE_SIZE;

	/* Pass 1: Collect and temporarily make RW any read-only target pages */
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
		for (uintptr_t p = p_start; p <= p_end; p += page_sz) {
			crypdom_record_ro_page(ro_pages, &n_ro_pages, p);
		}
	}

	for (size_t i = 0; i < n_ro_pages; i++) {
		(void)mprotect((void *)ro_pages[i], page_sz,
		    PROT_READ | PROT_WRITE);
	}

	/* Allocate temporary oid_pool via anonymous mmap */
	pool_bytes = (size_t)(hdr->id_count + 1ULL) * sizeof(uint64_t);
	pool_bytes = (pool_bytes + page_sz - 1U) & ~(page_sz - 1U);
	oid_pool = (uint64_t *)mmap(NULL, pool_bytes, PROT_READ | PROT_WRITE,
	    MAP_PRIVATE | MAP_ANON, -1, 0);
	if (oid_pool != MAP_FAILED) {
		/* Pass 2: Execute domain initialization (zero syscalls/calls) */
		crypdom_apply_records(oid_pool, hdr->id_count, hdr_va,
		    tls_base, has_tls, recs, hdr->record_count);
		/* Pass 3a: Unmap zeroed oid_pool */
		(void)munmap(oid_pool, pool_bytes);
	}

	/* Pass 3b: Restore read-only protections on .rodata pages */
	for (size_t i = 0; i < n_ro_pages; i++) {
		(void)mprotect((void *)ro_pages[i], page_sz, PROT_READ);
	}
}

#else

void
crypdom_rtld_init(struct Struct_Obj_Entry *obj __unused,
    Elf_Auxinfo *aux_info[] __unused)
{
}

#endif /* __riscv */
