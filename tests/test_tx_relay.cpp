#include "taz/chain.hpp"
#include "taz/crypto.hpp"
#include "taz/export.hpp"
#include "taz/net.hpp"
#include "taz/tx_relay.hpp"
#include <chrono>
#include <iostream>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <vector>
using namespace taz;
static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; ++failures; } } while (0)

struct Key { PrivKey sk{}; PubKey pk{}; Address address{}; };
static Key new_key() { Key k; CHECK(generate_keypair(k.sk, k.pk)); k.address = address_from_pubkey(k.pk); return k; }
static Transaction transfer(const Key& from, const Address& to, std::uint64_t amount, std::uint64_t nonce) {
    Transaction tx; tx.from = from.address; tx.to = to; tx.amount = amount; tx.nonce = nonce; tx.pubkey = from.pk;
    CHECK(sign(from.sk, tx.signable_bytes(), tx.signature)); return tx;
}
struct Pair { Listener listener; Socket sender; Socket receiver; };
static bool pair_open(Pair& p) {
    std::string error;
    if (!listen_loopback(0, p.listener, &error)) return false;
    if (!connect_loopback(p.listener.port, p.sender, &error)) return false;
    if (!accept_one(p.listener.socket, p.receiver, &error)) return false;
    return true;
}

int main() {
    std::string error; CHECK(net_startup(&error));
    const Key alice = new_key(), bob = new_key();
    Chain source, producer;
    CHECK(source.init_genesis(alice.address, 1000000, bob.address, 0));
    CHECK(producer.init_genesis(alice.address, 1000000, bob.address, 0));
    Mempool source_pool, producer_pool;
    std::shared_mutex producer_chain_lock;
    std::mutex producer_pool_lock;
    TxRelayState source_relay, producer_relay;
    TxRelayStats stats;
    const Transaction tx = transfer(alice, bob.address, 25, 0);
    CHECK(source_pool.submit(tx, source.state(), source.height(), &error));

    // Two independent nodes exchange a signed transaction over the real framed TCP transport.
    {
        Pair p; CHECK(pair_open(p));
        PlainTransport sending(p.sender), receiving(p.receiver);
        bool received = false;
        std::thread server([&] {
            received = receive_tx_relay_batch(receiving, producer, producer_pool, producer_chain_lock,
                                               producer_pool_lock, producer_relay, "node-A", stats, &error);
        });
        CHECK(send_tx_relay_batch(sending, source_pool.get_pending(16), source_relay, "node-B", &error));
        server.join();
        CHECK(received);
        CHECK(producer_pool.size() == 1);
        CHECK(stats.accepted == 1);
        const auto included = producer_pool.select(producer.state(), producer.height(), MAX_BLOCK_TXS);
        CHECK(included.size() == 1 && included.front().txid() == tx.txid());
        const auto now = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        CHECK(producer.append_block(included, now).ok);
        producer_pool.remove_included(included);
        CHECK(producer.blocks().back().transactions.size() == 1);
        CHECK(producer.blocks().back().transactions.front().txid() == tx.txid());
        CHECK(producer.state().balance(bob.address) == 25);
    }

    // More than one batch rotates through the pool instead of starving entries after the first 16.
    {
        for (std::uint64_t nonce = 1; nonce < 20; ++nonce) {
            const Transaction next = transfer(alice, bob.address, 1, nonce);
            CHECK(source_pool.submit(next, source.state(), source.height(), &error));
        }
        Chain rotation_chain;
        CHECK(rotation_chain.init_genesis(alice.address, 1000000, bob.address, 0));
        const auto rotation_stamp = rotation_chain.blocks().back().timestamp + 1;
        CHECK(rotation_chain.append_block({tx}, rotation_stamp).ok);
        Mempool rotation_pool;
        std::shared_mutex rotation_chain_lock;
        std::mutex rotation_pool_lock;
        TxRelayState rotation_relay;
        TxRelayStats first_batch_stats, second_batch_stats;
        {
            Pair p; CHECK(pair_open(p));
            PlainTransport sending(p.sender), receiving(p.receiver);
            std::thread server([&] {
                CHECK(receive_tx_relay_batch(receiving, rotation_chain, rotation_pool, rotation_chain_lock,
                                             rotation_pool_lock, rotation_relay, "node-A", first_batch_stats, &error));
            });
            CHECK(send_tx_relay_batch(sending, source_pool.get_pending(32), source_relay, "node-B", &error));
            server.join();
        }
        CHECK(first_batch_stats.accepted == 16);
        CHECK(rotation_pool.size() == 16);
        {
            Pair p; CHECK(pair_open(p));
            PlainTransport sending(p.sender), receiving(p.receiver);
            std::thread server([&] {
                CHECK(receive_tx_relay_batch(receiving, rotation_chain, rotation_pool, rotation_chain_lock,
                                             rotation_pool_lock, rotation_relay, "node-A", second_batch_stats, &error));
            });
            CHECK(send_tx_relay_batch(sending, source_pool.get_pending(32), source_relay, "node-B", &error));
            server.join();
        }
        CHECK(second_batch_stats.accepted == 3);
        CHECK(rotation_pool.size() == 19);
    }

    // A second copy, including after the transaction is known, is ignored by txid.
    {
        Pair p; CHECK(pair_open(p));
        PlainTransport sending(p.sender), receiving(p.receiver);
        std::thread server([&] {
            CHECK(receive_tx_relay_batch(receiving, producer, producer_pool, producer_chain_lock,
                                         producer_pool_lock, producer_relay, "node-A", stats, &error));
        });
        CHECK(send_tx_relay_batch(sending, {tx}, source_relay, "node-B", &error));
        server.join();
        CHECK(producer_pool.size() == 0); // the first copy is already in the producer's block
        CHECK(stats.duplicates >= 1);
    }
    // A duplicate arriving from another neighbour is also remembered as an origin and never bounced back.
    {
        TxRelayStats duplicate_stats;
        Pair p; CHECK(pair_open(p));
        PlainTransport sending(p.sender), receiving(p.receiver);
        std::thread server([&] {
            CHECK(receive_tx_relay_batch(receiving, producer, producer_pool, producer_chain_lock,
                                         producer_pool_lock, producer_relay, "node-C", duplicate_stats, &error));
        });
        CHECK(send_tx_relay_batch(sending, {tx}, source_relay, "node-C", &error));
        server.join();
        CHECK(duplicate_stats.duplicates == 1);
        CHECK(filter_tx_relay_for_peer({tx}, producer_relay, "node-A").empty());
        CHECK(filter_tx_relay_for_peer({tx}, producer_relay, "node-C").empty());
        CHECK(filter_tx_relay_for_peer({tx}, producer_relay, "node-B").size() == 1);
    }

    // A malicious peer cannot bypass POST /tx validation: a bad signature never enters the receiving pool.
    {
        Transaction forged = transfer(alice, bob.address, 7, 1);
        forged.signature[0] ^= 0x80;
        Pair p; CHECK(pair_open(p));
        PlainTransport sending(p.sender), receiving(p.receiver);
        TxRelayStats bad_stats;
        std::thread server([&] {
            CHECK(receive_tx_relay_batch(receiving, producer, producer_pool, producer_chain_lock,
                                         producer_pool_lock, producer_relay, "node-A", bad_stats, &error));
        });
        CHECK(send_tx_relay_batch(sending, {forged}, source_relay, "node-B", &error));
        server.join();
        CHECK(producer_pool.size() == 0);
        CHECK(bad_stats.rejected == 1);
    }

    // An otherwise valid but expired transaction is rejected by the same mempool admission path.
    {
        const auto later = producer.blocks().back().timestamp + 1;
        CHECK(producer.append_block({}, later).ok);
        Transaction expired = transfer(alice, bob.address, 7, 1);
        expired.expiry_height = 1;
        CHECK(sign(alice.sk, expired.signable_bytes(), expired.signature));
        Pair p; CHECK(pair_open(p));
        PlainTransport sending(p.sender), receiving(p.receiver);
        TxRelayStats expired_stats;
        std::thread server([&] {
            CHECK(receive_tx_relay_batch(receiving, producer, producer_pool, producer_chain_lock,
                                         producer_pool_lock, producer_relay, "node-A", expired_stats, &error));
        });
        CHECK(send_tx_relay_batch(sending, {expired}, source_relay, "node-B", &error));
        server.join();
        CHECK(producer_pool.size() == 0);
        CHECK(expired_stats.rejected == 1);
    }

    // The transaction is not sent back to the peer it arrived from.
    CHECK(filter_tx_relay_for_peer({tx}, producer_relay, "node-A").empty());
    producer_relay.remember(tx.txid(), "node-C"); // duplicate copies can arrive from more than one neighbour
    CHECK(filter_tx_relay_for_peer({tx}, producer_relay, "node-C").empty());
    CHECK(filter_tx_relay_for_peer({tx}, producer_relay, "node-B").size() == 1);
    CHECK(kMsgTxRelay == 9);
    CHECK(kTxRelayMaxTransactions == 16);
    CHECK(kTxRelayMaxBytes == 64u * 1024u);

    // Both independent batch ceilings are enforced before any frame is written.
    {
        std::string encoded;
        std::vector<Transaction> too_many(kTxRelayMaxTransactions + 1, tx);
        CHECK(!encode_tx_relay_batch(too_many, encoded, &error));
        std::vector<Transaction> too_wide(kTxRelayMaxTransactions, tx);
        for (auto& item : too_wide) item.guardians.assign(100, bob.address);
        CHECK(!encode_tx_relay_batch(too_wide, encoded, &error));
    }

    // Unknown message types are delivered as opaque frames; the caller can ignore them without a parser crash.
    {
        Pair p; CHECK(pair_open(p));
        PlainTransport sending(p.sender), receiving(p.receiver);
        CHECK(send_message(sending, 250, "future message", &error));
        CHECK(!send_message(sending, kMsgTxRelay, std::string(kMaxTxRelayMessageBytes + 1, 'x'), &error));
        TxRelayStats ignored;
        CHECK(receive_tx_relay_batch(receiving, producer, producer_pool, producer_chain_lock,
                                     producer_pool_lock, producer_relay, "legacy-peer", ignored, &error));
        CHECK(producer_pool.size() == 0);
    }

    // The relay exchange is two units now (node threading): the network read parses a batch without touching
    // the pool or the chain, and the chain work applies it without touching the socket. Each is tested on its
    // own here; receive_tx_relay_batch() above is what their combination keeps being.
    {
        Chain split_chain; CHECK(split_chain.init_genesis(alice.address, 1000000, bob.address, 0));
        Mempool split_pool;
        std::shared_mutex split_chain_lock;
        std::mutex split_pool_lock;
        TxRelayState split_relay;

        // A valid batch: the read parses it and leaves the chain side untouched; the apply then does its work.
        {
            Pair p; CHECK(pair_open(p));
            PlainTransport sending(p.sender), receiving(p.receiver);
            std::thread writer([&] {
                std::string payload;
                CHECK(encode_tx_relay_batch({tx}, payload, &error));
                CHECK(send_message(sending, kMsgTxRelay, payload, &error));
            });
            std::vector<Transaction> transactions;
            std::size_t rejected = 0;
            const TxRelayReadResult read = read_tx_relay_batch(receiving, transactions, rejected, &error);
            writer.join();
            CHECK(read == TxRelayReadResult::Batch);
            CHECK(transactions.size() == 1 && transactions.front().txid() == tx.txid());
            CHECK(rejected == 0);
            CHECK(split_pool.size() == 0);   // the read alone did nothing to the chain side
            TxRelayStats read_stats;
            apply_tx_relay_batch(split_chain, split_pool, split_chain_lock, split_pool_lock,
                                 split_relay, "node-A", transactions, read_stats);
            CHECK(read_stats.accepted == 1 && read_stats.duplicates == 0 && read_stats.rejected == 0);
            CHECK(split_pool.size() == 1);
            CHECK(split_relay.was_seen(tx.txid()));
        }
        // The same batch again: the chain work counts it as a duplicate, exactly as before the split.
        {
            Pair p; CHECK(pair_open(p));
            PlainTransport sending(p.sender), receiving(p.receiver);
            std::thread writer([&] {
                std::string payload;
                CHECK(encode_tx_relay_batch({tx}, payload, &error));
                CHECK(send_message(sending, kMsgTxRelay, payload, &error));
            });
            std::vector<Transaction> transactions;
            std::size_t rejected = 0;
            CHECK(read_tx_relay_batch(receiving, transactions, rejected, &error) == TxRelayReadResult::Batch);
            writer.join();
            TxRelayStats duplicate_stats;
            apply_tx_relay_batch(split_chain, split_pool, split_chain_lock, split_pool_lock,
                                 split_relay, "node-A", transactions, duplicate_stats);
            CHECK(duplicate_stats.accepted == 0 && duplicate_stats.duplicates == 1);
            CHECK(split_pool.size() == 1);
        }
        // A message that is not a relay batch: the read ignores it and there is nothing to apply.
        {
            Pair p; CHECK(pair_open(p));
            PlainTransport sending(p.sender), receiving(p.receiver);
            std::thread writer([&] { CHECK(send_message(sending, 250, "future message", &error)); });
            std::vector<Transaction> transactions;
            std::size_t rejected = 0;
            CHECK(read_tx_relay_batch(receiving, transactions, rejected, &error) == TxRelayReadResult::Ignore);
            writer.join();
            CHECK(transactions.empty());
        }
        // A batch whose header is not a relay header: the read fails with the same reason it always gave.
        {
            Pair p; CHECK(pair_open(p));
            PlainTransport sending(p.sender), receiving(p.receiver);
            std::thread writer([&] { CHECK(send_message(sending, kMsgTxRelay, std::string("TXR2xxxx", 8), &error)); });
            std::vector<Transaction> transactions;
            std::size_t rejected = 0;
            CHECK(read_tx_relay_batch(receiving, transactions, rejected, &error) == TxRelayReadResult::Failed);
            writer.join();
            CHECK(error == "invalid transaction relay batch header or size");
        }
        // One readable item and one item the parser cannot read: the read keeps the good one and counts the
        // reject; the chain work only ever sees the good one.
        {
            Pair p; CHECK(pair_open(p));
            PlainTransport sending(p.sender), receiving(p.receiver);
            const std::string good = transaction_to_json(tx);
            const std::string bad = "{not a transaction";
            auto put_u32 = [](std::string& out, std::uint32_t v) {
                out += static_cast<char>((v >> 24) & 0xff); out += static_cast<char>((v >> 16) & 0xff);
                out += static_cast<char>((v >> 8) & 0xff); out += static_cast<char>(v & 0xff);
            };
            std::string payload = "TXR1";
            payload += static_cast<char>(0); payload += static_cast<char>(2);   // two items
            put_u32(payload, static_cast<std::uint32_t>(good.size())); payload += good;
            put_u32(payload, static_cast<std::uint32_t>(bad.size())); payload += bad;
            std::thread writer([&] { CHECK(send_message(sending, kMsgTxRelay, payload, &error)); });
            std::vector<Transaction> transactions;
            std::size_t rejected = 0;
            CHECK(read_tx_relay_batch(receiving, transactions, rejected, &error) == TxRelayReadResult::Batch);
            writer.join();
            CHECK(transactions.size() == 1 && transactions.front().txid() == tx.txid());
            CHECK(rejected == 1);
        }
    }

    net_cleanup();
    if (failures) { std::cerr << failures << " tx relay test(s) failed\n"; return 1; }
    std::cout << "tx relay tests: all passed\n";
    return 0;
}
