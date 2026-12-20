#if defined(__arm__) && !defined(__EMSCRIPTEN__)
// xyo-cpp: AArch32 host-helper dispatch/wrappers.  Keep in sync with
// rt_symbols.cpp prototypes when new host helpers are used by native
// lowering.  Each wrapper marshals x86-role virtual registers to the
// AAPCS32 C ABI of the real helper.
#include "a32_abi.hpp"

#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <type_traits>

#include "../jit.hpp"
#include "../../core/gc.hpp"
#include "../../core/slist.hpp"
#include "../../core/sstr.hpp"
#include "../../core/value.hpp"
#include "../../engine/runtime.hpp"
#include "../../engine/thread.hpp"
#include "../../model/target.hpp"
#include "../../model/variable.hpp"

extern "C" int puts(const char*);
namespace xyo::native_detail { int32_t intExactOk(uint64_t, int32_t); }

using namespace xyo;
using namespace xyo::native::a32;

template <class T>
static T a32Arg(uint64_t bits) {
    if constexpr (std::is_same_v<T, double>)
        return std::bit_cast<double>(bits);
    else if constexpr (std::is_pointer_v<T>)
        return reinterpret_cast<T>(
            static_cast<uintptr_t>(static_cast<uint32_t>(bits)));
    else if constexpr (std::is_same_v<T, bool>)
        return (bits & 0xffu) != 0;
    else if constexpr (std::is_integral_v<T> && sizeof(T) <= 4)
        return static_cast<T>(static_cast<uint32_t>(bits));
    else
        return static_cast<T>(bits);
}

namespace {
extern "C" {
XYO_JIT_HELPER_ABI void xyo_yield(xyo::JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_wait_begin(xyo::JitCtx* p0, double p1);
XYO_JIT_HELPER_ABI int32_t xyo_wait_poll(xyo::JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_loop_yield(xyo::JitCtx* p0);
XYO_JIT_HELPER_ABI int32_t xyo_warp_yield_due(xyo::JitCtx* p0);
XYO_JIT_HELPER_ABI double xyo_to_num(uint64_t p0);
XYO_JIT_HELPER_ABI uint64_t xyo_num(double p0);
XYO_JIT_HELPER_ABI int32_t xyo_truthy(uint64_t p0);
XYO_JIT_HELPER_ABI uint64_t xyo_join(uint64_t p0, uint64_t p1);
XYO_JIT_HELPER_ABI uint64_t xyo_join_suffix(uint64_t p0, uint64_t p1);
XYO_JIT_HELPER_ABI uint64_t xyo_letterof(uint64_t p0, uint64_t p1);
XYO_JIT_HELPER_ABI uint64_t xyo_strlen(uint64_t p0);
XYO_JIT_HELPER_ABI xyo::SStr* const* xyo_ascii_cache(void);
XYO_JIT_HELPER_ABI uint64_t xyo_strcontains(uint64_t p0, uint64_t p1);
XYO_JIT_HELPER_ABI uint64_t xyo_add(uint64_t p0, uint64_t p1);
XYO_JIT_HELPER_ABI uint64_t xyo_sub(uint64_t p0, uint64_t p1);
XYO_JIT_HELPER_ABI uint64_t xyo_mul(uint64_t p0, uint64_t p1);
XYO_JIT_HELPER_ABI uint64_t xyo_div(uint64_t p0, uint64_t p1);
XYO_JIT_HELPER_ABI uint64_t xyo_mod(uint64_t p0, uint64_t p1);
XYO_JIT_HELPER_ABI int32_t xyo_lt(uint64_t p0, uint64_t p1);
XYO_JIT_HELPER_ABI int32_t xyo_gt(uint64_t p0, uint64_t p1);
XYO_JIT_HELPER_ABI int32_t xyo_eq(uint64_t p0, uint64_t p1);
XYO_JIT_HELPER_ABI double xyo_round(double p0);
XYO_JIT_HELPER_ABI double xyo_math_abs(xyo::JitCtx* p0, double p1);
XYO_JIT_HELPER_ABI double xyo_math_floor(xyo::JitCtx* p0, double p1);
XYO_JIT_HELPER_ABI double xyo_math_ceil(xyo::JitCtx* p0, double p1);
XYO_JIT_HELPER_ABI double xyo_math_sqrt(xyo::JitCtx* p0, double p1);
XYO_JIT_HELPER_ABI double xyo_math_sin(xyo::JitCtx* p0, double p1);
XYO_JIT_HELPER_ABI double xyo_math_cos(xyo::JitCtx* p0, double p1);
XYO_JIT_HELPER_ABI double xyo_math_tan(xyo::JitCtx* p0, double p1);
XYO_JIT_HELPER_ABI double xyo_math_asin(xyo::JitCtx* p0, double p1);
XYO_JIT_HELPER_ABI double xyo_math_acos(xyo::JitCtx* p0, double p1);
XYO_JIT_HELPER_ABI double xyo_math_atan(xyo::JitCtx* p0, double p1);
XYO_JIT_HELPER_ABI double xyo_math_ln(xyo::JitCtx* p0, double p1);
XYO_JIT_HELPER_ABI double xyo_math_log(xyo::JitCtx* p0, double p1);
XYO_JIT_HELPER_ABI double xyo_math_exp(xyo::JitCtx* p0, double p1);
XYO_JIT_HELPER_ABI double xyo_math_pow10(xyo::JitCtx* p0, double p1);
XYO_JIT_HELPER_ABI const double* xyo_math_ln_table_data(void);
XYO_JIT_HELPER_ABI const double* xyo_math_exp_table_data(void);
XYO_JIT_HELPER_ABI const double* xyo_math_pow10_table_data(void);
XYO_JIT_HELPER_ABI void xyo_varslot_init(xyo::JitCtx* p0, uint64_t p1, const char* p2, const char16_t* p3, int32_t p4);
XYO_JIT_HELPER_ABI uint64_t xyo_native_canonical_number(uint64_t p0);
XYO_JIT_HELPER_ABI void xyo_stop_all_begin(xyo::JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_var_monitor(xyo::JitCtx* p0, const char* p1, int32_t p2);
XYO_JIT_HELPER_ABI void xyo_pen_setsize(xyo::JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI uint64_t xyo_snd_getvolume(xyo::JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_snd_setvolume(xyo::JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_snd_changevolume(xyo::JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_stop_script_begin(xyo::JitCtx* p0);
XYO_JIT_HELPER_ABI int32_t xyo_ctl_deleteclone_begin(xyo::JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_empty_repeat_warp(xyo::JitCtx* p0, double p1);
XYO_JIT_HELPER_ABI void xyo_list_add(xyo::JitCtx* p0, xyo::Variable* p1, uint64_t p2);
XYO_JIT_HELPER_ABI void xyo_list_delete(xyo::JitCtx* p0, xyo::Variable* p1, uint64_t p2);
XYO_JIT_HELPER_ABI void xyo_list_deleteall(xyo::JitCtx* p0, xyo::Variable* p1);
XYO_JIT_HELPER_ABI void xyo_list_insert(xyo::JitCtx* p0, xyo::Variable* p1, uint64_t p2, uint64_t p3);
XYO_JIT_HELPER_ABI void xyo_list_insert_delete(xyo::JitCtx*, xyo::Variable*, uint64_t, uint64_t, uint32_t);
XYO_JIT_HELPER_ABI void xyo_list_replace(xyo::JitCtx* p0, xyo::Variable* p1, uint64_t p2, uint64_t p3);
XYO_JIT_HELPER_ABI uint64_t xyo_list_item(xyo::JitCtx* p0, xyo::Variable* p1, uint64_t p2);
XYO_JIT_HELPER_ABI uint64_t xyo_list_itemnum(xyo::JitCtx* p0, xyo::Variable* p1, uint64_t p2);
XYO_JIT_HELPER_ABI uint64_t xyo_list_length(xyo::JitCtx* p0, xyo::Variable* p1);
XYO_JIT_HELPER_ABI uint64_t xyo_list_contains(xyo::JitCtx* p0, xyo::Variable* p1, uint64_t p2);
XYO_JIT_HELPER_ABI uint64_t xyo_list_contents(xyo::JitCtx* p0, xyo::Variable* p1);
XYO_JIT_HELPER_ABI int32_t xyo_wait_should_yield(xyo::JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_bcastwait_begin_v(xyo::JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI int32_t xyo_bcastwait_step(xyo::JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_empty_repeat_begin(xyo::JitCtx* p0, double p1);
XYO_JIT_HELPER_ABI int32_t xyo_empty_repeat_step(xyo::JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_mot_glidebegin_xy(xyo::JitCtx* p0, uint64_t p1, uint64_t p2, uint64_t p3);
XYO_JIT_HELPER_ABI void xyo_mot_glidebegin_to(xyo::JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI int32_t xyo_mot_glidestep(xyo::JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_looks_backdropbegin(xyo::JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI int32_t xyo_looks_backdropstep(xyo::JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_looks_saybegin(xyo::JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI void xyo_looks_thinkbegin(xyo::JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI void xyo_sns_askbegin(xyo::JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI int32_t xyo_snd_playbegin(xyo::JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI int32_t xyo_music_playnote_begin(xyo::JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI int32_t xyo_music_playdrum_begin(xyo::JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI int32_t xyo_music_mididrum_begin(xyo::JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI int32_t xyo_music_rest_begin(xyo::JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI int32_t xyo_snd_seteffect_begin(xyo::JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI int32_t xyo_snd_changeeffect_begin(xyo::JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI int32_t xyo_snd_setvolume_begin(xyo::JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI int32_t xyo_snd_changevolume_begin(xyo::JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_rt_setarg(const void* p0, const char* p1, uint64_t p2);
XYO_JIT_HELPER_ABI uint64_t xyo_rt_compat(xyo::JitCtx* p0, const void* p1);
XYO_JIT_HELPER_ABI int32_t xyo_proc_push_ex(xyo::JitCtx* p0, const char* p1, const void* p2, int32_t p3, const char* p4, int32_t p5, int32_t p6, int32_t p7);
XYO_JIT_HELPER_ABI void xyo_proc_pop(xyo::JitCtx* p0);
XYO_JIT_HELPER_ABI int32_t xyo_recursion_yield_due(xyo::JitCtx* p0);
XYO_JIT_HELPER_ABI double xyo_sns_dayssince2000_f64(xyo::JitCtx* p0);
XYO_JIT_HELPER_ABI double xyo_timer(xyo::JitCtx* p0);int xyo_matpow(void* p0, double p1, const xyo::Value* const* p2, int64_t p3, const int64_t* p4, int64_t p5, int64_t p6, double* p7, const int32_t* p8, const uint8_t* p9, int32_t p10, int32_t p11, int32_t p12, const int64_t* p13);
int xyo_par_for(xyo::JitCtx* p0, int64_t p1, double p2, double p3, void** p4, int64_t* p5, int64_t p6, void (*p7)(xyo::JitCtx*, int64_t, double, void**, int64_t*));
XYO_JIT_HELPER_ABI void xyo_yield_fast(xyo::Fiber* p0);
XYO_JIT_HELPER_ABI void xyo_yield_fast_direct(xyo::Fiber* p0);
XYO_JIT_HELPER_ABI int32_t xyo_is_stuck(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_wait_yield(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_wait_event_yield(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_wait_event_done(JitCtx* p0);
XYO_JIT_HELPER_ABI int32_t xyo_rt_gc_soft_budget_due(JitCtx* p0);
XYO_JIT_HELPER_ABI uint64_t xyo_gc_epoch(void);
XYO_JIT_HELPER_ABI double xyo_to_num_uncached(SStr* p0);
XYO_JIT_HELPER_ABI int32_t xyo_int_exact_ok(uint64_t p0, int32_t p1);
XYO_JIT_HELPER_ABI uint64_t xyo_undefined(void);
XYO_JIT_HELPER_ABI uint64_t xyo_to_str(uint64_t p0);
XYO_JIT_HELPER_ABI double xyo_log(double p0);
XYO_JIT_HELPER_ABI double xyo_asin(double p0);
XYO_JIT_HELPER_ABI double xyo_acos(double p0);
XYO_JIT_HELPER_ABI double xyo_atan(double p0);
XYO_JIT_HELPER_ABI double xyo_exp(double p0);
XYO_JIT_HELPER_ABI int32_t xyo_not(uint64_t p0);
XYO_JIT_HELPER_ABI int32_t xyo_and(uint64_t p0, uint64_t p1);
XYO_JIT_HELPER_ABI int32_t xyo_or(uint64_t p0, uint64_t p1);
XYO_JIT_HELPER_ABI uint64_t xyo_random(JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI uint64_t xyo_arg_missing_string(JitCtx* p0, const char16_t* p1, uint32_t p2);
XYO_JIT_HELPER_ABI uint64_t xyo_arg_missing_boolean(JitCtx* p0, const char16_t* p1, uint32_t p2);
XYO_JIT_HELPER_ABI double xyo_mathop(JitCtx* p0, int32_t p1, double p2);
XYO_JIT_HELPER_ABI int32_t xyo_letter_eq(uint64_t p0, uint64_t p1, int32_t p2);
XYO_JIT_HELPER_ABI int32_t xyo_letter_eq_i(int32_t p0, uint64_t p1, int32_t p2);
XYO_JIT_HELPER_ABI uint64_t xyo_var_get(JitCtx* p0, const char* p1, const char16_t* p2);
XYO_JIT_HELPER_ABI void xyo_var_set(JitCtx* p0, const char* p1, const char16_t* p2, uint64_t p3);
XYO_JIT_HELPER_ABI void xyo_wait_notify_var_store(JitCtx* p0, Variable* p1);
XYO_JIT_HELPER_ABI void xyo_var_change(JitCtx* p0, const char* p1, const char16_t* p2, uint64_t p3);
XYO_JIT_HELPER_ABI uint64_t xyo_arg_get(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_rt_wait(JitCtx* p0, double p1);
XYO_JIT_HELPER_ABI void xyo_stop_all(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_stop_others(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_stop_script(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_broadcast_v(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_broadcast_wait_v(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_broadcast_wait_lit(JitCtx* p0, const char16_t* p1, uint32_t p2);
XYO_JIT_HELPER_ABI void xyo_bcastwait_begin_lit(JitCtx* p0, const char16_t* p1, uint32_t p2);
XYO_JIT_HELPER_ABI const void* xyo_rt_aot_cached(void* p0);
XYO_JIT_HELPER_ABI uint64_t xyo_rt_reporter(JitCtx* p0, const char* p1);
XYO_JIT_HELPER_ABI uint64_t xyo_rt_async_reporter(JitCtx* p0, const char* p1);
XYO_JIT_HELPER_ABI uint64_t xyo_rt_async_reporter_rooted(JitCtx* p0, const char* p1, const uint64_t* p2, uint32_t p3);
XYO_JIT_HELPER_ABI uint64_t xyo_rt_nested_osr_arg_get(JitCtx* p0, const char* p1, const char16_t* p2, uint32_t p3);
XYO_JIT_HELPER_ABI uint64_t xyo_rt_nested_osr_arg_peek(JitCtx* p0, const char16_t* p1, uint32_t p2);
XYO_JIT_HELPER_ABI void xyo_rt_nested_osr_yield_checkpoint(JitCtx* p0, double p1);
XYO_JIT_HELPER_ABI void xyo_rt_nested_osr_inner_yield_checkpoint(JitCtx* p0, double p1, double p2);
XYO_JIT_HELPER_ABI void xyo_rt_nested_osr_triple_yield_checkpoint(JitCtx* p0, double p1, double p2, double p3);
XYO_JIT_HELPER_ABI void xyo_rt_nested_osr_quad_yield_checkpoint(JitCtx* p0, double p1, double p2, double p3, double p4);
XYO_JIT_HELPER_ABI void xyo_proc_push(JitCtx* p0, const char* p1, const void* p2, int32_t p3, const char* p4, int32_t p5, int32_t p6);
XYO_JIT_HELPER_ABI void xyo_coro_push_frame(JitCtx* p0, void* p1, uint64_t p2);
XYO_JIT_HELPER_ABI void* xyo_coro_top_frame(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_coro_pop_frame(JitCtx* p0, void* p1);
XYO_JIT_HELPER_ABI void xyo_proc_frame_init_root_verified(JitCtx* p0, uint64_t p1, uint64_t p2, uint64_t p3);
XYO_JIT_HELPER_ABI void xyo_ir001_list_content_write_begin(void);
XYO_JIT_HELPER_ABI void xyo_ir001_list_content_write_end(void);
XYO_JIT_HELPER_ABI void xyo_ir001_scalar_read_eval(JitCtx* p0, uint64_t p1, const char* p2, uint64_t p3);
XYO_JIT_HELPER_ABI uint64_t xyo_ir001_list_read_epoch(void);
XYO_JIT_HELPER_ABI void xyo_ir001_list_read_eval(JitCtx* p0, uint64_t p1, const char* p2, uint64_t p3, uint64_t p4, uint64_t p5);
XYO_JIT_HELPER_ABI void xyo_rt_capture_llvm_ssa(JitCtx* p0, const uint64_t* p1, const uint64_t* p2, uint32_t p3, uint32_t p4, uint32_t p5, uint64_t p6, uint64_t p7, uint64_t p8, uint64_t p9, uint32_t p10, uint32_t p11, const uint32_t* p12, uint32_t p13, uint32_t p14, const uint32_t* p15, const uint32_t* p16);
XYO_JIT_HELPER_ABI void xyo_proc_frame_enter(JitCtx* p0, const char* p1, const char* p2, const uint64_t* p3, uint32_t p4);
XYO_JIT_HELPER_ABI void xyo_proc_frame_enter_rev(JitCtx* p0, const char* p1, const char* p2, const uint64_t* p3, uint32_t p4, uint64_t p5);
XYO_JIT_HELPER_ABI void xyo_proc_frame_enter_verified(JitCtx* p0, const char* p1, const char* p2, const uint64_t* p3, uint32_t p4, uint64_t p5, uint64_t p6, uint64_t p7);
XYO_JIT_HELPER_ABI void xyo_proc_frame_enter_verified_rootpath(JitCtx* p0, const char* p1, const char* p2, const uint64_t* p3, uint32_t p4, uint64_t p5, uint64_t p6, uint64_t p7, const char* const* p8, const uint64_t* p9, uint32_t p10);
XYO_JIT_HELPER_ABI void xyo_proc_frame_leave(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_proc_frame_body_started(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_proc_frame_statement_started(JitCtx* p0, const char* p1);
XYO_JIT_HELPER_ABI void xyo_proc_frame_checkpoint(JitCtx* p0, const char* p1, uint64_t p2);
XYO_JIT_HELPER_ABI void xyo_proc_frame_checkpoint_path(JitCtx* p0, const char* const* p1, const uint64_t* p2, uint32_t p3);
XYO_JIT_HELPER_ABI void xyo_proc_frame_checkpoint_path_phase(JitCtx* p0, const char* const* p1, const uint64_t* p2, uint32_t p3, uint32_t p4);
XYO_JIT_HELPER_ABI void* xyo_transient_begin(uint64_t p0, uint64_t* p1);
XYO_JIT_HELPER_ABI void xyo_transient_append(void* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_transient_append_value(void* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_transient_append_packed(void* p0, uint64_t p1, uint32_t p2);
XYO_JIT_HELPER_ABI void xyo_transient_append_repeat_packed(void* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI void xyo_transient_append_repeat_string(void* p0, uint64_t p1, uint32_t p2);
XYO_JIT_HELPER_ABI void xyo_transient_append_repeat_value(void* p0, uint64_t p1, uint32_t p2);
XYO_JIT_HELPER_ABI void xyo_transient_flush(void* p0, uint64_t* p1);
XYO_JIT_HELPER_ABI void xyo_transient_finish(void* p0, uint64_t* p1);
XYO_JIT_HELPER_ABI void* xyo_transient_resume(void* p0, uint64_t* p1);
XYO_JIT_HELPER_ABI void xyo_mega_bench_end(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_mot_movesteps(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_mot_gotoxy(JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI void xyo_mot_setxy_num(JitCtx* p0, double p1, double p2);
XYO_JIT_HELPER_ABI void xyo_mot_goto(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_mot_turnright(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_mot_turnleft(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_mot_pointdir(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_mot_pointtowards(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_mot_glidexy(JitCtx* p0, uint64_t p1, uint64_t p2, uint64_t p3);
XYO_JIT_HELPER_ABI void xyo_mot_glideto(JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI void xyo_mot_edgebounce(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_mot_setrotstyle(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_mot_changex(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_mot_setx(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_mot_changey(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_mot_sety(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI uint64_t xyo_mot_getx(JitCtx* p0);
XYO_JIT_HELPER_ABI uint64_t xyo_mot_gety(JitCtx* p0);
XYO_JIT_HELPER_ABI uint64_t xyo_mot_getdir(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_looks_say(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_looks_think(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_looks_saysecs(JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI void xyo_looks_thinksecs(JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI void xyo_looks_show(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_looks_hide(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_looks_switchcostume(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_looks_nextcostume(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_looks_switchbackdrop(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_looks_nextbackdrop(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_looks_switchbackdropwait(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_looks_changeeffect(JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI void xyo_looks_seteffect(JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI void xyo_looks_cleareffects(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_looks_changesize(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_looks_setsize(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_looks_frontback(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_looks_fwdbacklayers(JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI uint64_t xyo_looks_size(JitCtx* p0);
XYO_JIT_HELPER_ABI uint64_t xyo_looks_costumenumname(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI uint64_t xyo_looks_backdropnumname(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_touchingobj(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_touchingcolor(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_coloristouching(JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_distanceto(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_mousex(JitCtx* p0);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_mousey(JitCtx* p0);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_mousedown(JitCtx* p0);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_keypressed(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_sns_setdragmode(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_sns_resettimer(JitCtx* p0);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_current(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_dayssince2000(JitCtx* p0);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_loudness(JitCtx* p0);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_loud(JitCtx* p0);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_answer(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_sns_askwait(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_of(JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_username(JitCtx* p0);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_online(JitCtx* p0);
XYO_JIT_HELPER_ABI uint64_t xyo_ctl_getcounter(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_ctl_incrcounter(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_ctl_clearcounter(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_ctl_createclone(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_ctl_deleteclone(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_snd_play(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_snd_playwait(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_music_playnote(JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI void xyo_music_playdrum(JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI void xyo_music_mididrum(JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI void xyo_music_rest(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_music_setinstrument(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_music_midiinstrument(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_music_settempo(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_music_changetempo(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI uint64_t xyo_music_gettempo(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_snd_stopall(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_snd_seteffect(JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI void xyo_snd_changeeffect(JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI void xyo_snd_cleareffects(JitCtx* p0);Variable* xyo_jitVar(JitCtx* p0, const char* p1, const char16_t* p2, int p3);
XYO_JIT_HELPER_ABI void xyo_pen_up(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_pen_down(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_pen_clear(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_pen_stamp(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_pen_setcolor(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_pen_setcolor_ps(void* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_pen_changeparam(JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI void xyo_pen_setparam(JitCtx* p0, uint64_t p1, uint64_t p2);
XYO_JIT_HELPER_ABI void xyo_pen_changesize(JitCtx* p0, uint64_t p1);
XYO_JIT_HELPER_ABI void xyo_pen_recolor(JitCtx* p0);
XYO_JIT_HELPER_ABI void xyo_pen_paramnum(JitCtx* p0, int32_t p1, int32_t p2, double p3);
XYO_JIT_HELPER_ABI int32_t xyo_gpu_repeat(JitCtx* p0, const void* p1, double p2);
XYO_JIT_HELPER_ABI void xyo_list_reserve(void* p0, int64_t p1);
XYO_JIT_HELPER_ABI void xyo_par_slot(void* p0, int64_t p1, int64_t p2);
XYO_JIT_HELPER_ABI void* xyo_native_coro_create(JitCtx* p0, uint32_t p1, uint32_t p2, uint32_t p3);
XYO_JIT_HELPER_ABI void xyo_native_coro_destroy(void* p0);}

static uint64_t w_xyo_yield(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_yield(a32Arg<xyo::JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_wait_begin(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_wait_begin(a32Arg<xyo::JitCtx*>(vr[7]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return 0;
}

static uint64_t w_xyo_wait_poll(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_wait_poll(a32Arg<xyo::JitCtx*>(vr[7]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_loop_yield(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_loop_yield(a32Arg<xyo::JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_warp_yield_due(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_warp_yield_due(a32Arg<xyo::JitCtx*>(vr[7]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_to_num(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_to_num(a32Arg<uint64_t>(vr[7]));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_num(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_num(std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_truthy(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_truthy(a32Arg<uint64_t>(vr[7]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_join(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_join(a32Arg<uint64_t>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_join_suffix(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_join_suffix(a32Arg<uint64_t>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_letterof(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_letterof(a32Arg<uint64_t>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_strlen(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_strlen(a32Arg<uint64_t>(vr[7]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_ascii_cache(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    XYO_JIT_HELPER_ABI const auto r = xyo_ascii_cache();    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(r));
}

static uint64_t w_xyo_strcontains(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_strcontains(a32Arg<uint64_t>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_add(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_add(a32Arg<uint64_t>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_sub(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_sub(a32Arg<uint64_t>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_mul(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_mul(a32Arg<uint64_t>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_div(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_div(a32Arg<uint64_t>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_mod(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_mod(a32Arg<uint64_t>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_lt(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_lt(a32Arg<uint64_t>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_gt(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_gt(a32Arg<uint64_t>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_eq(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_eq(a32Arg<uint64_t>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_round(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_round(std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_math_abs(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_math_abs(a32Arg<xyo::JitCtx*>(vr[7]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_math_floor(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_math_floor(a32Arg<xyo::JitCtx*>(vr[7]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_math_ceil(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_math_ceil(a32Arg<xyo::JitCtx*>(vr[7]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_math_sqrt(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_math_sqrt(a32Arg<xyo::JitCtx*>(vr[7]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_math_sin(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_math_sin(a32Arg<xyo::JitCtx*>(vr[7]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_math_cos(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_math_cos(a32Arg<xyo::JitCtx*>(vr[7]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_math_tan(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_math_tan(a32Arg<xyo::JitCtx*>(vr[7]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_math_asin(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_math_asin(a32Arg<xyo::JitCtx*>(vr[7]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_math_acos(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_math_acos(a32Arg<xyo::JitCtx*>(vr[7]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_math_atan(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_math_atan(a32Arg<xyo::JitCtx*>(vr[7]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_math_ln(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_math_ln(a32Arg<xyo::JitCtx*>(vr[7]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_math_log(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_math_log(a32Arg<xyo::JitCtx*>(vr[7]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_math_exp(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_math_exp(a32Arg<xyo::JitCtx*>(vr[7]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_math_pow10(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_math_pow10(a32Arg<xyo::JitCtx*>(vr[7]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_math_ln_table_data(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    XYO_JIT_HELPER_ABI const auto r = xyo_math_ln_table_data();    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(r));
}

static uint64_t w_xyo_math_exp_table_data(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    XYO_JIT_HELPER_ABI const auto r = xyo_math_exp_table_data();    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(r));
}

static uint64_t w_xyo_math_pow10_table_data(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    XYO_JIT_HELPER_ABI const auto r = xyo_math_pow10_table_data();    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(r));
}

static uint64_t w_xyo_varslot_init(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_varslot_init(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<const char*>(vr[2]), a32Arg<const char16_t*>(vr[1]), a32Arg<int32_t>(vr[8]));
    return 0;
}

static uint64_t w_xyo_native_canonical_number(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_native_canonical_number(a32Arg<uint64_t>(vr[7]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_stop_all_begin(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_stop_all_begin(a32Arg<xyo::JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_var_monitor(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_var_monitor(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<const char*>(vr[6]), a32Arg<int32_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_pen_setsize(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_pen_setsize(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_snd_getvolume(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_snd_getvolume(a32Arg<xyo::JitCtx*>(vr[7]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_snd_setvolume(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_snd_setvolume(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_snd_changevolume(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_snd_changevolume(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_stop_script_begin(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_stop_script_begin(a32Arg<xyo::JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_ctl_deleteclone_begin(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_ctl_deleteclone_begin(a32Arg<xyo::JitCtx*>(vr[7]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_empty_repeat_warp(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_empty_repeat_warp(a32Arg<xyo::JitCtx*>(vr[7]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return 0;
}

static uint64_t w_xyo_list_add(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_list_add(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<xyo::Variable*>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_list_delete(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_list_delete(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<xyo::Variable*>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_list_deleteall(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_list_deleteall(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<xyo::Variable*>(vr[6]));
    return 0;
}

static uint64_t w_xyo_list_insert(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_list_insert(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<xyo::Variable*>(vr[6]), a32Arg<uint64_t>(vr[2]), a32Arg<uint64_t>(vr[1]));
    return 0;
}

static uint64_t w_xyo_list_insert_delete(uint64_t* vr, uint32_t oldsp) {
    (void)oldsp;
    xyo_list_insert_delete(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<xyo::Variable*>(vr[6]), a32Arg<uint64_t>(vr[2]), a32Arg<uint64_t>(vr[1]), a32Arg<uint32_t>(vr[8]));
    return 0;
}

static uint64_t w_xyo_list_replace(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_list_replace(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<xyo::Variable*>(vr[6]), a32Arg<uint64_t>(vr[2]), a32Arg<uint64_t>(vr[1]));
    return 0;
}

static uint64_t w_xyo_list_item(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_list_item(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<xyo::Variable*>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_list_itemnum(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_list_itemnum(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<xyo::Variable*>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_list_length(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_list_length(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<xyo::Variable*>(vr[6]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_list_contains(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_list_contains(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<xyo::Variable*>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_list_contents(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_list_contents(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<xyo::Variable*>(vr[6]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_wait_should_yield(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_wait_should_yield(a32Arg<xyo::JitCtx*>(vr[7]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_bcastwait_begin_v(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_bcastwait_begin_v(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_bcastwait_step(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_bcastwait_step(a32Arg<xyo::JitCtx*>(vr[7]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_empty_repeat_begin(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_empty_repeat_begin(a32Arg<xyo::JitCtx*>(vr[7]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return 0;
}

static uint64_t w_xyo_empty_repeat_step(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_empty_repeat_step(a32Arg<xyo::JitCtx*>(vr[7]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_mot_glidebegin_xy(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_mot_glidebegin_xy(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]), a32Arg<uint64_t>(vr[1]));
    return 0;
}

static uint64_t w_xyo_mot_glidebegin_to(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_mot_glidebegin_to(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_mot_glidestep(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_mot_glidestep(a32Arg<xyo::JitCtx*>(vr[7]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_looks_backdropbegin(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_looks_backdropbegin(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_looks_backdropstep(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_looks_backdropstep(a32Arg<xyo::JitCtx*>(vr[7]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_looks_saybegin(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_looks_saybegin(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_looks_thinkbegin(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_looks_thinkbegin(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_sns_askbegin(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_sns_askbegin(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_snd_playbegin(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_snd_playbegin(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_music_playnote_begin(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_music_playnote_begin(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_music_playdrum_begin(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_music_playdrum_begin(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_music_mididrum_begin(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_music_mididrum_begin(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_music_rest_begin(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_music_rest_begin(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_snd_seteffect_begin(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_snd_seteffect_begin(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_snd_changeeffect_begin(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_snd_changeeffect_begin(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_snd_setvolume_begin(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_snd_setvolume_begin(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_snd_changevolume_begin(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_snd_changevolume_begin(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_rt_setarg(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_rt_setarg(a32Arg<const void*>(vr[7]), a32Arg<const char*>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_rt_compat(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_rt_compat(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<const void*>(vr[6]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_proc_push_ex(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_proc_push_ex(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<const char*>(vr[6]), a32Arg<const void*>(vr[2]), a32Arg<int32_t>(vr[1]), a32Arg<const char*>(vr[8]), a32Arg<int32_t>(vr[9]), a32Arg<int32_t>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 0, 8); return b; })()), a32Arg<int32_t>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 8, 8); return b; })()));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_proc_pop(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_proc_pop(a32Arg<xyo::JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_recursion_yield_due(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_recursion_yield_due(a32Arg<xyo::JitCtx*>(vr[7]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_sns_dayssince2000_f64(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_sns_dayssince2000_f64(a32Arg<xyo::JitCtx*>(vr[7]));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_timer(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_timer(a32Arg<xyo::JitCtx*>(vr[7]));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_matpow(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_matpow(a32Arg<void*>(vr[7]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))), a32Arg<const xyo::Value* const*>(vr[6]), a32Arg<int64_t>(vr[2]), a32Arg<const int64_t*>(vr[1]), a32Arg<int64_t>(vr[8]), a32Arg<int64_t>(vr[9]), a32Arg<double*>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 0, 8); return b; })()), a32Arg<const int32_t*>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 8, 8); return b; })()), a32Arg<const uint8_t*>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 16, 8); return b; })()), a32Arg<int32_t>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 24, 8); return b; })()), a32Arg<int32_t>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 32, 8); return b; })()), a32Arg<int32_t>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 40, 8); return b; })()), a32Arg<const int64_t*>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 48, 8); return b; })()));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_par_for(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_par_for(a32Arg<xyo::JitCtx*>(vr[7]), a32Arg<int64_t>(vr[6]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(1))), a32Arg<void**>(vr[2]), a32Arg<int64_t*>(vr[1]), a32Arg<int64_t>(vr[8]), reinterpret_cast<void (*)(xyo::JitCtx*, int64_t, double, void**, int64_t*)>(static_cast<uintptr_t>(static_cast<uint32_t>(vr[9]))));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_yield_fast(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_yield_fast(a32Arg<xyo::Fiber*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_yield_fast_direct(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_yield_fast_direct(a32Arg<xyo::Fiber*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_is_stuck(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_is_stuck(a32Arg<JitCtx*>(vr[7]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_wait_yield(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_wait_yield(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_wait_event_yield(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_wait_event_yield(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_wait_event_done(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_wait_event_done(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_rt_gc_soft_budget_due(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_rt_gc_soft_budget_due(a32Arg<JitCtx*>(vr[7]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_gc_epoch(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    XYO_JIT_HELPER_ABI const auto r = xyo_gc_epoch();    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_to_num_uncached(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_to_num_uncached(a32Arg<SStr*>(vr[7]));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_int_exact_ok(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_int_exact_ok(a32Arg<uint64_t>(vr[7]), a32Arg<int32_t>(vr[6]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_undefined(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    XYO_JIT_HELPER_ABI const auto r = xyo_undefined();    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_to_str(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_to_str(a32Arg<uint64_t>(vr[7]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_log(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_log(std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_asin(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_asin(std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_acos(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_acos(std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_atan(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_atan(std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_exp(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_exp(std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_not(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_not(a32Arg<uint64_t>(vr[7]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_and(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_and(a32Arg<uint64_t>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_or(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_or(a32Arg<uint64_t>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_random(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_random(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_arg_missing_string(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_arg_missing_string(a32Arg<JitCtx*>(vr[7]), a32Arg<const char16_t*>(vr[6]), a32Arg<uint32_t>(vr[2]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_arg_missing_boolean(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_arg_missing_boolean(a32Arg<JitCtx*>(vr[7]), a32Arg<const char16_t*>(vr[6]), a32Arg<uint32_t>(vr[2]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_mathop(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const double r = xyo_mathop(a32Arg<JitCtx*>(vr[7]), a32Arg<int32_t>(vr[6]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return std::bit_cast<uint64_t>(r);
}

static uint64_t w_xyo_letter_eq(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_letter_eq(a32Arg<uint64_t>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<int32_t>(vr[2]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_letter_eq_i(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_letter_eq_i(a32Arg<int32_t>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<int32_t>(vr[2]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_var_get(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_var_get(a32Arg<JitCtx*>(vr[7]), a32Arg<const char*>(vr[6]), a32Arg<const char16_t*>(vr[2]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_var_set(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_var_set(a32Arg<JitCtx*>(vr[7]), a32Arg<const char*>(vr[6]), a32Arg<const char16_t*>(vr[2]), a32Arg<uint64_t>(vr[1]));
    return 0;
}

static uint64_t w_xyo_wait_notify_var_store(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_wait_notify_var_store(a32Arg<JitCtx*>(vr[7]), a32Arg<Variable*>(vr[6]));
    return 0;
}

static uint64_t w_xyo_var_change(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_var_change(a32Arg<JitCtx*>(vr[7]), a32Arg<const char*>(vr[6]), a32Arg<const char16_t*>(vr[2]), a32Arg<uint64_t>(vr[1]));
    return 0;
}

static uint64_t w_xyo_arg_get(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_arg_get(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_rt_wait(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_rt_wait(a32Arg<JitCtx*>(vr[7]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return 0;
}

static uint64_t w_xyo_stop_all(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_stop_all(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_stop_others(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_stop_others(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_stop_script(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_stop_script(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_broadcast_v(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_broadcast_v(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_broadcast_wait_v(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_broadcast_wait_v(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_broadcast_wait_lit(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_broadcast_wait_lit(a32Arg<JitCtx*>(vr[7]), a32Arg<const char16_t*>(vr[6]), a32Arg<uint32_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_bcastwait_begin_lit(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_bcastwait_begin_lit(a32Arg<JitCtx*>(vr[7]), a32Arg<const char16_t*>(vr[6]), a32Arg<uint32_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_rt_aot_cached(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_rt_aot_cached(a32Arg<void*>(vr[7]));
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(r));
}

static uint64_t w_xyo_rt_reporter(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_rt_reporter(a32Arg<JitCtx*>(vr[7]), a32Arg<const char*>(vr[6]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_rt_async_reporter(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_rt_async_reporter(a32Arg<JitCtx*>(vr[7]), a32Arg<const char*>(vr[6]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_rt_async_reporter_rooted(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_rt_async_reporter_rooted(a32Arg<JitCtx*>(vr[7]), a32Arg<const char*>(vr[6]), a32Arg<const uint64_t*>(vr[2]), a32Arg<uint32_t>(vr[1]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_rt_nested_osr_arg_get(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_rt_nested_osr_arg_get(a32Arg<JitCtx*>(vr[7]), a32Arg<const char*>(vr[6]), a32Arg<const char16_t*>(vr[2]), a32Arg<uint32_t>(vr[1]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_rt_nested_osr_arg_peek(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_rt_nested_osr_arg_peek(a32Arg<JitCtx*>(vr[7]), a32Arg<const char16_t*>(vr[6]), a32Arg<uint32_t>(vr[2]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_rt_nested_osr_yield_checkpoint(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_rt_nested_osr_yield_checkpoint(a32Arg<JitCtx*>(vr[7]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return 0;
}

static uint64_t w_xyo_rt_nested_osr_inner_yield_checkpoint(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_rt_nested_osr_inner_yield_checkpoint(a32Arg<JitCtx*>(vr[7]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(1))));
    return 0;
}

static uint64_t w_xyo_rt_nested_osr_triple_yield_checkpoint(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_rt_nested_osr_triple_yield_checkpoint(a32Arg<JitCtx*>(vr[7]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(1))), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(2))));
    return 0;
}

static uint64_t w_xyo_rt_nested_osr_quad_yield_checkpoint(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_rt_nested_osr_quad_yield_checkpoint(a32Arg<JitCtx*>(vr[7]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(1))), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(2))), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(3))));
    return 0;
}

static uint64_t w_xyo_proc_push(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_proc_push(a32Arg<JitCtx*>(vr[7]), a32Arg<const char*>(vr[6]), a32Arg<const void*>(vr[2]), a32Arg<int32_t>(vr[1]), a32Arg<const char*>(vr[8]), a32Arg<int32_t>(vr[9]), a32Arg<int32_t>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 0, 8); return b; })()));
    return 0;
}

static uint64_t w_xyo_coro_push_frame(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_coro_push_frame(a32Arg<JitCtx*>(vr[7]), a32Arg<void*>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_coro_top_frame(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_coro_top_frame(a32Arg<JitCtx*>(vr[7]));
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(r));
}

static uint64_t w_xyo_coro_pop_frame(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_coro_pop_frame(a32Arg<JitCtx*>(vr[7]), a32Arg<void*>(vr[6]));
    return 0;
}

static uint64_t w_xyo_proc_frame_init_root_verified(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_proc_frame_init_root_verified(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]), a32Arg<uint64_t>(vr[1]));
    return 0;
}

static uint64_t w_xyo_ir001_list_content_write_begin(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_ir001_list_content_write_begin();
    return 0;
}

static uint64_t w_xyo_ir001_list_content_write_end(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_ir001_list_content_write_end();
    return 0;
}

static uint64_t w_xyo_ir001_scalar_read_eval(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_ir001_scalar_read_eval(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<const char*>(vr[2]), a32Arg<uint64_t>(vr[1]));
    return 0;
}

static uint64_t w_xyo_ir001_list_read_epoch(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    XYO_JIT_HELPER_ABI const auto r = xyo_ir001_list_read_epoch();    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_ir001_list_read_eval(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_ir001_list_read_eval(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<const char*>(vr[2]), a32Arg<uint64_t>(vr[1]), a32Arg<uint64_t>(vr[8]), a32Arg<uint64_t>(vr[9]));
    return 0;
}

static uint64_t w_xyo_rt_capture_llvm_ssa(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_rt_capture_llvm_ssa(a32Arg<JitCtx*>(vr[7]), a32Arg<const uint64_t*>(vr[6]), a32Arg<const uint64_t*>(vr[2]), a32Arg<uint32_t>(vr[1]), a32Arg<uint32_t>(vr[8]), a32Arg<uint32_t>(vr[9]), a32Arg<uint64_t>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 0, 8); return b; })()), a32Arg<uint64_t>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 8, 8); return b; })()), a32Arg<uint64_t>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 16, 8); return b; })()), a32Arg<uint64_t>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 24, 8); return b; })()), a32Arg<uint32_t>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 32, 8); return b; })()), a32Arg<uint32_t>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 40, 8); return b; })()), a32Arg<const uint32_t*>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 48, 8); return b; })()), a32Arg<uint32_t>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 56, 8); return b; })()), a32Arg<uint32_t>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 64, 8); return b; })()), a32Arg<const uint32_t*>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 72, 8); return b; })()), a32Arg<const uint32_t*>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 80, 8); return b; })()));
    return 0;
}

static uint64_t w_xyo_proc_frame_enter(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_proc_frame_enter(a32Arg<JitCtx*>(vr[7]), a32Arg<const char*>(vr[6]), a32Arg<const char*>(vr[2]), a32Arg<const uint64_t*>(vr[1]), a32Arg<uint32_t>(vr[8]));
    return 0;
}

static uint64_t w_xyo_proc_frame_enter_rev(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_proc_frame_enter_rev(a32Arg<JitCtx*>(vr[7]), a32Arg<const char*>(vr[6]), a32Arg<const char*>(vr[2]), a32Arg<const uint64_t*>(vr[1]), a32Arg<uint32_t>(vr[8]), a32Arg<uint64_t>(vr[9]));
    return 0;
}

static uint64_t w_xyo_proc_frame_enter_verified(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_proc_frame_enter_verified(a32Arg<JitCtx*>(vr[7]), a32Arg<const char*>(vr[6]), a32Arg<const char*>(vr[2]), a32Arg<const uint64_t*>(vr[1]), a32Arg<uint32_t>(vr[8]), a32Arg<uint64_t>(vr[9]), a32Arg<uint64_t>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 0, 8); return b; })()), a32Arg<uint64_t>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 8, 8); return b; })()));
    return 0;
}

static uint64_t w_xyo_proc_frame_enter_verified_rootpath(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_proc_frame_enter_verified_rootpath(a32Arg<JitCtx*>(vr[7]), a32Arg<const char*>(vr[6]), a32Arg<const char*>(vr[2]), a32Arg<const uint64_t*>(vr[1]), a32Arg<uint32_t>(vr[8]), a32Arg<uint64_t>(vr[9]), a32Arg<uint64_t>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 0, 8); return b; })()), a32Arg<uint64_t>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 8, 8); return b; })()), a32Arg<const char* const*>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 16, 8); return b; })()), a32Arg<const uint64_t*>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 24, 8); return b; })()), a32Arg<uint32_t>(([&](){ uint64_t b; std::memcpy(&b, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(oldsp)) + 32, 8); return b; })()));
    return 0;
}

static uint64_t w_xyo_proc_frame_leave(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_proc_frame_leave(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_proc_frame_body_started(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_proc_frame_body_started(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_proc_frame_statement_started(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_proc_frame_statement_started(a32Arg<JitCtx*>(vr[7]), a32Arg<const char*>(vr[6]));
    return 0;
}

static uint64_t w_xyo_proc_frame_checkpoint(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_proc_frame_checkpoint(a32Arg<JitCtx*>(vr[7]), a32Arg<const char*>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_proc_frame_checkpoint_path(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_proc_frame_checkpoint_path(a32Arg<JitCtx*>(vr[7]), a32Arg<const char* const*>(vr[6]), a32Arg<const uint64_t*>(vr[2]), a32Arg<uint32_t>(vr[1]));
    return 0;
}

static uint64_t w_xyo_proc_frame_checkpoint_path_phase(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_proc_frame_checkpoint_path_phase(a32Arg<JitCtx*>(vr[7]), a32Arg<const char* const*>(vr[6]), a32Arg<const uint64_t*>(vr[2]), a32Arg<uint32_t>(vr[1]), a32Arg<uint32_t>(vr[8]));
    return 0;
}

static uint64_t w_xyo_transient_begin(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_transient_begin(a32Arg<uint64_t>(vr[7]), a32Arg<uint64_t*>(vr[6]));
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(r));
}

static uint64_t w_xyo_transient_append(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_transient_append(a32Arg<void*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_transient_append_value(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_transient_append_value(a32Arg<void*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_transient_append_packed(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_transient_append_packed(a32Arg<void*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint32_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_transient_append_repeat_packed(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_transient_append_repeat_packed(a32Arg<void*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_transient_append_repeat_string(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_transient_append_repeat_string(a32Arg<void*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint32_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_transient_append_repeat_value(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_transient_append_repeat_value(a32Arg<void*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint32_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_transient_flush(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_transient_flush(a32Arg<void*>(vr[7]), a32Arg<uint64_t*>(vr[6]));
    return 0;
}

static uint64_t w_xyo_transient_finish(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_transient_finish(a32Arg<void*>(vr[7]), a32Arg<uint64_t*>(vr[6]));
    return 0;
}

static uint64_t w_xyo_transient_resume(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_transient_resume(a32Arg<void*>(vr[7]), a32Arg<uint64_t*>(vr[6]));
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(r));
}

static uint64_t w_xyo_mega_bench_end(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_mega_bench_end(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_mot_movesteps(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_mot_movesteps(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_mot_gotoxy(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_mot_gotoxy(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_mot_setxy_num(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_mot_setxy_num(a32Arg<JitCtx*>(vr[7]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(1))));
    return 0;
}

static uint64_t w_xyo_mot_goto(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_mot_goto(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_mot_turnright(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_mot_turnright(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_mot_turnleft(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_mot_turnleft(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_mot_pointdir(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_mot_pointdir(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_mot_pointtowards(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_mot_pointtowards(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_mot_glidexy(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_mot_glidexy(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]), a32Arg<uint64_t>(vr[1]));
    return 0;
}

static uint64_t w_xyo_mot_glideto(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_mot_glideto(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_mot_edgebounce(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_mot_edgebounce(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_mot_setrotstyle(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_mot_setrotstyle(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_mot_changex(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_mot_changex(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_mot_setx(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_mot_setx(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_mot_changey(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_mot_changey(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_mot_sety(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_mot_sety(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_mot_getx(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_mot_getx(a32Arg<JitCtx*>(vr[7]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_mot_gety(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_mot_gety(a32Arg<JitCtx*>(vr[7]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_mot_getdir(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_mot_getdir(a32Arg<JitCtx*>(vr[7]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_looks_say(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_looks_say(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_looks_think(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_looks_think(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_looks_saysecs(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_looks_saysecs(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_looks_thinksecs(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_looks_thinksecs(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_looks_show(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_looks_show(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_looks_hide(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_looks_hide(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_looks_switchcostume(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_looks_switchcostume(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_looks_nextcostume(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_looks_nextcostume(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_looks_switchbackdrop(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_looks_switchbackdrop(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_looks_nextbackdrop(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_looks_nextbackdrop(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_looks_switchbackdropwait(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_looks_switchbackdropwait(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_looks_changeeffect(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_looks_changeeffect(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_looks_seteffect(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_looks_seteffect(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_looks_cleareffects(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_looks_cleareffects(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_looks_changesize(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_looks_changesize(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_looks_setsize(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_looks_setsize(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_looks_frontback(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_looks_frontback(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_looks_fwdbacklayers(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_looks_fwdbacklayers(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_looks_size(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_looks_size(a32Arg<JitCtx*>(vr[7]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_looks_costumenumname(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_looks_costumenumname(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_looks_backdropnumname(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_looks_backdropnumname(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_sns_touchingobj(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_sns_touchingobj(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_sns_touchingcolor(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_sns_touchingcolor(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_sns_coloristouching(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_sns_coloristouching(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_sns_distanceto(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_sns_distanceto(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_sns_mousex(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_sns_mousex(a32Arg<JitCtx*>(vr[7]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_sns_mousey(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_sns_mousey(a32Arg<JitCtx*>(vr[7]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_sns_mousedown(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_sns_mousedown(a32Arg<JitCtx*>(vr[7]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_sns_keypressed(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_sns_keypressed(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_sns_setdragmode(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_sns_setdragmode(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_sns_resettimer(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_sns_resettimer(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_sns_current(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_sns_current(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_sns_dayssince2000(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_sns_dayssince2000(a32Arg<JitCtx*>(vr[7]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_sns_loudness(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_sns_loudness(a32Arg<JitCtx*>(vr[7]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_sns_loud(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_sns_loud(a32Arg<JitCtx*>(vr[7]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_sns_answer(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_sns_answer(a32Arg<JitCtx*>(vr[7]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_sns_askwait(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_sns_askwait(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_sns_of(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_sns_of(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_sns_username(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_sns_username(a32Arg<JitCtx*>(vr[7]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_sns_online(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_sns_online(a32Arg<JitCtx*>(vr[7]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_ctl_getcounter(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_ctl_getcounter(a32Arg<JitCtx*>(vr[7]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_ctl_incrcounter(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_ctl_incrcounter(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_ctl_clearcounter(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_ctl_clearcounter(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_ctl_createclone(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_ctl_createclone(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_ctl_deleteclone(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_ctl_deleteclone(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_snd_play(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_snd_play(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_snd_playwait(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_snd_playwait(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_music_playnote(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_music_playnote(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_music_playdrum(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_music_playdrum(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_music_mididrum(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_music_mididrum(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_music_rest(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_music_rest(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_music_setinstrument(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_music_setinstrument(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_music_midiinstrument(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_music_midiinstrument(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_music_settempo(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_music_settempo(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_music_changetempo(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_music_changetempo(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_music_gettempo(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_music_gettempo(a32Arg<JitCtx*>(vr[7]));
    return static_cast<uint64_t>(r);
}

static uint64_t w_xyo_snd_stopall(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_snd_stopall(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_snd_seteffect(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_snd_seteffect(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_snd_changeeffect(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_snd_changeeffect(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_snd_cleareffects(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_snd_cleareffects(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_jitVar(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_jitVar(a32Arg<JitCtx*>(vr[7]), a32Arg<const char*>(vr[6]), a32Arg<const char16_t*>(vr[2]), a32Arg<int>(vr[1]));
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(r));
}

static uint64_t w_xyo_pen_up(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_pen_up(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_pen_down(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_pen_down(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_pen_clear(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_pen_clear(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_pen_stamp(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_pen_stamp(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_pen_setcolor(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_pen_setcolor(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_pen_setcolor_ps(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_pen_setcolor_ps(a32Arg<void*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_pen_changeparam(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_pen_changeparam(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_pen_setparam(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_pen_setparam(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]), a32Arg<uint64_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_pen_changesize(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_pen_changesize(a32Arg<JitCtx*>(vr[7]), a32Arg<uint64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_pen_recolor(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_pen_recolor(a32Arg<JitCtx*>(vr[7]));
    return 0;
}

static uint64_t w_xyo_pen_paramnum(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_pen_paramnum(a32Arg<JitCtx*>(vr[7]), a32Arg<int32_t>(vr[6]), a32Arg<int32_t>(vr[2]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return 0;
}

static uint64_t w_xyo_gpu_repeat(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_gpu_repeat(a32Arg<JitCtx*>(vr[7]), a32Arg<const void*>(vr[6]), std::bit_cast<double>(*reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(vr) + kXmmOff(0))));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_xyo_list_reserve(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_list_reserve(a32Arg<void*>(vr[7]), a32Arg<int64_t>(vr[6]));
    return 0;
}

static uint64_t w_xyo_par_slot(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_par_slot(a32Arg<void*>(vr[7]), a32Arg<int64_t>(vr[6]), a32Arg<int64_t>(vr[2]));
    return 0;
}

static uint64_t w_xyo_native_coro_create(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo_native_coro_create(a32Arg<JitCtx*>(vr[7]), a32Arg<uint32_t>(vr[6]), a32Arg<uint32_t>(vr[2]), a32Arg<uint32_t>(vr[1]));
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(r));
}

static uint64_t w_xyo_native_coro_destroy(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    xyo_native_coro_destroy(a32Arg<void*>(vr[7]));
    return 0;
}

static uint64_t w_puts(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = ::puts(a32Arg<const char*>(vr[7]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

static uint64_t w_native_detail__intExactOk(uint64_t* vr, uint32_t oldsp) {
    (void)vr; (void)oldsp;
    const auto r = xyo::native_detail::intExactOk(a32Arg<uint64_t>(vr[7]), a32Arg<int32_t>(vr[6]));
    return static_cast<uint64_t>(static_cast<uint32_t>(r));
}

struct WrapEntry { const void* fn; uint64_t (*wrap)(uint64_t*, uint32_t); uint8_t retKind; };
static const WrapEntry kEntries[] = {
    {reinterpret_cast<const void*>(&xyo_yield), &w_xyo_yield, 0},
    {reinterpret_cast<const void*>(&xyo_wait_begin), &w_xyo_wait_begin, 0},
    {reinterpret_cast<const void*>(&xyo_wait_poll), &w_xyo_wait_poll, 1},
    {reinterpret_cast<const void*>(&xyo_loop_yield), &w_xyo_loop_yield, 0},
    {reinterpret_cast<const void*>(&xyo_warp_yield_due), &w_xyo_warp_yield_due, 1},
    {reinterpret_cast<const void*>(&xyo_to_num), &w_xyo_to_num, 2},
    {reinterpret_cast<const void*>(&xyo_num), &w_xyo_num, 1},
    {reinterpret_cast<const void*>(&xyo_truthy), &w_xyo_truthy, 1},
    {reinterpret_cast<const void*>(&xyo_join), &w_xyo_join, 1},
    {reinterpret_cast<const void*>(&xyo_join_suffix), &w_xyo_join_suffix, 1},
    {reinterpret_cast<const void*>(&xyo_letterof), &w_xyo_letterof, 1},
    {reinterpret_cast<const void*>(&xyo_strlen), &w_xyo_strlen, 1},
    {reinterpret_cast<const void*>(&xyo_ascii_cache), &w_xyo_ascii_cache, 1},
    {reinterpret_cast<const void*>(&xyo_strcontains), &w_xyo_strcontains, 1},
    {reinterpret_cast<const void*>(&xyo_add), &w_xyo_add, 1},
    {reinterpret_cast<const void*>(&xyo_sub), &w_xyo_sub, 1},
    {reinterpret_cast<const void*>(&xyo_mul), &w_xyo_mul, 1},
    {reinterpret_cast<const void*>(&xyo_div), &w_xyo_div, 1},
    {reinterpret_cast<const void*>(&xyo_mod), &w_xyo_mod, 1},
    {reinterpret_cast<const void*>(&xyo_lt), &w_xyo_lt, 1},
    {reinterpret_cast<const void*>(&xyo_gt), &w_xyo_gt, 1},
    {reinterpret_cast<const void*>(&xyo_eq), &w_xyo_eq, 1},
    {reinterpret_cast<const void*>(&xyo_round), &w_xyo_round, 2},
    {reinterpret_cast<const void*>(&xyo_math_abs), &w_xyo_math_abs, 2},
    {reinterpret_cast<const void*>(&xyo_math_floor), &w_xyo_math_floor, 2},
    {reinterpret_cast<const void*>(&xyo_math_ceil), &w_xyo_math_ceil, 2},
    {reinterpret_cast<const void*>(&xyo_math_sqrt), &w_xyo_math_sqrt, 2},
    {reinterpret_cast<const void*>(&xyo_math_sin), &w_xyo_math_sin, 2},
    {reinterpret_cast<const void*>(&xyo_math_cos), &w_xyo_math_cos, 2},
    {reinterpret_cast<const void*>(&xyo_math_tan), &w_xyo_math_tan, 2},
    {reinterpret_cast<const void*>(&xyo_math_asin), &w_xyo_math_asin, 2},
    {reinterpret_cast<const void*>(&xyo_math_acos), &w_xyo_math_acos, 2},
    {reinterpret_cast<const void*>(&xyo_math_atan), &w_xyo_math_atan, 2},
    {reinterpret_cast<const void*>(&xyo_math_ln), &w_xyo_math_ln, 2},
    {reinterpret_cast<const void*>(&xyo_math_log), &w_xyo_math_log, 2},
    {reinterpret_cast<const void*>(&xyo_math_exp), &w_xyo_math_exp, 2},
    {reinterpret_cast<const void*>(&xyo_math_pow10), &w_xyo_math_pow10, 2},
    {reinterpret_cast<const void*>(&xyo_math_ln_table_data), &w_xyo_math_ln_table_data, 1},
    {reinterpret_cast<const void*>(&xyo_math_exp_table_data), &w_xyo_math_exp_table_data, 1},
    {reinterpret_cast<const void*>(&xyo_math_pow10_table_data), &w_xyo_math_pow10_table_data, 1},
    {reinterpret_cast<const void*>(&xyo_varslot_init), &w_xyo_varslot_init, 0},
    {reinterpret_cast<const void*>(&xyo_native_canonical_number), &w_xyo_native_canonical_number, 1},
    {reinterpret_cast<const void*>(&xyo_stop_all_begin), &w_xyo_stop_all_begin, 0},
    {reinterpret_cast<const void*>(&xyo_var_monitor), &w_xyo_var_monitor, 0},
    {reinterpret_cast<const void*>(&xyo_pen_setsize), &w_xyo_pen_setsize, 0},
    {reinterpret_cast<const void*>(&xyo_snd_getvolume), &w_xyo_snd_getvolume, 1},
    {reinterpret_cast<const void*>(&xyo_snd_setvolume), &w_xyo_snd_setvolume, 0},
    {reinterpret_cast<const void*>(&xyo_snd_changevolume), &w_xyo_snd_changevolume, 0},
    {reinterpret_cast<const void*>(&xyo_stop_script_begin), &w_xyo_stop_script_begin, 0},
    {reinterpret_cast<const void*>(&xyo_ctl_deleteclone_begin), &w_xyo_ctl_deleteclone_begin, 1},
    {reinterpret_cast<const void*>(&xyo_empty_repeat_warp), &w_xyo_empty_repeat_warp, 0},
    {reinterpret_cast<const void*>(&xyo_list_add), &w_xyo_list_add, 0},
    {reinterpret_cast<const void*>(&xyo_list_delete), &w_xyo_list_delete, 0},
    {reinterpret_cast<const void*>(&xyo_list_deleteall), &w_xyo_list_deleteall, 0},
    {reinterpret_cast<const void*>(&xyo_list_insert), &w_xyo_list_insert, 0},
    {reinterpret_cast<const void*>(&xyo_list_insert_delete), &w_xyo_list_insert_delete, 0},
    {reinterpret_cast<const void*>(&xyo_list_replace), &w_xyo_list_replace, 0},
    {reinterpret_cast<const void*>(&xyo_list_item), &w_xyo_list_item, 1},
    {reinterpret_cast<const void*>(&xyo_list_itemnum), &w_xyo_list_itemnum, 1},
    {reinterpret_cast<const void*>(&xyo_list_length), &w_xyo_list_length, 1},
    {reinterpret_cast<const void*>(&xyo_list_contains), &w_xyo_list_contains, 1},
    {reinterpret_cast<const void*>(&xyo_list_contents), &w_xyo_list_contents, 1},
    {reinterpret_cast<const void*>(&xyo_wait_should_yield), &w_xyo_wait_should_yield, 1},
    {reinterpret_cast<const void*>(&xyo_bcastwait_begin_v), &w_xyo_bcastwait_begin_v, 0},
    {reinterpret_cast<const void*>(&xyo_bcastwait_step), &w_xyo_bcastwait_step, 1},
    {reinterpret_cast<const void*>(&xyo_empty_repeat_begin), &w_xyo_empty_repeat_begin, 0},
    {reinterpret_cast<const void*>(&xyo_empty_repeat_step), &w_xyo_empty_repeat_step, 1},
    {reinterpret_cast<const void*>(&xyo_mot_glidebegin_xy), &w_xyo_mot_glidebegin_xy, 0},
    {reinterpret_cast<const void*>(&xyo_mot_glidebegin_to), &w_xyo_mot_glidebegin_to, 0},
    {reinterpret_cast<const void*>(&xyo_mot_glidestep), &w_xyo_mot_glidestep, 1},
    {reinterpret_cast<const void*>(&xyo_looks_backdropbegin), &w_xyo_looks_backdropbegin, 0},
    {reinterpret_cast<const void*>(&xyo_looks_backdropstep), &w_xyo_looks_backdropstep, 1},
    {reinterpret_cast<const void*>(&xyo_looks_saybegin), &w_xyo_looks_saybegin, 0},
    {reinterpret_cast<const void*>(&xyo_looks_thinkbegin), &w_xyo_looks_thinkbegin, 0},
    {reinterpret_cast<const void*>(&xyo_sns_askbegin), &w_xyo_sns_askbegin, 0},
    {reinterpret_cast<const void*>(&xyo_snd_playbegin), &w_xyo_snd_playbegin, 1},
    {reinterpret_cast<const void*>(&xyo_music_playnote_begin), &w_xyo_music_playnote_begin, 1},
    {reinterpret_cast<const void*>(&xyo_music_playdrum_begin), &w_xyo_music_playdrum_begin, 1},
    {reinterpret_cast<const void*>(&xyo_music_mididrum_begin), &w_xyo_music_mididrum_begin, 1},
    {reinterpret_cast<const void*>(&xyo_music_rest_begin), &w_xyo_music_rest_begin, 1},
    {reinterpret_cast<const void*>(&xyo_snd_seteffect_begin), &w_xyo_snd_seteffect_begin, 1},
    {reinterpret_cast<const void*>(&xyo_snd_changeeffect_begin), &w_xyo_snd_changeeffect_begin, 1},
    {reinterpret_cast<const void*>(&xyo_snd_setvolume_begin), &w_xyo_snd_setvolume_begin, 1},
    {reinterpret_cast<const void*>(&xyo_snd_changevolume_begin), &w_xyo_snd_changevolume_begin, 1},
    {reinterpret_cast<const void*>(&xyo_rt_setarg), &w_xyo_rt_setarg, 0},
    {reinterpret_cast<const void*>(&xyo_rt_compat), &w_xyo_rt_compat, 1},
    {reinterpret_cast<const void*>(&xyo_proc_push_ex), &w_xyo_proc_push_ex, 1},
    {reinterpret_cast<const void*>(&xyo_proc_pop), &w_xyo_proc_pop, 0},
    {reinterpret_cast<const void*>(&xyo_recursion_yield_due), &w_xyo_recursion_yield_due, 1},
    {reinterpret_cast<const void*>(&xyo_sns_dayssince2000_f64), &w_xyo_sns_dayssince2000_f64, 2},
    {reinterpret_cast<const void*>(&xyo_timer), &w_xyo_timer, 2},
    {reinterpret_cast<const void*>(&xyo_matpow), &w_xyo_matpow, 1},
    {reinterpret_cast<const void*>(&xyo_par_for), &w_xyo_par_for, 1},
    {reinterpret_cast<const void*>(&xyo_yield_fast), &w_xyo_yield_fast, 0},
    {reinterpret_cast<const void*>(&xyo_yield_fast_direct), &w_xyo_yield_fast_direct, 0},
    {reinterpret_cast<const void*>(&xyo_is_stuck), &w_xyo_is_stuck, 1},
    {reinterpret_cast<const void*>(&xyo_wait_yield), &w_xyo_wait_yield, 0},
    {reinterpret_cast<const void*>(&xyo_wait_event_yield), &w_xyo_wait_event_yield, 0},
    {reinterpret_cast<const void*>(&xyo_wait_event_done), &w_xyo_wait_event_done, 0},
    {reinterpret_cast<const void*>(&xyo_rt_gc_soft_budget_due), &w_xyo_rt_gc_soft_budget_due, 1},
    {reinterpret_cast<const void*>(&xyo_gc_epoch), &w_xyo_gc_epoch, 1},
    {reinterpret_cast<const void*>(&xyo_to_num_uncached), &w_xyo_to_num_uncached, 2},
    {reinterpret_cast<const void*>(&xyo_int_exact_ok), &w_xyo_int_exact_ok, 1},
    {reinterpret_cast<const void*>(&xyo_undefined), &w_xyo_undefined, 1},
    {reinterpret_cast<const void*>(&xyo_to_str), &w_xyo_to_str, 1},
    {reinterpret_cast<const void*>(&xyo_log), &w_xyo_log, 2},
    {reinterpret_cast<const void*>(&xyo_asin), &w_xyo_asin, 2},
    {reinterpret_cast<const void*>(&xyo_acos), &w_xyo_acos, 2},
    {reinterpret_cast<const void*>(&xyo_atan), &w_xyo_atan, 2},
    {reinterpret_cast<const void*>(&xyo_exp), &w_xyo_exp, 2},
    {reinterpret_cast<const void*>(&xyo_not), &w_xyo_not, 1},
    {reinterpret_cast<const void*>(&xyo_and), &w_xyo_and, 1},
    {reinterpret_cast<const void*>(&xyo_or), &w_xyo_or, 1},
    {reinterpret_cast<const void*>(&xyo_random), &w_xyo_random, 1},
    {reinterpret_cast<const void*>(&xyo_arg_missing_string), &w_xyo_arg_missing_string, 1},
    {reinterpret_cast<const void*>(&xyo_arg_missing_boolean), &w_xyo_arg_missing_boolean, 1},
    {reinterpret_cast<const void*>(&xyo_mathop), &w_xyo_mathop, 2},
    {reinterpret_cast<const void*>(&xyo_letter_eq), &w_xyo_letter_eq, 1},
    {reinterpret_cast<const void*>(&xyo_letter_eq_i), &w_xyo_letter_eq_i, 1},
    {reinterpret_cast<const void*>(&xyo_var_get), &w_xyo_var_get, 1},
    {reinterpret_cast<const void*>(&xyo_var_set), &w_xyo_var_set, 0},
    {reinterpret_cast<const void*>(&xyo_wait_notify_var_store), &w_xyo_wait_notify_var_store, 0},
    {reinterpret_cast<const void*>(&xyo_var_change), &w_xyo_var_change, 0},
    {reinterpret_cast<const void*>(&xyo_arg_get), &w_xyo_arg_get, 1},
    {reinterpret_cast<const void*>(&xyo_rt_wait), &w_xyo_rt_wait, 0},
    {reinterpret_cast<const void*>(&xyo_stop_all), &w_xyo_stop_all, 0},
    {reinterpret_cast<const void*>(&xyo_stop_others), &w_xyo_stop_others, 0},
    {reinterpret_cast<const void*>(&xyo_stop_script), &w_xyo_stop_script, 0},
    {reinterpret_cast<const void*>(&xyo_broadcast_v), &w_xyo_broadcast_v, 0},
    {reinterpret_cast<const void*>(&xyo_broadcast_wait_v), &w_xyo_broadcast_wait_v, 0},
    {reinterpret_cast<const void*>(&xyo_broadcast_wait_lit), &w_xyo_broadcast_wait_lit, 0},
    {reinterpret_cast<const void*>(&xyo_bcastwait_begin_lit), &w_xyo_bcastwait_begin_lit, 0},
    {reinterpret_cast<const void*>(&xyo_rt_aot_cached), &w_xyo_rt_aot_cached, 1},
    {reinterpret_cast<const void*>(&xyo_rt_reporter), &w_xyo_rt_reporter, 1},
    {reinterpret_cast<const void*>(&xyo_rt_async_reporter), &w_xyo_rt_async_reporter, 1},
    {reinterpret_cast<const void*>(&xyo_rt_async_reporter_rooted), &w_xyo_rt_async_reporter_rooted, 1},
    {reinterpret_cast<const void*>(&xyo_rt_nested_osr_arg_get), &w_xyo_rt_nested_osr_arg_get, 1},
    {reinterpret_cast<const void*>(&xyo_rt_nested_osr_arg_peek), &w_xyo_rt_nested_osr_arg_peek, 1},
    {reinterpret_cast<const void*>(&xyo_rt_nested_osr_yield_checkpoint), &w_xyo_rt_nested_osr_yield_checkpoint, 0},
    {reinterpret_cast<const void*>(&xyo_rt_nested_osr_inner_yield_checkpoint), &w_xyo_rt_nested_osr_inner_yield_checkpoint, 0},
    {reinterpret_cast<const void*>(&xyo_rt_nested_osr_triple_yield_checkpoint), &w_xyo_rt_nested_osr_triple_yield_checkpoint, 0},
    {reinterpret_cast<const void*>(&xyo_rt_nested_osr_quad_yield_checkpoint), &w_xyo_rt_nested_osr_quad_yield_checkpoint, 0},
    {reinterpret_cast<const void*>(&xyo_proc_push), &w_xyo_proc_push, 0},
    {reinterpret_cast<const void*>(&xyo_coro_push_frame), &w_xyo_coro_push_frame, 0},
    {reinterpret_cast<const void*>(&xyo_coro_top_frame), &w_xyo_coro_top_frame, 1},
    {reinterpret_cast<const void*>(&xyo_coro_pop_frame), &w_xyo_coro_pop_frame, 0},
    {reinterpret_cast<const void*>(&xyo_proc_frame_init_root_verified), &w_xyo_proc_frame_init_root_verified, 0},
    {reinterpret_cast<const void*>(&xyo_ir001_list_content_write_begin), &w_xyo_ir001_list_content_write_begin, 0},
    {reinterpret_cast<const void*>(&xyo_ir001_list_content_write_end), &w_xyo_ir001_list_content_write_end, 0},
    {reinterpret_cast<const void*>(&xyo_ir001_scalar_read_eval), &w_xyo_ir001_scalar_read_eval, 0},
    {reinterpret_cast<const void*>(&xyo_ir001_list_read_epoch), &w_xyo_ir001_list_read_epoch, 1},
    {reinterpret_cast<const void*>(&xyo_ir001_list_read_eval), &w_xyo_ir001_list_read_eval, 0},
    {reinterpret_cast<const void*>(&xyo_rt_capture_llvm_ssa), &w_xyo_rt_capture_llvm_ssa, 0},
    {reinterpret_cast<const void*>(&xyo_proc_frame_enter), &w_xyo_proc_frame_enter, 0},
    {reinterpret_cast<const void*>(&xyo_proc_frame_enter_rev), &w_xyo_proc_frame_enter_rev, 0},
    {reinterpret_cast<const void*>(&xyo_proc_frame_enter_verified), &w_xyo_proc_frame_enter_verified, 0},
    {reinterpret_cast<const void*>(&xyo_proc_frame_enter_verified_rootpath), &w_xyo_proc_frame_enter_verified_rootpath, 0},
    {reinterpret_cast<const void*>(&xyo_proc_frame_leave), &w_xyo_proc_frame_leave, 0},
    {reinterpret_cast<const void*>(&xyo_proc_frame_body_started), &w_xyo_proc_frame_body_started, 0},
    {reinterpret_cast<const void*>(&xyo_proc_frame_statement_started), &w_xyo_proc_frame_statement_started, 0},
    {reinterpret_cast<const void*>(&xyo_proc_frame_checkpoint), &w_xyo_proc_frame_checkpoint, 0},
    {reinterpret_cast<const void*>(&xyo_proc_frame_checkpoint_path), &w_xyo_proc_frame_checkpoint_path, 0},
    {reinterpret_cast<const void*>(&xyo_proc_frame_checkpoint_path_phase), &w_xyo_proc_frame_checkpoint_path_phase, 0},
    {reinterpret_cast<const void*>(&xyo_transient_begin), &w_xyo_transient_begin, 1},
    {reinterpret_cast<const void*>(&xyo_transient_append), &w_xyo_transient_append, 0},
    {reinterpret_cast<const void*>(&xyo_transient_append_value), &w_xyo_transient_append_value, 0},
    {reinterpret_cast<const void*>(&xyo_transient_append_packed), &w_xyo_transient_append_packed, 0},
    {reinterpret_cast<const void*>(&xyo_transient_append_repeat_packed), &w_xyo_transient_append_repeat_packed, 0},
    {reinterpret_cast<const void*>(&xyo_transient_append_repeat_string), &w_xyo_transient_append_repeat_string, 0},
    {reinterpret_cast<const void*>(&xyo_transient_append_repeat_value), &w_xyo_transient_append_repeat_value, 0},
    {reinterpret_cast<const void*>(&xyo_transient_flush), &w_xyo_transient_flush, 0},
    {reinterpret_cast<const void*>(&xyo_transient_finish), &w_xyo_transient_finish, 0},
    {reinterpret_cast<const void*>(&xyo_transient_resume), &w_xyo_transient_resume, 1},
    {reinterpret_cast<const void*>(&xyo_mega_bench_end), &w_xyo_mega_bench_end, 0},
    {reinterpret_cast<const void*>(&xyo_mot_movesteps), &w_xyo_mot_movesteps, 0},
    {reinterpret_cast<const void*>(&xyo_mot_gotoxy), &w_xyo_mot_gotoxy, 0},
    {reinterpret_cast<const void*>(&xyo_mot_setxy_num), &w_xyo_mot_setxy_num, 0},
    {reinterpret_cast<const void*>(&xyo_mot_goto), &w_xyo_mot_goto, 0},
    {reinterpret_cast<const void*>(&xyo_mot_turnright), &w_xyo_mot_turnright, 0},
    {reinterpret_cast<const void*>(&xyo_mot_turnleft), &w_xyo_mot_turnleft, 0},
    {reinterpret_cast<const void*>(&xyo_mot_pointdir), &w_xyo_mot_pointdir, 0},
    {reinterpret_cast<const void*>(&xyo_mot_pointtowards), &w_xyo_mot_pointtowards, 0},
    {reinterpret_cast<const void*>(&xyo_mot_glidexy), &w_xyo_mot_glidexy, 0},
    {reinterpret_cast<const void*>(&xyo_mot_glideto), &w_xyo_mot_glideto, 0},
    {reinterpret_cast<const void*>(&xyo_mot_edgebounce), &w_xyo_mot_edgebounce, 0},
    {reinterpret_cast<const void*>(&xyo_mot_setrotstyle), &w_xyo_mot_setrotstyle, 0},
    {reinterpret_cast<const void*>(&xyo_mot_changex), &w_xyo_mot_changex, 0},
    {reinterpret_cast<const void*>(&xyo_mot_setx), &w_xyo_mot_setx, 0},
    {reinterpret_cast<const void*>(&xyo_mot_changey), &w_xyo_mot_changey, 0},
    {reinterpret_cast<const void*>(&xyo_mot_sety), &w_xyo_mot_sety, 0},
    {reinterpret_cast<const void*>(&xyo_mot_getx), &w_xyo_mot_getx, 1},
    {reinterpret_cast<const void*>(&xyo_mot_gety), &w_xyo_mot_gety, 1},
    {reinterpret_cast<const void*>(&xyo_mot_getdir), &w_xyo_mot_getdir, 1},
    {reinterpret_cast<const void*>(&xyo_looks_say), &w_xyo_looks_say, 0},
    {reinterpret_cast<const void*>(&xyo_looks_think), &w_xyo_looks_think, 0},
    {reinterpret_cast<const void*>(&xyo_looks_saysecs), &w_xyo_looks_saysecs, 0},
    {reinterpret_cast<const void*>(&xyo_looks_thinksecs), &w_xyo_looks_thinksecs, 0},
    {reinterpret_cast<const void*>(&xyo_looks_show), &w_xyo_looks_show, 0},
    {reinterpret_cast<const void*>(&xyo_looks_hide), &w_xyo_looks_hide, 0},
    {reinterpret_cast<const void*>(&xyo_looks_switchcostume), &w_xyo_looks_switchcostume, 0},
    {reinterpret_cast<const void*>(&xyo_looks_nextcostume), &w_xyo_looks_nextcostume, 0},
    {reinterpret_cast<const void*>(&xyo_looks_switchbackdrop), &w_xyo_looks_switchbackdrop, 0},
    {reinterpret_cast<const void*>(&xyo_looks_nextbackdrop), &w_xyo_looks_nextbackdrop, 0},
    {reinterpret_cast<const void*>(&xyo_looks_switchbackdropwait), &w_xyo_looks_switchbackdropwait, 0},
    {reinterpret_cast<const void*>(&xyo_looks_changeeffect), &w_xyo_looks_changeeffect, 0},
    {reinterpret_cast<const void*>(&xyo_looks_seteffect), &w_xyo_looks_seteffect, 0},
    {reinterpret_cast<const void*>(&xyo_looks_cleareffects), &w_xyo_looks_cleareffects, 0},
    {reinterpret_cast<const void*>(&xyo_looks_changesize), &w_xyo_looks_changesize, 0},
    {reinterpret_cast<const void*>(&xyo_looks_setsize), &w_xyo_looks_setsize, 0},
    {reinterpret_cast<const void*>(&xyo_looks_frontback), &w_xyo_looks_frontback, 0},
    {reinterpret_cast<const void*>(&xyo_looks_fwdbacklayers), &w_xyo_looks_fwdbacklayers, 0},
    {reinterpret_cast<const void*>(&xyo_looks_size), &w_xyo_looks_size, 1},
    {reinterpret_cast<const void*>(&xyo_looks_costumenumname), &w_xyo_looks_costumenumname, 1},
    {reinterpret_cast<const void*>(&xyo_looks_backdropnumname), &w_xyo_looks_backdropnumname, 1},
    {reinterpret_cast<const void*>(&xyo_sns_touchingobj), &w_xyo_sns_touchingobj, 1},
    {reinterpret_cast<const void*>(&xyo_sns_touchingcolor), &w_xyo_sns_touchingcolor, 1},
    {reinterpret_cast<const void*>(&xyo_sns_coloristouching), &w_xyo_sns_coloristouching, 1},
    {reinterpret_cast<const void*>(&xyo_sns_distanceto), &w_xyo_sns_distanceto, 1},
    {reinterpret_cast<const void*>(&xyo_sns_mousex), &w_xyo_sns_mousex, 1},
    {reinterpret_cast<const void*>(&xyo_sns_mousey), &w_xyo_sns_mousey, 1},
    {reinterpret_cast<const void*>(&xyo_sns_mousedown), &w_xyo_sns_mousedown, 1},
    {reinterpret_cast<const void*>(&xyo_sns_keypressed), &w_xyo_sns_keypressed, 1},
    {reinterpret_cast<const void*>(&xyo_sns_setdragmode), &w_xyo_sns_setdragmode, 0},
    {reinterpret_cast<const void*>(&xyo_sns_resettimer), &w_xyo_sns_resettimer, 0},
    {reinterpret_cast<const void*>(&xyo_sns_current), &w_xyo_sns_current, 1},
    {reinterpret_cast<const void*>(&xyo_sns_dayssince2000), &w_xyo_sns_dayssince2000, 1},
    {reinterpret_cast<const void*>(&xyo_sns_loudness), &w_xyo_sns_loudness, 1},
    {reinterpret_cast<const void*>(&xyo_sns_loud), &w_xyo_sns_loud, 1},
    {reinterpret_cast<const void*>(&xyo_sns_answer), &w_xyo_sns_answer, 1},
    {reinterpret_cast<const void*>(&xyo_sns_askwait), &w_xyo_sns_askwait, 0},
    {reinterpret_cast<const void*>(&xyo_sns_of), &w_xyo_sns_of, 1},
    {reinterpret_cast<const void*>(&xyo_sns_username), &w_xyo_sns_username, 1},
    {reinterpret_cast<const void*>(&xyo_sns_online), &w_xyo_sns_online, 1},
    {reinterpret_cast<const void*>(&xyo_ctl_getcounter), &w_xyo_ctl_getcounter, 1},
    {reinterpret_cast<const void*>(&xyo_ctl_incrcounter), &w_xyo_ctl_incrcounter, 0},
    {reinterpret_cast<const void*>(&xyo_ctl_clearcounter), &w_xyo_ctl_clearcounter, 0},
    {reinterpret_cast<const void*>(&xyo_ctl_createclone), &w_xyo_ctl_createclone, 0},
    {reinterpret_cast<const void*>(&xyo_ctl_deleteclone), &w_xyo_ctl_deleteclone, 0},
    {reinterpret_cast<const void*>(&xyo_snd_play), &w_xyo_snd_play, 0},
    {reinterpret_cast<const void*>(&xyo_snd_playwait), &w_xyo_snd_playwait, 0},
    {reinterpret_cast<const void*>(&xyo_music_playnote), &w_xyo_music_playnote, 0},
    {reinterpret_cast<const void*>(&xyo_music_playdrum), &w_xyo_music_playdrum, 0},
    {reinterpret_cast<const void*>(&xyo_music_mididrum), &w_xyo_music_mididrum, 0},
    {reinterpret_cast<const void*>(&xyo_music_rest), &w_xyo_music_rest, 0},
    {reinterpret_cast<const void*>(&xyo_music_setinstrument), &w_xyo_music_setinstrument, 0},
    {reinterpret_cast<const void*>(&xyo_music_midiinstrument), &w_xyo_music_midiinstrument, 0},
    {reinterpret_cast<const void*>(&xyo_music_settempo), &w_xyo_music_settempo, 0},
    {reinterpret_cast<const void*>(&xyo_music_changetempo), &w_xyo_music_changetempo, 0},
    {reinterpret_cast<const void*>(&xyo_music_gettempo), &w_xyo_music_gettempo, 1},
    {reinterpret_cast<const void*>(&xyo_snd_stopall), &w_xyo_snd_stopall, 0},
    {reinterpret_cast<const void*>(&xyo_snd_seteffect), &w_xyo_snd_seteffect, 0},
    {reinterpret_cast<const void*>(&xyo_snd_changeeffect), &w_xyo_snd_changeeffect, 0},
    {reinterpret_cast<const void*>(&xyo_snd_cleareffects), &w_xyo_snd_cleareffects, 0},
    {reinterpret_cast<const void*>(&xyo_jitVar), &w_xyo_jitVar, 1},
    {reinterpret_cast<const void*>(&xyo_pen_up), &w_xyo_pen_up, 0},
    {reinterpret_cast<const void*>(&xyo_pen_down), &w_xyo_pen_down, 0},
    {reinterpret_cast<const void*>(&xyo_pen_clear), &w_xyo_pen_clear, 0},
    {reinterpret_cast<const void*>(&xyo_pen_stamp), &w_xyo_pen_stamp, 0},
    {reinterpret_cast<const void*>(&xyo_pen_setcolor), &w_xyo_pen_setcolor, 0},
    {reinterpret_cast<const void*>(&xyo_pen_setcolor_ps), &w_xyo_pen_setcolor_ps, 0},
    {reinterpret_cast<const void*>(&xyo_pen_changeparam), &w_xyo_pen_changeparam, 0},
    {reinterpret_cast<const void*>(&xyo_pen_setparam), &w_xyo_pen_setparam, 0},
    {reinterpret_cast<const void*>(&xyo_pen_changesize), &w_xyo_pen_changesize, 0},
    {reinterpret_cast<const void*>(&xyo_pen_recolor), &w_xyo_pen_recolor, 0},
    {reinterpret_cast<const void*>(&xyo_pen_paramnum), &w_xyo_pen_paramnum, 0},
    {reinterpret_cast<const void*>(&xyo_gpu_repeat), &w_xyo_gpu_repeat, 1},
    {reinterpret_cast<const void*>(&xyo_list_reserve), &w_xyo_list_reserve, 0},
    {reinterpret_cast<const void*>(&xyo_par_slot), &w_xyo_par_slot, 0},
    {reinterpret_cast<const void*>(&xyo_native_coro_create), &w_xyo_native_coro_create, 1},
    {reinterpret_cast<const void*>(&xyo_native_coro_destroy), &w_xyo_native_coro_destroy, 0},
    {reinterpret_cast<const void*>(&::puts), &w_puts, 1},
    {reinterpret_cast<const void*>(&xyo::native_detail::intExactOk), &w_native_detail__intExactOk, 1},
};
} // namespace

extern "C" uint64_t a32_host_call(uint64_t* vr, uint32_t oldsp, uint32_t target) {
    if (target == 0) return 0;
    const void* fn = reinterpret_cast<const void*>(static_cast<uintptr_t>(target));
    for (const WrapEntry& e : kEntries) {
        if (e.fn == fn) {
            const uint64_t r = e.wrap(vr, oldsp);
            if (e.retKind == 1) {
                vr[0] = r;
            } else if (e.retKind == 2) {
                uint8_t* base = reinterpret_cast<uint8_t*>(vr) + kXmmOff(0);
                std::memcpy(base, &r, 8);
                const uint64_t z = 0;
                std::memcpy(base + 8, &z, 8);
            }
            return 0;
        }
    }
    std::fprintf(stderr, "[xyo-a32] unknown host helper target %p\n", fn);
    std::abort();
}

#endif // __arm__ && !__EMSCRIPTEN__
