// xyo-cpp: JIT ランタイムシンボル表（LLVM 非依存）。
//
// backend_llvm.cpp から切り出した生成コード用 extern "C" シンボル表。
// 表の中身（シンボルとアドレスのペア）は一切変更していない。
// XYO_JIT_LLVM_BACKEND 定義時のみ、backend_llvm.cpp 内で定義される
// 診断シンボル（xyo_jit_guard_slow / xyo_ir001_*）のエントリを含む。
#include "jit.hpp"

#include <cstdint>
#include <cstring>
#include <utility>

#include "../core/gc.hpp"
#include "../core/slist.hpp"
#include "../core/sstr.hpp"
#include "../core/value.hpp"
#include "../engine/runtime.hpp"
#include "../engine/thread.hpp"
#include "../model/target.hpp"
#include "../model/variable.hpp"

// backend_llvm.cpp と同じく namespace xyo の内側で宣言する（SStr 等の
// 非修飾名と jit.hpp 内 extern "C" 宣言の再宣言を同じエンティティにする）。
namespace xyo {

// 生成コードが参照する extern "C" ヘルパ（rt.cpp 定義）
extern "C" {
XYO_JIT_HELPER_ABI void xyo_yield(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_yield_fast(xyo::Fiber*);
XYO_JIT_HELPER_ABI void xyo_yield_fast_direct(xyo::Fiber*);
XYO_JIT_HELPER_ABI int32_t xyo_is_stuck(JitCtx*);
XYO_JIT_HELPER_ABI int32_t xyo_wait_should_yield(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_wait_yield(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_wait_event_yield(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_wait_event_done(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_loop_yield(JitCtx*);
XYO_JIT_HELPER_ABI int32_t xyo_warp_yield_due(JitCtx*);
XYO_JIT_HELPER_ABI int32_t xyo_rt_gc_soft_budget_due(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_empty_repeat_warp(JitCtx*, double);
XYO_JIT_HELPER_ABI uint64_t xyo_gc_epoch();
XYO_JIT_HELPER_ABI double xyo_to_num(uint64_t);
XYO_JIT_HELPER_ABI double xyo_to_num_uncached(SStr*);
XYO_JIT_HELPER_ABI int32_t xyo_int_exact_ok(uint64_t, int32_t);
XYO_JIT_HELPER_ABI int32_t xyo_truthy(uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_num(double);
XYO_JIT_HELPER_ABI uint64_t xyo_undefined();
XYO_JIT_HELPER_ABI uint64_t xyo_to_str(uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_add(uint64_t, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_sub(uint64_t, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_mul(uint64_t, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_div(uint64_t, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_mod(uint64_t, uint64_t);
XYO_JIT_HELPER_ABI double xyo_log(double);
XYO_JIT_HELPER_ABI double xyo_asin(double);
XYO_JIT_HELPER_ABI double xyo_acos(double);
XYO_JIT_HELPER_ABI double xyo_atan(double);
XYO_JIT_HELPER_ABI double xyo_exp(double);
XYO_JIT_HELPER_ABI int32_t xyo_lt(uint64_t, uint64_t);
XYO_JIT_HELPER_ABI int32_t xyo_gt(uint64_t, uint64_t);
XYO_JIT_HELPER_ABI int32_t xyo_eq(uint64_t, uint64_t);
XYO_JIT_HELPER_ABI int32_t xyo_not(uint64_t);
XYO_JIT_HELPER_ABI int32_t xyo_and(uint64_t, uint64_t);
XYO_JIT_HELPER_ABI int32_t xyo_or(uint64_t, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_random(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_arg_missing_string(JitCtx*, const char16_t*, uint32_t);
XYO_JIT_HELPER_ABI uint64_t xyo_arg_missing_boolean(JitCtx*, const char16_t*, uint32_t);
XYO_JIT_HELPER_ABI double xyo_mathop(JitCtx*, int32_t, double);
XYO_JIT_HELPER_ABI double xyo_math_abs(JitCtx*, double);
XYO_JIT_HELPER_ABI double xyo_math_floor(JitCtx*, double);
XYO_JIT_HELPER_ABI double xyo_math_ceil(JitCtx*, double);
XYO_JIT_HELPER_ABI double xyo_math_sqrt(JitCtx*, double);
XYO_JIT_HELPER_ABI double xyo_math_sin(JitCtx*, double);
XYO_JIT_HELPER_ABI double xyo_math_cos(JitCtx*, double);
XYO_JIT_HELPER_ABI double xyo_math_tan(JitCtx*, double);
XYO_JIT_HELPER_ABI double xyo_math_asin(JitCtx*, double);
XYO_JIT_HELPER_ABI double xyo_math_acos(JitCtx*, double);
XYO_JIT_HELPER_ABI double xyo_math_atan(JitCtx*, double);
XYO_JIT_HELPER_ABI double xyo_math_ln(JitCtx*, double);
XYO_JIT_HELPER_ABI double xyo_math_log(JitCtx*, double);
XYO_JIT_HELPER_ABI double xyo_math_exp(JitCtx*, double);
XYO_JIT_HELPER_ABI double xyo_math_pow10(JitCtx*, double);
XYO_JIT_HELPER_ABI int32_t xyo_letter_eq(uint64_t, uint64_t, int32_t);
XYO_JIT_HELPER_ABI int32_t xyo_letter_eq_i(int32_t, uint64_t, int32_t);
XYO_JIT_HELPER_ABI double xyo_round(double);
XYO_JIT_HELPER_ABI uint64_t xyo_var_get(JitCtx*, const char*, const char16_t*);
XYO_JIT_HELPER_ABI void xyo_var_set(JitCtx*, const char*, const char16_t*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_wait_notify_var_store(JitCtx*, Variable*);
XYO_JIT_HELPER_ABI void xyo_var_change(JitCtx*, const char*, const char16_t*, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_arg_get(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_rt_wait(JitCtx*, double);
XYO_JIT_HELPER_ABI void xyo_wait_begin(JitCtx*, double);
XYO_JIT_HELPER_ABI int32_t xyo_wait_poll(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_stop_all(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_stop_script_begin(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_stop_all_begin(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_stop_others(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_stop_script(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_broadcast_v(JitCtx*, uint64_t);
#ifdef XYO_JIT_LLVM_BACKEND
XYO_JIT_HELPER_ABI void xyo_ir001_broadcast_v_source(
    JitCtx*, uint64_t, const char*, uint64_t, uint64_t, uint64_t, uint64_t);
#endif
#ifdef XYO_JIT_LLVM_BACKEND
XYO_JIT_HELPER_ABI void xyo_ir001_pen_stamp_source(
    JitCtx*, const char*, uint64_t, uint64_t, uint64_t, uint64_t);
#endif
#ifdef XYO_JIT_LLVM_BACKEND
XYO_JIT_HELPER_ABI void xyo_ir001_effect_checkpoint(
    JitCtx*, const char*, uint64_t, uint64_t, uint64_t, uint64_t,
    uint32_t);
#endif
#ifdef XYO_JIT_LLVM_BACKEND
XYO_JIT_HELPER_ABI void xyo_ir001_vm_write(JitCtx*);
#endif
XYO_JIT_HELPER_ABI void xyo_broadcast_wait_v(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_broadcast_wait_lit(JitCtx*, const char16_t*, uint32_t);
XYO_JIT_HELPER_ABI void xyo_bcastwait_begin_v(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_bcastwait_begin_lit(JitCtx*, const char16_t*, uint32_t);
XYO_JIT_HELPER_ABI int32_t xyo_bcastwait_step(JitCtx*);
XYO_JIT_HELPER_ABI double xyo_timer(JitCtx*);
XYO_JIT_HELPER_ABI uint64_t xyo_rt_compat(JitCtx*, const void*);
XYO_JIT_HELPER_ABI const void* xyo_rt_aot_cached(void*);
XYO_JIT_HELPER_ABI uint64_t xyo_rt_reporter(JitCtx*, const char*);
XYO_JIT_HELPER_ABI uint64_t xyo_rt_async_reporter(JitCtx*, const char*);
XYO_JIT_HELPER_ABI uint64_t xyo_rt_async_reporter_rooted(
    JitCtx*, const char*, const uint64_t*, uint32_t);
XYO_JIT_HELPER_ABI uint64_t xyo_rt_nested_osr_arg_get(JitCtx*, const char*,
                                    const char16_t*, uint32_t);
XYO_JIT_HELPER_ABI uint64_t xyo_rt_nested_osr_arg_peek(JitCtx*, const char16_t*, uint32_t);
XYO_JIT_HELPER_ABI void xyo_rt_nested_osr_yield_checkpoint(JitCtx*, double);
XYO_JIT_HELPER_ABI void xyo_rt_nested_osr_inner_yield_checkpoint(JitCtx*, double, double);
XYO_JIT_HELPER_ABI void xyo_rt_nested_osr_triple_yield_checkpoint(
    JitCtx*, double, double, double);
XYO_JIT_HELPER_ABI void xyo_rt_nested_osr_quad_yield_checkpoint(
    JitCtx*, double, double, double, double);
XYO_JIT_HELPER_ABI void xyo_proc_push(JitCtx*, const char*, const void*, int32_t,
                   const char*, int32_t, int32_t);
XYO_JIT_HELPER_ABI int32_t xyo_proc_push_ex(JitCtx*, const char*, const void*, int32_t,
                         const char*, int32_t, int32_t, int32_t);
XYO_JIT_HELPER_ABI int32_t xyo_recursion_yield_due(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_coro_push_frame(JitCtx*, void*, uint64_t);
XYO_JIT_HELPER_ABI void* xyo_coro_top_frame(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_coro_pop_frame(JitCtx*, void*);
XYO_JIT_HELPER_ABI void xyo_proc_pop(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_proc_frame_init_root_verified(
    JitCtx*, uint64_t, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI void xyo_ir001_list_content_write_begin();
XYO_JIT_HELPER_ABI void xyo_ir001_list_content_write_end();
XYO_JIT_HELPER_ABI void xyo_ir001_scalar_read_eval(
    JitCtx*, uint64_t, const char*, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_ir001_list_read_epoch();
XYO_JIT_HELPER_ABI void xyo_ir001_list_read_eval(
    JitCtx*, uint64_t, const char*, uint64_t, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI void xyo_rt_capture_llvm_ssa(
    JitCtx*, const uint64_t*, const uint64_t*,
    uint32_t, uint32_t, uint32_t, uint64_t, uint64_t, uint64_t, uint64_t,
    uint32_t, uint32_t, const uint32_t*, uint32_t, uint32_t,
    const uint32_t*, const uint32_t*);
XYO_JIT_HELPER_ABI void xyo_proc_frame_enter(JitCtx*, const char*, const char*,
                          const uint64_t*, uint32_t);
XYO_JIT_HELPER_ABI void xyo_proc_frame_enter_rev(JitCtx*, const char*, const char*,
                              const uint64_t*, uint32_t, uint64_t);
XYO_JIT_HELPER_ABI void xyo_proc_frame_enter_verified(JitCtx*, const char*, const char*,
                                   const uint64_t*, uint32_t, uint64_t,
                                   uint64_t, uint64_t);
XYO_JIT_HELPER_ABI void xyo_proc_frame_enter_verified_rootpath(
    JitCtx*, const char*, const char*, const uint64_t*, uint32_t,
    uint64_t, uint64_t, uint64_t, const char* const*,
    const uint64_t*, uint32_t);
XYO_JIT_HELPER_ABI void xyo_proc_frame_leave(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_proc_frame_body_started(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_proc_frame_statement_started(JitCtx*, const char*);
XYO_JIT_HELPER_ABI void xyo_proc_frame_checkpoint(JitCtx*, const char*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_proc_frame_checkpoint_path(JitCtx*, const char* const*,
                                    const uint64_t*, uint32_t);
XYO_JIT_HELPER_ABI void xyo_proc_frame_checkpoint_path_phase(JitCtx*, const char* const*,
                                          const uint64_t*, uint32_t, uint32_t);
XYO_JIT_HELPER_ABI void xyo_rt_setarg(const void*, const char*, uint64_t);

// --- rt_blocks.cpp: ブロック直接ヘルパ ---
XYO_JIT_HELPER_ABI uint64_t xyo_join(uint64_t, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_join_suffix(uint64_t, uint64_t);
XYO_JIT_HELPER_ABI void* xyo_transient_begin(uint64_t, uint64_t*);
XYO_JIT_HELPER_ABI void xyo_transient_append(void*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_transient_append_value(void*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_transient_append_packed(void*, uint64_t, uint32_t);
XYO_JIT_HELPER_ABI void xyo_transient_append_repeat_packed(void*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI void xyo_transient_append_repeat_string(void*, uint64_t, uint32_t);
XYO_JIT_HELPER_ABI void xyo_transient_append_repeat_value(void*, uint64_t, uint32_t);
XYO_JIT_HELPER_ABI void xyo_transient_flush(void*, uint64_t*);
XYO_JIT_HELPER_ABI void xyo_transient_finish(void*, uint64_t*);
XYO_JIT_HELPER_ABI void* xyo_transient_resume(void*, uint64_t*);

#if defined(XYO_STRING_JOIN_SPECIALIZED)
XYO_JIT_HELPER_ABI uint64_t xyo_join_strings(uint64_t, uint64_t);
#endif
XYO_JIT_HELPER_ABI uint64_t xyo_letterof(uint64_t, uint64_t);
XYO_JIT_HELPER_ABI SStr* const* xyo_ascii_cache();
XYO_JIT_HELPER_ABI uint64_t xyo_strlen(uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_strcontains(uint64_t, uint64_t);
XYO_JIT_HELPER_ABI void xyo_list_add(JitCtx*, const char*, const char16_t*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_list_delete(JitCtx*, const char*, const char16_t*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_list_deleteall(JitCtx*, const char*, const char16_t*);
XYO_JIT_HELPER_ABI void xyo_list_insert(JitCtx*, const char*, const char16_t*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI void xyo_list_insert_delete(JitCtx*, Variable*, uint64_t, uint64_t, uint32_t);
XYO_JIT_HELPER_ABI void xyo_list_replace(JitCtx*, const char*, const char16_t*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_list_item(JitCtx*, const char*, const char16_t*, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_list_itemnum(JitCtx*, const char*, const char16_t*, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_list_length(JitCtx*, const char*, const char16_t*);
XYO_JIT_HELPER_ABI uint64_t xyo_list_contains(JitCtx*, const char*, const char16_t*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_mega_bench_end(JitCtx*);
XYO_JIT_HELPER_ABI uint64_t xyo_list_contents(JitCtx*, const char*, const char16_t*);
XYO_JIT_HELPER_ABI void xyo_var_monitor(JitCtx*, const char*, int32_t);
XYO_JIT_HELPER_ABI void xyo_mot_movesteps(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_mot_gotoxy(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI void xyo_mot_setxy_num(JitCtx*, double, double);
XYO_JIT_HELPER_ABI void xyo_mot_goto(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_mot_turnright(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_mot_turnleft(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_mot_pointdir(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_mot_pointtowards(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_mot_glidexy(JitCtx*, uint64_t, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI void xyo_mot_glidebegin_xy(JitCtx*, uint64_t, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI void xyo_mot_glidebegin_to(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI int32_t xyo_mot_glidestep(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_looks_saybegin(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI void xyo_looks_thinkbegin(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI int32_t xyo_snd_playbegin(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_mot_glideto(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI void xyo_mot_edgebounce(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_mot_setrotstyle(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_mot_changex(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_mot_setx(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_mot_changey(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_mot_sety(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_mot_getx(JitCtx*);
XYO_JIT_HELPER_ABI uint64_t xyo_mot_gety(JitCtx*);
XYO_JIT_HELPER_ABI uint64_t xyo_mot_getdir(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_looks_say(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_looks_think(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_looks_saysecs(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI void xyo_looks_thinksecs(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI void xyo_looks_show(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_looks_hide(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_looks_switchcostume(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_looks_nextcostume(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_looks_switchbackdrop(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_looks_nextbackdrop(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_looks_switchbackdropwait(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_looks_backdropbegin(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI int32_t xyo_looks_backdropstep(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_looks_changeeffect(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI void xyo_looks_seteffect(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI void xyo_looks_cleareffects(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_looks_changesize(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_looks_setsize(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_looks_frontback(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_looks_fwdbacklayers(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_looks_size(JitCtx*);
XYO_JIT_HELPER_ABI uint64_t xyo_looks_costumenumname(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_looks_backdropnumname(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_touchingobj(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_touchingcolor(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_coloristouching(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_distanceto(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_mousex(JitCtx*);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_mousey(JitCtx*);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_mousedown(JitCtx*);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_keypressed(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_sns_setdragmode(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_sns_resettimer(JitCtx*);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_current(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_dayssince2000(JitCtx*);
XYO_JIT_HELPER_ABI double xyo_sns_dayssince2000_f64(JitCtx*);
XYO_JIT_HELPER_ABI double xyo_numeric_days2000();
XYO_JIT_HELPER_ABI uint64_t xyo_sns_loudness(JitCtx*);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_loud(JitCtx*);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_answer(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_sns_askwait(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_sns_askbegin(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_of(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_username(JitCtx*);
XYO_JIT_HELPER_ABI uint64_t xyo_sns_online(JitCtx*);
XYO_JIT_HELPER_ABI uint64_t xyo_ctl_getcounter(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_ctl_incrcounter(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_ctl_clearcounter(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_ctl_createclone(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_ctl_deleteclone(JitCtx*);
XYO_JIT_HELPER_ABI int32_t xyo_ctl_deleteclone_begin(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_snd_play(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_snd_playwait(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI int32_t xyo_music_playnote_begin(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI int32_t xyo_music_playdrum_begin(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI int32_t xyo_music_mididrum_begin(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI int32_t xyo_music_rest_begin(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_music_playnote(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI void xyo_music_playdrum(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI void xyo_music_mididrum(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI void xyo_music_rest(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_music_setinstrument(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_music_midiinstrument(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_music_settempo(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_music_changetempo(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_music_gettempo(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_snd_stopall(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_snd_seteffect(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI int32_t xyo_snd_seteffect_begin(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI int32_t xyo_snd_changeeffect_begin(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI int32_t xyo_snd_setvolume_begin(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI int32_t xyo_snd_changevolume_begin(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_snd_changeeffect(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI void xyo_snd_cleareffects(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_snd_setvolume(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_snd_changevolume(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_snd_getvolume(JitCtx*);Variable* xyo_jitVar(JitCtx*, const char*, const char16_t*, int);
XYO_JIT_HELPER_ABI void xyo_pen_up(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_pen_down(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_pen_clear(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_pen_stamp(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_pen_setcolor(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_pen_setcolor_ps(void*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_pen_changeparam(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI void xyo_pen_setparam(JitCtx*, uint64_t, uint64_t);
XYO_JIT_HELPER_ABI void xyo_pen_setsize(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_pen_changesize(JitCtx*, uint64_t);
XYO_JIT_HELPER_ABI void xyo_pen_recolor(JitCtx*);
XYO_JIT_HELPER_ABI void xyo_pen_paramnum(JitCtx*, int32_t, int32_t, double);
XYO_JIT_HELPER_ABI int32_t xyo_gpu_repeat(JitCtx*, const void*, double);// par-for（並列 append ループ）— parfor_rt.cpp
XYO_JIT_HELPER_ABI void xyo_list_reserve(void* list, int64_t newLen);
XYO_JIT_HELPER_ABI void xyo_par_slot(void* list, int64_t idx, int64_t bits);
XYO_JIT_HELPER_ABI int xyo_par_for(JitCtx*, int64_t trip, double init, double delta,
                void** lists, int64_t* bases, int64_t nl,
                void (*body)(JitCtx*, int64_t, double, void**, int64_t*));
XYO_JIT_HELPER_ABI int xyo_par_for_native(JitCtx*, int64_t trip, double init, double delta,
                void** lists, int64_t* bases, int64_t nl,
                void (*body)(JitCtx*, int64_t, int64_t, double, double,
                             void**, int64_t*));
// matpow（線形漸化式ループの行列累乗）— matpow_rt.cpp
XYO_JIT_HELPER_ABI int xyo_matpow(void*, double n, const Value* const* vars, int64_t k,
               const int64_t* mat, int64_t dim, int64_t stmtBound,
               double* out, const int32_t* postSrc, const uint8_t* writ,
               int32_t flags, int32_t condKind, int32_t cmpKind,
               const int64_t* diff);
#ifdef XYO_SAIKYO
// SAIKYO 閉形式ループ評価 — saikyo_bridge.cpp（libxyo_saikyo_bridge）。
XYO_JIT_HELPER_ABI int xyo_saikyo_eval(void* ctx, const uint8_t* blob, int64_t blobLen,
                    const Value* const* vars, int64_t k, int64_t wSlot,
                    int64_t trip, const uint8_t* written,
                    const int32_t* postSrc, double* out);
#endif
}

#ifdef XYO_JIT_LLVM_BACKEND
// backend_llvm.cpp で定義される診断シンボル（LLVM ビルドのみ）。
extern "C" XYO_JIT_HELPER_ABI void xyo_jit_guard_slow(uint32_t kind) noexcept;
#endif

namespace {

// 生成コードが直接参照する extern "C" シンボル
const std::pair<const char*, void*> kRtSymbols[] = {
#ifdef XYO_JIT_LLVM_BACKEND
    {"xyo_jit_guard_slow", (void*)&xyo_jit_guard_slow},
#endif
    // リスト長上限（データシンボル: 生成コードが直接ロードする）
    {"xyo_list_limit", (void*)&xyo::xyo_list_limit},
    {"xyo_proc_frame_init_root_verified",
     (void*)&xyo_proc_frame_init_root_verified},
    {"xyo_rt_capture_llvm_ssa", (void*)&xyo_rt_capture_llvm_ssa},
    {"xyo_proc_frame_enter", (void*)&xyo_proc_frame_enter},
    {"xyo_proc_frame_enter_rev", (void*)&xyo_proc_frame_enter_rev},
    {"xyo_proc_frame_enter_verified",
     (void*)&xyo_proc_frame_enter_verified},
    {"xyo_proc_frame_enter_verified_rootpath",
     (void*)&xyo_proc_frame_enter_verified_rootpath},
    {"xyo_proc_frame_leave", (void*)&xyo_proc_frame_leave},
    {"xyo_proc_frame_body_started", (void*)&xyo_proc_frame_body_started},
    {"xyo_proc_frame_statement_started",
     (void*)&xyo_proc_frame_statement_started},
    {"xyo_proc_frame_checkpoint", (void*)&xyo_proc_frame_checkpoint},
    {"xyo_proc_frame_checkpoint_path", (void*)&xyo_proc_frame_checkpoint_path},
    {"xyo_proc_frame_checkpoint_path_phase",
     (void*)&xyo_proc_frame_checkpoint_path_phase},
    {"xyo_yield", (void*)&xyo_yield},
    {"xyo_yield_fast", (void*)&xyo_yield_fast},
    {"xyo_is_stuck", (void*)&xyo_is_stuck},
    {"xyo_wait_should_yield", (void*)&xyo_wait_should_yield},
    {"xyo_wait_yield", (void*)&xyo_wait_yield},
    {"xyo_wait_event_yield", (void*)&xyo_wait_event_yield},
    {"xyo_wait_event_done", (void*)&xyo_wait_event_done},
    {"xyo_loop_yield", (void*)&xyo_loop_yield},
    {"xyo_warp_yield_due", (void*)&xyo_warp_yield_due},
    {"xyo_rt_gc_soft_budget_due", (void*)&xyo_rt_gc_soft_budget_due},
    {"xyo_empty_repeat_warp", (void*)&xyo_empty_repeat_warp},
    {"xyo_gc_epoch", (void*)&xyo_gc_epoch},
    {"xyo_to_num", (void*)&xyo_to_num},
    {"xyo_to_num_uncached", (void*)&xyo_to_num_uncached},
    {"xyo_int_exact_ok", (void*)&xyo_int_exact_ok},
    {"xyo_truthy", (void*)&xyo_truthy},
    {"xyo_num", (void*)&xyo_num},
    {"xyo_undefined", (void*)&xyo_undefined},
    {"xyo_to_str", (void*)&xyo_to_str},
    {"xyo_add", (void*)&xyo_add},
    {"xyo_sub", (void*)&xyo_sub},
    {"xyo_mul", (void*)&xyo_mul},
    {"xyo_div", (void*)&xyo_div},
    {"xyo_mod", (void*)&xyo_mod},
    {"xyo_lt", (void*)&xyo_lt},
    {"xyo_gt", (void*)&xyo_gt},
    {"xyo_eq", (void*)&xyo_eq},
    {"xyo_not", (void*)&xyo_not},
    {"xyo_and", (void*)&xyo_and},
    {"xyo_or", (void*)&xyo_or},
    {"xyo_random", (void*)&xyo_random},
    {"xyo_arg_missing_string", (void*)&xyo_arg_missing_string},
    {"xyo_arg_missing_boolean", (void*)&xyo_arg_missing_boolean},
    {"xyo_mathop", (void*)&xyo_mathop},
    {"xyo_math_abs", (void*)&xyo_math_abs},
    {"xyo_math_floor", (void*)&xyo_math_floor},
    {"xyo_math_ceil", (void*)&xyo_math_ceil},
    {"xyo_math_sqrt", (void*)&xyo_math_sqrt},
    {"xyo_math_sin", (void*)&xyo_math_sin},
    {"xyo_math_cos", (void*)&xyo_math_cos},
    {"xyo_math_tan", (void*)&xyo_math_tan},
    {"xyo_math_asin", (void*)&xyo_math_asin},
    {"xyo_math_acos", (void*)&xyo_math_acos},
    {"xyo_math_atan", (void*)&xyo_math_atan},
    {"xyo_math_ln", (void*)&xyo_math_ln},
    {"xyo_math_log", (void*)&xyo_math_log},
    {"xyo_math_exp", (void*)&xyo_math_exp},
    {"xyo_math_pow10", (void*)&xyo_math_pow10},
    {"xyo_letter_eq", (void*)&xyo_letter_eq},
    {"xyo_letter_eq_i", (void*)&xyo_letter_eq_i},
    {"xyo_round", (void*)&xyo_round},
    {"xyo_log", (void*)&xyo_log},
        {"xyo_asin", (void*)&xyo_asin},
        {"xyo_acos", (void*)&xyo_acos},
        {"xyo_atan", (void*)&xyo_atan},
        {"xyo_exp", (void*)&xyo_exp},
    {"xyo_var_get", (void*)&xyo_var_get},
    {"xyo_var_set", (void*)&xyo_var_set},
    {"xyo_wait_notify_var_store", (void*)&xyo_wait_notify_var_store},
    {"xyo_var_change", (void*)&xyo_var_change},
    {"xyo_jitVar", (void*)&xyo_jitVar},
    {"xyo_varslot_init", (void*)&xyo_varslot_init},
    {"xyo_varslot_checked", (void*)&xyo_varslot_checked},
    {"xyo_varslot_guard_stage", (void*)&xyo_varslot_guard_stage},
    {"xyo_pen_up", (void*)&xyo_pen_up},
    {"xyo_pen_down", (void*)&xyo_pen_down},
    {"xyo_pen_clear", (void*)&xyo_pen_clear},
    {"xyo_pen_stamp", (void*)&xyo_pen_stamp},
    {"xyo_pen_setcolor", (void*)&xyo_pen_setcolor},
    {"xyo_pen_setcolor_ps", (void*)&xyo_pen_setcolor_ps},
    {"xyo_pen_changeparam", (void*)&xyo_pen_changeparam},
    {"xyo_pen_setparam", (void*)&xyo_pen_setparam},
    {"xyo_pen_setsize", (void*)&xyo_pen_setsize},
    {"xyo_pen_changesize", (void*)&xyo_pen_changesize},
    {"xyo_pen_recolor", (void*)&xyo_pen_recolor},
    {"xyo_pen_paramnum", (void*)&xyo_pen_paramnum},
    {"xyo_gpu_repeat", (void*)&xyo_gpu_repeat},
    {"xyo_list_reserve", (void*)&xyo_list_reserve},
    {"xyo_par_slot", (void*)&xyo_par_slot},
    {"xyo_par_for", (void*)&xyo_par_for},
    {"xyo_par_for_native", (void*)&xyo_par_for_native},
    {"xyo_matpow", (void*)&xyo_matpow},
#ifdef XYO_SAIKYO
    {"xyo_saikyo_eval", (void*)&xyo_saikyo_eval},
#endif
    {"xyo_arg_get", (void*)&xyo_arg_get},
    {"xyo_rt_wait", (void*)&xyo_rt_wait},
    {"xyo_wait_begin", (void*)&xyo_wait_begin},
    {"xyo_wait_poll", (void*)&xyo_wait_poll},
    {"xyo_stop_all", (void*)&xyo_stop_all},
    {"xyo_stop_script_begin", (void*)&xyo_stop_script_begin},
    {"xyo_stop_all_begin", (void*)&xyo_stop_all_begin},
    {"xyo_stop_others", (void*)&xyo_stop_others},
    {"xyo_stop_script", (void*)&xyo_stop_script},
    {"xyo_broadcast_v", (void*)&xyo_broadcast_v},
#ifdef XYO_JIT_LLVM_BACKEND
    {"xyo_ir001_broadcast_v_source",
     (void*)&xyo_ir001_broadcast_v_source},
#endif
#ifdef XYO_JIT_LLVM_BACKEND
    {"xyo_ir001_pen_stamp_source",
     (void*)&xyo_ir001_pen_stamp_source},
#endif
#ifdef XYO_JIT_LLVM_BACKEND
    {"xyo_ir001_effect_checkpoint",
     (void*)&xyo_ir001_effect_checkpoint},
#endif
#ifdef XYO_JIT_LLVM_BACKEND
    {"xyo_ir001_vm_write", (void*)&xyo_ir001_vm_write},
#endif
    {"xyo_broadcast_wait_v", (void*)&xyo_broadcast_wait_v},
    {"xyo_broadcast_wait_lit", (void*)&xyo_broadcast_wait_lit},
    {"xyo_bcastwait_begin_v", (void*)&xyo_bcastwait_begin_v},
    {"xyo_bcastwait_begin_lit", (void*)&xyo_bcastwait_begin_lit},
    {"xyo_bcastwait_step", (void*)&xyo_bcastwait_step},
    {"xyo_timer", (void*)&xyo_timer},
    {"xyo_rt_compat", (void*)&xyo_rt_compat},
    {"xyo_rt_aot_cached", (void*)&xyo_rt_aot_cached},
    {"xyo_rt_reporter", (void*)&xyo_rt_reporter},
    {"xyo_rt_async_reporter", (void*)&xyo_rt_async_reporter},
    {"xyo_rt_async_reporter_rooted",
     (void*)&xyo_rt_async_reporter_rooted},
    {"xyo_rt_nested_osr_arg_get", (void*)&xyo_rt_nested_osr_arg_get},
    {"xyo_rt_nested_osr_arg_peek", (void*)&xyo_rt_nested_osr_arg_peek},
    {"xyo_rt_nested_osr_yield_checkpoint",
     (void*)&xyo_rt_nested_osr_yield_checkpoint},
    {"xyo_rt_nested_osr_inner_yield_checkpoint",
     (void*)&xyo_rt_nested_osr_inner_yield_checkpoint},
    {"xyo_rt_nested_osr_triple_yield_checkpoint",
     (void*)&xyo_rt_nested_osr_triple_yield_checkpoint},
    {"xyo_rt_nested_osr_quad_yield_checkpoint",
     (void*)&xyo_rt_nested_osr_quad_yield_checkpoint},
    {"xyo_proc_push", (void*)&xyo_proc_push},
    {"xyo_proc_push_ex", (void*)&xyo_proc_push_ex},
    {"xyo_recursion_yield_due", (void*)&xyo_recursion_yield_due},
    {"xyo_coro_push_frame", (void*)&xyo_coro_push_frame},
    {"xyo_coro_top_frame", (void*)&xyo_coro_top_frame},
    {"xyo_coro_pop_frame", (void*)&xyo_coro_pop_frame},
    {"xyo_proc_pop", (void*)&xyo_proc_pop},
    {"xyo_rt_setarg", (void*)&xyo_rt_setarg},
    {"xyo_join", (void*)&xyo_join},
    {"xyo_join_suffix", (void*)&xyo_join_suffix},
    {"xyo_transient_begin", (void*)&xyo_transient_begin},
    {"xyo_transient_append", (void*)&xyo_transient_append},
    {"xyo_transient_append_value", (void*)&xyo_transient_append_value},
    {"xyo_transient_append_packed", (void*)&xyo_transient_append_packed},
    {"xyo_transient_append_repeat_packed",
        (void*)&xyo_transient_append_repeat_packed},
    {"xyo_transient_append_repeat_string",
        (void*)&xyo_transient_append_repeat_string},
    {"xyo_transient_append_repeat_value",
        (void*)&xyo_transient_append_repeat_value},
    {"xyo_transient_flush", (void*)&xyo_transient_flush},
    {"xyo_transient_finish", (void*)&xyo_transient_finish},
    {"xyo_transient_resume", (void*)&xyo_transient_resume},

#if defined(XYO_STRING_JOIN_SPECIALIZED)
    {"xyo_join_strings", (void*)&xyo_join_strings},
#endif
    {"xyo_letterof", (void*)&xyo_letterof},
    {"xyo_ascii_cache", (void*)&xyo_ascii_cache},
    {"xyo_strlen", (void*)&xyo_strlen},
    {"xyo_strcontains", (void*)&xyo_strcontains},
    {"xyo_list_add", (void*)&xyo_list_add},
    {"xyo_mega_bench_end", (void*)&xyo_mega_bench_end},
    {"xyo_list_delete", (void*)&xyo_list_delete},
    {"xyo_list_deleteall", (void*)&xyo_list_deleteall},
    {"xyo_list_insert", (void*)&xyo_list_insert},
    {"xyo_list_insert_delete", (void*)&xyo_list_insert_delete},
    {"xyo_list_replace", (void*)&xyo_list_replace},
    {"xyo_ir001_scalar_read_eval",
        (void*)&xyo_ir001_scalar_read_eval},
    {"xyo_ir001_list_read_epoch",
        (void*)&xyo_ir001_list_read_epoch},
    {"xyo_ir001_list_read_eval",
        (void*)&xyo_ir001_list_read_eval},
    {"xyo_ir001_list_content_write_begin",
        (void*)&xyo_ir001_list_content_write_begin},
    {"xyo_ir001_list_content_write_end",
        (void*)&xyo_ir001_list_content_write_end},
    {"xyo_list_item", (void*)&xyo_list_item},
    {"xyo_list_itemnum", (void*)&xyo_list_itemnum},
    {"xyo_list_length", (void*)&xyo_list_length},
    {"xyo_list_contains", (void*)&xyo_list_contains},
    {"xyo_list_contents", (void*)&xyo_list_contents},
    {"xyo_var_monitor", (void*)&xyo_var_monitor},
    {"xyo_mot_movesteps", (void*)&xyo_mot_movesteps},
    {"xyo_mot_gotoxy", (void*)&xyo_mot_gotoxy},
    {"xyo_mot_setxy_num", (void*)&xyo_mot_setxy_num},
    {"xyo_mot_goto", (void*)&xyo_mot_goto},
    {"xyo_mot_turnright", (void*)&xyo_mot_turnright},
    {"xyo_mot_turnleft", (void*)&xyo_mot_turnleft},
    {"xyo_mot_pointdir", (void*)&xyo_mot_pointdir},
    {"xyo_mot_pointtowards", (void*)&xyo_mot_pointtowards},
    {"xyo_mot_glidexy", (void*)&xyo_mot_glidexy},
    {"xyo_mot_glidebegin_xy", (void*)&xyo_mot_glidebegin_xy},
    {"xyo_mot_glidebegin_to", (void*)&xyo_mot_glidebegin_to},
    {"xyo_mot_glidestep", (void*)&xyo_mot_glidestep},
    {"xyo_looks_saybegin", (void*)&xyo_looks_saybegin},
    {"xyo_looks_thinkbegin", (void*)&xyo_looks_thinkbegin},
    {"xyo_snd_playbegin", (void*)&xyo_snd_playbegin},
    {"xyo_mot_glideto", (void*)&xyo_mot_glideto},
    {"xyo_mot_edgebounce", (void*)&xyo_mot_edgebounce},
    {"xyo_mot_setrotstyle", (void*)&xyo_mot_setrotstyle},
    {"xyo_mot_changex", (void*)&xyo_mot_changex},
    {"xyo_mot_setx", (void*)&xyo_mot_setx},
    {"xyo_mot_changey", (void*)&xyo_mot_changey},
    {"xyo_mot_sety", (void*)&xyo_mot_sety},
    {"xyo_mot_getx", (void*)&xyo_mot_getx},
    {"xyo_mot_gety", (void*)&xyo_mot_gety},
    {"xyo_mot_getdir", (void*)&xyo_mot_getdir},
    {"xyo_looks_say", (void*)&xyo_looks_say},
    {"xyo_looks_think", (void*)&xyo_looks_think},
    {"xyo_looks_saysecs", (void*)&xyo_looks_saysecs},
    {"xyo_looks_thinksecs", (void*)&xyo_looks_thinksecs},
    {"xyo_looks_show", (void*)&xyo_looks_show},
    {"xyo_looks_hide", (void*)&xyo_looks_hide},
    {"xyo_looks_switchcostume", (void*)&xyo_looks_switchcostume},
    {"xyo_looks_nextcostume", (void*)&xyo_looks_nextcostume},
    {"xyo_looks_switchbackdrop", (void*)&xyo_looks_switchbackdrop},
    {"xyo_looks_nextbackdrop", (void*)&xyo_looks_nextbackdrop},
    {"xyo_looks_switchbackdropwait", (void*)&xyo_looks_switchbackdropwait},
    {"xyo_looks_backdropbegin", (void*)&xyo_looks_backdropbegin},
    {"xyo_looks_backdropstep", (void*)&xyo_looks_backdropstep},
    {"xyo_looks_changeeffect", (void*)&xyo_looks_changeeffect},
    {"xyo_looks_seteffect", (void*)&xyo_looks_seteffect},
    {"xyo_looks_cleareffects", (void*)&xyo_looks_cleareffects},
    {"xyo_looks_changesize", (void*)&xyo_looks_changesize},
    {"xyo_looks_setsize", (void*)&xyo_looks_setsize},
    {"xyo_looks_frontback", (void*)&xyo_looks_frontback},
    {"xyo_looks_fwdbacklayers", (void*)&xyo_looks_fwdbacklayers},
    {"xyo_looks_size", (void*)&xyo_looks_size},
    {"xyo_looks_costumenumname", (void*)&xyo_looks_costumenumname},
    {"xyo_looks_backdropnumname", (void*)&xyo_looks_backdropnumname},
    {"xyo_sns_touchingobj", (void*)&xyo_sns_touchingobj},
    {"xyo_sns_touchingcolor", (void*)&xyo_sns_touchingcolor},
    {"xyo_sns_coloristouching", (void*)&xyo_sns_coloristouching},
    {"xyo_sns_distanceto", (void*)&xyo_sns_distanceto},
    {"xyo_sns_mousex", (void*)&xyo_sns_mousex},
    {"xyo_sns_mousey", (void*)&xyo_sns_mousey},
    {"xyo_sns_mousedown", (void*)&xyo_sns_mousedown},
    {"xyo_sns_keypressed", (void*)&xyo_sns_keypressed},
    {"xyo_sns_setdragmode", (void*)&xyo_sns_setdragmode},
    {"xyo_sns_resettimer", (void*)&xyo_sns_resettimer},
    {"xyo_sns_current", (void*)&xyo_sns_current},
    {"xyo_sns_dayssince2000", (void*)&xyo_sns_dayssince2000},
    {"xyo_sns_dayssince2000_f64", (void*)&xyo_sns_dayssince2000_f64},
    {"xyo_numeric_days2000", (void*)&xyo_numeric_days2000},
    {"xyo_sns_loudness", (void*)&xyo_sns_loudness},
    {"xyo_sns_loud", (void*)&xyo_sns_loud},
    {"xyo_sns_answer", (void*)&xyo_sns_answer},
    {"xyo_sns_askwait", (void*)&xyo_sns_askwait},
    {"xyo_sns_askbegin", (void*)&xyo_sns_askbegin},
    {"xyo_sns_of", (void*)&xyo_sns_of},
    {"xyo_sns_username", (void*)&xyo_sns_username},
    {"xyo_sns_online", (void*)&xyo_sns_online},
    {"xyo_ctl_getcounter", (void*)&xyo_ctl_getcounter},
    {"xyo_ctl_incrcounter", (void*)&xyo_ctl_incrcounter},
    {"xyo_ctl_clearcounter", (void*)&xyo_ctl_clearcounter},
    {"xyo_ctl_createclone", (void*)&xyo_ctl_createclone},
    {"xyo_ctl_deleteclone", (void*)&xyo_ctl_deleteclone},
    {"xyo_ctl_deleteclone_begin", (void*)&xyo_ctl_deleteclone_begin},
    {"xyo_snd_play", (void*)&xyo_snd_play},
    {"xyo_snd_playwait", (void*)&xyo_snd_playwait},
    {"xyo_music_playnote_begin", (void*)&xyo_music_playnote_begin},
    {"xyo_music_playdrum_begin", (void*)&xyo_music_playdrum_begin},
    {"xyo_music_mididrum_begin", (void*)&xyo_music_mididrum_begin},
    {"xyo_music_rest_begin", (void*)&xyo_music_rest_begin},
    {"xyo_music_playnote", (void*)&xyo_music_playnote},
    {"xyo_music_playdrum", (void*)&xyo_music_playdrum},
    {"xyo_music_mididrum", (void*)&xyo_music_mididrum},
    {"xyo_music_rest", (void*)&xyo_music_rest},
    {"xyo_music_setinstrument", (void*)&xyo_music_setinstrument},
    {"xyo_music_midiinstrument", (void*)&xyo_music_midiinstrument},
    {"xyo_music_settempo", (void*)&xyo_music_settempo},
    {"xyo_music_changetempo", (void*)&xyo_music_changetempo},
    {"xyo_music_gettempo", (void*)&xyo_music_gettempo},
    {"xyo_snd_stopall", (void*)&xyo_snd_stopall},
    {"xyo_snd_seteffect", (void*)&xyo_snd_seteffect},
    {"xyo_snd_seteffect_begin", (void*)&xyo_snd_seteffect_begin},
    {"xyo_snd_changeeffect_begin", (void*)&xyo_snd_changeeffect_begin},
    {"xyo_snd_setvolume_begin", (void*)&xyo_snd_setvolume_begin},
    {"xyo_snd_changevolume_begin", (void*)&xyo_snd_changevolume_begin},
    {"xyo_snd_changeeffect", (void*)&xyo_snd_changeeffect},
    {"xyo_snd_cleareffects", (void*)&xyo_snd_cleareffects},
    {"xyo_snd_setvolume", (void*)&xyo_snd_setvolume},
    {"xyo_snd_changevolume", (void*)&xyo_snd_changevolume},
    {"xyo_snd_getvolume", (void*)&xyo_snd_getvolume},
};

} // namespace

/// kRtSymbols 表（backend_llvm.cpp の registerRuntimeSymbols 用）。
std::pair<const char*, void*> const* rtSymbolsBegin() {
    return kRtSymbols;
}
std::pair<const char*, void*> const* rtSymbolsEnd() {
    return kRtSymbols + sizeof(kRtSymbols) / sizeof(kRtSymbols[0]);
}

// LLVM 非依存ネイティブバックエンド (src/jit/native) からのランタイム
// シンボル検索フック。kRtSymbols に登録された extern "C" ヘルパの
// アドレスを返す（無ければ nullptr）。
void* xyoRtSymbolLookup(const char* name) {
    for (const auto& [n, addr] : kRtSymbols) {
        if (std::strcmp(n, name) == 0)
            return addr;
    }
    return nullptr;
}

} // namespace xyo
