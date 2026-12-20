# GCB Mobile Patch Notes

## Changes
- Changed the AAudio output request to shared mode only; the mod no longer requests exclusive audio-device access.
- Replaced `std::filesystem::path::string()` conversions in the reviewed source files with Geode's `utils::string::pathToString` helper.
- Made case-insensitive clickpack database filtering safe for signed-char values.
- Rewrote README/about audio wording so it does not promise identical audio behavior on every Android device.
- Clarified the ZCB Live code-adaptation credit and preserved the Clickpack Database credit.

## Not included / still needs work
- This patch does not resolve Geode's `reject-vibecoded` guideline. The author must be able to explain, maintain, and take responsibility for the code; a patch or rewritten documentation cannot change the code's origin.
- ZIP extraction size is still checked after extraction. A robust pre-extraction/streaming size limit needs a separate implementation and testing.
- Runtime audio behavior has not been verified on physical Android devices.
- No Android32/Android64 Geode build was run while preparing this patch.
- Geode Index tags are part of the index submission metadata; they are not guessed or added as an undocumented `mod.json` field here.
