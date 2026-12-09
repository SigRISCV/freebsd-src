/*-
 * CrypDom Kernel & ABI Definitions for FreeBSD RISC-V
 */
#ifndef _SYS_CRYPDOM_H_
#define _SYS_CRYPDOM_H_

#include <sys/types.h>

/*
 * ELF / ptrace regset exposed via NT_RISCV_CRYPDOM (0x902).
 */
struct riscv_crypdom_regset {
	uint32_t	gpr_sr[32];	/* 26-bit (V << 25) | OID per GPR */
	uint32_t	pc_sr;		/* 26-bit (V << 25) | OID for PC */
	uint32_t	reserved;
	uint64_t	cdcsr;
	uint64_t	cd_exit_pc;
};

/*
 * Encrypted per-thread PCB context size (in 64-bit words):
 *   16 words: gpr_sr[0..31] packed 2 per 64-bit word
 *    1 word : pc_sr (low 32)
 *    1 word : cdcsr
 *    1 word : cd_exit_pc
 *    4 words: cd_prng[0..3]
 * Total = 23 words (184 bytes)
 */
#define CRYPDOM_CTX_WORDS	23

/*
 * Encrypted + CBC-MAC authenticated signal frame payload (in 64-bit words):
 *   16 words: gpr_sr[0..31]
 *    1 word : pc_sr
 *    1 word : cdcsr
 *    1 word : cd_exit_pc
 *    1 word : trailing encrypted CBC-MAC authentication tag
 * Total = 20 words (160 bytes)
 */
#define CRYPDOM_SIGCTX_WORDS	20

#define SEGV_CRYPDOM		100

/*
 * ELF PT_RISCV_CRYPDOM (0x70000010) / AT_CRYPDOM_HEADER (40) metadata ABI.
 * All addresses in crypdom_header_t and crypdom_init_record_t are relative
 * to the header virtual address (PIE-safe).
 */
#define CRYPDOM_MAGIC		0x4D445243U	/* "CRDM" */
#define CRYPDOM_VERSION		1U

#define CRYPDOM_OBJ_PC_GOT	0x00000000U	/* PC / GOT domain */
#define CRYPDOM_OBJ_TLS		0xFFFFFFFFU	/* Per-thread TLS domain */

#define CRYPDOM_TGT_NONE	0x00000000U	/* NULL or non-pointer data */
#define CRYPDOM_TGT_RAW		0xFFFFFFFEU	/* External __raw pointer (V=0) */
#define CRYPDOM_TGT_PC		0xFFFFFFFFU	/* Code / function pointer (PC OID) */

/* Field Role IDs (3-bit FID in imm[2:0]) */
#define CRYPDOM_FID_DATA	0U		/* F_D  : encrypted scalar/__rand */
#define CRYPDOM_FID_DP		1U		/* F_DP : data pointer */
#define CRYPDOM_FID_CP		2U		/* F_CP : code/function pointer */
#define CRYPDOM_FID_CS		3U		/* F_CS : callee-save V-bitmap */
#define CRYPDOM_FID_GP		4U		/* F_GP : GOT entry */

/* Record flags */
#define CRYPDOM_REC_RO		0x0001U		/* Target resides in read-only page */

typedef struct crypdom_header {
	uint32_t	magic;		/* CRYPDOM_MAGIC */
	uint32_t	version;	/* CRYPDOM_VERSION */
	uint64_t	id_count;	/* Number of logical global object IDs (1..id_count) */
	uint64_t	got_offset;	/* Relative byte offset to .got (0 if none) */
	uint64_t	got_count;	/* Number of 8-byte GOT slots */
	uint64_t	record_offset;	/* Relative byte offset to crypdom_init_record_t[] */
	uint64_t	record_count;	/* Number of init records */
} crypdom_header_t;

typedef struct crypdom_init_record {
	int64_t		rel_addr;	/* Offset from header VA (or TLS offset if obj_id==TLS) */
	uint32_t	obj_id;		/* Owner domain: 0=PC/GOT, 0xFFFFFFFF=TLS, 1..id_count */
	uint32_t	target_id;	/* Pointee domain: 0=NULL/data, 0xFFFFFFFE=raw, 0xFFFFFFFF=PC, 1..id_count */
	uint8_t		fid;		/* 3-bit FID (0..7) */
	uint8_t		form_r;		/* 0 = SF.D (data), 1 = SF.C (pointer) */
	uint16_t	flags;		/* CRYPDOM_REC_* */
	uint32_t	count;		/* Number of consecutive 8-byte elements (>=1) */
} crypdom_init_record_t;

#ifdef _KERNEL
struct proc;
struct thread;

#ifdef CRYPDOM
void	crypdom_proc0_init(struct proc *p, struct thread *td);
void	crypdom_exec_init(struct thread *td, bool enable);
void	crypdom_fork(struct thread *td1, struct proc *p2, struct thread *td2);
void	crypdom_copy_thread(struct thread *td, struct thread *td0);
void	crypdom_save_sw(struct thread *td);
void	crypdom_activate_sw(struct thread *td);
void	crypdom_sendsig(struct thread *td, uintptr_t uc_uaddr,
	    uint64_t enc_out[CRYPDOM_SIGCTX_WORDS]);
int	crypdom_sigreturn(struct thread *td, uintptr_t uc_uaddr,
	    const uint64_t enc_in[CRYPDOM_SIGCTX_WORDS]);
void	crypdom_get_regset(struct thread *td, struct riscv_crypdom_regset *rs);
void	crypdom_set_regset(struct thread *td,
	    const struct riscv_crypdom_regset *rs);
#endif /* CRYPDOM */
#endif /* _KERNEL */

#endif /* !_SYS_CRYPDOM_H_ */
