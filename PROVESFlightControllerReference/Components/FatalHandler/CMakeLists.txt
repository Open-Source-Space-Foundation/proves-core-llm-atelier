# FatalHandler.cpp reboots through Zephyr, so the host UT build gets the autocoded base only (as ResetManager)
if(FPRIME_PLATFORM STREQUAL "Zephyr")
    register_fprime_module(
        AUTOCODER_INPUTS
            "${CMAKE_CURRENT_LIST_DIR}/FatalHandler.fpp"
        SOURCES
            "${CMAKE_CURRENT_LIST_DIR}/FatalHandler.cpp"
            "${CMAKE_CURRENT_LIST_DIR}/FaultLoopCounter.cpp"
        DEPENDS
            Os
            Fw_Logger
    )
else()
    register_fprime_module(
        AUTOCODER_INPUTS
            "${CMAKE_CURRENT_LIST_DIR}/FatalHandler.fpp"
    )
endif()
