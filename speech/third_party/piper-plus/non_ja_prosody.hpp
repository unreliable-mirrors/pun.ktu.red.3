// pun.ktu.red.3: computeNonJaProsody from piper-plus's piper.cpp
// (non_ja_prosody.cpp), and ProsodyFeature from its piper.hpp.

#ifndef PUN_PIPER_PLUS_NON_JA_PROSODY_HPP
#define PUN_PIPER_PLUS_NON_JA_PROSODY_HPP

#include <string>
#include <vector>

#include "phoneme_parser.hpp" // Phoneme = char32_t

namespace piper {

struct ProsodyFeature {
    int a1;  // Relative position from accent nucleus
    int a2;  // Position in accent phrase (1-based)
    int a3;  // Total morae in accent phrase
};

std::vector<ProsodyFeature> computeNonJaProsody(
    const std::vector<Phoneme> &phonemes, const std::string &lang);

} // namespace piper

#endif // PUN_PIPER_PLUS_NON_JA_PROSODY_HPP
