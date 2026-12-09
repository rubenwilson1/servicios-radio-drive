// Autopruebas de Servicios Radio Drive.
// Se ejecuta en el CI: sin argumentos corre las pruebas locales; con SRD_TEST_FTP
// o SRD_TEST_DAV (host:puerto, user, pass) prueba contra servidores reales.
// Copyright (c) 2026 Servicios de Radio. Todos los derechos reservados.
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../src/core/cloud.h"
#include "../src/core/config.h"
#include "../src/core/parse.h"
#include "../src/core/provider.h"
#ifdef SRD_NO_NET
#endif
#include "../src/core/vfs.h"

using namespace srd;

static int failures = 0;
static int checks = 0;
#define CHECK(cond)                                                       \
    do {                                                                  \
        checks++;                                                         \
        if (!(cond)) { failures++; printf("FALLO %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)

static void testPaths() {
    CHECK(normalizePath("") == "/");
    CHECK(normalizePath("//a//b/") == "/a/b");
    CHECK(normalizePath("/a/../b/./c") == "/b/c");
    CHECK(parentPath("/a/b") == "/a");
    CHECK(parentPath("/a") == "/");
    CHECK(baseName("/a/b") == "b");
    CHECK(baseName("/") == "");
    CHECK(joinPath("/", "x") == "/x");
    CHECK(joinPath("/a", "x y") == "/a/x y");
    CHECK(wideToUtf8(utf8ToWide("a\xC3\xB1o/é")) == "a\xC3\xB1o/\xC3\xA9");
}

static void testPkce() {
    CHECK(base64UrlEncode(sha256Raw("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk")) == "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM");
    std::string h = sha256Raw("abc");
    CHECK(h.size() == 32 && (unsigned char)h[0] == 0xba && (unsigned char)h[1] == 0x78 && (unsigned char)h[31] == 0xad);
    auto s = dropboxAuthStart("miclave");
    CHECK(s.url.find("client_id=miclave") != std::string::npos && s.url.find("code_challenge=") != std::string::npos && s.verifier.size() == 64);
    auto g = googleAuthStart("abc:def", 5000);
    CHECK(g.url.find("client_id=abc&") != std::string::npos && g.redirect == "http://127.0.0.1:5000");
}

static void testMlsd() {
    const char* t = "type=cdir;modify=20261201090000; .\r\n"
                    "type=pdir;modify=20261201090000; ..\r\n"
                    "type=dir;modify=20261201100000;sizd=0; carpeta con espacios\r\n"
                    "type=file;size=1234;modify=20261209101530; un archivo.txt\r\n"
                    "type=file;size=0;modify=20261201000000; vacio\r\n";
    auto items = parseMlsd(t);
    CHECK(items.size() == 3);
    CHECK(items[0].isDir && items[0].name == "carpeta con espacios");
    CHECK(!items[1].isDir && items[1].size == 1234 && items[1].name == "un archivo.txt");
    CHECK(items[1].mtime == parseMlsdTime("20261209101530"));
    CHECK(items[2].size == 0);
}

static void testLongList() {
    const char* t = "total 2\r\n"
                    "drwxr-xr-x  2 user group 0 Dec  1 10:00 dir1\r\n"
                    "-rw-r--r--  1 user group 999 Dec  9  2026 fichero largo.txt\r\n"
                    "lrwxrwxrwx  1 user group 5 Dec  1 00:00 link -> dest\r\n";
    auto items = parseLongList(t, 1765380000);  // ~10 dic 2026
    CHECK(items.size() == 3);
    CHECK(items[0].isDir && items[0].name == "dir1");
    CHECK(!items[1].isDir && items[1].size == 999 && items[1].name == "fichero largo.txt");
    CHECK(items[2].name == "link");
    const char* dos = "12-09-26  10:00AM       <DIR>          una carpeta\r\n"
                      "12-01-26  02:30PM             2048 un fichero.bin\r\n";
    auto d2 = parseLongList(dos, 1765380000);
    CHECK(d2.size() == 2);
    CHECK(d2[0].isDir && d2[0].name == "una carpeta");
    CHECK(d2[1].size == 2048 && !d2[1].isDir);
}

static void testPropfind() {
    const char* xml =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
        "<d:multistatus xmlns:d=\"DAV:\">"
        "<d:response><d:href>/remoto/</d:href><d:propstat><d:prop><d:resourcetype><d:collection/></d:resourcetype></d:prop>"
        "<d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response>"
        "<d:response><d:href>/remoto/carpeta/</d:href><d:propstat><d:prop><d:resourcetype><d:collection/></d:resourcetype>"
        "<d:getlastmodified>Tue, 09 Dec 2026 10:00:00 GMT</d:getlastmodified></d:prop>"
        "<d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response>"
        "<d:response><d:href>/remoto/archivo%20uno.txt</d:href><d:propstat><d:prop><d:resourcetype/>"
        "<d:getcontentlength>42</d:getcontentlength><d:getlastmodified>Tue, 09 Dec 2026 11:30:15 GMT</d:getlastmodified></d:prop>"
        "<d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response>"
        "</d:multistatus>";
    auto items = parsePropfind(xml);
    CHECK(items.size() == 3);
    CHECK(items[0].entry.isDir);
    CHECK(items[1].entry.isDir && items[1].entry.name == "carpeta");
    CHECK(items[2].entry.name == "archivo uno.txt");
    CHECK(items[2].entry.size == 42);
    CHECK(items[2].entry.mtime == parseHttpDate("Tue, 09 Dec 2026 11:30:15 GMT"));
}

static void testUrlAndDates() {
    CHECK(urlDecode("/a%20b/c%C3%B1") == "/a b/c\xC3\xB1");
    CHECK(urlEncodePath("/a b/ç#?") == "/a%20b/%C3%A7%23%3F");
    CHECK(parseIso8601("2026-12-09T10:00:00Z") > 0);
    CHECK(daysFromCivil(1970, 1, 1) == 0);
    CHECK(daysFromCivil(2000, 2, 29) == 11016);
}

static void testConfigRoundtrip() {
    std::vector<DriveConfig> v;
    DriveConfig d;
    d.id = "test1";
    d.name = "Mi nube";
    d.type = "ftp";
    d.host = "ftp.ejemplo.com";
    d.port = 2121;
    d.user = "ana";
    d.password = "secreto\xC3\xB1 123";
    d.remotePath = "/radio";
    d.letter = "z";
    d.tls = true;
    d.verifyCert = false;
    d.readCacheMB = 16;
    d.writeBufferMB = 64;
    v.push_back(d);
    std::string err;
    CHECK(saveConfig(v, err));
    std::vector<DriveConfig> out;
    CHECK(loadConfig(out, err));
    CHECK(out.size() == 1);
    if (out.empty()) { printf("%d comprobaciones, %d fallos\n", checks, failures + 1); exit(1); }
    DriveConfig& r = out[0];
    CHECK(r.name == d.name && r.host == d.host && r.port == 2121 && r.user == "ana");
    CHECK(r.password == d.password);  // clave cifrada en disco, legible en memoria
    CHECK(r.remotePath == "/radio" && r.letter == "Z" && r.tls && !r.verifyCert);
    CHECK(r.readCacheMB == 16 && r.writeBufferMB == 64);
    // el JSON en disco no debe contener la clave en claro
    {
        std::string path = configFile();
        FILE* f = fopen(path.c_str(), "rb");
        CHECK(f != nullptr);
        if (f) {
            fseek(f, 0, SEEK_END);
            long n = ftell(f);
            fseek(f, 0, SEEK_SET);
            std::string content(n, '\0');
            if (n > 0 && fread(&content[0], 1, (size_t)n, f) != (size_t)n) content.clear();
            fclose(f);
            CHECK(content.find("secreto") == std::string::npos);
        }
    }
    // sin clave, toJson no la incluye
    auto j = toJson(d, false);
    CHECK(!j.contains("password"));
}

// Prueba funcional contra un servidor real (solo si se piden con variables).
static void testProvider(const DriveConfig& d, const char* what) {
    printf("== prueba funcional: %s ==\n", what);
    std::string err;
    auto p = makeProvider(d, err);
    CHECK(p != nullptr);
    if (!p) return;
    std::string msg;
    CHECK(p->test(msg));
    printf("test: %s\n", msg.c_str());
    // borrado de restos de pruebas anteriores
    std::vector<FileEntry> root;
    if (p->list("/", root) == Err::Ok)
        for (auto& e : root) {
            if (e.name == "srd-test") p->removeDir("/srd-test");
            if (e.name == "srd-hola.txt") p->removeFile("/srd-hola.txt");
            if (e.name == "srd-hola2.txt") p->removeFile("/srd-hola2.txt");
        }
    CHECK(p->makeDir("/srd-test") == Err::Ok);
    std::string data = "0123456789 abcdefghij";
    CHECK(p->writeAll("/srd-test/hola.txt", data) == Err::Ok);
    std::vector<FileEntry> items;
    p->invalidate();
    CHECK(p->list("/srd-test", items) == Err::Ok);
    bool found = false;
    for (auto& e : items) found |= e.name == "hola.txt" && !e.isDir && e.size == data.size();
    CHECK(found);
    FileEntry fe;
    CHECK(p->stat("/srd-test/hola.txt", fe) == Err::Ok && !fe.isDir && fe.size == data.size());
    char buf[32];
    size_t got = 0;
    CHECK(p->read("/srd-test/hola.txt", 10, buf, 5, got) == Err::Ok && got == 5 && std::string(buf, 5) == " abcd");
    CHECK(p->rename("/srd-test/hola.txt", "/srd-test/hola2.txt") == Err::Ok);
    CHECK(p->stat("/srd-test/hola2.txt", fe) == Err::Ok);
    CHECK(p->removeFile("/srd-test/hola2.txt") == Err::Ok);
    CHECK(p->stat("/srd-test/hola2.txt", fe) == Err::NotFound);
    CHECK(p->removeDir("/srd-test") == Err::Ok);
}

int main(int argc, char** argv) {
    testPaths();
    testPkce();
    testMlsd();
    testLongList();
    testPropfind();
    testUrlAndDates();
    testConfigRoundtrip();
#ifndef SRD_NO_NET
    if (argc > 2 && std::strcmp(argv[1], "--server") == 0) {
        // --server <tipo> <host:puerto> <usuario> <clave>
        DriveConfig d;
        d.id = "selftest";
        d.name = "Prueba";
        d.type = argv[2];
        d.host = argv[3];
        if (argc > 4) d.user = argv[4];
        if (argc > 5) d.password = argv[5];
        d.verifyCert = false;
        d.remotePath = argc > 6 ? argv[6] : "/";
        testProvider(d, d.type.c_str());
    }
#endif
    printf("%d comprobaciones, %d fallos\n", checks, failures);
    return failures ? 1 : 0;
}
