// Table of lifted modules (the exe and the game's own DLLs). Defined by the generated
// platform/modules_gen.cpp; each module's tables come from `recomp lift --tag <tag>`.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include "recomp/runtime.h"

namespace rt {
struct Module {
    const char* tag;
    const char* file;   // file name in the game folder / generated/pe
    const RecompImageInfo* info;
    const RecompFnEntry* fns;
    const uint32_t* nfn;
    const RecompImport* imps;
    const uint32_t* nimp;
    // runtime state
    bool loaded = false, attached = false, is_dll = false;
    std::map<std::string, uint32_t> exports_by_name;  // lower-case name -> guest address
    std::map<uint32_t, uint32_t> exports_by_ord;
};
extern Module g_modules[];
extern const int g_module_count;
Module* module_by_name(const std::string& file);  // case-insensitive, with or without extension
Module* module_by_base(uint32_t base);
// Maps every module, resolves imports (lifted modules directly, the rest through shims).
bool load_all(const std::string& pe_dir, std::string& error);
// Runs DllMain(PROCESS_ATTACH) once; returns false if it failed.
bool attach_module(X86* c, Module& m);
}  // namespace rt
