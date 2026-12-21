if(NOT DEFINED CLI OR NOT DEFINED SOURCE_DIR OR NOT DEFINED BINARY_DIR)
    message(FATAL_ERROR "cli_smoke.cmake requires CLI, SOURCE_DIR, BINARY_DIR")
endif()

macro(run_cli name expected)
    execute_process(
        COMMAND "${CLI}" ${ARGN}
        RESULT_VARIABLE rc
        OUTPUT_VARIABLE out
        ERROR_VARIABLE err)
    if(NOT "${rc}" STREQUAL "${expected}")
        message(FATAL_ERROR
            "${name}: exit ${rc}, expected ${expected}\nstdout:\n${out}\nstderr:\n${err}")
    endif()
    set(LAST_OUT "${out}")
    set(LAST_ERR "${err}")
endmacro()

function(expect_substr name text needle)
    string(FIND "${text}" "${needle}" pos)
    if(pos EQUAL -1)
        message(FATAL_ERROR "${name}: missing substring: ${needle}\n${text}")
    endif()
endfunction()

run_cli(version 0 version)
expect_substr(version "${LAST_OUT}" "saikyo-fp ")

run_cli(prove-grid 0 expr prove --lhs "x+x" --rhs "2*x" --grid "x=-100:100:0")
expect_substr(prove-grid "${LAST_OUT}" "status: PROVED")

run_cli(prove-grid-disproved 1 expr prove --lhs "x+1" --rhs "x" --grid "x=0:2:0")
expect_substr(prove-grid-disproved "${LAST_OUT}" "status: DISPROVED")
expect_substr(prove-grid-disproved "${LAST_OUT}" "witness:")

run_cli(prove-int-json 0 expr prove --lhs "x+1" --rhs "1+x" --int "x=0:10" --json)
expect_substr(prove-int-json "${LAST_OUT}" "\"schema\":\"saikyo-fp.cli.v1\"")
expect_substr(prove-int-json "${LAST_OUT}" "\"status\":\"proved\"")
expect_substr(prove-int-json "${LAST_OUT}" "\"passes\":")

run_cli(prove-full-fp 0 expr prove --lhs "x+x" --rhs "2*x" --full-fp)
expect_substr(prove-full-fp "${LAST_OUT}" "status: PROVED")

run_cli(prove-full-fp-rewrite 0 expr prove
    --lhs "((x+x)+(x+x))*y" --rhs "(4*x)*y" --full-fp)
expect_substr(prove-full-fp-rewrite "${LAST_OUT}" "status: PROVED")
expect_substr(prove-full-fp-rewrite "${LAST_OUT}" "method: exact algebraic rewrite")
expect_substr(prove-full-fp-rewrite "${LAST_OUT}" "work: 0")

run_cli(prove-full-fp-final-boss 1 expr prove
    --lhs "((x+y)-(x-y))*((z+w)-(z-w))+((x+y)+(x-y))*((z+w)+(z-w))"
    --rhs "((z+w)+(z-w))*((y+x)-(y-x))+((z+w)-(z-w))*((y+x)+(y-x))"
    --full-fp)
expect_substr(prove-full-fp-final-boss "${LAST_OUT}" "status: DISPROVED")
expect_substr(prove-full-fp-final-boss "${LAST_OUT}" "method: edge-class concrete witness")
expect_substr(prove-full-fp-final-boss "${LAST_OUT}" "work: 0")
expect_substr(prove-full-fp-final-boss "${LAST_OUT}" "x=-0(0x8000000000000000)")
expect_substr(prove-full-fp-final-boss "${LAST_OUT}" "rhs=0(0x0000000000000000)")

run_cli(prove-full-fp-decimal-scaling 1 expr prove
    --lhs "((x*0.5)*0.5)*4" --rhs "x" --full-fp)
expect_substr(prove-full-fp-decimal-scaling "${LAST_OUT}" "status: DISPROVED")
expect_substr(prove-full-fp-decimal-scaling "${LAST_OUT}" "work: 0")
expect_substr(prove-full-fp-decimal-scaling "${LAST_OUT}" "x=5e-324(0x0000000000000001)")

run_cli(prove-full-fp-decimal-fold 0 expr prove
    --lhs "x*(0.5*2)" --rhs "x" --full-fp)
expect_substr(prove-full-fp-decimal-fold "${LAST_OUT}" "status: PROVED")
expect_substr(prove-full-fp-decimal-fold "${LAST_OUT}" "method: exact algebraic rewrite")

run_cli(prove-decimal-reject 2 expr prove
    --lhs "x+9007199254740993" --rhs "x" --full-fp)
expect_substr(prove-decimal-reject "${LAST_ERR}" "constant not exactly representable")

run_cli(optimize-grid 0 expr optimize --expr "x*y+x*z"
    --grid "x=1:100:0" --grid "y=1:100:0" --grid "z=1:100:0")
expect_substr(optimize-grid "${LAST_OUT}" "status: IMPROVED")
expect_substr(optimize-grid "${LAST_OUT}" "optimized: (x*(y+z))")

run_cli(catalog-square 0 expr catalog --expr "x*x+2*x+1" --int "x=1:20")
expect_substr(catalog-square "${LAST_OUT}" "status: IMPROVED")
expect_substr(catalog-square "${LAST_OUT}" "method: pre-proven rewrite catalog")
expect_substr(catalog-square "${LAST_OUT}" "optimized: ((x+1)*(x+1))")

run_cli(catalog-cascade-json 0 expr catalog --expr "((x+1)+2)+3" --int "x=1:20" --json)
expect_substr(catalog-cascade-json "${LAST_OUT}" "\"optimized\":\"(x+6)\"")
expect_substr(catalog-cascade-json "${LAST_OUT}" "\"applications\":2")

run_cli(catalog-rounding 0 expr catalog --expr "(x+9007199254740992)+1"
    --int "x=4:1000000000000:0:4")
expect_substr(catalog-rounding "${LAST_OUT}" "optimized: (x+9007199254740992)")

run_cli(catalog-side-condition 3 expr catalog --expr "(x+9007199254740992)+1"
    --int "x=2:1000000000000:2:4")
expect_substr(catalog-side-condition "${LAST_OUT}" "status: NO_IMPROVEMENT")

run_cli(superopt-square 0 expr superopt --expr "x*x+2*x+1" --int "x=1:20")
expect_substr(superopt-square "${LAST_OUT}" "status: IMPROVED")
expect_substr(superopt-square "${LAST_OUT}" "optimized: ((x+1)*(x+1))")
expect_substr(superopt-square "${LAST_OUT}" "optimal: true")

run_cli(superopt-rounding 0 expr superopt --expr "(x+9007199254740992)+1"
    --int "x=0:1000000000000:0:4")
expect_substr(superopt-rounding "${LAST_OUT}" "status: IMPROVED")
expect_substr(superopt-rounding "${LAST_OUT}" "optimized: (x+9007199254740992)")

run_cli(superopt-optimal-json 0 expr superopt --expr "x+1" --int "x=1:20" --json)
expect_substr(superopt-optimal-json "${LAST_OUT}" "\"status\":\"optimal\"")

run_cli(superopt-stochastic-square 0 expr superopt --expr "x*x+2*x+1" --int "x=1:20"
    --stochastic --iterations 5000 --nodes 16384 --target-cost 2)
expect_substr(superopt-stochastic-square "${LAST_OUT}" "status: IMPROVED")
expect_substr(superopt-stochastic-square "${LAST_OUT}" "optimized: ((x+1)*(x+1))")
expect_substr(superopt-stochastic-square "${LAST_OUT}" "optimal: false")

run_cli(superopt-stochastic-rounding-json 0 expr superopt --expr "(x+9007199254740992)+1"
    --int "x=0:1000000000000:0:4" --stochastic --iterations 5000 --nodes 16384 --target-cost 1 --json)
expect_substr(superopt-stochastic-rounding-json "${LAST_OUT}" "\"method\":\"stochastic mutation superoptimization\"")
expect_substr(superopt-stochastic-rounding-json "${LAST_OUT}" "\"optimized\":\"(x+9007199254740992)\"")

run_cli(guard-int 0 expr guard --lhs "x+1" --rhs "1+x" --int "x=0:10")
expect_substr(guard-int "${LAST_OUT}" "status: COMPLETE")
expect_substr(guard-int "${LAST_OUT}" "safe: 1")

run_cli(classify-grid 1 expr classify --lhs "x+1" --rhs "x" --grid "x=0:2:0")
expect_substr(classify-grid "${LAST_OUT}" "bad: 3")

run_cli(emit-grid 0 expr emit --lhs "x*y+x*z" --rhs "x*(y+z)"
    --grid "x=1:100:0" --grid "y=1:100:0" --grid "z=1:100:0")
expect_substr(emit-grid "${LAST_OUT}" "can_optimize")

run_cli(program-prove 0 program prove
    --lhs-file "${SOURCE_DIR}/examples/branch-original.sai"
    --rhs-file "${SOURCE_DIR}/examples/branch-optimized.sai"
    --grid "x=-100000:100000:0" --grid "y=1:100000:0" --grid "z=1:100000:0")
expect_substr(program-prove "${LAST_OUT}" "status: PROVED")

set(poly_file "${BINARY_DIR}/cli_smoke_poly.sai")
file(WRITE "${poly_file}" "for i in 0..w {y=y+x*x; x=x+1;} return y;\n")
run_cli(loop-polynomial 0 loop analyze "${poly_file}" --method polynomial
    --int "x=0:0" --int "y=0:0" --int "z=0:0" --int "w=0:300000"
    --eval "x=0,y=0,z=0,w=300000")
expect_substr(loop-polynomial "${LAST_OUT}" "status: PROVED")
expect_substr(loop-polynomial "${LAST_OUT}" "eval: 8999955000050000")

set(inline_poly "for i in 0..w {y=y+x*x\; x=x+1\;} return y\;")
set(inline_cubic "for i in 0..w { x=x+y\; y=y+z\; z=z+1\; } return x\;")
run_cli(loop-inline-source 0 loop analyze "${inline_poly}" --method polynomial
    --int "x=0:0" --int "y=0:0" --int "z=0:0" --int "w=0:300000"
    --eval "x=0,y=0,z=0,w=300000")
expect_substr(loop-inline-source "${LAST_OUT}" "status: PROVED")
expect_substr(loop-inline-source "${LAST_OUT}" "eval: 8999955000050000")

run_cli(expr-program-hint 2 expr optimize "${inline_cubic}")
expect_substr(expr-program-hint "${LAST_ERR}" "loop analyze")

run_cli(loop-recurrence 0 loop analyze
    "${SOURCE_DIR}/examples/recurrence/fibonacci.sai" --method recurrence
    --grid "x=0:0:0" --grid "y=1:1:0" --grid "w=77:77:0"
    --eval "x=0,y=1,w=77")
expect_substr(loop-recurrence "${LAST_OUT}" "status: PROVED")
expect_substr(loop-recurrence "${LAST_OUT}" "eval: 5527939700884757")

run_cli(error-exit 2 expr prove --lhs "x" --rhs "x" --grid "x=0:1:0" --bogus)
run_cli(error-json 2 expr prove --lhs "x" --rhs "x" --grid "x=0:1:0" --bogus --json)
expect_substr(error-json "${LAST_OUT}" "\"status\":\"error\"")
expect_substr(error-json "${LAST_OUT}" "\"kind\":\"usage\"")

# Deterministic default output: running the same command twice must match.
run_cli(deterministic-a 0 expr prove --lhs "x+x" --rhs "2*x" --grid "x=-10:10:0")
set(first_output "${LAST_OUT}")
run_cli(deterministic-b 0 expr prove --lhs "x+x" --rhs "2*x" --grid "x=-10:10:0")
if(NOT "${first_output}" STREQUAL "${LAST_OUT}")
    message(FATAL_ERROR "deterministic output mismatch")
endif()

message(STATUS "saikyo-fp CLI smoke tests passed")
