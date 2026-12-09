/*-
 * CrypDom U-mode Two-Level Domain Loader for FreeBSD rtld-elf
 */
#ifndef _RTLD_CRYPDOM_LOADER_H_
#define _RTLD_CRYPDOM_LOADER_H_

#include <sys/types.h>
#include <sys/elf.h>

struct Struct_Obj_Entry;

void crypdom_rtld_init(struct Struct_Obj_Entry *obj,
    Elf_Auxinfo *aux_info[]);

#endif /* !_RTLD_CRYPDOM_LOADER_H_ */
