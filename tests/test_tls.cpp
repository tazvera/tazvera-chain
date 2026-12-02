// TLS 1.3 runtime tests. The PEM fixtures are test-only identities; production always loads operator files.
#include "taz/net.hpp"
#include "taz/tls.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

using namespace taz;
static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; ++failures; } } while (0)

static constexpr const char* cert_a = R"PEM(-----BEGIN CERTIFICATE-----
MIIBhjCCAS2gAwIBAgIUC8APuJu4cXrilMbeXj/uT0e4F2MwCgYIKoZIzj0EAwIw
GTEXMBUGA1UEAwwOdGF6dmVyYS10ZXN0LWEwHhcNMjYxMjAyMTkwMjExWhcNMzYx
MTMwMTkwMjExWjAZMRcwFQYDVQQDDA50YXp2ZXJhLXRlc3QtYTBZMBMGByqGSM49
AgEGCCqGSM49AwEHA0IABAC68Kw52DgvBlaYwJT6meCw8RNZ4VhHBkR6+iSb4NAE
99Fj6Us0kmtWovX5CqGnGIH032QIbPAkh6MOMzAeRrGjUzBRMB0GA1UdDgQWBBRP
VIjAxHoNGUa6z0wqoGB21/WAJDAfBgNVHSMEGDAWgBRPVIjAxHoNGUa6z0wqoGB2
1/WAJDAPBgNVHRMBAf8EBTADAQH/MAoGCCqGSM49BAMCA0cAMEQCICpNGrwQ+SoR
7XkcFBV084TB8sYc1gHMNErZTVdwGJdJAiBSqAM+Ap3lCTtaxvxvKyh5syC5634e
OaYEP418eamRiw==
-----END CERTIFICATE-----
)PEM";
static constexpr const char* key_a = R"PEM(-----BEGIN PRIVATE KEY-----
MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQg/cjwsbdCm6uTiRGQ
7sM5FbAVCCK8JFtcC+8+fSqdRtqhRANCAAQAuvCsOdg4LwZWmMCU+pngsPETWeFY
RwZEevokm+DQBPfRY+lLNJJrVqL1+QqhpxiB9N9kCGzwJIejDjMwHkax
-----END PRIVATE KEY-----
)PEM";
static constexpr const char* cert_b = R"PEM(-----BEGIN CERTIFICATE-----
MIIBhzCCAS2gAwIBAgIUEy0954LdiH0aREn7ES25HmHKRfswCgYIKoZIzj0EAwIw
GTEXMBUGA1UEAwwOdGF6dmVyYS10ZXN0LWIwHhcNMjYxMjAyMTkwMjExWhcNMzYx
MTMwMTkwMjExWjAZMRcwFQYDVQQDDA50YXp2ZXJhLXRlc3QtYjBZMBMGByqGSM49
AgEGCCqGSM49AwEHA0IABCUaCNfqVfc+hJrz11tAWm5C5WjVvz/yaeZwMiXfKVWD
ZUvydgxvk45oRDhPdh+sEdiTqhFPZAg9eVTMbONpWiSjUzBRMB0GA1UdDgQWBBRG
+CoAM5CklwX1fbJEAOjqdTt9bTAfBgNVHSMEGDAWgBRG+CoAM5CklwX1fbJEAOjq
dTt9bTAPBgNVHRMBAf8EBTADAQH/MAoGCCqGSM49BAMCA0gAMEUCIQDF2Tso3kxg
UDga0bMgMSk65cWh4WuzxpA6+Gl1VRfXmQIgZWHwRKnh6zOcyze6orXIwQ1tN8xr
SLIE0inoYskdgMA=
-----END CERTIFICATE-----
)PEM";
static constexpr const char* key_b = R"PEM(-----BEGIN PRIVATE KEY-----
MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQgAxftxIFBXLWsf1zh
lGZ+qtjKZigcBxl3sqQz5JhsvKyhRANCAAQlGgjX6lX3PoSa89dbQFpuQuVo1b8/
8mnmcDIl3ylVg2VL8nYMb5OOaEQ4T3YfrBHYk6oRT2QIPXlUzGzjaVok
-----END PRIVATE KEY-----
)PEM";

struct Fixture {
    std::filesystem::path dir = std::filesystem::temp_directory_path() / "tazvera_tls_runtime_test";
    std::string a_cert, a_key, b_cert, b_key;
    Fixture() {
        std::filesystem::create_directories(dir);
        a_cert=(dir/"a.crt").string(); a_key=(dir/"a.key").string();
        b_cert=(dir/"b.crt").string(); b_key=(dir/"b.key").string();
        std::ofstream(a_cert) << cert_a; std::ofstream(a_key) << key_a;
        std::ofstream(b_cert) << cert_b; std::ofstream(b_key) << key_b;
    }
};
static TlsConfig config(const std::string& cert, const std::string& key, const std::string& pin) {
    TlsConfig c; c.certificate_file=cert; c.private_key_file=key; c.peer_fingerprint=pin; return c;
}
static void valid_pair(Fixture& f) {
    std::string err; Listener listener;
    CHECK(listen_loopback(0, listener, &err));
    auto server_ctx=TlsContext::make_server(config(f.a_cert,f.a_key,"597dee9e0723481f1dcff1d69227f044ecde5957c7856bdea3b63983ddb98317"),&err);
    auto client_ctx=TlsContext::make_client(config(f.b_cert,f.b_key,"0f69a110805ee6334789d7f9065e7dcd9ac3aa6e350450a7e663439b511bbd31"),&err);
    CHECK(server_ctx!=nullptr); CHECK(client_ctx!=nullptr); if(!server_ctx||!client_ctx)return;
    bool server_ok=false; std::string server_err;
    const Deadline deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    std::thread server([&]{Socket s; if(!accept_one(listener.socket,s,&server_err,deadline))return;
        auto c=server_ctx->accept(s,&server_err,deadline); server_ok=(c!=nullptr);});
    Socket s; CHECK(connect_loopback(listener.port,s,&err));
    auto c=client_ctx->connect(s,&err,deadline); CHECK(c!=nullptr);
    server.join(); CHECK(server_ok);
}
static void wrong_fingerprint_rejected(Fixture& f) {
    std::string err; Listener listener; CHECK(listen_loopback(0,listener,&err));
    auto server_ctx=TlsContext::make_server(config(f.a_cert,f.a_key,"597dee9e0723481f1dcff1d69227f044ecde5957c7856bdea3b63983ddb98317"),&err);
    auto client_ctx=TlsContext::make_client(config(f.b_cert,f.b_key,std::string(64,'0')),&err);
    CHECK(server_ctx!=nullptr); CHECK(client_ctx!=nullptr); if(!server_ctx||!client_ctx)return;
    const Deadline d=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    std::thread server([&]{Socket s; if(accept_one(listener.socket,s,&err,d)) (void)server_ctx->accept(s,&err,d);});
    Socket s; CHECK(connect_loopback(listener.port,s,&err)); auto c=client_ctx->connect(s,&err,d);
    CHECK(c==nullptr); CHECK(err.find("fingerprint mismatch")!=std::string::npos); server.join();
}
static void wrong_peer_certificate_rejected(Fixture& f) {
    std::string err; Listener listener; CHECK(listen_loopback(0,listener,&err));
    auto server_ctx=TlsContext::make_server(config(f.a_cert,f.a_key,"0f69a110805ee6334789d7f9065e7dcd9ac3aa6e350450a7e663439b511bbd31"),&err);
    auto client_ctx=TlsContext::make_client(config(f.b_cert,f.b_key,"0f69a110805ee6334789d7f9065e7dcd9ac3aa6e350450a7e663439b511bbd31"),&err);
    CHECK(server_ctx!=nullptr); CHECK(client_ctx!=nullptr); if(!server_ctx||!client_ctx)return;
    bool server_rejected=false; const Deadline d=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    std::thread server([&]{Socket s; if(!accept_one(listener.socket,s,&err,d))return;
        auto c=server_ctx->accept(s,&err,d); server_rejected=(c==nullptr);});
    Socket s; CHECK(connect_loopback(listener.port,s,&err)); (void)client_ctx->connect(s,&err,d);
    server.join(); CHECK(server_rejected); CHECK(err.find("fingerprint mismatch")!=std::string::npos);
}
static void bad_key_and_incomplete_config_rejected(Fixture& f) {
    std::string err;
    auto mismatch=TlsContext::make_server(config(f.a_cert,f.b_key,"597dee9e0723481f1dcff1d69227f044ecde5957c7856bdea3b63983ddb98317"),&err);
    CHECK(mismatch==nullptr); CHECK(err.find("do not match")!=std::string::npos);
    TlsConfig missing; missing.certificate_file=f.a_cert; missing.private_key_file=f.a_key;
    auto no_trust=TlsContext::make_server(missing,&err);
    CHECK(no_trust==nullptr); CHECK(err.find("exactly one")!=std::string::npos);
}
int main() {
    std::string err; if(!net_startup(&err)){std::cerr<<"network startup failed: "<<err<<"\n";return 1;}
    Fixture f; valid_pair(f); wrong_fingerprint_rejected(f); wrong_peer_certificate_rejected(f); bad_key_and_incomplete_config_rejected(f);
    net_cleanup();
    if(failures==0){std::cout<<"tls tests: all passed\n";return 0;}
    std::cerr<<"tls tests: "<<failures<<" failure(s)\n";return 1;
}
