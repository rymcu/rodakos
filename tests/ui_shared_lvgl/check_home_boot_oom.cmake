# CTest ignores the exit code once PASS_REGULAR_EXPRESSION is set, so require both here.
execute_process(COMMAND "${HOME_UI_TESTS}" RESULT_VARIABLE result
    OUTPUT_VARIABLE output ERROR_VARIABLE error)
message("${output}${error}")
if(NOT result EQUAL 0)
    message(FATAL_ERROR "rodakos_home_ui_tests exited with ${result}")
endif()
string(FIND "${output}"
    "[PASS] BootAnimation creation boundary failures release resources before builtin fallback"
    boot_oom_passed)
if(boot_oom_passed EQUAL -1)
    message(FATAL_ERROR "BootAnimation lv_obj/lv_image/lv_timer OOM case did not run")
endif()
