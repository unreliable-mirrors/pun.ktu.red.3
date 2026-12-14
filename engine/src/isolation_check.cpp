// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Compile-time guard for ADR 0001/0002: if any JUCE or platform/app header is
// reachable from the engine's include paths, the engine stops compiling.
// (The configure-time check in cmake/PunEngineIsolation.cmake covers link
// dependencies; this covers include paths however they got there.)

#if __has_include(<juce_core/juce_core.h>)
#error "engine/ must not see JUCE headers (ADR 0001, 0002). Remove the JUCE include path or link from the engine target."
#endif

#if __has_include(<JuceHeader.h>)
#error "engine/ must not see JUCE headers (ADR 0001, 0002)."
#endif

#if __has_include(<pun/platform/platform.hpp>)
#error "engine/ must not include platform/ (ADR 0001)."
#endif

#if __has_include(<pun/app/app.hpp>)
#error "engine/ must not include app/ (ADR 0001)."
#endif

#if __has_include(<pun/speech/speech.hpp>) || __has_include(<espeak-ng/espeak_ng.h>)
#error "engine/ must not see speech/ or eSpeak NG (ADR 0374)."
#endif

// A TU with no declarations is ill-formed in strict modes; keep one.
namespace pun::engine::detail {
[[maybe_unused]] constexpr bool isolation_checked = true;
} // namespace pun::engine::detail
