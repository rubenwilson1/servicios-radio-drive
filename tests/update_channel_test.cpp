// Copyright (c) 2026 Servicios de Radio. Todos los derechos reservados.
#include <iostream>
#include "core/update_channel.h"

using J=nlohmann::json;
J release(const std::string& tag,const std::string& name,bool draft=false,bool pre=true) {
    return {{"tag_name",tag},{"draft",draft},{"prerelease",pre},{"assets",J::array({{{"name",name},{"browser_download_url","https://github.com/rubenwilson1/servicios-radio-drive/releases/download/"+tag+"/"+name},{"size",1234},{"digest","sha256:"+std::string(64,'a')}}})}};
}
int main() {
    const std::string normal="ServiciosRadioDrive-Setup.exe";
    const std::string beta="ServiciosRadioDrive-WinFsp-Beta-Setup.exe";
    J rows=J::array({release("v0.1.21-dev",normal),release("v0.1.29-dev",normal),release("winfsp-beta-88",beta),release("winfsp-beta-99",normal),release("winfsp-beta-101",beta,true),release("winfsp-beta-102",beta,false,false),release("v0.1.999-dev-extra",normal),release("v0.1.2147483648-dev",normal)});
    J incorrect=release("winfsp-beta-103",beta);
    incorrect["assets"][0]["browser_download_url"]="https://example.invalid/beta.exe";
    rows.push_back(incorrect);
    incorrect=release("winfsp-beta-104",beta);
    incorrect["assets"][0].erase("digest");
    rows.push_back(incorrect);
    if(srd::selectRelease(rows,false).build!=29) return 1;
    if(srd::selectRelease(rows,true).build!=88) return 2;
    if(srd::selectRelease(rows,false).build!=29) return 3;
    if(srd::selectRelease(J::array({release("winfsp-beta-88",beta)}),false).build!=0) return 4;
    if(srd::selectRelease(J::array({release("v0.1.88-dev",normal)}),true).build!=0) return 5;
    std::cout << "5 update channel checks passed.\n";
}
