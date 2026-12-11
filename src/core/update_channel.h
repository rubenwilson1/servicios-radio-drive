// Copyright (c) 2026 Servicios de Radio. Todos los derechos reservados.
#pragma once
#include <nlohmann/json.hpp>
#include <string>
#include <limits>

namespace srd {
struct UpdateCandidate {
    int build = 0;
    std::string url, digest;
    long long size = 0;
};
inline int matchReleaseTag(const std::string& tag, bool beta) {
    const std::string prefix = beta ? "winfsp-beta-" : "v0.1.";
    const std::string suffix = beta ? "" : "-dev";
    if (tag.size() <= prefix.size()+suffix.size() || tag.compare(0,prefix.size(),prefix) || tag.compare(tag.size()-suffix.size(),suffix.size(),suffix)) return 0;
    int n=0;
    for (size_t i=prefix.size(); i<tag.size()-suffix.size(); ++i) {
        const int d=tag[i]-'0';
        if (d<0 || d>9 || n>(std::numeric_limits<int>::max()-d)/10) return 0;
        n=n*10+d;
    }
    return n;
}
inline UpdateCandidate selectRelease(const nlohmann::json& list, bool beta) {
    UpdateCandidate out;
    const std::string root="https://github.com/rubenwilson1/servicios-radio-drive/releases/download/";
    const std::string file=beta ? "ServiciosRadioDrive-WinFsp-Beta-Setup.exe" : "ServiciosRadioDrive-Setup.exe";
    if (!list.is_array()) return out;
    for (const auto& rel : list) {
        try {
            if (!rel.is_object() || rel.value("draft", false) || (beta && !rel.value("prerelease", false))) continue;
            const auto tag=rel.value("tag_name", std::string{});
            const int build=matchReleaseTag(tag,beta);
            if (build<=out.build || !rel.contains("assets") || !rel["assets"].is_array()) continue;
            for (const auto& asset : rel["assets"]) {
                if (!asset.is_object() || asset.value("name",std::string{})!=file) continue;
                const auto url=asset.value("browser_download_url",std::string{});
                const auto size=asset.value("size",0LL);
                const auto digest=asset.contains("digest") && asset["digest"].is_string() ? asset["digest"].get<std::string>() : std::string{};
                if (size<=0 || url!=root+tag+"/"+file) continue;
                if (digest.size()!=71 || digest.compare(0,7,"sha256:") || digest.find_first_not_of("0123456789abcdef",7)!=std::string::npos) continue;
                out={build,url,digest.substr(7),size};
                break;
            }
        } catch (const nlohmann::json::exception&) { continue; }
    }
    return out;
}
}
