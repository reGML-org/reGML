#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace regml::aot {

inline constexpr std::array<char, 8> kMagic{'R', 'C', 'O', 'D', '1', '\0', '\0', '\0'};
inline constexpr std::uint32_t kAbiVersion = 6u;
inline constexpr std::uint32_t kDone = 0xFFFFFFFFu;
inline constexpr std::uint32_t kNanBoxPrefixHigh = 0xFFF80000u;
inline constexpr std::uint32_t kNanBoxI32Tag = 0xFFF80001u;
inline constexpr std::size_t kMaxEvalStack = 24;

enum DeoptReason : std::uint8_t {
    kDeoptNone = 0,
    kDeoptUnsupported = 1,
    kDeoptTypeMismatch = 2,
    kDeoptDstHasRc = 3,
    kDeoptBudget = 4,
    kDeoptDivZero = 5,
    kDeoptHostError = 6,
    kDeoptOom = 7,
    kDeoptStackOverflow = 8,
};

inline const char *deopt_reason_name(std::uint8_t reason) noexcept {
    switch (reason) {
    case kDeoptNone:
        return "none";
    case kDeoptUnsupported:
        return "unsupported_op";
    case kDeoptTypeMismatch:
        return "type_mismatch";
    case kDeoptDstHasRc:
        return "dst_has_rc";
    case kDeoptBudget:
        return "budget_exhausted";
    case kDeoptDivZero:
        return "div_by_zero";
    case kDeoptHostError:
        return "host_error";
    case kDeoptOom:
        return "out_of_memory";
    case kDeoptStackOverflow:
        return "stack_overflow";
    default:
        return "unknown";
    }
}

enum OpTag : std::uint8_t {
    kOpTagPrologue = 0,
    kOpTagLoadLocal = 1,
    kOpTagStoreLocal = 2,
    kOpTagLoadImm = 3,
    kOpTagAdd = 4,
    kOpTagSub = 5,
    kOpTagMul = 6,
    kOpTagShl = 7,
    kOpTagShr = 8,
    kOpTagAnd = 9,
    kOpTagOr = 10,
    kOpTagXor = 11,
    kOpTagNeg = 12,
    kOpTagNot = 13,
    kOpTagDiv = 14,
    kOpTagMod = 15,
    kOpTagCmp = 16,
    kOpTagBranch = 17,
    kOpTagBranchCmp = 18,
    kOpTagFusedInc = 19,
    kOpTagDeopt = 20,
    kOpTagRet = 21,
    kOpTagGetVar = 22,
    kOpTagSetVar = 23,
    kOpTagCall = 24,
    kOpTagPopz = 25,
    kOpTagDup = 26,
    kOpTagConv = 27,
    kOpTagEpilogue = 28,
    kOpTagConstVal = 29,
    kOpTagGetVarExt = 30,
    kOpTagSetVarExt = 31,
    kOpTagEnv = 32,
};

struct Header {
    std::array<char, 8> magic = kMagic;
    std::uint32_t abi_version = kAbiVersion;
    std::uint32_t data_win_size = 0;
    std::uint64_t data_win_hash = 0;
    std::uint32_t entry_count = 0;
    std::uint32_t code_bytes = 0;
    std::uint32_t debug_offset = 0;
    std::uint32_t debug_entry_count = 0;
    std::uint32_t debug_string_bytes = 0;
};
static_assert(sizeof(Header) == 48);

enum EntryFlags : std::uint16_t {
    kEntryFlagNone = 0,
    kEntryFlagHasLoop = 1 << 0,
    kEntryFlagPureI32 = 1 << 1,
    kEntryFlagFullScript = 1 << 2,
};

struct Entry {
    std::uint32_t code_id = 0;
    std::uint32_t code_offset = 0;
    std::uint64_t bytecode_hash = 0;
    std::uint32_t code_size = 0;
    std::uint16_t entry_pc = 0;
    std::uint16_t flags = 0;
    std::uint16_t expected_local_count = 0;
    std::uint16_t debug_first = 0;
    std::uint16_t debug_count = 0;
    std::uint16_t compiled_ops = 0;
};
static_assert(sizeof(Entry) == 32);

struct DebugEntry {
    std::uint32_t thumb_offset = 0;
    std::uint32_t gml_pc = 0;
    std::uint32_t text_offset = 0;
    std::uint16_t gml_insn_index = 0;
    std::uint8_t op_tag = 0;
    std::uint8_t aux = 0;
};
static_assert(sizeof(DebugEntry) == 16);

inline constexpr int kCtxOffLocalSlots = 0;
inline constexpr int kCtxOffLocalPresent = 4;
inline constexpr int kCtxOffGmlPc = 8;
inline constexpr int kCtxOffBudget = 12;
inline constexpr int kCtxOffEvalSp = 16;
inline constexpr int kCtxOffEnv = 20;
inline constexpr int kCtxOffInsns = 24;
inline constexpr int kCtxOffVarCache = 28;
inline constexpr int kCtxOffVarCacheGen = 32;
inline constexpr int kCtxOffEngineGenPtr = 36;
inline constexpr int kCtxOffSelfStore = 40;
inline constexpr int kCtxOffSelfGenPtr = 44;
inline constexpr int kCtxOffGlobalStore = 48;
inline constexpr int kCtxOffGlobalGenPtr = 52;
inline constexpr int kCtxOffEvalStack = 56;

inline constexpr int kHostOffI32Div = 4;
inline constexpr int kHostOffI32Mod = 8;
inline constexpr int kHostOffGetVar = 12;
inline constexpr int kHostOffSetVar = 16;
inline constexpr int kHostOffCallFn = 20;
inline constexpr int kHostOffBinopVal = 24;
inline constexpr int kHostOffCmpVal = 28;
inline constexpr int kHostOffValCopy = 32;
inline constexpr int kHostOffValRelease = 36;
inline constexpr int kHostOffToTruthy = 40;
inline constexpr int kHostOffLoadConst = 44;
inline constexpr int kHostOffLoadLocal = 48;
inline constexpr int kHostOffStoreLocal = 52;
inline constexpr int kHostOffUnaryVal = 56;
inline constexpr int kHostOffConvVal = 60;
inline constexpr int kHostOffGetVarExt = 64;
inline constexpr int kHostOffSetVarExt = 68;
inline constexpr int kHostOffPushEnv = 72;
inline constexpr int kHostOffPopEnv = 76;

struct AotCtx {
    std::uint64_t *local_slots = nullptr;
    std::uint64_t *local_present = nullptr;     // +4  (uint64_t[2] presence bitmask)
    std::uint32_t gml_pc = 0;
    std::uint32_t budget = 0;                   // +12 (event instruction budget)
    std::int32_t eval_sp = 0;
    void *env = nullptr;
    const void *insns = nullptr;                // +24  (Instruction*)
    const void *var_cache = nullptr;            // +28  (DsiVariableCacheEntry[256])
    std::uint32_t var_cache_gen = 0;            // +32
    const std::uint32_t *engine_gen_ptr = nullptr; // +36
    const void *self_store = nullptr;           // +40  (VariableStore*)
    const std::uint32_t *self_gen_ptr = nullptr;   // +44
    const void *global_store = nullptr;         // +48  (VariableStore*)
    const std::uint32_t *global_gen_ptr = nullptr; // +52
    std::uint64_t eval_stack[kMaxEvalStack]{};
};
#if defined(__arm__) && !defined(__aarch64__)
static_assert(offsetof(AotCtx, local_slots) == kCtxOffLocalSlots);
static_assert(offsetof(AotCtx, local_present) == kCtxOffLocalPresent);
static_assert(offsetof(AotCtx, gml_pc) == kCtxOffGmlPc);
static_assert(offsetof(AotCtx, budget) == kCtxOffBudget);
static_assert(offsetof(AotCtx, eval_sp) == kCtxOffEvalSp);
static_assert(offsetof(AotCtx, env) == kCtxOffEnv);
static_assert(offsetof(AotCtx, eval_stack) == kCtxOffEvalStack);
static_assert(offsetof(AotCtx, insns) == kCtxOffInsns);
static_assert(offsetof(AotCtx, var_cache) == kCtxOffVarCache);
static_assert(offsetof(AotCtx, var_cache_gen) == kCtxOffVarCacheGen);
static_assert(offsetof(AotCtx, engine_gen_ptr) == kCtxOffEngineGenPtr);
static_assert(offsetof(AotCtx, self_store) == kCtxOffSelfStore);
static_assert(offsetof(AotCtx, self_gen_ptr) == kCtxOffSelfGenPtr);
static_assert(offsetof(AotCtx, global_store) == kCtxOffGlobalStore);
static_assert(offsetof(AotCtx, global_gen_ptr) == kCtxOffGlobalGenPtr);
#endif

struct AotHostTable {
    std::uint32_t abi_version = kAbiVersion;
    int (*i32_div)(std::int32_t a, std::int32_t b, std::int32_t *out) = nullptr;
    int (*i32_mod)(std::int32_t a, std::int32_t b, std::int32_t *out) = nullptr;
    int (*get_var)(AotCtx *ctx, std::uint32_t insn_idx, std::uint64_t *out) = nullptr;
    int (*set_var)(AotCtx *ctx, std::uint32_t insn_idx, const std::uint64_t *in) = nullptr;
    int (*call_fn)(AotCtx *ctx, std::uint32_t insn_idx, std::uint64_t *args,
                   std::uint32_t argc, std::uint64_t *out) = nullptr;
    int (*binop_val)(AotCtx *ctx, std::uint32_t insn_idx, const std::uint64_t *a,
                     const std::uint64_t *b, std::uint64_t *out) = nullptr;
    int (*cmp_val)(AotCtx *ctx, std::uint32_t cmp_op, const std::uint64_t *a,
                   const std::uint64_t *b, std::int32_t *out_bool) = nullptr;
    void (*val_copy)(std::uint64_t *dst, const std::uint64_t *src) = nullptr;
    void (*val_release)(std::uint64_t *v) = nullptr;
    int (*to_truthy)(const std::uint64_t *v) = nullptr;
    int (*load_const)(AotCtx *ctx, std::uint32_t insn_idx, std::uint64_t *out) = nullptr;
    int (*load_local)(AotCtx *ctx, std::uint32_t slot, std::uint32_t insn_idx,
                      std::uint64_t *out) = nullptr;
    int (*store_local)(AotCtx *ctx, std::uint32_t slot, const std::uint64_t *in) = nullptr;
    int (*unary_val)(AotCtx *ctx, std::uint32_t insn_idx, const std::uint64_t *a,
                     std::uint64_t *out) = nullptr;
    int (*conv_val)(AotCtx *ctx, std::uint32_t insn_idx, const std::uint64_t *a,
                    std::uint64_t *out) = nullptr;
    int (*get_var_ext)(AotCtx *ctx, std::uint32_t insn_idx, std::uint64_t *base,
                       std::uint32_t addr_argc, std::uint64_t *out) = nullptr;
    int (*set_var_ext)(AotCtx *ctx, std::uint32_t insn_idx, std::uint64_t *base,
                       std::uint32_t pop_count) = nullptr;
    int (*push_env)(AotCtx *ctx, std::uint64_t *scope_val, std::int32_t *out_skip) = nullptr;
    int (*pop_env)(AotCtx *ctx, std::uint32_t insn_idx, std::int32_t *out_again) = nullptr;
};
#if defined(__arm__) && !defined(__aarch64__)
static_assert(offsetof(AotHostTable, abi_version) == 0);
static_assert(offsetof(AotHostTable, i32_div) == kHostOffI32Div);
static_assert(offsetof(AotHostTable, i32_mod) == kHostOffI32Mod);
static_assert(offsetof(AotHostTable, get_var) == kHostOffGetVar);
static_assert(offsetof(AotHostTable, set_var) == kHostOffSetVar);
static_assert(offsetof(AotHostTable, call_fn) == kHostOffCallFn);
static_assert(offsetof(AotHostTable, binop_val) == kHostOffBinopVal);
static_assert(offsetof(AotHostTable, cmp_val) == kHostOffCmpVal);
static_assert(offsetof(AotHostTable, val_copy) == kHostOffValCopy);
static_assert(offsetof(AotHostTable, val_release) == kHostOffValRelease);
static_assert(offsetof(AotHostTable, to_truthy) == kHostOffToTruthy);
static_assert(offsetof(AotHostTable, load_const) == kHostOffLoadConst);
static_assert(offsetof(AotHostTable, load_local) == kHostOffLoadLocal);
static_assert(offsetof(AotHostTable, store_local) == kHostOffStoreLocal);
static_assert(offsetof(AotHostTable, unary_val) == kHostOffUnaryVal);
static_assert(offsetof(AotHostTable, conv_val) == kHostOffConvVal);
static_assert(offsetof(AotHostTable, get_var_ext) == kHostOffGetVarExt);
static_assert(offsetof(AotHostTable, set_var_ext) == kHostOffSetVarExt);
static_assert(offsetof(AotHostTable, push_env) == kHostOffPushEnv);
static_assert(offsetof(AotHostTable, pop_env) == kHostOffPopEnv);
#endif

using AotEntryFn = std::uint32_t (*)(const AotHostTable *host, AotCtx *ctx, std::uint32_t start_pc);

inline std::uint64_t fnv1a64(const std::uint8_t *data, std::size_t size) noexcept {
    std::uint64_t h = 14695981039346656037ULL;
    for (std::size_t i = 0; i < size; ++i) {
        h ^= static_cast<std::uint64_t>(data[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

inline std::uint32_t pack_deopt(std::uint32_t gml_pc, DeoptReason reason) noexcept {
    return (gml_pc << 8) | static_cast<std::uint32_t>(reason);
}

} // namespace regml::aot
