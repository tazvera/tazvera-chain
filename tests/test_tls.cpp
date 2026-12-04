// TLS 1.3 runtime tests. The PEM fixtures are test-only identities; production always loads operator files.
#include "taz/net.hpp"
#include "taz/tls.hpp"
#include <openssl/evp.h>
#include <openssl/pem.h>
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
MIIBpjCCAUygAwIBAgICEAAwCgYIKoZIzj0EAwIwGTEXMBUGA1UEAwwOdGF6dmVy
YS10ZXN0LWEwHhcNMjYwMTAxMDAwMDAwWhcNMzYxMjMxMDAwMDAwWjAZMRcwFQYD
VQQDDA50YXp2ZXJhLXRlc3QtYTBZMBMGByqGSM49AgEGCCqGSM49AwEHA0IABFJY
9E6ZZABek5qGLWY9DzaFci0Twef89wkpZTMpsZTrPrZ6EP4mCOLLYzHIglzDuOf3
PctAKq0E78UcvXvHyNOjgYMwgYAwDwYDVR0TAQH/BAUwAwEB/zAOBgNVHQ8BAf8E
BAMCAYYwHwYDVR0RBBgwFocEfwAAAYIOdGF6dmVyYS10ZXN0LWEwHQYDVR0lBBYw
FAYIKwYBBQUHAwEGCCsGAQUFBwMCMB0GA1UdDgQWBBQ/JBLdjyzOhfcvpTQnAoNd
mR5erDAKBggqhkjOPQQDAgNIADBFAiEA1X5/3xp3MFsOY+TVguzF9RuxHDzFZ9kn
MTfyUYv69bACIBLZy1n1zvMSDRJ7f5VUJ+ZVioGGPpHub7GoIfBGGXmp
-----END CERTIFICATE-----
)PEM";
static constexpr const char* key_a = R"PEM(-----BEGIN PRIVATE KEY-----
MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQgi3RDz4GniLICpQFx
2YcpbiuHmr1XwZCHAoEC1EA6y4KhRANCAARSWPROmWQAXpOahi1mPQ82hXItE8Hn
/PcJKWUzKbGU6z62ehD+Jgjiy2MxyIJcw7jn9z3LQCqtBO/FHL17x8jT
-----END PRIVATE KEY-----
)PEM";
static constexpr const char* cert_b = R"PEM(-----BEGIN CERTIFICATE-----
MIIBhzCCAS2gAwIBAgIUaHtt8e5UfimqOHTZGrPWfbwVMGQwCgYIKoZIzj0EAwIw
GTEXMBUGA1UEAwwOdGF6dmVyYS10ZXN0LWIwHhcNMjYxMjAyMTkwMjIwWhcNMzYx
MTI5MTkwMjIwWjAZMRcwFQYDVQQDDA50YXp2ZXJhLXRlc3QtYjBZMBMGByqGSM49
AgEGCCqGSM49AwEHA0IABJkt/+lgptO9q6+TZvM5r+Tej9jmJsLCLyl1E7jykwlR
KMyEzNxjEYYJ+vcBI6HbbqWJn4JBFGNSVgYo4C1zAfKjUzBRMB0GA1UdDgQWBBQT
7+FyRiiF4pghI0DMmfoiZT0wcTAfBgNVHSMEGDAWgBQT7+FyRiiF4pghI0DMmfoi
ZT0wcTAPBgNVHRMBAf8EBTADAQH/MAoGCCqGSM49BAMCA0gAMEUCIQDgckQTjGy7
IeOIrsQzFMhRbTsdq8tOb6qmr4/FWzg6ZAIgIfsOPjA5sMH4zqpvEj4KDi+DmPXI
V3TKo17x384gK7w=
-----END CERTIFICATE-----
)PEM";
static constexpr const char* key_b = R"PEM(-----BEGIN PRIVATE KEY-----
MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQggfWSBnd5TWWkxyVz
lnfWZ0gaUotAfr95rZ8Zaf6OMj2hRANCAASZLf/pYKbTvauvk2bzOa/k3o/Y5ibC
wi8pdRO48pMJUSjMhMzcYxGGCfr3ASOh226liZ+CQRRjUlYGKOAtcwHy
-----END PRIVATE KEY-----
)PEM";

struct Fixture {
    std::filesystem::path dir = std::filesystem::temp_directory_path() / "tazvera_tls_runtime_test";
    std::string a_cert, a_key, b_cert, b_key, ca_bundle;
    Fixture() {
        std::filesystem::create_directories(dir);
        a_cert=(dir/"a.crt").string(); a_key=(dir/"a.key").string();
        b_cert=(dir/"b.crt").string(); b_key=(dir/"b.key").string(); ca_bundle=(dir/"ca-bundle.pem").string();
        std::ofstream(a_cert) << cert_a; std::ofstream(a_key) << key_a;
        std::ofstream(b_cert) << cert_b; std::ofstream(b_key) << key_b;
        std::ofstream(ca_bundle) << cert_a << cert_b;
    }
    ~Fixture() { std::error_code ignored; std::filesystem::remove_all(dir, ignored); }
};
static TlsConfig config(const std::string& cert, const std::string& key, const std::string& pin) {
    TlsConfig c; c.certificate_file=cert; c.private_key_file=key; c.peer_fingerprint=pin; return c;
}
static void valid_pair(Fixture& f) {
    std::string err, server_err, server_seen; Listener listener;
    CHECK(listen_loopback(0, listener, &err));
    auto server_ctx=TlsContext::make_server(config(f.a_cert,f.a_key,"597dee9e0723481f1dcff1d69227f044ecde5957c7856bdea3b63983ddb98317"),&err);
    auto client_ctx=TlsContext::make_client(config(f.b_cert,f.b_key,"6a198825bd82a8b431d94bc47a24a4fe64276411a52716690ff3c107d6b6bc26"),&err);
    CHECK(server_ctx!=nullptr); CHECK(client_ctx!=nullptr); if(!server_ctx||!client_ctx)return;
    bool server_ok=false; Hash32 server_saw_client{};
    const Deadline deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    std::thread server([&]{Socket peer; if(!accept_one(listener.socket,peer,&server_err,deadline))return;
        auto c=server_ctx->accept(peer,&server_err,deadline); if(!c)return;
        server_saw_client=c->peer_certificate_fingerprint();
        if(!c->recv_exact(5,server_seen,&server_err,deadline))return;
        server_ok=c->send_all("world",&server_err,deadline);});
    Socket peer; CHECK(connect_loopback(listener.port,peer,&err));
    auto c=client_ctx->connect(peer,&err,deadline); CHECK(c!=nullptr);
    if(c){CHECK(c->peer_certificate_fingerprint()==server_ctx->certificate_fingerprint());
        CHECK(c->send_all("hello",&err,deadline)); std::string reply;
        CHECK(c->recv_exact(5,reply,&err,deadline)); CHECK(reply=="world");}
    server.join(); CHECK(server_ok); CHECK(server_seen=="hello");
    CHECK(server_saw_client==client_ctx->certificate_fingerprint());
}
static void plaintext_client_is_refused(Fixture& f) {
    std::string err, server_err; Listener listener; CHECK(listen_loopback(0,listener,&err));
    auto server_ctx=TlsContext::make_server(config(f.a_cert,f.a_key,"597dee9e0723481f1dcff1d69227f044ecde5957c7856bdea3b63983ddb98317"),&err);
    CHECK(server_ctx!=nullptr); if(!server_ctx)return;
    bool refused=false; const Deadline d=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    std::thread server([&]{Socket peer; if(!accept_one(listener.socket,peer,&server_err,d))return;
        auto c=server_ctx->accept(peer,&server_err,d); refused=(c==nullptr);});
    Socket peer; if(connect_loopback(listener.port,peer,&err)){
        (void)send_all(peer,"GET / HTTP/1.0\\r\\n\\r\\n",&err); peer.close();
    }
    server.join(); CHECK(refused);
}
static void stalled_handshake_is_cut_off(Fixture& f) {
    std::string err, server_err; Listener listener; CHECK(listen_loopback(0,listener,&err));
    auto server_ctx=TlsContext::make_server(config(f.a_cert,f.a_key,"597dee9e0723481f1dcff1d69227f044ecde5957c7856bdea3b63983ddb98317"),&err);
    CHECK(server_ctx!=nullptr); if(!server_ctx)return;
    bool refused=false; long long elapsed=-1;
    std::thread server([&]{Socket peer; const Deadline a=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        if(!accept_one(listener.socket,peer,&server_err,a))return;
        const Deadline d=std::chrono::steady_clock::now()+std::chrono::seconds(1);
        const auto began=std::chrono::steady_clock::now(); auto c=server_ctx->accept(peer,&server_err,d);
        elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-began).count();
        refused=(c==nullptr);});
    Socket peer; if(connect_loopback(listener.port,peer,&err))std::this_thread::sleep_for(std::chrono::seconds(2));
    peer.close(); server.join(); CHECK(refused); CHECK(server_err.find("deadline")!=std::string::npos);
    CHECK(elapsed>=0 && elapsed<1800);
}
static void stalled_client_handshake_is_cut_off(Fixture& f) {
    std::string err, server_err; Listener listener; CHECK(listen_loopback(0,listener,&err));
    auto client_ctx=TlsContext::make_client(config(f.b_cert,f.b_key,"6a198825bd82a8b431d94bc47a24a4fe64276411a52716690ff3c107d6b6bc26"),&err);
    CHECK(client_ctx!=nullptr); if(!client_ctx)return;
    std::thread server([&]{Socket peer; const Deadline accept_deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        if(!accept_one(listener.socket,peer,&server_err,accept_deadline))return;
        std::this_thread::sleep_for(std::chrono::seconds(2));});
    Socket peer; CHECK(connect_loopback(listener.port,peer,&err));
    const Deadline deadline=std::chrono::steady_clock::now()+std::chrono::seconds(1);
    const auto began=std::chrono::steady_clock::now();
    auto connection=client_ctx->connect(peer,&err,deadline);
    const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-began).count();
    CHECK(connection==nullptr); CHECK(err.find("deadline")!=std::string::npos);
    CHECK(elapsed>=0 && elapsed<1800);
    peer.close(); server.join();
}
static void stalled_tls_read_is_cut_off(Fixture& f) {
    std::string err, server_err; Listener listener; CHECK(listen_loopback(0,listener,&err));
    auto server_ctx=TlsContext::make_server(config(f.a_cert,f.a_key,"597dee9e0723481f1dcff1d69227f044ecde5957c7856bdea3b63983ddb98317"),&err);
    auto client_ctx=TlsContext::make_client(config(f.b_cert,f.b_key,"6a198825bd82a8b431d94bc47a24a4fe64276411a52716690ff3c107d6b6bc26"),&err);
    CHECK(server_ctx!=nullptr); CHECK(client_ctx!=nullptr); if(!server_ctx||!client_ctx)return;
    const Deadline handshake_deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    std::thread server([&]{Socket peer; if(!accept_one(listener.socket,peer,&server_err,handshake_deadline))return;
        auto c=server_ctx->accept(peer,&server_err,handshake_deadline);
        if(c) std::this_thread::sleep_for(std::chrono::seconds(2));});
    Socket peer; CHECK(connect_loopback(listener.port,peer,&err));
    auto c=client_ctx->connect(peer,&err,handshake_deadline); CHECK(c!=nullptr);
    if(c) {
        std::string received;
        const Deadline read_deadline=std::chrono::steady_clock::now()+std::chrono::seconds(1);
        const auto began=std::chrono::steady_clock::now();
        CHECK(!c->recv_exact(1,received,&err,read_deadline));
        const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-began).count();
        CHECK(err.find("deadline")!=std::string::npos);
        CHECK(elapsed>=0 && elapsed<1800);
    }
    peer.close(); server.join();
}
static void stalled_tls_write_is_cut_off(Fixture& f) {
    std::string err, server_err; Listener listener; CHECK(listen_loopback(0,listener,&err));
    auto server_ctx=TlsContext::make_server(config(f.a_cert,f.a_key,"597dee9e0723481f1dcff1d69227f044ecde5957c7856bdea3b63983ddb98317"),&err);
    auto client_ctx=TlsContext::make_client(config(f.b_cert,f.b_key,"6a198825bd82a8b431d94bc47a24a4fe64276411a52716690ff3c107d6b6bc26"),&err);
    CHECK(server_ctx!=nullptr); CHECK(client_ctx!=nullptr); if(!server_ctx||!client_ctx)return;
    const Deadline handshake_deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    std::thread server([&]{Socket peer; if(!accept_one(listener.socket,peer,&server_err,handshake_deadline))return;
        auto c=server_ctx->accept(peer,&server_err,handshake_deadline);
        if(c) std::this_thread::sleep_for(std::chrono::seconds(2));});
    Socket peer; CHECK(connect_loopback(listener.port,peer,&err));
    auto c=client_ctx->connect(peer,&err,handshake_deadline); CHECK(c!=nullptr);
    if(c) {
        const std::string payload(32u*1024u*1024u,'x');
        const Deadline write_deadline=std::chrono::steady_clock::now()+std::chrono::seconds(1);
        const auto began=std::chrono::steady_clock::now();
        CHECK(!c->send_all(payload,&err,write_deadline));
        const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-began).count();
        std::cerr << "DEBUG stalled_tls_write_is_cut_off: err=[" << err << "], elapsed_ms=" << elapsed << std::endl;
        CHECK(err.find("deadline")!=std::string::npos);
        CHECK(elapsed>=0 && elapsed<1800);
    }
    peer.close(); server.join();
}
static void ca_bundle_mode_connects(Fixture& f) {
    std::string err, server_err; Listener listener; CHECK(listen_loopback(0,listener,&err));
    TlsConfig server_config; server_config.certificate_file=f.a_cert; server_config.private_key_file=f.a_key; server_config.ca_file=f.ca_bundle;
    TlsConfig client_config; client_config.certificate_file=f.b_cert; client_config.private_key_file=f.b_key; client_config.ca_file=f.ca_bundle; client_config.peer_name="tazvera-test-a";
    auto server_ctx=TlsContext::make_server(server_config,&err);
    auto client_ctx=TlsContext::make_client(client_config,&err);
    CHECK(server_ctx!=nullptr); CHECK(client_ctx!=nullptr); if(!server_ctx||!client_ctx)return;
    bool server_ok=false; const Deadline d=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    std::thread server([&]{Socket peer; if(!accept_one(listener.socket,peer,&server_err,d))return;
        auto c=server_ctx->accept(peer,&server_err,d); server_ok=(c!=nullptr);});
    Socket peer; CHECK(connect_loopback(listener.port,peer,&err)); auto c=client_ctx->connect(peer,&err,d);
    CHECK(c!=nullptr); server.join(); CHECK(server_ok);
}
static void ca_ip_subject_alt_name_connects(Fixture& f) {
    std::string err, server_err; Listener listener; CHECK(listen_loopback(0,listener,&err));
    TlsConfig server_config; server_config.certificate_file=f.a_cert; server_config.private_key_file=f.a_key; server_config.ca_file=f.ca_bundle;
    TlsConfig client_config; client_config.certificate_file=f.b_cert; client_config.private_key_file=f.b_key;
    client_config.ca_file=f.ca_bundle; client_config.peer_name="127.0.0.1";
    auto server_ctx=TlsContext::make_server(server_config,&err);
    auto client_ctx=TlsContext::make_client(client_config,&err);
    CHECK(server_ctx!=nullptr); CHECK(client_ctx!=nullptr); if(!server_ctx||!client_ctx)return;
    bool server_ok=false; const Deadline d=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    std::thread server([&]{Socket peer; if(!accept_one(listener.socket,peer,&server_err,d))return;
        auto c=server_ctx->accept(peer,&server_err,d); server_ok=(c!=nullptr);});
    Socket peer; CHECK(connect_loopback(listener.port,peer,&err)); auto c=client_ctx->connect(peer,&err,d);
    CHECK(c!=nullptr); server.join(); CHECK(server_ok);
}
static void ca_name_mismatch_rejected(Fixture& f) {
    std::string err, server_err; Listener listener; CHECK(listen_loopback(0,listener,&err));
    TlsConfig server_config; server_config.certificate_file=f.a_cert; server_config.private_key_file=f.a_key; server_config.ca_file=f.ca_bundle;
    TlsConfig client_config; client_config.certificate_file=f.b_cert; client_config.private_key_file=f.b_key;
    client_config.ca_file=f.ca_bundle; client_config.peer_name="not-the-server";
    auto server_ctx=TlsContext::make_server(server_config,&err);
    auto client_ctx=TlsContext::make_client(client_config,&err);
    CHECK(server_ctx!=nullptr); CHECK(client_ctx!=nullptr); if(!server_ctx||!client_ctx)return;
    bool server_rejected=false; const Deadline d=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    std::thread server([&]{Socket peer; if(!accept_one(listener.socket,peer,&server_err,d))return;
        auto c=server_ctx->accept(peer,&server_err,d); server_rejected=(c==nullptr);});
    Socket peer; CHECK(connect_loopback(listener.port,peer,&err)); auto c=client_ctx->connect(peer,&err,d);
    CHECK(c==nullptr); CHECK(err.find("certificate")!=std::string::npos || err.find("verify")!=std::string::npos);
    server.join(); CHECK(server_rejected);
}
static void ca_common_name_without_san_rejected(Fixture& f) {
    std::string err, server_err; Listener listener; CHECK(listen_loopback(0,listener,&err));
    // Certificate B has a matching subject CN but no subjectAltName. Endpoint verification must
    // reject it rather than falling back to the deprecated Common Name identity.
    TlsConfig server_config; server_config.certificate_file=f.b_cert; server_config.private_key_file=f.b_key; server_config.ca_file=f.ca_bundle;
    TlsConfig client_config; client_config.certificate_file=f.a_cert; client_config.private_key_file=f.a_key;
    client_config.ca_file=f.ca_bundle; client_config.peer_name="tazvera-test-b";
    auto server_ctx=TlsContext::make_server(server_config,&err);
    auto client_ctx=TlsContext::make_client(client_config,&err);
    CHECK(server_ctx!=nullptr); CHECK(client_ctx!=nullptr); if(!server_ctx||!client_ctx)return;
    bool server_rejected=false; const Deadline d=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    std::thread server([&]{Socket peer; if(!accept_one(listener.socket,peer,&server_err,d))return;
        auto c=server_ctx->accept(peer,&server_err,d); server_rejected=(c==nullptr);});
    Socket peer; CHECK(connect_loopback(listener.port,peer,&err)); auto c=client_ctx->connect(peer,&err,d);
    CHECK(c==nullptr); CHECK(err.find("certificate")!=std::string::npos || err.find("verify")!=std::string::npos);
    server.join(); CHECK(server_rejected);
}
static void ca_client_requires_peer_name(Fixture& f) {
    std::string err;
    TlsConfig config; config.certificate_file=f.b_cert; config.private_key_file=f.b_key; config.ca_file=f.ca_bundle;
    auto client=TlsContext::make_client(config,&err);
    CHECK(client==nullptr); CHECK(err.find("expected peer")!=std::string::npos);
}
static void wrong_ca_rejected(Fixture& f) {
    std::string err, server_err; Listener listener; CHECK(listen_loopback(0,listener,&err));
    TlsConfig server_config; server_config.certificate_file=f.a_cert; server_config.private_key_file=f.a_key; server_config.ca_file=f.a_cert;
    TlsConfig client_config; client_config.certificate_file=f.b_cert; client_config.private_key_file=f.b_key; client_config.ca_file=f.b_cert; client_config.peer_name="tazvera-test-a";
    auto server_ctx=TlsContext::make_server(server_config,&err);
    auto client_ctx=TlsContext::make_client(client_config,&err);
    CHECK(server_ctx!=nullptr); CHECK(client_ctx!=nullptr); if(!server_ctx||!client_ctx)return;
    bool server_rejected=false; const Deadline d=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    std::thread server([&]{Socket peer; if(!accept_one(listener.socket,peer,&server_err,d))return;
        auto c=server_ctx->accept(peer,&server_err,d); server_rejected=(c==nullptr);});
    Socket peer; CHECK(connect_loopback(listener.port,peer,&err)); auto c=client_ctx->connect(peer,&err,d);
    server.join(); CHECK(c==nullptr); CHECK(server_rejected);
}
static void wrong_fingerprint_rejected(Fixture& f) {
    std::string err, server_err; Listener listener; CHECK(listen_loopback(0,listener,&err));
    auto server_ctx=TlsContext::make_server(config(f.a_cert,f.a_key,"597dee9e0723481f1dcff1d69227f044ecde5957c7856bdea3b63983ddb98317"),&err);
    auto client_ctx=TlsContext::make_client(config(f.b_cert,f.b_key,std::string(64,'0')),&err);
    CHECK(server_ctx!=nullptr); CHECK(client_ctx!=nullptr); if(!server_ctx||!client_ctx)return;
    const Deadline d=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    std::thread server([&]{Socket s; if(accept_one(listener.socket,s,&server_err,d)) (void)server_ctx->accept(s,&server_err,d);});
    Socket s; CHECK(connect_loopback(listener.port,s,&err)); auto c=client_ctx->connect(s,&err,d);
    CHECK(c==nullptr); CHECK(err.find("fingerprint mismatch")!=std::string::npos); server.join();
}
static void wrong_peer_certificate_rejected(Fixture& f) {
    std::string err, server_err; Listener listener; CHECK(listen_loopback(0,listener,&err));
    auto server_ctx=TlsContext::make_server(config(f.a_cert,f.a_key,"6a198825bd82a8b431d94bc47a24a4fe64276411a52716690ff3c107d6b6bc26"),&err);
    auto client_ctx=TlsContext::make_client(config(f.b_cert,f.b_key,"6a198825bd82a8b431d94bc47a24a4fe64276411a52716690ff3c107d6b6bc26"),&err);
    CHECK(server_ctx!=nullptr); CHECK(client_ctx!=nullptr); if(!server_ctx||!client_ctx)return;
    bool server_rejected=false; const Deadline d=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    std::thread server([&]{Socket s; if(!accept_one(listener.socket,s,&server_err,d))return;
        auto c=server_ctx->accept(s,&server_err,d); server_rejected=(c==nullptr);});
    Socket s; CHECK(connect_loopback(listener.port,s,&err)); (void)client_ctx->connect(s,&err,d);
    server.join(); CHECK(server_rejected); CHECK(server_err.find("fingerprint mismatch")!=std::string::npos);
}
static void encrypted_private_key_is_rejected_without_prompt(Fixture& f) {
    const std::string encrypted_path=(f.dir/"encrypted-a.key").string();
    BIO* input=BIO_new_file(f.a_key.c_str(),"r");
    CHECK(input!=nullptr); if(!input)return;
    EVP_PKEY* key=PEM_read_bio_PrivateKey(input,nullptr,nullptr,nullptr);
    BIO_free(input);
    CHECK(key!=nullptr); if(!key)return;
    BIO* output=BIO_new_file(encrypted_path.c_str(),"w");
    CHECK(output!=nullptr); if(!output){EVP_PKEY_free(key);return;}
    static constexpr unsigned char password[]="test-only-passphrase";
    const int wrote=PEM_write_bio_PrivateKey(output,key,EVP_aes_256_cbc(),password,
        static_cast<int>(sizeof(password)-1),nullptr,nullptr);
    BIO_free(output); EVP_PKEY_free(key);
    CHECK(wrote==1); if(wrote!=1)return;
    std::string err;
    auto encrypted= TlsContext::make_server(config(f.a_cert,encrypted_path,
        "597dee9e0723481f1dcff1d69227f044ecde5957c7856bdea3b63983ddb98317"),&err);
    CHECK(encrypted==nullptr);
    CHECK(err.find("private key file")!=std::string::npos);
}
static void bad_key_and_incomplete_config_rejected(Fixture& f) {
    std::string err;
    auto mismatch=TlsContext::make_server(config(f.a_cert,f.b_key,"597dee9e0723481f1dcff1d69227f044ecde5957c7856bdea3b63983ddb98317"),&err);
    CHECK(mismatch==nullptr); CHECK(err.find("private key file")!=std::string::npos || err.find("do not match")!=std::string::npos);
    TlsConfig missing; missing.certificate_file=f.a_cert; missing.private_key_file=f.a_key;
    auto no_trust=TlsContext::make_server(missing,&err);
    CHECK(no_trust==nullptr); CHECK(err.find("exactly one")!=std::string::npos);
    TlsConfig both=config(f.a_cert,f.a_key,"597dee9e0723481f1dcff1d69227f044ecde5957c7856bdea3b63983ddb98317");
    both.ca_file=f.ca_bundle; both.peer_name="127.0.0.1";
    auto both_trust=TlsContext::make_server(both,&err);
    CHECK(both_trust==nullptr); CHECK(err.find("exactly one")!=std::string::npos);
    TlsConfig malformed=config(f.a_cert,f.a_key,"not-a-fingerprint");
    auto bad_pin=TlsContext::make_client(malformed,&err);
    CHECK(bad_pin==nullptr); CHECK(err.find("64 hexadecimal")!=std::string::npos);
    TlsConfig absent=config((f.dir/"missing.crt").string(),f.a_key,"597dee9e0723481f1dcff1d69227f044ecde5957c7856bdea3b63983ddb98317");
    auto bad_cert=TlsContext::make_server(absent,&err);
    CHECK(bad_cert==nullptr); CHECK(err.find("certificate file")!=std::string::npos);
}
int main() {
    std::string err; if(!net_startup(&err)){std::cerr<<"network startup failed: "<<err<<"\n";return 1;}
    Fixture f; valid_pair(f); ca_bundle_mode_connects(f); plaintext_client_is_refused(f); stalled_handshake_is_cut_off(f); stalled_client_handshake_is_cut_off(f); stalled_tls_read_is_cut_off(f); stalled_tls_write_is_cut_off(f);
    wrong_ca_rejected(f); ca_ip_subject_alt_name_connects(f); ca_name_mismatch_rejected(f); ca_common_name_without_san_rejected(f); ca_client_requires_peer_name(f); wrong_fingerprint_rejected(f); wrong_peer_certificate_rejected(f); encrypted_private_key_is_rejected_without_prompt(f); bad_key_and_incomplete_config_rejected(f);
    net_cleanup();
    if(failures==0){std::cout<<"tls tests: all passed\n";return 0;}
    std::cerr<<"tls tests: "<<failures<<" failure(s)\n";return 1;
}
