#include <Geode/Geode.hpp>
#include <Geode/utils/web.hpp>
#include <Geode/utils/async.hpp>
#include <imgui-cocos.hpp>
#include <regex>
#include <algorithm>
#include <cctype>
#include <sstream>
#include "Config.hpp"

using namespace geode::prelude;

// ClickpackDB (zeozeozeo/clickpack-db): name -> zip url. big thanks to whoever collected all of these
static std::vector<std::pair<std::string, std::string>> s_entries;
static std::string s_status = "Not loaded";
static char s_filter[64] = "";
static async::TaskHolder<web::WebResponse> s_listDb, s_listZip;

static std::string clean(std::string name) {
    std::string out;
    out.reserve(std::min<size_t>(name.size(), 80));
    for (unsigned char c : name) {
        if (out.size() >= 80) break;
        if (std::isalnum(c) || c == '-' || c == '_') out += static_cast<char>(c);
        else if (c == ' ' || c == '.') out += '_';
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    if (out.empty() || out == "." || out == "..") return "clickpack";
    return out;
}

static bool isWithin(std::filesystem::path const& root, std::filesystem::path const& candidate) {
    auto r = root.begin();
    auto c = candidate.begin();
    for (; r != root.end(); ++r, ++c) {
        if (c == candidate.end() || *r != *c) return false;
    }
    return true;
}

static bool safeZipPath(std::string entry, std::filesystem::path& relative) {
    if (entry.empty()) return false;
    std::replace(entry.begin(), entry.end(), '\\', '/');
    if (entry.front() == '/' || entry.find(':') != std::string::npos) return false;
    // Check raw components before normalization so suspicious parent traversal is rejected,
    // even when a/../b would normalize back inside the root.
    std::stringstream parts(entry);
    std::string component;
    while (std::getline(parts, component, '/')) {
        if (component == "..") return false;
    }
    relative = std::filesystem::path(entry).lexically_normal();
    if (relative.empty() || relative.is_absolute() || relative.has_root_name()) return false;
    for (auto const& part : relative) {
        auto component = utils::string::pathToString(part);
        if (component.empty() || component == "." || component == "..") return false;
    }
    return true;
}

static void fetchList() {
    s_status = "Loading...";
    s_listDb.spawn(
        web::WebRequest().get("https://raw.githubusercontent.com/zeozeozeo/clickpack-db/main/db.json"),
        [](web::WebResponse res) {
            if (!res.ok()) { s_status = "Failed to load ClickpackDB"; return; }
            auto body = res.string().unwrapOr("");
            s_entries.clear();
            std::regex re(R"re("([^"]+)":\s*\{[^}]*?"url":\s*"([^"]+)")re");
            for (std::sregex_iterator it(body.begin(), body.end(), re), end; it != end; ++it) {
                auto name = (*it)[1].str();
                auto url = (*it)[2].str();
                if (url.rfind("https://", 0) == 0) s_entries.emplace_back(std::move(name), std::move(url));
            }
            s_status = fmt::format("{} clickpacks", s_entries.size());
        }
    );
}

static bool extractZip(std::filesystem::path const& zip, std::filesystem::path const& dir) {
    namespace fs = std::filesystem;
    std::error_code ec;
    auto archiveBytes = fs::file_size(zip, ec);
    if (ec || archiveBytes == 0 || archiveBytes > 128ull * 1024ull * 1024ull) return false;

    auto unzipResult = utils::file::Unzip::create(utils::string::pathToString(zip));
    if (unzipResult.isErr()) return false;
    auto& unzip = unzipResult.unwrap();

    // Extract into a staging directory. Never delete the currently installed pack
    // until every archive entry has passed validation and extraction has succeeded.
    auto staging = dir;
    staging += ".gcb-staging";
    auto backup = dir;
    backup += ".gcb-backup";

    // Recover an interrupted previous swap before cleaning stale temporary data.
    bool destinationExists = fs::exists(dir, ec);
    if (ec) return false;
    bool backupExists = fs::exists(backup, ec);
    if (ec) return false;
    if (!destinationExists && backupExists) {
        fs::rename(backup, dir, ec);
        if (ec) return false;
        backupExists = false;
    }
    fs::remove_all(staging, ec);
    if (ec) return false;
    if (backupExists) {
        fs::remove_all(backup, ec);
        if (ec) return false;
    }
    fs::create_directories(staging, ec);
    if (ec) return false;

    auto root = fs::weakly_canonical(staging, ec);
    if (ec) {
        fs::remove_all(staging, ec);
        return false;
    }
    auto fail = [&]() {
        std::error_code cleanupError;
        fs::remove_all(staging, cleanupError);
        return false;
    };

    auto entries = unzip.getEntries();
    if (entries.empty() || entries.size() > 10000) return fail();
    uintmax_t extractedBytes = 0;
    constexpr uintmax_t maxExtractedBytes = 256ull * 1024ull * 1024ull;
    for (auto const& entry : entries) {
        auto raw = utils::string::pathToString(entry);
        if (raw.empty() || raw.back() == '/' || raw.back() == '\\') continue;

        fs::path relative;
        if (!safeZipPath(raw, relative)) {
            log::warn("Rejected unsafe clickpack ZIP path: {}", raw);
            return fail();
        }

        auto target = (root / relative).lexically_normal();
        if (!isWithin(root, target)) {
            log::warn("Rejected clickpack ZIP path outside extraction root: {}", raw);
            return fail();
        }

        fs::create_directories(target.parent_path(), ec);
        if (ec) return fail();
        auto parent = fs::weakly_canonical(target.parent_path(), ec);
        if (ec || !isWithin(root, parent)) {
            log::warn("Rejected clickpack ZIP parent outside extraction root: {}", raw);
            return fail();
        }
        if (unzip.extractTo(raw, utils::string::pathToString(target)).isErr()) return fail();

        auto status = fs::symlink_status(target, ec);
        if (ec || fs::is_symlink(status)) {
            log::warn("Rejected symlink in clickpack ZIP: {}", raw);
            return fail();
        }
        if (fs::is_regular_file(status)) {
            auto size = fs::file_size(target, ec);
            if (ec || size > maxExtractedBytes - extractedBytes) return fail();
            extractedBytes += size;
        } else {
            // ZIP entries should be regular files here; reject special filesystem objects.
            return fail();
        }
    }

    // Swap the completed staging directory into place, restoring the old pack
    // if the final rename fails.
    bool hadOldPack = fs::exists(dir, ec) && !ec;
    if (ec) return fail();
    if (hadOldPack) {
        fs::rename(dir, backup, ec);
        if (ec) return fail();
    }
    fs::rename(staging, dir, ec);
    if (ec) {
        if (hadOldPack) {
            std::error_code restoreError;
            fs::rename(backup, dir, restoreError);
        }
        return fail();
    }
    if (hadOldPack) {
        std::error_code cleanupError;
        fs::remove_all(backup, cleanupError);
        if (cleanupError) log::warn("Could not remove old clickpack backup: {}", utils::string::pathToString(backup));
    }
    return true;
}

static void download(std::string name, std::string url) {
    name = clean(std::move(name));
    if (url.rfind("https://", 0) != 0) {
        showToast("Invalid clickpack URL", NotificationIcon::Error);
        return;
    }
    showToast("Downloading " + name + "...", NotificationIcon::Loading);
    s_listZip.spawn(web::WebRequest().get(url), [name](web::WebResponse res) {
        auto zip = Mod::get()->getSaveDir() / "download.zip";
        bool ok = res.ok() && res.into(utils::string::pathToString(zip)).isOk() && extractZip(zip, packRoot() / clean(name));
        std::error_code ec;
        std::filesystem::remove(zip, ec);
        if (!ok) {
            showToast("Download failed: " + name, NotificationIcon::Error);
            return;
        }
        selectPack(clean(name));
        showToast("Loaded " + name, NotificationIcon::Success);
    });
}

void drawClickpackDb() {
    if (!ImGui::CollapsingHeader("ClickpackDB")) return;
    if (ImGui::Button("Load list")) fetchList();
    ImGui::SameLine();
    ImGui::TextUnformatted(s_status.c_str());
    ImGui::InputText("Search", s_filter, sizeof(s_filter));

    // rebuild the filtered list only when the search or the list changes (drawing 1000+ names every frame was a bad idea)
    static std::vector<int> shown;
    static std::string lastFilter = "\x01";
    static size_t lastCount = 0;
    std::string filter = s_filter;
    for (auto& c : filter) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (filter != lastFilter || lastCount != s_entries.size()) {
        lastFilter = filter;
        lastCount = s_entries.size();
        shown.clear();
        for (size_t i = 0; i < s_entries.size(); i++) {
            std::string name = s_entries[i].first;
            for (auto& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (filter.empty() || name.find(filter) != std::string::npos) shown.push_back(static_cast<int>(i));
        }
    }

    ImGui::BeginChild("dblist", { 0, 300 * ImGui::GetIO().FontGlobalScale }, true);
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(shown.size()));
    while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; row++) {
            auto const& [name, url] = s_entries[shown[row]];
            ImGui::PushID(shown[row]);
            if (ImGui::Button("Get")) download(name, url);
            ImGui::PopID();
            ImGui::SameLine();
            ImGui::TextUnformatted(name.c_str());
        }
    }
    ImGui::EndChild();
}
