#pragma once

#include "bridge.hpp"
#include "arithmetic.hpp"

// Include after the ReXGlue PPCContext declaration. The overlay generator
// replaces the original memory/dispatch macros, not the PPC instruction code.
#define VITA_REX_EXEC(token) (::vita_recomp::Execution<PPCContext>::from(token))
#define VITA_REX_MEM (VITA_REX_EXEC(base).memory)

#define REX_LOAD_U8(a) (VITA_REX_MEM.load<uint8_t>(uint32_t(a)))
#define REX_LOAD_U16(a) (VITA_REX_MEM.load<uint16_t>(uint32_t(a)))
#define REX_LOAD_U32(a) (VITA_REX_MEM.load<uint32_t>(uint32_t(a)))
#define REX_LOAD_U64(a) (VITA_REX_MEM.load<uint64_t>(uint32_t(a)))
#define REX_STORE_U8(a,v) (VITA_REX_MEM.store<uint8_t>(uint32_t(a),uint8_t(v)))
#define REX_STORE_U16(a,v) (VITA_REX_MEM.store<uint16_t>(uint32_t(a),uint16_t(v)))
#define REX_STORE_U32(a,v) (VITA_REX_MEM.store<uint32_t>(uint32_t(a),uint32_t(v)))
#define REX_STORE_U64(a,v) (VITA_REX_MEM.store<uint64_t>(uint32_t(a),uint64_t(v)))
#define REX_LOAD_STRING(a,n) (VITA_REX_MEM.read_string(uint32_t(a),size_t(n)))
#define REX_MM_LOAD_U8(a) (VITA_REX_MEM.mm_load<uint8_t>(uint32_t(a)))
#define REX_MM_LOAD_U16(a) (VITA_REX_MEM.mm_load<uint16_t>(uint32_t(a)))
#define REX_MM_LOAD_U32(a) (VITA_REX_MEM.mm_load<uint32_t>(uint32_t(a)))
#define REX_MM_LOAD_U64(a) (VITA_REX_MEM.mm_load<uint64_t>(uint32_t(a)))
#define REX_MM_STORE_U8(a,v) (VITA_REX_MEM.mm_store<uint8_t>(uint32_t(a),uint8_t(v)))
#define REX_MM_STORE_U16(a,v) (VITA_REX_MEM.mm_store<uint16_t>(uint32_t(a),uint16_t(v)))
#define REX_MM_STORE_U32(a,v) (VITA_REX_MEM.mm_store<uint32_t>(uint32_t(a),uint32_t(v)))
#define REX_MM_STORE_U64(a,v) (VITA_REX_MEM.mm_store<uint64_t>(uint32_t(a),uint64_t(v)))

#define REX_VITA_RAW_READ(a,n) (VITA_REX_MEM.raw_read(uint32_t(a),size_t(n),size_t(n)))
#define REX_VITA_RAW_WRITE(a,n) (VITA_REX_MEM.raw_write(uint32_t(a),size_t(n),size_t(n)))
#define REX_CALL_FUNC(x) x(ctx,base)
#define REX_LOOKUP_FUNC(token,a) (VITA_REX_EXEC(token).lookup(uint32_t(a)))
#define REX_CALL_INDIRECT_FUNC(a) do { \
    const uint32_t target_ = uint32_t(a); \
    ctx.last_indirect_target = target_; \
    VITA_REX_EXEC(base).call(target_,ctx); \
} while (0)

// The old raw-address operation had no size or access type. Deliberately not
// defined. The overlay tool recognizes the exact supported instruction forms.
