
# GCB Mobile Patch Notes

## Build compatibility: Geode 6.1.0 / Geometry Dash 2.2091

- Fixed the `ImTextureID` initialization in `src/Menu.cpp`. The current ImGui build defines `ImTextureID` as an integer type, so it must be initialized with `0` rather than `nullptr`.
- Explicitly set both Android build jobs to `sdk: given`, so the workflow uses the Geode version declared in `mod.json`.
- Confirmed the project metadata targets Geode `6.1.0` and Android Geometry Dash `2.2091`.

## Files included in this patch

- `.github/workflows/build.yml`
- `PATCH_NOTES.md`
- `src/Menu.cpp`

The uploaded source archive already contains the path-type conversions that correspond to the earlier `pathToString`, `extractZip`, and `getConfigDir()` errors in the supplied build logs. Those files are therefore not duplicated in this patch.

This patch has not been compiled against the Geode 6.1.0 Android32/Android64 SDK in this environment. Run the workflow to verify the actual build.
