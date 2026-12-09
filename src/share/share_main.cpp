// Servicios Radio Drive - acciones del menú contextual: copiar enlace e invitar.
// Copyright (c) 2026 Servicios de Radio. Todos los derechos reservados.
#include <wx/wx.h>
#include <wx/clipbrd.h>
#include <wx/choicdlg.h>

#include <string>

#include "../core/ipc.h"

#define U8(x) wxString::FromUTF8(x)
using nlohmann::json;

static std::string S(const wxString& w) { return std::string(w.ToUTF8().data()); }

static bool call(const json& req, json& resp, wxString& error) {
    std::string err;
    wxBusyCursor busy;
    if (!srd::ipcCall(req, resp, err, 90000, srd::kSharePipeName)) {
        error = U8(err.c_str());
        if (err.find("Sin permiso") != std::string::npos) error = U8("Sin permiso para hablar con el servicio.");
        return false;
    }
    if (!resp.value("ok", false)) {
        error = U8(resp.value("error", std::string("Error desconocido.")).c_str());
        return false;
    }
    return true;
}

class App : public wxApp {
public:
    bool OnInit() override {
        wxString mode, path;
        if (argc >= 3) { mode = argv[1]; path = argv[2]; }
        if ((mode != "--link" && mode != "--invite") || path.empty()) {
            wxMessageBox(U8("Uso: ServiciosRadioDriveShare.exe --link|--invite \"ruta\""), "Servicios Radio Drive", wxOK | wxICON_ERROR);
            return false;
        }
        const wxString title = U8("Servicios Radio Drive");
        json resp;
        wxString err;
        if (mode == "--link") {
            if (!call({{"cmd", "sharelink"}, {"path", S(path)}}, resp, err)) {
                wxMessageBox(err, title, wxOK | wxICON_ERROR);
                return false;
            }
            wxString url = U8(resp.value("url", std::string()).c_str());
            if (wxTheClipboard->Open()) {
                wxTheClipboard->SetData(new wxTextDataObject(url));
                wxTheClipboard->Close();
            }
            wxMessageBox(U8("Enlace copiado al portapapeles. Cualquiera que tenga el enlace podrá verlo.\n\n") + url, title, wxOK | wxICON_INFORMATION);
            return false;
        }
        wxTextEntryDialog ed(nullptr, U8("Correo electrónico de la persona a la que quieres invitar:"), U8("Invitar a alguien"));
        if (ed.ShowModal() != wxID_OK) return false;
        wxString email = ed.GetValue().Trim().Trim(false);
        if (email.empty()) return false;
        wxArrayString opts;
        opts.Add(U8("Solo puede ver"));
        opts.Add(U8("Puede editar"));
        wxSingleChoiceDialog cd(nullptr, U8("Permiso que tendrá la persona:"), U8("Invitar a alguien"), opts);
        cd.SetSelection(0);
        if (cd.ShowModal() != wxID_OK) return false;
        bool edit = cd.GetSelection() == 1;
        if (!call({{"cmd", "invite"}, {"path", S(path)}, {"email", S(email)}, {"edit", edit}}, resp, err)) {
            wxMessageBox(err, title, wxOK | wxICON_ERROR);
            return false;
        }
        wxMessageBox(U8("Invitación enviada a ") + email + U8(". Recibirá un aviso por correo."), title, wxOK | wxICON_INFORMATION);
        return false;
    }
};

wxIMPLEMENT_APP(App);
