// Panel de administracion de Servicios Radio Drive (wxWidgets, controles nativos de Windows).
// Solo sirve para conectar, editar y eliminar unidades: las unidades las mantiene el servicio.
// Copyright (c) 2026 Servicios de Radio. Todos los derechos reservados.
#include <wx/wx.h>
#include <wx/filedlg.h>
#include <wx/listctrl.h>
#include <wx/spinctrl.h>
#include <wx/progdlg.h>

#include <curl/curl.h>
#include <thread>
#include <atomic>
#include <mutex>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>

#include "../core/cloud.h"
#include "../core/config.h"
#include "../core/ipc.h"

#ifndef SRD_BUILD
#define SRD_BUILD 0
#endif
#ifndef SRD_VERSION
#define SRD_VERSION "0.0.0"
#endif

using nlohmann::json;
using srd::DriveConfig;

static wxString U(const std::string& s) { return wxString::FromUTF8(s.c_str()); }
#define U8(x) wxString::FromUTF8(x)
static std::string S(const wxString& s) { return std::string(s.utf8_str()); }

static bool startService(wxString& err) {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) { err = "No se pudo abrir el administrador de servicios."; return false; }
    SC_HANDLE svc = OpenServiceW(scm, srd::kServiceName, SERVICE_START | SERVICE_QUERY_STATUS);
    if (!svc) { CloseServiceHandle(scm); err = "El servicio no esta instalado."; return false; }
    bool ok = StartServiceW(svc, 0, nullptr) || GetLastError() == ERROR_SERVICE_ALREADY_RUNNING;
    if (!ok) err = U("No se pudo iniciar el servicio (error " + std::to_string(GetLastError()) + ").");
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    if (ok) Sleep(1500);
    return ok;
}

static bool call(const json& req, json& resp, wxWindow* parent, bool allowStart = true) {
    std::string err;
    if (srd::ipcCall(req, resp, err)) return true;
    if (allowStart && err.find("no está en marcha") != std::string::npos) {
        int a = wxMessageBox(U8("El servicio Servicios Radio Drive no está en marcha. ¿Quieres iniciarlo ahora?"), "Servicios Radio Drive", wxYES_NO | wxICON_QUESTION, parent);
        if (a == wxYES) {
            wxString serr;
            if (startService(serr)) {
                if (srd::ipcCall(req, resp, err)) return true;
            } else err = S(serr);
        }
    }
    wxMessageBox(U(err), "Servicios Radio Drive", wxOK | wxICON_ERROR, parent);
    return false;
}


// ---------------------------------------------------------------- Inicio de sesión OAuth
static std::string urlDec(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size()) { o.push_back((char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16)); i += 2; }
        else if (s[i] == '+') o.push_back(' ');
        else o.push_back(s[i]);
    }
    return o;
}

// Escucha en 127.0.0.1 un puerto libre para recibir la redirección de Google.
struct Loopback {
    SOCKET sock = INVALID_SOCKET;
    int port = 0;
    bool open() {
        WSADATA w;
        WSAStartup(MAKEWORD(2, 2), &w);
        sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (sock == INVALID_SOCKET) return false;
        sockaddr_in a = {};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = 0;
        if (bind(sock, (sockaddr*)&a, sizeof a) != 0 || listen(sock, 1) != 0) return false;
        int len = sizeof a;
        getsockname(sock, (sockaddr*)&a, &len);
        port = ntohs(a.sin_port);
        return true;
    }
    // Sirve en segundo plano hasta recibir el código (o hasta que se pida parar).
    void start() {
        th = std::thread([this] {
            for (int i = 0; i < 600 && !stop.load() && !done.load(); i++) {
                fd_set fds;
                FD_ZERO(&fds);
                FD_SET(sock, &fds);
                timeval tv = {0, 500000};
                if (select(0, &fds, nullptr, nullptr, &tv) <= 0) continue;
                SOCKET c = accept(sock, nullptr, nullptr);
                if (c == INVALID_SOCKET) continue;
                DWORD to = 3000;
                setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, (const char*)&to, sizeof to);
                char buf[8192];
                int n = recv(c, buf, sizeof buf - 1, 0);
                std::string req = n > 0 ? std::string(buf, n) : std::string();
                std::string cd;
                bool den = false;
                size_t p = req.find("code=");
                if (p != std::string::npos) {
                    size_t e = req.find_first_of("& \r\n", p);
                    cd = urlDec(req.substr(p + 5, e == std::string::npos ? std::string::npos : e - p - 5));
                } else if (req.find("error=") != std::string::npos) den = true;
                bool real = !cd.empty() || den;
                std::string html = "<html><head><meta charset=\"utf-8\"><title>Servicios Radio Drive</title></head><body><h1>";
                html += !cd.empty() ? "Cuenta conectada" : (den ? "No se pudo conectar" : "Servicios Radio Drive");
                html += "</h1><p>Ya puedes cerrar esta pestaña y volver a Servicios Radio Drive.</p></body></html>";
                std::string resp = std::string(real ? "HTTP/1.1 200 OK" : "HTTP/1.1 404 Not Found") + "\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: " + std::to_string(html.size()) + "\r\nConnection: close\r\n\r\n" + html;
                send(c, resp.data(), (int)resp.size(), 0);
                shutdown(c, SD_SEND);
                closesocket(c);
                if (real) {
                    { std::lock_guard<std::mutex> g(mu); code = cd; denied = den; }
                    done = true;
                }
            }
        });
    }
    bool finished() { return done.load(); }
    std::string getCode(bool& den) { std::lock_guard<std::mutex> g(mu); den = denied; return code; }
    std::thread th;
    std::atomic<bool> stop{false}, done{false};
    std::mutex mu;
    std::string code;
    bool denied = false;
    ~Loopback() { stop = true; if (th.joinable()) th.join(); if (sock != INVALID_SOCKET) closesocket(sock); }
};

// ---------------------------------------------------------------- Dialogo de unidad
class DriveDialog : public wxDialog {
public:
    DriveDialog(wxWindow* parent, const json& types, const wxString& freeLetters, const DriveConfig* d)
        : wxDialog(parent, wxID_ANY, d ? U8("Editar unidad") : U8("Añadir unidad"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER) {
        edit_ = d != nullptr;
        if (d) cfg_ = *d;
        auto* top = new wxBoxSizer(wxVERTICAL);
        auto* grid = new wxFlexGridSizer(2, 6, 8);
        grid->AddGrowableCol(1, 1);

        auto addRow = [&](const wxString& label, wxWindow* ctl) {
            grid->Add(new wxStaticText(this, wxID_ANY, label), 0, wxALIGN_CENTER_VERTICAL);
            grid->Add(ctl, 1, wxEXPAND);
        };
        // La etiqueta se crea justo antes de cada control para que los lectores de pantalla la lean.
        auto mk = [&](const wxString& label, auto make) {
            auto* st = new wxStaticText(this, wxID_ANY, label);
            auto* c = make();
            grid->Add(st, 0, wxALIGN_CENTER_VERTICAL);
            grid->Add(c, 1, wxEXPAND);
            rows_.push_back({st, c});
            return c;
        };
        (void)addRow;

        type_ = mk("&Tipo de unidad:", [&] { return new wxChoice(this, wxID_ANY); });
        name_ = mk("&Nombre de la unidad:", [&] { return new wxTextCtrl(this, wxID_ANY, d ? U(d->name) : wxString("Radio Drive Beta")); });
        for (auto& t : types) type_->Append(U(t["name"].get<std::string>()), new wxStringClientData(U(t["id"].get<std::string>())));
        host_ = mk(U8("&Servidor o dirección (en WebDAV, la URL completa):"), [&] { return new wxTextCtrl(this, wxID_ANY, d ? U(d->host) : wxString("http://127.0.0.1:39167/")); });
        port_ = mk("&Puerto (0 = el habitual):", [&] { return new wxSpinCtrl(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxSP_ARROW_KEYS, 0, 65535, d ? d->port : 0); });
        user_ = mk("&Usuario:", [&] { return new wxTextCtrl(this, wxID_ANY, d ? U(d->user) : wxString()); });
        pass_ = mk(edit_ ? U8("&Contraseña (vacia = no cambiarla):") : U8("&Contraseña:"), [&] { return new wxTextCtrl(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_PASSWORD); });
        path_ = mk("Carpeta &remota inicial:", [&] { return new wxTextCtrl(this, wxID_ANY, d ? U(d->remotePath) : wxString("/")); });
        letter_ = mk("&Letra de unidad:", [&] { return new wxChoice(this, wxID_ANY); });
        for (wxUniChar c : freeLetters) letter_->Append(wxString(c));
        tls_ = mk("Usar FTP &seguro (FTPS):", [&] { auto* c = new wxCheckBox(this, wxID_ANY, "Activado"); c->SetValue(d ? d->tls : false); return c; });
        verify_ = mk("&Validar el certificado del servidor:", [&] { auto* c = new wxCheckBox(this, wxID_ANY, "Activado"); c->SetValue(d ? d->verifyCert : true); return c; });
        connect_ = mk("&Conexión de la cuenta:", [&] { return new wxButton(this, wxID_ANY, "Conectar"); });
        key_ = mk("Archivo de clave &privada SSH (opcional, solo SFTP):", [&] { return new wxTextCtrl(this, wxID_ANY, d ? U(d->sshKeyFile) : wxString()); });
        fp_ = mk("&Huella SHA256 del servidor SSH (opcional, solo SFTP):", [&] { return new wxTextCtrl(this, wxID_ANY, d ? U(d->sshFingerprint) : wxString()); });
        rc_ = mk("Memoria por archivo de &lectura, en MB (0 = ninguna):", [&] { return new wxSpinCtrl(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxSP_ARROW_KEYS, 0, 1024, d ? d->readCacheMB : 32); });

        top->Add(grid, 1, wxEXPAND | wxALL, 10);

        auto* btns = new wxBoxSizer(wxHORIZONTAL);
        auto* test = new wxButton(this, wxID_ANY, U8("&Probar conexión"));
        btns->Add(test, 0, wxRIGHT, 10);
        btns->AddStretchSpacer();
        auto* ok = new wxButton(this, wxID_OK, "&Aceptar");
        auto* cancel = new wxButton(this, wxID_CANCEL, "Cancelar");
        btns->Add(ok, 0, wxRIGHT, 6);
        btns->Add(cancel);
        top->Add(btns, 0, wxEXPAND | wxALL, 10);
        SetSizerAndFit(top);
        SetMinSize(wxSize(560, -1));
        Centre();
        ok->SetDefault();

        // valores iniciales
        int ti = 0;
        for (unsigned i = 0; i < type_->GetCount(); i++)
            if (d && ((wxStringClientData*)type_->GetClientObject(i))->GetData() == U(d->type)) ti = (int)i;
        type_->SetSelection(ti);
        if (d && !d->letter.empty()) {
            int li = letter_->FindString(U(d->letter));
            letter_->SetSelection(li != wxNOT_FOUND ? li : 0);
        } else if (letter_->GetCount()) letter_->SetSelection(0);

        type_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) { UpdateFields(); });
        UpdateFields();
        SetMinSize(wxSize(560, -1));
        connect_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { OnConnect(); });
        test->Bind(wxEVT_BUTTON, &DriveDialog::OnTest, this);
        ok->Bind(wxEVT_BUTTON, &DriveDialog::OnOk, this);
        type_->SetFocus();
    }

    json toJsonReq() const {
        json j = srd::toJson(read(), true);
        std::string t = curType();
        bool cloud = t == "dropbox" || t == "gdrive";
        bool keep = edit_ && (cloud ? token_.empty() : pass_->GetValue().empty());
        j["keepPassword"] = keep;
        if (keep) j.erase("password");
        return j;
    }
    bool isEdit() const { return edit_; }

private:
    DriveConfig read() const {
        DriveConfig d = cfg_;
        d.name = S(name_->GetValue().Trim().Trim(false));
        int ts = type_->GetSelection();
        d.type = ts >= 0 ? S(((wxStringClientData*)type_->GetClientObject(ts))->GetData()) : "ftp";
        d.host = S(host_->GetValue().Trim().Trim(false));
        d.port = port_->GetValue();
        d.user = S(user_->GetValue());
        { std::string t = curType(); d.password = (t == "dropbox" || t == "gdrive") ? token_ : S(pass_->GetValue()); }
        d.remotePath = S(path_->GetValue().Trim().Trim(false));
        if (d.remotePath.empty()) d.remotePath = "/";
        int ls = letter_->GetSelection();
        d.letter = ls >= 0 ? S(letter_->GetString(ls)) : "";
        d.tls = tls_->GetValue();
        d.verifyCert = verify_->GetValue();
        d.sshKeyFile = S(key_->GetValue().Trim().Trim(false));
        d.sshFingerprint = S(fp_->GetValue().Trim().Trim(false));
        d.readCacheMB = rc_->GetValue();
        return d;
    }

    void OnTest(wxCommandEvent&) {
        wxBusyCursor busy;
        json req = {{"cmd", "test"}, {"drive", toJsonReq()}};
        json resp;
        if (!call(req, resp, this)) return;
        if (!resp.value("ok", false)) { wxMessageBox(U(resp.value("error", "Error")), U8("Probar conexión"), wxOK | wxICON_ERROR, this); return; }
        wxMessageBox(U(resp.value("message", "")), U8("Probar conexión"), wxOK | (resp.value("success", false) ? wxICON_INFORMATION : wxICON_WARNING), this);
    }

    void OnOk(wxCommandEvent& e) {
        if (name_->GetValue().Trim().empty()) { wxMessageBox("Escribe un nombre para la unidad.", "Falta un dato", wxOK | wxICON_WARNING, this); name_->SetFocus(); return; }
        bool cloudT = curType() == "dropbox" || curType() == "gdrive";
        if (cloudT && !edit_ && token_.empty()) { wxMessageBox(U8("Conecta la cuenta antes de aceptar."), U8("Falta un dato"), wxOK | wxICON_WARNING, this); connect_->SetFocus(); return; }
        if (!cloudT && host_->GetValue().Trim().empty()) { wxMessageBox(U8("Escribe el servidor o la dirección."), "Falta un dato", wxOK | wxICON_WARNING, this); host_->SetFocus(); return; }
        if (letter_->GetSelection() < 0) { wxMessageBox("Elige una letra de unidad.", "Falta un dato", wxOK | wxICON_WARNING, this); letter_->SetFocus(); return; }
        e.Skip();
    }

    struct Row { wxStaticText* label; wxWindow* ctl; };
    std::vector<Row> rows_;
    void showRow(wxWindow* ctl, bool show) {
        for (auto& r : rows_) if (r.ctl == ctl) { r.label->Show(show); r.ctl->Show(show); }
    }
    wxStaticText* labelOf(wxWindow* ctl) {
        for (auto& r : rows_) if (r.ctl == ctl) return r.label;
        return nullptr;
    }
    std::string curType() const {
        int ts = type_->GetSelection();
        return ts >= 0 ? S(((wxStringClientData*)type_->GetClientObject(ts))->GetData()) : "ftp";
    }
    void UpdateFields() {
        std::string t = curType();
        bool ftp = t == "ftp", sftp = t == "sftp", dav = t == "webdav";
        bool db = t == "dropbox", gd = t == "gdrive", cloud = db || gd;
        showRow(host_, !cloud || (db ? !srd::dropboxBuiltIn() : !srd::googleBuiltIn()));
        labelOf(host_)->SetLabel(cloud ? U8("&Clave de aplicación (solo si la aplicación no la trae integrada):") : U8("&Servidor o dirección (en WebDAV, la URL completa):"));
        showRow(port_, !cloud && !dav);
        showRow(pass_, !cloud && !dav);
        showRow(tls_, ftp);
        showRow(verify_, ftp);
        showRow(key_, sftp);
        showRow(fp_, sftp);
        showRow(user_, !dav);
        labelOf(user_)->SetLabel(cloud ? U8("Cuenta conectada (solo lectura):") : U8("&Usuario:"));
        user_->SetEditable(!cloud);
        showRow(connect_, cloud);
        connect_->SetLabel(db ? U8("&Conectar con Dropbox...") : U8("&Conectar con Google Drive..."));
        Layout();
        Fit();
    }

    void OnConnect() {
        std::string t = curType();
        std::string clientId = S(host_->GetValue().Trim().Trim(false));
        std::string refresh, account, err;
        if (t == "dropbox") {
            if (clientId.empty() && !srd::dropboxBuiltIn()) { wxMessageBox(U8("Falta la clave de aplicación de Dropbox. Escríbela en su campo."), "Dropbox", wxOK | wxICON_WARNING, this); return; }
            srd::OAuthStart st = srd::dropboxAuthStart(clientId);
            wxLaunchDefaultBrowser(U(st.url));
            wxTextEntryDialog td(this, U8("Se ha abierto el navegador. Autoriza el acceso en Dropbox, copia el código que te muestra y pégalo aquí."), U8("Código de Dropbox"));
            if (td.ShowModal() != wxID_OK) return;
            std::string code = S(td.GetValue().Trim().Trim(false));
            if (code.empty()) return;
            wxBusyCursor busy;
            if (!srd::dropboxExchange(clientId, code, st.verifier, refresh, account, err)) { wxMessageBox(U(err), "Dropbox", wxOK | wxICON_ERROR, this); return; }
        } else {
            if (clientId.empty() && !srd::googleBuiltIn()) { wxMessageBox(U8("Falta el identificador de cliente de Google. Escríbelo en su campo."), "Google Drive", wxOK | wxICON_WARNING, this); return; }
            Loopback lb;
            if (!lb.open()) { wxMessageBox(U8("No se pudo preparar la conexión local."), "Google Drive", wxOK | wxICON_ERROR, this); return; }
            srd::OAuthStart st = srd::googleAuthStart(clientId, lb.port);
            lb.start();
            wxLaunchDefaultBrowser(U(st.url));
            wxTextEntryDialog td(this, U8("Se ha abierto el navegador. Inicia sesión en Google y autoriza el acceso. Esta ventana se cierra sola al terminar. Si el navegador no vuelve a la aplicación, copia aquí la dirección de esa página (o el código) y pulsa Aceptar."), U8("Conectar con Google Drive"));
            wxTimer tmr(&td);
            td.Bind(wxEVT_TIMER, [&](wxTimerEvent&) { if (lb.finished()) td.EndModal(wxID_OK); });
            tmr.Start(400);
            if (td.ShowModal() != wxID_OK) return;
            tmr.Stop();
            wxBusyCursor busy;
            bool denied = false;
            std::string code = lb.getCode(denied);
            if (code.empty() && !denied) {
                std::string typed = S(td.GetValue().Trim().Trim(false));
                size_t cp = typed.find("code=");
                if (cp != std::string::npos) {
                    size_t ce = typed.find_first_of("& \r\n", cp);
                    code = urlDec(typed.substr(cp + 5, ce == std::string::npos ? std::string::npos : ce - cp - 5));
                } else if (!typed.empty() && typed.find("://") == std::string::npos) code = typed;
            }
            if (code.empty()) { wxMessageBox(denied ? U8("Has cancelado la autorización en Google.") : U8("No se recibió la autorización. Vuelve a intentarlo."), "Google Drive", wxOK | wxICON_WARNING, this); return; }
            if (!srd::googleExchange(clientId, code, st.verifier, st.redirect, refresh, account, err)) { wxMessageBox(U(err), "Google Drive", wxOK | wxICON_ERROR, this); return; }
        }
        token_ = refresh;
        user_->SetValue(U(account));
        wxMessageBox(U8("Cuenta conectada.") + (account.empty() ? wxString() : U8(" Cuenta: ") + U(account)), "Servicios Radio Drive", wxOK | wxICON_INFORMATION, this);
    }

    bool edit_ = false;
    std::string token_;
    wxButton* connect_ = nullptr;
    DriveConfig cfg_;
    wxTextCtrl *name_, *host_, *user_, *pass_, *path_, *key_, *fp_;
    wxChoice *type_, *letter_;
    wxSpinCtrl *port_, *rc_;
    wxCheckBox *tls_, *verify_;
};

// ---------------------------------------------------------------- Ventana principal
class MainFrame : public wxFrame {
public:
    MainFrame() : wxFrame(nullptr, wxID_ANY, U8("Servicios Radio Drive - Prueba aislada de rclone"), wxDefaultPosition, wxSize(760, 460)) {
        auto* panel = new wxPanel(this);
        auto* top = new wxBoxSizer(wxVERTICAL);
        auto* label = new wxStaticText(panel, wxID_ANY, "&Unidades:");
        top->Add(label, 0, wxLEFT | wxTOP, 10);
        list_ = new wxListCtrl(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxLC_REPORT | wxLC_SINGLE_SEL);
        list_->AppendColumn("Nombre", wxLIST_FORMAT_LEFT, 220);
        list_->AppendColumn("Letra", wxLIST_FORMAT_LEFT, 60);
        list_->AppendColumn("Tipo", wxLIST_FORMAT_LEFT, 100);
        list_->AppendColumn("Estado", wxLIST_FORMAT_LEFT, 300);
        top->Add(list_, 1, wxEXPAND | wxALL, 10);
        auto* row = new wxBoxSizer(wxHORIZONTAL);
        auto add = [&](const wxString& t, void (MainFrame::*fn)(wxCommandEvent&)) {
            auto* b = new wxButton(panel, wxID_ANY, t);
            row->Add(b, 0, wxRIGHT, 8);
            b->Bind(wxEVT_BUTTON, fn, this);
            return b;
        };
        add(U8("&Añadir"), &MainFrame::OnAdd);
        btnEdit_ = add("&Editar", &MainFrame::OnEdit);
        btnDel_ = add("E&liminar", &MainFrame::OnDelete);
        btnRemount_ = add("&Reconectar", &MainFrame::OnRemount);
        add("Actuali&zar lista", &MainFrame::OnRefresh);
        row->AddStretchSpacer();
        auto* close = new wxButton(panel, wxID_CLOSE, "&Cerrar");
        row->Add(close);
        close->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { Close(); });
        top->Add(row, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 10);
        panel->SetSizer(top);

        list_->Bind(wxEVT_LIST_ITEM_ACTIVATED, [this](wxListEvent&) { DoEdit(); });
        list_->Bind(wxEVT_KEY_DOWN, [this](wxKeyEvent& e) {
            if (e.GetKeyCode() == WXK_DELETE) DoDelete();
            else if (e.GetKeyCode() == WXK_F5) Reload();
            else e.Skip();
        });
        Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent&) { Destroy(); });  // cerrar el panel no toca las unidades
        Centre();
        CallAfter([this] { Reload(); list_->SetFocus(); });
    }

private:
    void Reload(const std::string& selectId = std::string()) {
        json resp;
        if (!call({{"cmd", "list"}}, resp, this)) return;
        if (!resp.value("ok", false)) { wxMessageBox(U(resp.value("error", "Error")), "Servicios Radio Drive", wxOK | wxICON_ERROR, this); return; }
        types_ = resp["types"];
        used_ = U(resp.value("usedLetters", ""));
        drives_.clear();
        list_->DeleteAllItems();
        long sel = -1;
        for (auto& d : resp["drives"]) {
            DriveConfig c = srd::fromJson(d);
            drives_.push_back(c);
            long i = list_->InsertItem(list_->GetItemCount(), U(c.name));
            list_->SetItem(i, 1, U(c.letter) + ":");
            std::string tn = c.type;
            for (auto& t : types_) if (t["id"] == c.type) tn = t["name"].get<std::string>();
            list_->SetItem(i, 2, U(tn));
            list_->SetItem(i, 3, U(d.value("status", "")));
            if (c.id == selectId) sel = i;
        }
        if (list_->GetItemCount() > 0) {
            if (sel < 0) sel = 0;
            list_->SetItemState(sel, wxLIST_STATE_SELECTED | wxLIST_STATE_FOCUSED, wxLIST_STATE_SELECTED | wxLIST_STATE_FOCUSED);
        }
        if (!resp.value("mountDependencies", true)) {
            wxMessageBox(U8("Para montar una unidad, instala WinFsp y coloca rclone en Program Files\\rclone."), "Servicios Radio Drive", wxOK | wxICON_WARNING, this);
        }
        SetStatusText(U(std::to_string(drives_.size()) + " unidades"));
    }

    int selected() const {
        long i = list_->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED);
        return (int)i;
    }

    wxString freeLetters(const std::string& own) const {
        wxString out;
        for (wxUniChar c = 'D'; c <= 'Z'; c = wxUniChar(c.GetValue() + 1)) {
            if (used_.Find(c) != wxNOT_FOUND && U(own) != wxString(c)) continue;
            out += c;
        }
        return out;
    }

    void OnAdd(wxCommandEvent&) {
        wxString free = freeLetters("");
        if (free.empty()) { wxMessageBox("No quedan letras de unidad libres.", "Servicios Radio Drive", wxOK | wxICON_WARNING, this); return; }
        DriveDialog dlg(this, types_, free, nullptr);
        if (dlg.ShowModal() != wxID_OK) return;
        wxBusyCursor busy;
        json resp;
        if (!call({{"cmd", "add"}, {"drive", dlg.toJsonReq()}}, resp, this)) return;
        if (!resp.value("ok", false)) { wxMessageBox(U(resp.value("error", "Error")), U8("No se pudo añadir"), wxOK | wxICON_ERROR, this); return; }
        std::string id = resp["drive"].value("id", "");
        Reload(id);
        if (resp.contains("warning")) wxMessageBox(U(resp["warning"].get<std::string>()), U8("Unidad añadida con un aviso"), wxOK | wxICON_WARNING, this);
        else wxMessageBox(U8("Unidad añadida y conectada."), "Servicios Radio Drive", wxOK | wxICON_INFORMATION, this);
    }

    void DoEdit() {
        int i = selected();
        if (i < 0 || i >= (int)drives_.size()) return;
        DriveConfig c = drives_[i];
        DriveDialog dlg(this, types_, freeLetters(c.letter), &c);
        if (dlg.ShowModal() != wxID_OK) return;
        wxBusyCursor busy;
        json d = dlg.toJsonReq();
        d["id"] = c.id;
        json resp;
        if (!call({{"cmd", "update"}, {"drive", d}}, resp, this)) return;
        if (!resp.value("ok", false)) { wxMessageBox(U(resp.value("error", "Error")), "No se pudo guardar", wxOK | wxICON_ERROR, this); return; }
        Reload(c.id);
        if (resp.contains("warning")) wxMessageBox(U(resp["warning"].get<std::string>()), "Guardado con un aviso", wxOK | wxICON_WARNING, this);
        else wxMessageBox("Cambios guardados.", "Servicios Radio Drive", wxOK | wxICON_INFORMATION, this);
    }
    void OnEdit(wxCommandEvent&) { DoEdit(); }

    void DoDelete() {
        int i = selected();
        if (i < 0 || i >= (int)drives_.size()) return;
        DriveConfig c = drives_[i];
        int a = wxMessageBox(U8("¿Eliminar la unidad \"") + U(c.name) + "\" (" + U(c.letter) + ":)? Se desconectara. Los archivos del servidor no se tocan.", "Eliminar unidad", wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION, this);
        if (a != wxYES) return;
        wxBusyCursor busy;
        json resp;
        if (!call({{"cmd", "delete"}, {"id", c.id}}, resp, this)) return;
        if (!resp.value("ok", false)) { wxMessageBox(U(resp.value("error", "Error")), "No se pudo eliminar", wxOK | wxICON_ERROR, this); return; }
        Reload();
        wxMessageBox("Unidad eliminada.", "Servicios Radio Drive", wxOK | wxICON_INFORMATION, this);
    }
    void OnDelete(wxCommandEvent&) { DoDelete(); }

    void OnRemount(wxCommandEvent&) {
        int i = selected();
        if (i < 0 || i >= (int)drives_.size()) return;
        wxBusyCursor busy;
        json resp;
        if (!call({{"cmd", "remount"}, {"id", drives_[i].id}}, resp, this)) return;
        Reload(drives_[i].id);
        if (resp.value("ok", false)) {
            std::string st = resp["drive"].value("status", "");
            wxMessageBox(U(st), "Reconectar", wxOK | (resp["drive"].value("mounted", false) ? wxICON_INFORMATION : wxICON_WARNING), this);
        }
    }
    void OnRefresh(wxCommandEvent&) { Reload(); }
    wxListCtrl* list_;
    wxButton *btnEdit_, *btnDel_, *btnRemount_;
    json types_;
    wxString used_;
    std::vector<DriveConfig> drives_;
};

class App : public wxApp {
public:
    bool OnInit() override {
        auto* f = new MainFrame();
        f->CreateStatusBar();
        f->Show();
        return true;
    }
};

wxIMPLEMENT_APP(App);
