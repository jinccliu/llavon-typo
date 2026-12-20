# Runs llavon-typo-eval; see CMakeLists.txt.
file(REMOVE_RECURSE "${OUTPUT}")
file(MAKE_DIRECTORY "${OUTPUT}")

function(evaluate input expected_result)
    file(WRITE "${OUTPUT}/in.jsonl" "${input}")
    execute_process(COMMAND "${PROGRAM}" --model "${MODEL}" --tables "${TABLES}" --libraries "${LIBRARIES}"
        --cache "${OUTPUT}/cache" --in "${OUTPUT}/in.jsonl" --out "${OUTPUT}/out.jsonl" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE standard_output ERROR_VARIABLE standard_error)
    if(NOT result EQUAL expected_result OR NOT standard_output STREQUAL "")
        message(FATAL_ERROR "result ${result} for ${input}\n${standard_output}${standard_error}")
    endif()
    message(STATUS "${standard_error}")
endfunction()

foreach(device IN ITEMS "" --cpu)
    evaluate([=[
{"id": 7, "context": "", "readings": ["ㄨㄛˇ", "ㄇㄟˋ", "ㄧㄡˇ", "ㄑㄧㄢˊ"], "shown": null}
{"id": "given", "context": "你有帶傘嗎？", "readings": ["ㄇㄟˋ", "ㄧㄡˇ"], "shown": "妹有", "more": 1}

{"id": "fixed", "context": "", "readings": ["=", "=", "ㄨㄛˇ", "ㄇㄟˋ", "ㄧㄡˇ", "ㄑㄧㄢˊ"], "shown": "A，我沒有錢", "convert": true}
{"id": "text", "context": "", "readings": ["=", "="], "shown": "OK"}
{"id": "tone", "context": "", "readings": ["ㄊㄚ", "ㄕㄨㄛ", "ㄇㄟˋ", "ㄧㄡˇ"], "shown": null, "convert": false}
]=] 0 ${device})
    file(STRINGS "${OUTPUT}/out.jsonl" lines ENCODING UTF-8)
    list(LENGTH lines count)
    if(NOT count EQUAL 5)
        message(FATAL_ERROR "${count} lines")
    endif()
    set(expected "7|我妹有錢|1|ㄇㄟˊ|tone|我沒有錢" "given|妹有|0|ㄇㄟˊ|tone|沒有" "fixed|A，我妹有錢|3|ㄇㄟˊ|tone|A，我沒有錢"
        "text|OK|none" "tone|他說妹有|2|ㄇㄟˊ|tone|他說沒有")
    foreach(line expectation IN ZIP_LISTS lines expected)
        string(JSON id GET "${line}" id)
        string(JSON shown GET "${line}" shown)
        string(JSON ms GET "${line}" ms)
        string(JSON hypotheses LENGTH "${line}" hyp)
        set(got "${id}|${shown}")
        if(hypotheses EQUAL 0)
            string(APPEND got "|none")
        else()
            foreach(member IN ITEMS index reading kind text)
                string(JSON value GET "${line}" hyp 0 ${member})
                string(APPEND got "|${value}")
            endforeach()
        endif()
        message(STATUS "${got}")
        if(NOT got STREQUAL expectation)
            message(FATAL_ERROR "instead of ${expectation}: ${line}")
        endif()
    endforeach()
endforeach()

foreach(bad IN ITEMS
        [=[{"id": 1, "context": "", "readings": ["ㄨㄛˇ"]]=]
        [=[{"id": 1, "readings": ["ㄨㄛˇ"], "shown": null}]=]
        [=[{"id": 1, "context": "", "readings": ["ㄨㄛˇ", "="], "shown": null}]=]
        [=[{"id": 1, "context": "", "readings": ["ㄨㄛˇ", "ㄇㄟˋ"], "shown": "我"}]=]
        [=[{"id": 1, "context": "", "readings": ["ㄅㄅ"], "shown": null}]=]
        [=[{"id": 1, "context": "", "readings": [""], "shown": null}]=])
    evaluate("${bad}" 1)
endforeach()
evaluate("" 2 --unknown)
