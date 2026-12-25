/* dbc.h — design-by-contract (DbC) assertions for the arlobot firmware core.
 *
 * Header-only contract layer: DBC_REQUIRE / DBC_ENSURE / DBC_INVARIANT /
 * DBC_ASSERT document and check the caller-visible contracts that the core
 * headers state in prose (argument ranges, return invariants, module state).
 * On violation the kind-tagged fault handler arlo_dbc_fault() is called;
 * every port (sim, PSoC5 adapter) must provide one — the link fails if none
 * exists, so a build can never silently drop contract failures.
 *
 * This is an original implementation of the classic embedded-C DbC idiom
 * (per-TU module name, stable numeric labels, zero-cost success path); it
 * carries no third-party code.
 *
 * Flash model (per assertion): one compare, one branch, one uint16_t
 * constant. The module name is stored once per translation unit by
 * DBC_MODULE_NAME(), never per assertion. Labels are author-chosen
 * integers, not __LINE__, so a failure ID stays stable across unrelated
 * edits upstream of the assertion; the trade is a per-module label
 * registry (see "Label policy" below).
 *
 * Usage (exactly once per .c file that uses any DBC macro):
 *
 *   #include "dbc.h"
 *   DBC_MODULE_NAME("nvmcore") // note: no trailing semicolon
 *
 *   int foo(uint8_t row) {
 *       DBC_REQUIRE(1U, row < 64U);          // caller's obligation
 *       ...
 *       DBC_ENSURE(2U, result_is_sane());    // my obligation to caller
 *       return result;
 *   }
 *
 * Label policy:
 *  - Labels are unique within a module (translation unit), never reused
 *    once assigned, and numbered from a module-local registry (a comment
 *    block or enum at the top of the file). A field failure is reported as
 *    (module, kind, label); the registry is what maps it back to code.
 *  - Prefer small per-function ranges (e.g. 10..19 for foo) so inserting a
 *    new contract never renumbers an existing one.
 *
 * Disable policy:
 *  - Defining DBC_DISABLE compiles out every runtime check except
 *    DBC_ALLEGE (whose expression is always evaluated) and
 *    DBC_STATIC_ASSERT (compile-time, zero runtime cost, always active).
 *  - Disabling contracts in production is discouraged: a contract
 *    violation means the program has already lost an assumption, and
 *    continuing silently is worse than a controlled fault. The correct
 *    response to a hot-path cost problem is a cheaper predicate, not
 *    DBC_DISABLE.
 *
 * Fault handler contract (arlo_dbc_fault):
 *  - Must not return; continuation after a violation is meaningless.
 *  - Must be safe to call from any context, including ISRs: no heap, no
 *    stdio, no locking, bounded stack. Typical firmware body: record the
 *    (module, kind, label) triple in a noinit/reset-keeping region, then
 *    halt into a tight loop for the watchdog or enter the safe-stop path.
 *  - The sim port logs the triple to stderr and abort()s.
 */
#ifndef DBC_H_
#define DBC_H_

#include <stdint.h>

/* DBC_NORETURN: overridable no-return marker (C11 _Noreturn by default).
 * A build may predefine it (e.g. to __attribute__((noreturn)) for a
 * pre-C11 toolchain); tests override it only via longjmp-based handlers,
 * which never return either. */
#ifndef DBC_NORETURN
#define DBC_NORETURN _Noreturn
#endif

/* DBC_STATIC_ASSERT: compile-time invariant, always active regardless of
 * DBC_DISABLE — it costs nothing at runtime. msg_ must be a string
 * literal (C11 _Static_assert requirement), so it is passed through
 * unparenthesized. */
#define DBC_STATIC_ASSERT(cond_, msg_) _Static_assert((cond_), msg_)

#ifdef __cplusplus
extern "C" {
#endif

/* Contract violation class, passed to the fault handler so a field
 * failure can be triaged by class (caller broke a precondition vs. the
 * module broke its own postcondition) without a label-table lookup. */
typedef enum {
    DBC_KIND_ASSERT = 0,     /* DBC_ASSERT: general internal check      */
    DBC_KIND_REQUIRE = 1,    /* DBC_REQUIRE: caller violated precondition */
    DBC_KIND_ENSURE = 2,     /* DBC_ENSURE: module broke postcondition    */
    DBC_KIND_INVARIANT = 3,  /* DBC_INVARIANT: state invariant broken     */
    DBC_KIND_UNREACHABLE = 4 /* DBC_UNREACHABLE: forbidden code path      */
} arlo_dbc_kind_t;

/* Fault handler: implemented by each port (never by this header). Must
 * satisfy the handler contract documented at the top of this file. */
DBC_NORETURN void arlo_dbc_fault(char const *module, arlo_dbc_kind_t kind, uint16_t label);

#ifdef __cplusplus
}
#endif

#ifdef DBC_DISABLE

/* Inactive contracts: no code, no module-name storage, no handler
 * reference (an unreferenced arlo_dbc_fault is fine to leave undefined).
 * ALLEGE still evaluates its expression — that is its whole point. */
#define DBC_MODULE_NAME(name_)
#define DBC_ASSERT(label_, expr_) ((void)0)
#define DBC_REQUIRE(label_, expr_) ((void)0)
#define DBC_ENSURE(label_, expr_) ((void)0)
#define DBC_INVARIANT(label_, expr_) ((void)0)
#define DBC_UNREACHABLE(label_) ((void)0)
#define DBC_ALLEGE(label_, expr_) ((void)(expr_))

#else /* active contracts */

/* One module-name string per translation unit; see usage above. The
 * semicolon is part of the expansion, so call this macro WITHOUT a
 * trailing ';' (the disabled build expands to nothing, where a stray ';'
 * would be an invalid file-scope declaration). */
#define DBC_MODULE_NAME(name_) static char const DBC_module_name_[] = (name_);

/* The ternary keeps the success path free of any call: the compiler sees
 * a branch around a cold function call with three constant-ish arguments.
 * expr_ is evaluated exactly once, and not at all when the check is
 * compiled out by DBC_DISABLE — so expr_ must be side-effect-free (use
 * DBC_ALLEGE when the evaluation itself is required). */
#define DBC_ASSERT(label_, expr_)                                                                  \
    ((expr_) ? (void)0 : arlo_dbc_fault(DBC_module_name_, DBC_KIND_ASSERT, (uint16_t)(label_)))

/* Caller violated a documented precondition. */
#define DBC_REQUIRE(label_, expr_)                                                                 \
    ((expr_) ? (void)0 : arlo_dbc_fault(DBC_module_name_, DBC_KIND_REQUIRE, (uint16_t)(label_)))

/* Module violated its own postcondition to the caller. */
#define DBC_ENSURE(label_, expr_)                                                                  \
    ((expr_) ? (void)0 : arlo_dbc_fault(DBC_module_name_, DBC_KIND_ENSURE, (uint16_t)(label_)))

/* A module state invariant does not hold at this observation point. */
#define DBC_INVARIANT(label_, expr_)                                                               \
    ((expr_) ? (void)0 : arlo_dbc_fault(DBC_module_name_, DBC_KIND_INVARIANT, (uint16_t)(label_)))

/* Forbidden path (e.g. switch default that "cannot happen"). Deliberately
 * NOT mapped to __builtin_unreachable() when disabled: a misjudged
 * "impossible" path would become undefined behavior instead of a
 * reportable fault. */
#define DBC_UNREACHABLE(label_)                                                                    \
    arlo_dbc_fault(DBC_module_name_, DBC_KIND_UNREACHABLE, (uint16_t)(label_))

/* Like DBC_ASSERT but the expression is evaluated even under DBC_DISABLE —
 * for checks whose evaluation is part of the required behavior (rare;
 * prefer DBC_ASSERT everywhere else). */
#define DBC_ALLEGE(label_, expr_) DBC_ASSERT((label_), (expr_))

#endif /* DBC_DISABLE */

#endif /* DBC_H_ */
