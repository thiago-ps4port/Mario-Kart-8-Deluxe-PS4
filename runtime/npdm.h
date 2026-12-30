// What the program's own files say about it (npdm.c): main.npdm in the ExeFS, control.nacp. A value the project gives
// (profile.h) goes over the file's, so everything here is what the runtime goes by.
#pragma once
#include <stdint.h>

typedef struct {
    uint64_t program_id;              // 0: neither the project nor the npdm names one
    int main_prio, main_core;
    uint64_t main_stack;
    uint64_t system_resource;         // bytes; 0: the program has none
    uint64_t core_mask, prio_mask;    // the cores and thread priorities the program may use
    int limits;                       // the two are main.npdm's, not a guess
    int address_space;                // NPDM_AS_*
} RtNpdm;
enum { NPDM_AS_32 = 0, NPDM_AS_36 = 1, NPDM_AS_32_NO_ALIAS = 2, NPDM_AS_39 = 3 };

typedef struct {
    char name[0x201];                 // "": no control.nacp
    char version[0x11];
    uint64_t add_on_base;             // GetAddOnContentBaseId
    int startup_user;                 // StartupUserAccount: the player chooses a user before the program starts
    // The user's and the console's save data. known: size is what the program has, not a guess.
    struct RtSaveSize { uint64_t size, journal; int known; } save, device_save;
} RtNacp;

extern RtNpdm rt_npdm;
extern RtNacp rt_nacp;
// Reads both (boot.c, before the memory and the modules). A missing file is one log line; a damaged npdm is fatal.
void npdm_load(void);
