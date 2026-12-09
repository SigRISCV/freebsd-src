/*-
 * CrypDom Kernel Key, Context, Signal-Frame & Regset Management (RISC-V)
 *
 * Security invariants:
 *  - Per-process 128-bit SKEY and per-thread ShadowReg/PRNG contexts are
 *    always stored encrypted in kernel memory under M-mode MKEY (via S-mode
 *    sf.d / lf.d).
 *  - User-stack signal frames (sf_crypdom_enc) are encrypted and CBC-MAC
 *    authenticated under MKEY bound to (user ucontext VA, PID) using the
 *    per-thread address-invariant pcb_crypdom_scratch slot.
 *  - On fork() and pthread creation, PRNG state is freshly re-seeded so
 *    parent/child/sibling threads never sample correlated OIDs.
 */

#include <sys/cdefs.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/crypdom.h>
#include <machine/atomic.h>
#include <machine/pcb.h>
#include <machine/riscvreg.h>

#ifdef CRYPDOM

#define CRYPDOM_SIG_MAGIC	0x43525950444F4D53ULL /* "CRYPOMS" */

/* S-mode MKEY hardware encryption/decryption (OPC_CUSTOM_0: sf.d / lf.d) */
static inline void
crypdom_mkey_store64(uint64_t *addr, uint64_t val)
{
	__asm__ __volatile__(".insn s 0x0b, 2, %0, 0(%1)"
	    : : "r"(val), "r"(addr) : "memory");
}

/* Domain-separated fid=1 MKEY encryption (imm[2:0]=1, imm[11:3]=0 => offset=0) */
static inline void
crypdom_mkey_store64_fid1(uint64_t *addr, uint64_t val)
{
	__asm__ __volatile__(".insn s 0x0b, 2, %0, 1(%1)"
	    : : "r"(val), "r"(addr) : "memory");
}

static inline uint64_t
crypdom_mkey_load64(const uint64_t *addr)
{
	uint64_t val;

	__asm__ __volatile__(".insn i 0x0b, 0, %0, %1, 0"
	    : "=r"(val) : "r"(addr) : "memory");
	return (val);
}

static inline uint64_t
crypdom_read_csr_num(int csr)
{
	uint64_t val = 0;

	switch (csr) {
	case CSR_SKEYL:		return (csr_read(0x5f0));
	case CSR_SKEYH:		return (csr_read(0x5f1));
	case CSR_CD_PC_SR:	return (csr_read(0x5f2));
	case CSR_CDCSR:		return (csr_read(0x5f3));
	case CSR_CD_EXIT_PC:	return (csr_read(0x5f4));
	case CSR_CD_PRNG0:	return (csr_read(0x5f5));
	case CSR_CD_PRNG1:	return (csr_read(0x5f6));
	case CSR_CD_PRNG2:	return (csr_read(0x5f7));
	case CSR_CD_PRNG3:	return (csr_read(0x5f8));
	default:		return (val);
	}
}

static uint64_t
crypdom_read_gpr_sr(int idx)
{
	switch (idx) {
	case 1:  return (csr_read(0x5d1));
	case 2:  return (csr_read(0x5d2));
	case 3:  return (csr_read(0x5d3));
	case 4:  return (csr_read(0x5d4));
	case 5:  return (csr_read(0x5d5));
	case 6:  return (csr_read(0x5d6));
	case 7:  return (csr_read(0x5d7));
	case 8:  return (csr_read(0x5d8));
	case 9:  return (csr_read(0x5d9));
	case 10: return (csr_read(0x5da));
	case 11: return (csr_read(0x5db));
	case 12: return (csr_read(0x5dc));
	case 13: return (csr_read(0x5dd));
	case 14: return (csr_read(0x5de));
	case 15: return (csr_read(0x5df));
	case 16: return (csr_read(0x5e0));
	case 17: return (csr_read(0x5e1));
	case 18: return (csr_read(0x5e2));
	case 19: return (csr_read(0x5e3));
	case 20: return (csr_read(0x5e4));
	case 21: return (csr_read(0x5e5));
	case 22: return (csr_read(0x5e6));
	case 23: return (csr_read(0x5e7));
	case 24: return (csr_read(0x5e8));
	case 25: return (csr_read(0x5e9));
	case 26: return (csr_read(0x5ea));
	case 27: return (csr_read(0x5eb));
	case 28: return (csr_read(0x5ec));
	case 29: return (csr_read(0x5ed));
	case 30: return (csr_read(0x5ee));
	case 31: return (csr_read(0x5ef));
	default: return (0);
	}
}

static void
crypdom_write_gpr_sr(int idx, uint64_t val)
{
	switch (idx) {
	case 1:  csr_write(0x5d1, val); break;
	case 2:  csr_write(0x5d2, val); break;
	case 3:  csr_write(0x5d3, val); break;
	case 4:  csr_write(0x5d4, val); break;
	case 5:  csr_write(0x5d5, val); break;
	case 6:  csr_write(0x5d6, val); break;
	case 7:  csr_write(0x5d7, val); break;
	case 8:  csr_write(0x5d8, val); break;
	case 9:  csr_write(0x5d9, val); break;
	case 10: csr_write(0x5da, val); break;
	case 11: csr_write(0x5db, val); break;
	case 12: csr_write(0x5dc, val); break;
	case 13: csr_write(0x5dd, val); break;
	case 14: csr_write(0x5de, val); break;
	case 15: csr_write(0x5df, val); break;
	case 16: csr_write(0x5e0, val); break;
	case 17: csr_write(0x5e1, val); break;
	case 18: csr_write(0x5e2, val); break;
	case 19: csr_write(0x5e3, val); break;
	case 20: csr_write(0x5e4, val); break;
	case 21: csr_write(0x5e5, val); break;
	case 22: csr_write(0x5e6, val); break;
	case 23: csr_write(0x5e7, val); break;
	case 24: csr_write(0x5e8, val); break;
	case 25: csr_write(0x5e9, val); break;
	case 26: csr_write(0x5ea, val); break;
	case 27: csr_write(0x5eb, val); break;
	case 28: csr_write(0x5ec, val); break;
	case 29: csr_write(0x5ed, val); break;
	case 30: csr_write(0x5ee, val); break;
	case 31: csr_write(0x5ef, val); break;
	default: break;
	}
}

static uint64_t
crypdom_gen_entropy64(void)
{
	static uint64_t counter = 0x517cc1b727220a95ULL;
	uint64_t __aligned(8) tmp;
	uint64_t x = atomic_fetchadd_64(&counter, 0x9e3779b97f4a7c15ULL) +
	    0x9e3779b97f4a7c15ULL;

	x ^= csr_read(0xc00); /* cycle */
	/* Diffuse via hardware QARMAv2-64 under MKEY */
	tmp = x;
	__asm__ __volatile__("" : : "r"(&tmp) : "memory");
	return (crypdom_mkey_load64(&tmp));
}

static void
crypdom_seed_prng_words(uint64_t prng[4])
{
	for (int i = 0; i < 4; i++) {
		prng[i] = crypdom_gen_entropy64();
	}
	if ((prng[0] | prng[1] | prng[2] | prng[3]) == 0)
		prng[0] = 0x517cc1b727220a95ULL;
}

static uint32_t
crypdom_sample_nonzero_oid(void)
{
	uint32_t oid;

	do {
		oid = (uint32_t)(crypdom_gen_entropy64() & CRYPDOM_SR_OID_MASK);
	} while (oid == 0);
	return (oid);
}

static void
crypdom_encrypt_ctx(uint64_t enc[CRYPDOM_CTX_WORDS],
    const uint64_t plain[CRYPDOM_CTX_WORDS])
{
	for (int i = 0; i < CRYPDOM_CTX_WORDS; i++)
		crypdom_mkey_store64(&enc[i], plain[i]);
}

static void
crypdom_decrypt_ctx(uint64_t plain[CRYPDOM_CTX_WORDS],
    const uint64_t enc[CRYPDOM_CTX_WORDS])
{
	for (int i = 0; i < CRYPDOM_CTX_WORDS; i++)
		plain[i] = crypdom_mkey_load64(&enc[i]);
}

static void
crypdom_hw_save_to_plain(uint64_t plain[CRYPDOM_CTX_WORDS])
{
	for (int i = 0; i < 16; i++) {
		uint64_t lo = crypdom_read_gpr_sr(2 * i) & 0xffffffffULL;
		uint64_t hi = crypdom_read_gpr_sr(2 * i + 1) & 0xffffffffULL;
		plain[i] = lo | (hi << 32);
	}
	plain[16] = csr_read(0x5f2) & 0xffffffffULL; /* CD_PC_SR */
	plain[17] = csr_read(0x5f3);                 /* CDCSR */
	plain[18] = csr_read(0x5f4);                 /* CD_EXIT_PC */
	plain[19] = csr_read(0x5f5);                 /* CD_PRNG0 */
	plain[20] = csr_read(0x5f6);                 /* CD_PRNG1 */
	plain[21] = csr_read(0x5f7);                 /* CD_PRNG2 */
	plain[22] = csr_read(0x5f8);                 /* CD_PRNG3 */
}

static void
crypdom_hw_load_from_plain(const uint64_t plain[CRYPDOM_CTX_WORDS])
{
	for (int i = 0; i < 16; i++) {
		if (i > 0)
			crypdom_write_gpr_sr(2 * i, plain[i] & 0xffffffffULL);
		crypdom_write_gpr_sr(2 * i + 1, (plain[i] >> 32) & 0xffffffffULL);
	}
	csr_write(0x5f2, plain[16] & 0xffffffffULL);
	csr_write(0x5f3, plain[17]);
	csr_write(0x5f4, plain[18]);
	csr_write(0x5f5, plain[19]);
	csr_write(0x5f6, plain[20]);
	csr_write(0x5f7, plain[21]);
	csr_write(0x5f8, plain[22]);
}

static void
crypdom_generate_store_skey(uint64_t skey_enc[2], bool load_hw)
{
	uint64_t kl = crypdom_gen_entropy64();
	uint64_t kh = crypdom_gen_entropy64();

	crypdom_mkey_store64(&skey_enc[0], kl);
	crypdom_mkey_store64(&skey_enc[1], kh);
	if (load_hw) {
		csr_write(0x5f0, kl);
		csr_write(0x5f1, kh);
	}
	kl = 0;
	kh = 0;
}

static void
crypdom_load_skey_hw(const uint64_t skey_enc[2])
{
	uint64_t kl = crypdom_mkey_load64(&skey_enc[0]);
	uint64_t kh = crypdom_mkey_load64(&skey_enc[1]);

	csr_write(0x5f0, kl);
	csr_write(0x5f1, kh);
	kl = 0;
	kh = 0;
}

void
crypdom_proc0_init(struct proc *p, struct thread *td)
{
	uint64_t plain[CRYPDOM_CTX_WORDS];

	p->p_crypdom_enabled = 0;
	crypdom_generate_store_skey(p->p_crypdom_skey_enc, true);

	memset(plain, 0, sizeof(plain));
	crypdom_seed_prng_words(&plain[19]);
	crypdom_encrypt_ctx(td->td_pcb->pcb_crypdom_ctx_enc, plain);
	td->td_pcb->pcb_crypdom_inited = 1;
	crypdom_hw_load_from_plain(plain);
	explicit_bzero(plain, sizeof(plain));
}

void
crypdom_exec_init(struct thread *td, bool enable)
{
	struct proc *p = td->td_proc;
	uint64_t plain[CRYPDOM_CTX_WORDS];

	critical_enter();
	p->p_crypdom_enabled = enable ? 1 : 0;
	crypdom_generate_store_skey(p->p_crypdom_skey_enc, true);

	memset(plain, 0, sizeof(plain));
	if (enable) {
		/* Initialize sp (x2) and PC ShadowRegs with distinct valid OIDs */
		plain[1] = (uint64_t)(CRYPDOM_SR_VALID |
		    crypdom_sample_nonzero_oid());
		plain[16] = (uint64_t)(CRYPDOM_SR_VALID |
		    crypdom_sample_nonzero_oid());
		plain[17] = CDCSR_EN;
	}
	crypdom_seed_prng_words(&plain[19]);
	crypdom_encrypt_ctx(td->td_pcb->pcb_crypdom_ctx_enc, plain);
	td->td_pcb->pcb_crypdom_inited = 1;
	crypdom_hw_load_from_plain(plain);
	explicit_bzero(plain, sizeof(plain));
	critical_exit();
}

void
crypdom_fork(struct thread *td1, struct proc *p2, struct thread *td2)
{
	struct proc *p1 = td1->td_proc;
	uint64_t plain[CRYPDOM_CTX_WORDS];
	uint64_t kl, kh;

	critical_enter();
	/* Re-encrypt parent's SKEY to child's proc address */
	kl = crypdom_mkey_load64(&p1->p_crypdom_skey_enc[0]);
	kh = crypdom_mkey_load64(&p1->p_crypdom_skey_enc[1]);
	crypdom_mkey_store64(&p2->p_crypdom_skey_enc[0], kl);
	crypdom_mkey_store64(&p2->p_crypdom_skey_enc[1], kh);
	kl = 0;
	kh = 0;
	p2->p_crypdom_enabled = p1->p_crypdom_enabled;

	/* Snapshot parent live state, re-seed child PRNG, encrypt to child PCB */
	if (td1 == curthread) {
		crypdom_hw_save_to_plain(plain);
		crypdom_encrypt_ctx(td1->td_pcb->pcb_crypdom_ctx_enc, plain);
		td1->td_pcb->pcb_crypdom_inited = 1;
	} else {
		crypdom_decrypt_ctx(plain, td1->td_pcb->pcb_crypdom_ctx_enc);
	}
	crypdom_seed_prng_words(&plain[19]);
	crypdom_encrypt_ctx(td2->td_pcb->pcb_crypdom_ctx_enc, plain);
	td2->td_pcb->pcb_crypdom_inited = 1;
	explicit_bzero(plain, sizeof(plain));
	critical_exit();
}

void
crypdom_copy_thread(struct thread *td, struct thread *td0)
{
	uint64_t plain[CRYPDOM_CTX_WORDS];

	critical_enter();
	if (td0 == curthread) {
		crypdom_hw_save_to_plain(plain);
		crypdom_encrypt_ctx(td0->td_pcb->pcb_crypdom_ctx_enc, plain);
		td0->td_pcb->pcb_crypdom_inited = 1;
	} else if (td0->td_pcb->pcb_crypdom_inited) {
		crypdom_decrypt_ctx(plain, td0->td_pcb->pcb_crypdom_ctx_enc);
	} else {
		memset(plain, 0, sizeof(plain));
	}

	/*
	 * Fresh thread starts at its own entry point (not inside parent's
	 * transient SWITCHS window): enable CrypDom if the process is a
	 * CrypDom process, clear GPR ShadowRegs, allocate a fresh sp OID,
	 * keep/ensure a valid pc_sr, and re-seed the PRNG.
	 */
	for (int i = 0; i < 16; i++)
		plain[i] = 0;
	if (td->td_proc != NULL && td->td_proc->p_crypdom_enabled != 0) {
		plain[17] = CDCSR_EN;
		plain[1] = (uint64_t)(CRYPDOM_SR_VALID |
		    crypdom_sample_nonzero_oid());
		if ((plain[16] & CRYPDOM_SR_VALID) == 0) {
			plain[16] = (uint64_t)(CRYPDOM_SR_VALID |
			    crypdom_sample_nonzero_oid());
		}
	} else {
		plain[17] = 0;
	}
	plain[18] = 0; /* cd_exit_pc */
	crypdom_seed_prng_words(&plain[19]);
	crypdom_encrypt_ctx(td->td_pcb->pcb_crypdom_ctx_enc, plain);
	td->td_pcb->pcb_crypdom_inited = 1;
	explicit_bzero(plain, sizeof(plain));
	critical_exit();
}

void
crypdom_save_sw(struct thread *td)
{
	uint64_t plain[CRYPDOM_CTX_WORDS];

	if (td == NULL || td->td_pcb == NULL)
		return;
	crypdom_hw_save_to_plain(plain);
	crypdom_encrypt_ctx(td->td_pcb->pcb_crypdom_ctx_enc, plain);
	td->td_pcb->pcb_crypdom_inited = 1;
	explicit_bzero(plain, sizeof(plain));
}

void
crypdom_activate_sw(struct thread *td)
{
	uint64_t plain[CRYPDOM_CTX_WORDS];

	if (td == NULL || td->td_pcb == NULL || td->td_proc == NULL)
		return;
	crypdom_load_skey_hw(td->td_proc->p_crypdom_skey_enc);
	if (td->td_pcb->pcb_crypdom_inited) {
		crypdom_decrypt_ctx(plain, td->td_pcb->pcb_crypdom_ctx_enc);
	} else {
		memset(plain, 0, sizeof(plain));
		crypdom_seed_prng_words(&plain[19]);
		crypdom_encrypt_ctx(td->td_pcb->pcb_crypdom_ctx_enc, plain);
		td->td_pcb->pcb_crypdom_inited = 1;
	}
	crypdom_hw_load_from_plain(plain);
	explicit_bzero(plain, sizeof(plain));
}

static inline uint64_t
crypdom_sig_iv(struct thread *td, uintptr_t uc_uaddr)
{
	return (CRYPDOM_SIG_MAGIC ^ (uint64_t)uc_uaddr ^
	    ((uint64_t)(uint32_t)td->td_proc->p_pid << 32));
}

void
crypdom_sendsig(struct thread *td, uintptr_t uc_uaddr,
    uint64_t enc_out[CRYPDOM_SIGCTX_WORDS])
{
	uint64_t plain[CRYPDOM_CTX_WORDS];
	uint64_t *scratch = &td->td_pcb->pcb_crypdom_scratch;
	uint64_t iv = crypdom_sig_iv(td, uc_uaddr);
	uint64_t prev = iv;

	critical_enter();
	crypdom_hw_save_to_plain(plain);

	/*
	 * CBC-encrypt plain[0..18] under (MKEY, fid=0) AND compute a domain-
	 * separated 64-bit QARMAv2 CBC-MAC under (MKEY, fid=1) over (~iv, plain).
	 * Any 1-bit flip in enc_out[0..19], uc_uaddr, or PID fails MAC w.p. 1-2^-64.
	 */
	uint64_t mac = ~iv;
	for (int i = 0; i < 19; i++) {
		crypdom_mkey_store64(scratch, plain[i] ^ prev);
		enc_out[i] = *scratch;
		prev = enc_out[i];
		crypdom_mkey_store64_fid1(scratch, mac ^ plain[i]);
		mac = *scratch;
	}
	enc_out[19] = mac;
	*scratch = 0;
	explicit_bzero(plain, sizeof(plain));

	/* If CrypDom process, ensure signal handler starts cleanly in EN=1 */
	if (td->td_proc->p_crypdom_enabled) {
		csr_write(0x5f3, CDCSR_EN);
		csr_write(0x5f4, 0); /* clear cd_exit_pc in handler */
		/* Clear caller-saved GPR ShadowRegs: ra(1), t0-t2(5-7), a0-a7(10-17), t3-t6(28-31) */
		crypdom_write_gpr_sr(1, 0);
		for (int r = 5; r <= 7; r++)
			crypdom_write_gpr_sr(r, 0);
		for (int r = 10; r <= 17; r++)
			crypdom_write_gpr_sr(r, 0);
		for (int r = 28; r <= 31; r++)
			crypdom_write_gpr_sr(r, 0);
		/* Ensure sp(x2) has a valid OID for the signal handler frame */
		if ((crypdom_read_gpr_sr(2) & CRYPDOM_SR_VALID) == 0) {
			crypdom_write_gpr_sr(2,
			    CRYPDOM_SR_VALID | crypdom_sample_nonzero_oid());
		}
	}
	critical_exit();
}

int
crypdom_sigreturn(struct thread *td, uintptr_t uc_uaddr,
    const uint64_t enc_in[CRYPDOM_SIGCTX_WORDS])
{
	uint64_t plain[CRYPDOM_CTX_WORDS];
	uint64_t *scratch = &td->td_pcb->pcb_crypdom_scratch;
	uint64_t iv = crypdom_sig_iv(td, uc_uaddr);
	uint64_t prev = iv;
	uint64_t mac;

	critical_enter();
	/* Decrypt 19 words (fid=0) and verify domain-separated CBC-MAC (fid=1) */
	mac = ~iv;
	for (int i = 0; i < 19; i++) {
		*scratch = enc_in[i];
		plain[i] = crypdom_mkey_load64(scratch) ^ prev;
		prev = enc_in[i];
		crypdom_mkey_store64_fid1(scratch, mac ^ plain[i]);
		mac = *scratch;
	}
	*scratch = 0;

	if (mac != enc_in[19]) {
		explicit_bzero(plain, sizeof(plain));
		critical_exit();
		return (EFAULT);
	}

	/* Keep current live PRNG state (don't rewind PRNG on sigreturn!) */
	plain[19] = csr_read(0x5f5);
	plain[20] = csr_read(0x5f6);
	plain[21] = csr_read(0x5f7);
	plain[22] = csr_read(0x5f8);

	crypdom_hw_load_from_plain(plain);
	explicit_bzero(plain, sizeof(plain));
	critical_exit();
	return (0);
}

void
crypdom_get_regset(struct thread *td, struct riscv_crypdom_regset *rs)
{
	uint64_t plain[CRYPDOM_CTX_WORDS];

	memset(rs, 0, sizeof(*rs));
	critical_enter();
	if (td == curthread) {
		crypdom_hw_save_to_plain(plain);
	} else if (td->td_pcb->pcb_crypdom_inited) {
		crypdom_decrypt_ctx(plain, td->td_pcb->pcb_crypdom_ctx_enc);
	} else {
		critical_exit();
		return;
	}
	critical_exit();

	for (int i = 0; i < 16; i++) {
		rs->gpr_sr[2 * i] = (uint32_t)(plain[i] & 0xffffffffULL);
		rs->gpr_sr[2 * i + 1] = (uint32_t)((plain[i] >> 32) & 0xffffffffULL);
	}
	rs->gpr_sr[0] = 0;
	rs->pc_sr = (uint32_t)(plain[16] & 0xffffffffULL);
	rs->cdcsr = plain[17];
	rs->cd_exit_pc = plain[18];
	explicit_bzero(plain, sizeof(plain));
}

void
crypdom_set_regset(struct thread *td, const struct riscv_crypdom_regset *rs)
{
	uint64_t plain[CRYPDOM_CTX_WORDS];

	critical_enter();
	if (td == curthread) {
		crypdom_hw_save_to_plain(plain);
	} else if (td->td_pcb->pcb_crypdom_inited) {
		crypdom_decrypt_ctx(plain, td->td_pcb->pcb_crypdom_ctx_enc);
	} else {
		memset(plain, 0, sizeof(plain));
		crypdom_seed_prng_words(&plain[19]);
	}

	for (int i = 0; i < 16; i++) {
		uint64_t lo = (i == 0) ? 0 : (rs->gpr_sr[2 * i] & CRYPDOM_SR_MASK);
		uint64_t hi = rs->gpr_sr[2 * i + 1] & CRYPDOM_SR_MASK;
		plain[i] = lo | (hi << 32);
	}
	plain[16] = rs->pc_sr & CRYPDOM_SR_MASK;
	plain[17] = rs->cdcsr & CDCSR_EN;
	plain[18] = rs->cd_exit_pc;

	crypdom_encrypt_ctx(td->td_pcb->pcb_crypdom_ctx_enc, plain);
	td->td_pcb->pcb_crypdom_inited = 1;
	if (td == curthread)
		crypdom_hw_load_from_plain(plain);
	explicit_bzero(plain, sizeof(plain));
	critical_exit();
}

#endif /* CRYPDOM */
