# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# Checks the synth demo pack's build report (issue #263, ADR 0307): its
# looped FM BASS plays VARISPEED by default (a pitched synthesized sound with
# sustain: no pitch-cache copies), and FM KEYS (played out) keeps the pitch
# cache's copies. Run by CTest after the builder's own test (a fixture):
#   cmake -DREPORT=<out>/build-report.txt -P check_synth_demo_report.cmake

if(NOT EXISTS "${REPORT}")
    message(FATAL_ERROR "no build report at ${REPORT}")
endif()
file(READ "${REPORT}" report)

# The report's section for one sound: from its "== NAME (" heading to the next.
function(section name out_var)
    string(FIND "${report}" "== ${name} (" at)
    if(at LESS 0)
        message(FATAL_ERROR "the report has no section for ${name}")
    endif()
    string(SUBSTRING "${report}" ${at} -1 rest)
    string(SUBSTRING "${rest}" 3 -1 after_heading)
    string(FIND "${after_heading}" "\n== " next)
    if(next GREATER_EQUAL 0)
        string(SUBSTRING "${after_heading}" 0 ${next} after_heading)
    endif()
    set(${out_var} "${after_heading}" PARENT_SCOPE)
endfunction()

function(expect name text)
    section("${name}" s)
    string(FIND "${s}" "${text}" at)
    if(at LESS 0)
        message(FATAL_ERROR "${name}: the report doesn't say \"${text}\":\n${s}")
    endif()
endfunction()

expect("FM BASS" "repitch: VARISPEED (every zone")
expect("FM BASS" "pitch cache: 0 copies")
expect("FM BASS" "5 VARISPEED zones, no copies")
expect("FM BASS" "click score over the note's own without a seam")
expect("FM KEYS" "repitch: the pitch cache's copies (every zone)")
message(STATUS "synth demo report: FM BASS VARISPEED, FM KEYS cached")
