# Runs EXE with ARGS (a ;-list), feeding INPUT to its standard input, and
# prints its output so PASS_REGULAR_EXPRESSION can check it.
#   cmake -DEXE=... -DARGS=... -DINPUT=... -P run_with_input.cmake
execute_process(COMMAND ${EXE} ${ARGS}
                INPUT_FILE ${INPUT}
                OUTPUT_VARIABLE out
                ERROR_VARIABLE err
                RESULT_VARIABLE rc)
message("${out}${err}exit: ${rc}")
