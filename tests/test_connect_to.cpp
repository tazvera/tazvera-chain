// connect_to(address, port): connect to a named IPv4 address instead of 127.0.0.1, with a time limit.
#include "taz/net.hpp"
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <vector>
using namespace taz;
static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; ++failures; } } while (0)
using clk = std::chrono::steady_clock;

int main() {
    std::string e; if (!net_startup(&e)) return EXIT_FAILURE;
    // 1. it connects to a listener on 127.0.0.1, and bytes really flow
    {
        Listener l; CHECK(listen_loopback(0, l, &e));
        Socket c; std::string err;
        CHECK(connect_to("127.0.0.1", l.port, c, &err, std::chrono::milliseconds(3000)) && c.valid());
        Socket s; CHECK(accept_one(l.socket, s, &err, clk::now() + std::chrono::seconds(3)));
        CHECK(send_all(c, "hi", &err));
        std::string got; CHECK(recv_exact(s, 2, got, &err) && got == "hi");
    }
    // 1b. the socket is a normal blocking one again afterwards: a reply that comes late is waited for, not "not ready"
    {
        Listener l; CHECK(listen_loopback(0, l, &e));
        Socket c; std::string err;
        CHECK(connect_to("127.0.0.1", l.port, c, &err));
        Socket s; CHECK(accept_one(l.socket, s, &err, clk::now() + std::chrono::seconds(3)));
        std::thread late([&] { std::this_thread::sleep_for(std::chrono::milliseconds(400)); std::string e3; send_all(s, "late", &e3); });
        std::string got, err2;
        CHECK(recv_exact(c, 4, got, &err2) && got == "late");
        late.join();
    }
    // 2. an address that is not a dotted quad is refused before any socket is made, and the message names it
    for (const char* bad : {"", "localhost", "1.2.3", "1.2.3.4.5", "256.0.0.1", "01.2.3.4", "::1", "1.2.3.4:80", " 127.0.0.1", "127.1"}) {
        Listener l; CHECK(listen_loopback(0, l, &e));
        Socket c; std::string err;
        CHECK(!connect_to(bad, l.port, c, &err) && !c.valid());
        CHECK(!err.empty());
        Socket s; std::string e2;
        CHECK(!accept_one(l.socket, s, &e2, clk::now() + std::chrono::milliseconds(50)));   // nothing reached the listener
    }
    // 3. nobody listening: a clear failure that names address and port, and it is quick
    {
        Listener l; CHECK(listen_loopback(0, l, &e)); const std::uint16_t port = l.port; l.socket.close();
        Socket c; std::string err; const auto t0 = clk::now();
        CHECK(!connect_to("127.0.0.1", port, c, &err) && !c.valid());
        CHECK(err.find("127.0.0.1:" + std::to_string(port)) != std::string::npos);
        CHECK(clk::now() - t0 < std::chrono::seconds(5));
    }
    // 4. an address that never answers (TEST-NET-3, reserved for documentation) ends at the time limit, not at the OS limit
    {
        Socket c; std::string err; const auto t0 = clk::now();
        CHECK(!connect_to("203.0.113.77", 9, c, &err, std::chrono::milliseconds(1500)) && !c.valid());
        CHECK(clk::now() - t0 < std::chrono::seconds(6));
        CHECK(err.find("203.0.113.77:9") != std::string::npos);
    }
    // 4a. the same, where this machine can make it happen for real: a listener whose queue is full does not answer a
    // new connection (Linux drops it). The limit must be what ends the wait, and the message must say it was a time-out.
    {
        Listener l; CHECK(listen_loopback(0, l, &e, 1));
        std::vector<Socket> held; std::string err; bool blocked = false;
        for (int i = 0; i < 16 && !blocked; ++i) {
            Socket c;
            if (connect_to("127.0.0.1", l.port, c, &err, std::chrono::milliseconds(300))) held.push_back(std::move(c)); else blocked = true;
        }
        if (blocked) {   // not every system leaves a full queue unanswered; where it does not, this case has nothing to test
            Socket c; const auto t0 = clk::now();
            const bool ok = connect_to("127.0.0.1", l.port, c, &err, std::chrono::milliseconds(1500));
            const auto took = clk::now() - t0;
            if (!ok) {
                CHECK(took >= std::chrono::milliseconds(1200) && took < std::chrono::seconds(6));
                CHECK(err.find("no answer within") != std::string::npos);
            }
        }
    }
    // 4b. the address really is the one asked for: a listener on 127.0.0.2 is reached at 127.0.0.2 and NOT at 127.0.0.1
    {
        Listener l; std::string err;
        if (listen_on("127.0.0.2", 0, l, &err)) {   // the whole of 127/8 is loopback on Linux and Windows; elsewhere, skip
            Socket c;
            CHECK(connect_to("127.0.0.2", l.port, c, &err, std::chrono::milliseconds(3000)) && c.valid());
            Socket d;
            CHECK(!connect_to("127.0.0.1", l.port, d, &err, std::chrono::milliseconds(3000)) && !d.valid());
        }
    }
    // 5. the old function is unchanged
    {
        Listener l; CHECK(listen_loopback(0, l, &e)); const std::uint16_t port = l.port; l.socket.close();
        Socket c; std::string err;
        CHECK(!connect_loopback(port, c, &err) && err == "could not connect to 127.0.0.1:" + std::to_string(port));
        Listener m; CHECK(listen_loopback(0, m, &e));
        CHECK(connect_loopback(m.port, c, &err) && c.valid());
    }
    net_cleanup();
    if (failures) { std::cerr << failures << " check(s) failed\n"; return EXIT_FAILURE; }
    std::cout << "connect-to tests: all passed (5 cases)\n";
    return EXIT_SUCCESS;
}
