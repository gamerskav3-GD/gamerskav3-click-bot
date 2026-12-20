# GCB Mobile Patch Notes

## Geode 6.1.0 / Geometry Dash 2.2091 build fixes

- Replaced unavailable `utils::string::pathToString` calls with explicit UTF-8 conversion for `std::filesystem::path` values.
- Kept `std::filesystem::path` consistent inside the clickpack loader, menu directory scan, and ZIP extraction code.
- Converted Geode `asp::fs::Path` values from `getConfigDir()` and `getSaveDir()` to `std::filesystem::path` at the boundary using the `asp::fs::Path::string()` API.
- Updated menu folder opening and directory labels to use explicit UTF-8 path conversion instead of `std::filesystem::path::string()`.

## Files included

- `src/Clickpack.cpp`
- `src/Main.cpp`
- `src/Menu.cpp`
- `src/Db.cpp`
- `PATCH_NOTES.md`
