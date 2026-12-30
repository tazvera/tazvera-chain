// Boundary tests for the decimal amount parser used by genesis and transaction CLI arguments.
#include "taz/chain.hpp"
#include "taz/persist.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

#ifndef TAZ_NODE_BINARY
#error "TAZ_NODE_BINARY must be defined by CMake"
#endif
#ifndef _WIN32
#include <sys/wait.h>
#endif

namespace fs = std::filesystem;
static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; ++failures; } } while (0)

static std::string quote(const std::string& value) {
    return "\"" + value + "\"";
}

static int run(const std::string& command) {
#ifdef _WIN32
    const std::string full = "\"" + command + "\"";
#else
    const std::string& full = command;
#endif
    const int rc = std::system(full.c_str());
    if (rc == -1) return -1;
#ifdef _WIN32
    return rc;
#else
    return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
#endif
}

static std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

static fs::path test_dir() {
    const fs::path dir = fs::temp_directory_path() / "taz-node-numeric-args";
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir;
}

struct Case {
    const char* name;
    const char* amount;
    bool valid;
};

static bool create_genesis(const std::string& amount, bool first_account, const std::string& name) {
    const fs::path dir = test_dir();
    const fs::path chain = dir / (name + ".json");
    const fs::path log = dir / (name + ".log");
    std::error_code ec;
    fs::remove(chain, ec);
    fs::remove(chain.string() + ".lock", ec);
    fs::remove(log, ec);

    const std::string a = std::string(40, '1');
    const std::string b = std::string(40, '2');
    const std::string first = first_account ? a + ":" + amount : a + ":0";
    const std::string second = first_account ? b + ":0" : b + ":" + amount;
    const std::string command = quote(TAZ_NODE_BINARY) + " --chain " + quote(chain.string()) +
        " --init-genesis " + first + " --init-genesis " + second +
        " > " + quote(log.string()) + " 2>&1";
    const int rc = run(command);

    if (!std::string(amount).empty() && amount.find_first_not_of("0123456789") == std::string::npos) {
        // A syntactically valid amount can still overflow the combined genesis supply.
        // The caller marks such cases separately and checks only the process result.
    }
    return rc == 0;
}

static void check_valid_case(const Case& c, bool first_account, int ordinal) {
    const std::string name = std::string("valid-") + std::to_string(ordinal) + (first_account ? "-first" : "-second");
    const bool created = create_genesis(c.amount, first_account, name);
    CHECK(created == c.valid);
    if (!c.valid) return;

    const fs::path chain_path = test_dir() / (name + ".json");
    taz::Chain chain;
    std::string why;
    CHECK(taz::load_chain_json(chain_path.string(), chain, &why));
    if (!why.empty()) std::cerr << why << "\n";
    const taz::Amount expected = static_cast<taz::Amount>(std::stoull(c.amount));
    const taz::Address first = [] { taz::Address a{}; a.fill(0x11); return a; }();
    const taz::Address second = [] { taz::Address a{}; a.fill(0x22); return a; }();
    CHECK(chain.state().balance(first) == (first_account ? expected : 0));
    CHECK(chain.state().balance(second) == (first_account ? 0 : expected));
    CHECK(chain.state().circulating() == expected);
}

static void check_invalid_case(const Case& c, bool first_account, int ordinal) {
    const std::string name = std::string("invalid-") + std::to_string(ordinal) + (first_account ? "-first" : "-second");
    const bool created = create_genesis(c.amount, first_account, name);
    CHECK(!created);
    const fs::path chain_path = test_dir() / (name + ".json");
    CHECK(!fs::exists(chain_path));
}

static void check_supply_overflow(const std::string& first_amount, const std::string& second_amount,
                                  const std::string& name) {
    const fs::path dir = test_dir();
    const fs::path chain = dir / (name + ".json");
    const fs::path log = dir / (name + ".log");
    std::error_code ec;
    fs::remove(chain, ec);
    fs::remove(chain.string() + ".lock", ec);
    const std::string command = quote(TAZ_NODE_BINARY) + " --chain " + quote(chain.string()) +
        " --init-genesis " + std::string(40, '1') + ":" + first_amount +
        " --init-genesis " + std::string(40, '2') + ":" + second_amount +
        " > " + quote(log.string()) + " 2>&1";
    CHECK(run(command) == 2);
    CHECK(!fs::exists(chain));
}

int main() {
    const std::vector<Case> valid = {
        {"zero", "0", true},
        {"one", "1", true},
        {"single-digit-upper", "9", true},
        {"two-digits", "99", true},
        {"ten-digits", "9999999999", true},
        {"nineteen-digit-upper", "9999999999999999999", true},
        {"twenty-digit-interior", "10000000000000000000", true},
        {"uint64-max-minus-one", "18446744073709551614", true},
        {"uint64-max", "18446744073709551615", true},
        {"leading-zero-one", "00000000000000000001", true},
        {"leading-zero-zero", "00000000000000000000", true},
        {"leading-zero-ten", "00000000000000000010", true},
        {"twenty-digit-leading-zero", "00000000000000000009", true}
    };
    const std::vector<Case> invalid = {
        {"uint64-max-plus-one", "18446744073709551616", false},
        {"twenty-digit-nines", "99999999999999999999", false},
        {"twenty-one-digits", "100000000000000000000", false},
        {"thirty-digits", "100000000000000000000000000000", false},
        {"negative", "-1", false},
        {"positive-sign", "+1", false},
        {"decimal-point", "1.0", false},
        {"scientific-notation", "1e3", false},
        {"leading-space", " 1", false},
        {"trailing-space", "1 ", false},
        {"alphabetic", "one", false},
        {"hexadecimal", "0x10", false},
        {"empty", "", false},
        {"embedded-space", "1 0", false},
        {"tab", "1\t0", false},
        {"newline", "1\n0", false},
        {"unicode-digits", "１２", false},
        {"comma", "1,000", false},
        {"underscore", "1_000", false},
        {"double-minus", "--1", false}
    };

    int ordinal = 0;
    for (const Case& c : valid) {
        check_valid_case(c, true, ordinal);
        check_valid_case(c, false, ordinal);
        ++ordinal;
    }
    ordinal = 0;
    for (const Case& c : invalid) {
        check_invalid_case(c, true, ordinal);
        check_invalid_case(c, false, ordinal);
        ++ordinal;
    }

    // Both individual values are valid uint64 values, but their sum is not.
    check_supply_overflow("18446744073709551615", "1", "supply-overflow-max-plus-one");
    check_supply_overflow("18446744073709551614", "2", "supply-overflow-near-max");
    check_supply_overflow("10000000000000000000", "8446744073709551616", "supply-overflow-split-max-plus-one");

    if (failures) {
        std::cerr << failures << " numeric CLI test(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "node numeric argument tests: all passed\n";
    return EXIT_SUCCESS;
}
