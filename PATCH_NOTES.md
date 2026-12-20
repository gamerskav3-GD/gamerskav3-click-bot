# GCB Mobile Patch Notes

## Geode 6.1.0 / Geometry Dash 2.2091 compatibility and safety fixes

### Files changed

- `src/Menu.cpp`
  - Replaced `std::filesystem::path::string()` conversions with Geode's `utils::string::pathToString` helper for the logo path, clickpack folder names, and folder-opening path.
- `src/Db.cpp`
  - Extracts downloaded clickpacks into a staging directory instead of deleting the currently installed pack first.
  - Keeps the existing pack if extraction or validation fails, and restores it if the final directory swap fails.
  - Rejects empty archives, limits the extracted payload to 256 MiB, and rejects special filesystem objects.
  - Retains ZIP path traversal checks and the 128 MiB compressed archive limit.

## Verification notes

- ZIP integrity and patch contents are checked when the archive is packaged.
- This environment has not compiled the project against the Geode 6.1.0 Android32/Android64 SDK. GitHub Actions must still confirm the actual build.
