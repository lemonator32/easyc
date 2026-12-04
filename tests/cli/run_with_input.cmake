# Runs EXE with ARGS (a ;-list), feeding INPUT to its standard input, and
# prints its output so PASS_REGULAR_EXPRESSION can check it.
# ARGS may also be '|'-separated. EMULATOR, if set, is a '|'-separated
# command that runs EXE (node, wasmtime).
#   cmake -DEXE=... -DARGS=... -DINPUT=... [-DEMULATOR=...] -P run_with_input.cmake
string(REPLACE "|" ";" EMULATOR "${EMULATOR}")
string(REPLACE "|" ";" ARGS "${ARGS}")
execute_process(COMMAND ${EMULATOR} ${EXE} ${ARGS}
                INPUT_FILE ${INPUT}
                OUTPUT_VARIABLE out
                ERROR_VARIABLE err
                RESULT_VARIABLE rc)
message("${out}${err}exit: ${rc}")
