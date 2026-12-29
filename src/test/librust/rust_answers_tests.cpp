// Distributed under the MIT software license, see the accompanying file COPYING.

#include "test/librust/sapling_test_fixture.h"
#include "test/librust/json_test_vectors.h"
#include "test/data/rust_answers.json.h"
#include "arith_uint256.h"
#include "crypto/common.h"
#include "sapling/incrementalmerkletree.h"
#include "sapling/note.h"
#include "sapling/zip32.h"
#include <librustzcash.h>

#include <boost/test/unit_test_parameters.hpp>
#include <algorithm>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <set>
#include <thread>

namespace {
using Bytes = std::vector<unsigned char>;
using Rows = std::vector<UniValue>;

template<typename T>
Bytes LittleEndian(T value)
{
    Bytes out(sizeof(value));
    for (auto& b : out) {
        b = value & 255;
        value >>= 8;
    }
    return out;
}

// Fields follow the header argument order. A bool precedes any returned bytes.
UniValue Row(const char* name, std::initializer_list<UniValue> fields)
{
    UniValue row(UniValue::VARR);
    row.push_back(name);
    for (const auto& field : fields) row.push_back(field);
    return row;
}

struct NoteInputs {
    Bytes ask, nsk, ak, nk, d, pkd, rcm, ar;
};

void ZipRows(Rows& rows)
{
    bool skipped = false;
    for (int i = 0; i < 5; ++i) {
        Bytes seed(32), master(ZIP32_XSK_SIZE);
        std::iota(seed.begin(), seed.end(), 32*i);
        librustzcash_zip32_xsk_master(seed.data(), seed.size(), master.data());
        rows.push_back(Row("zip32_xsk_master", {HexStr(seed), HexStr(master)}));
        libzcash::SaplingExtendedSpendingKey xsk;
        CDataStream input(master, SER_NETWORK, PROTOCOL_VERSION);
        input >> xsk;
        CDataStream view(SER_NETWORK, PROTOCOL_VERSION);
        view << xsk.ToXFVK();
        Bytes parent(view.begin(), view.end());
        BOOST_REQUIRE_EQUAL(parent.size(), ZIP32_XFVK_SIZE);
        for (uint32_t k = 0; k < 4; ++k) {
            uint32_t child = k | (k % 2 ? ZIP32_HARDENED_KEY_LIMIT : 0);
            auto index = HexStr(LittleEndian(child));
            Bytes sk(ZIP32_XSK_SIZE), vk(ZIP32_XFVK_SIZE);
            librustzcash_zip32_xsk_derive(master.data(), child, sk.data());
            rows.push_back(Row("zip32_xsk_derive", {HexStr(master), index, HexStr(sk)}));
            bool ok = librustzcash_zip32_xfvk_derive(parent.data(), child, vk.data());
            BOOST_REQUIRE_EQUAL(ok, k % 2 == 0);
            rows.push_back(Row("zip32_xfvk_derive", {HexStr(parent), index, ok, ok ? HexStr(vk) : ""}));
            Bytes j(11), found(11), addr(43);
            j[0] = k;
            ok = librustzcash_zip32_xfvk_address(parent.data(), j.data(), found.data(), addr.data());
            BOOST_REQUIRE(ok);
            skipped |= j != found;
            rows.push_back(Row("zip32_xfvk_address", {HexStr(parent), HexStr(j), ok, HexStr(found), HexStr(addr)}));
        }
    }
    BOOST_REQUIRE(skipped);
}

// Recompute from fixed inputs, so even a damaged table never supplies
// arbitrary bytes to functions requiring valid scalars or extended keys.
Rows FixedRows(std::vector<NoteInputs>& notes)
{
    Rows rows;
    Bytes out(32);
    librustzcash_tree_uncommitted(out.data());
    rows.push_back(Row("tree_uncommitted", {HexStr(out)}));
    std::vector<Bytes> scalars;
    for (int i = 0; i < 20; ++i) {
        Bytes wide(64, i == 1 ? 255 : 0);
        if (i >= 2) std::iota(wide.begin(), wide.end(), i * 7);
        librustzcash_to_scalar(wide.data(), out.data());
        rows.push_back(Row("to_scalar", {HexStr(wide), HexStr(out)}));
        scalars.push_back(out);
    }
    for (uint32_t depth = 0; depth < 32; ++depth) {
        for (int i = 0; i < 4; ++i) {
            const auto& a = scalars[2*i];
            const auto& b = scalars[2*i+1];
            librustzcash_merkle_hash(depth, a.data(), b.data(), out.data());
            rows.push_back(Row("merkle_hash", {HexStr(LittleEndian(depth)), HexStr(a), HexStr(b), HexStr(out)}));
        }
    }

    std::vector<Bytes> good, bad;
    for (int i = 0; i < 40; ++i) {
        Bytes d(11);
        d[0] = i;
        bool ok = librustzcash_check_diversifier(d.data());
        rows.push_back(Row("check_diversifier", {HexStr(d), ok}));
        (ok ? good : bad).push_back(d);
    }
    BOOST_REQUIRE(!good.empty());
    BOOST_REQUIRE_GE(bad.size(), 10U);

    const Bytes invalid(32, 255);
    for (int i = 0; i < 25; ++i) {
        const bool valid = i < 20;
        const auto& ask = scalars[i % 20];
        const auto& nsk = scalars[(i+1) % 20];
        const auto& rcm = scalars[(i+2) % 20];
        const auto& esk = scalars[(i+3) % 20];
        Bytes ak(32), nk(32), ivk(32), pkd(32);
        librustzcash_ask_to_ak(ask.data(), ak.data());
        librustzcash_nsk_to_nk(nsk.data(), nk.data());
        librustzcash_crh_ivk(ak.data(), nk.data(), ivk.data());
        if (valid) {
            rows.push_back(Row("ask_to_ak", {HexStr(ask), HexStr(ak)}));
            rows.push_back(Row("nsk_to_nk", {HexStr(nsk), HexStr(nk)}));
            rows.push_back(Row("crh_ivk", {HexStr(ak), HexStr(nk), HexStr(ivk)}));
        }

        const auto& d = good[i % good.size()];
        BOOST_REQUIRE(librustzcash_ivk_to_pkd(ivk.data(), d.data(), pkd.data()));
        if (valid) notes.push_back({ask, nsk, ak, nk, d, pkd, rcm, esk});

        // Change one argument at a time in the five negative cases.
        const auto& div = !valid && i % 2 == 0 ? bad[i-20] : d;
        const auto& secret = !valid && i % 2 ? invalid : ivk;
        const auto& ephemeral = !valid && i % 2 ? invalid : esk;
        const auto& point = !valid && i % 2 == 0 ? invalid : pkd;
        bool ok = librustzcash_ivk_to_pkd(secret.data(), div.data(), out.data());
        BOOST_REQUIRE_EQUAL(ok, valid);
        rows.push_back(Row("ivk_to_pkd", {HexStr(secret), HexStr(div), ok, ok ? HexStr(out) : ""}));
        ok = librustzcash_sapling_ka_agree(point.data(), ephemeral.data(), out.data());
        BOOST_REQUIRE_EQUAL(ok, valid);
        rows.push_back(Row("sapling_ka_agree", {HexStr(point), HexStr(ephemeral), ok, ok ? HexStr(out) : ""}));
        ok = librustzcash_sapling_ka_derivepublic(div.data(), ephemeral.data(), out.data());
        BOOST_REQUIRE_EQUAL(ok, valid);
        rows.push_back(Row("sapling_ka_derivepublic", {HexStr(div), HexStr(ephemeral), ok, ok ? HexStr(out) : ""}));

        const auto& nd = i == 20 || i == 23 ? bad[i-20] : d;
        const auto& pk = i == 21 || i == 24 ? invalid : pkd;
        const auto& r = i == 22 ? invalid : rcm;
        const uint64_t value = 100 + i, position = i;
        const auto v = HexStr(LittleEndian(value));
        ok = librustzcash_sapling_compute_cm(nd.data(), pk.data(), value, r.data(), out.data());
        BOOST_REQUIRE_EQUAL(ok, valid);
        rows.push_back(Row("sapling_compute_cm", {HexStr(nd), HexStr(pk), v, HexStr(r), ok, ok ? HexStr(out) : ""}));
        const auto& nfKey = i == 24 ? invalid : nk;
        const auto& nfPoint = i == 21 ? invalid : pkd;
        ok = librustzcash_sapling_compute_nf(nd.data(), nfPoint.data(), value, r.data(), ak.data(),
                                            nfKey.data(), position, out.data());
        BOOST_REQUIRE_EQUAL(ok, valid);
        rows.push_back(Row("sapling_compute_nf", {HexStr(nd), HexStr(nfPoint), v, HexStr(r), HexStr(ak),
                                                 HexStr(nfKey), HexStr(LittleEndian(position)), ok, ok ? HexStr(out) : ""}));
    }
    ZipRows(rows);
    return rows;
}

using Payment = std::map<std::string, Bytes>;
const std::map<std::string, size_t> sizes{
    {"cv", 32}, {"anchor", 32}, {"mark", 32}, {"rk", 32}, {"spend_proof", 192},
    {"spend_sig", 64}, {"sighash", 32}, {"balance", 8}, {"binding_sig", 64},
    {"cv0", 32}, {"cm0", 32}, {"epk0", 32}, {"proof0", 192},
    {"cv1", 32}, {"cm1", 32}, {"epk1", 32}, {"proof1", 192},
};

Payment Prove(const NoteInputs& n, int i)
{
    Payment p;
    for (const auto& field : sizes) p[field.first].resize(field.second);
    std::iota(p["sighash"].begin(), p["sighash"].end(), i);
    const uint64_t value = 100 + i;
    uint256 cm;
    BOOST_REQUIRE(librustzcash_sapling_compute_cm(n.d.data(), n.pkd.data(), value, n.rcm.data(), cm.begin()));
    SaplingMerkleTree tree;
    tree.append(cm);
    auto root = tree.root();
    p["anchor"].assign(root.begin(), root.end());
    CDataStream path(SER_NETWORK, PROTOCOL_VERSION);
    path << tree.witness().path();
    Bytes witness(path.begin(), path.end());
    BOOST_REQUIRE(librustzcash_sapling_compute_nf(n.d.data(), n.pkd.data(), value, n.rcm.data(),
                                                 n.ak.data(), n.nk.data(), 0, p["mark"].data()));

    std::unique_ptr<void, void(*)(void*)> ctx(librustzcash_sapling_proving_ctx_init(),
                                              librustzcash_sapling_proving_ctx_free);
    BOOST_REQUIRE(librustzcash_sapling_spend_proof(ctx.get(), n.ak.data(), n.nsk.data(), n.d.data(),
        n.rcm.data(), n.ar.data(), value, root.begin(), witness.data(), p["cv"].data(),
        p["rk"].data(), p["spend_proof"].data()));
    BOOST_REQUIRE(librustzcash_sapling_spend_sig(n.ask.data(), n.ar.data(), p["sighash"].data(), p["spend_sig"].data()));

    Bytes address = n.d;
    address.insert(address.end(), n.pkd.begin(), n.pkd.end());
    int64_t balance = value;
    for (int k = 0; k < 2; ++k) {
        const auto suffix = std::to_string(k);
        const auto& esk = k ? n.ask : n.nsk;
        const auto& r = k ? n.rcm : n.ar;
        const uint64_t amount = 40 + 5*k;
        balance -= amount;
        BOOST_REQUIRE(librustzcash_sapling_output_proof(ctx.get(), esk.data(), address.data(), r.data(),
            amount, p["cv"+suffix].data(), p["proof"+suffix].data()));
        BOOST_REQUIRE(librustzcash_sapling_compute_cm(n.d.data(), n.pkd.data(), amount, r.data(), p["cm"+suffix].data()));
        BOOST_REQUIRE(librustzcash_sapling_ka_derivepublic(n.d.data(), esk.data(), p["epk"+suffix].data()));
    }
    p["balance"] = LittleEndian(uint64_t(balance));
    BOOST_REQUIRE(librustzcash_sapling_binding_sig(ctx.get(), balance, p["sighash"].data(), p["binding_sig"].data()));
    return p;
}

std::string FirstFailure(const Payment& p)
{
    std::unique_ptr<void, void(*)(void*)> ctx(librustzcash_sapling_verification_ctx_init(),
                                              librustzcash_sapling_verification_ctx_free);
    auto data = [&](const std::string& key) { return p.at(key).data(); };
    if (!librustzcash_sapling_check_spend(ctx.get(), data("cv"), data("anchor"), data("mark"),
        data("rk"), data("spend_proof"), data("spend_sig"), data("sighash"))) return "spend";
    for (const std::string suffix : {"0", "1"}) {
        if (!librustzcash_sapling_check_output(ctx.get(), data("cv"+suffix), data("cm"+suffix),
            data("epk"+suffix), data("proof"+suffix))) return "output";
    }
    if (!librustzcash_sapling_final_check(ctx.get(), ReadLE64(data("balance")), data("binding_sig"),
                                          data("sighash"))) return "final";
    return "";
}

UniValue Damage(const std::vector<Payment>& payments, int i)
{
    static const char* fields[] = {"cv", "anchor", "mark", "rk", "spend_proof", "spend_sig",
                                   "cm0", "epk1", "proof0", "balance", "binding_sig", "sighash"};
    const int index = i % 10;
    const std::string field = fields[i % 12];
    const int byte = i / 12;
    const int mask = 1 << (i % 8);
    Payment changed = payments.at(index);
    changed.at(field).at(byte) ^= mask;
    const auto first = FirstFailure(changed);
    BOOST_REQUIRE_MESSAGE(!first.empty(), "damaged row " << i << " passed");
    UniValue spec(UniValue::VOBJ);
    spec.pushKV("payment", index);
    spec.pushKV("field", field);
    spec.pushKV("byte", byte);
    spec.pushKV("mask", mask);
    spec.pushKV("first", first);
    return Row("damaged", {spec});
}
} // namespace

BOOST_FIXTURE_TEST_SUITE(rust_answers_tests, SaplingTestingSetup)

static void MakeTable()
{
    SaplingTestingSetup setup;
    std::vector<NoteInputs> notes;
    auto rows = FixedRows(notes);
    std::vector<Payment> payments;
    for (int i = 0; i < 10; ++i) {
        payments.push_back(Prove(notes.at(i+1), i));
        BOOST_REQUIRE_EQUAL(FirstFailure(payments.back()), "");
        UniValue fields(UniValue::VOBJ);
        for (const auto& item : payments.back()) fields.pushKV(item.first, HexStr(item.second));
        rows.push_back(Row("payments", {fields}));
    }
    for (int i = 0; i < 30; ++i) rows.push_back(Damage(payments, i));
    std::cout << "[\n";
    for (size_t i = 0; i < rows.size(); ++i) std::cout << (i ? ",\n" : "") << rows[i].write();
    std::cout << "\n]\n";
}

// A suite filter in Boost enables even disabled children. Register this
// case lazily so a normal suite run only contains the comparison.
struct TableGenerator : boost::unit_test::test_unit_generator {
    mutable bool added{false};
    boost::unit_test::test_unit* next() const override
    {
        using namespace boost::unit_test::runtime_config;
        const auto& filters = get<std::vector<std::string>>(btrt_run_filters);
        if (added || std::find(filters.begin(), filters.end(), "rust_answers_tests/make_table") == filters.end())
            return nullptr;
        added = true;
        return BOOST_TEST_CASE_NAME(&MakeTable, "make_table");
    }
};

static boost::unit_test::ut_detail::auto_test_unit_registrar tableRegistration(
    boost::shared_ptr<boost::unit_test::test_unit_generator>(new TableGenerator),
    *boost::unit_test::disabled());

BOOST_AUTO_TEST_CASE(compare_table)
{
    const auto& raw = json_tests::rust_answers;
    BOOST_CHECK_LT(sizeof(raw), 200000U);
    const auto table = read_json(std::string(std::begin(raw), std::end(raw)));
    std::vector<NoteInputs> notes;
    const auto fixed = FixedRows(notes);
    std::map<std::string, int> expected{{"payments", 10}, {"damaged", 30}}, counts;
    for (const auto& row : fixed) ++expected[row[0].get_str()];
    std::vector<Payment> payments;
    size_t i = 0;
    for (const auto& row : table.getValues()) {
        BOOST_REQUIRE_MESSAGE(row.isArray() && row[0].isStr(), "invalid row " << i);
        const auto name = row[0].get_str();
        BOOST_TEST_CONTEXT(name << " row " << i) {
            BOOST_REQUIRE_MESSAGE(expected.count(name), "unknown function");
            ++counts[name];
            if (i < fixed.size()) {
                BOOST_CHECK_MESSAGE(row.write() == fixed[i].write(), "unexpected answer for " << fixed[i][0].get_str());
            } else if (i < fixed.size() + 10) {
                BOOST_REQUIRE(name == "payments" && row.size() == 2 && row[1].isObject());
                BOOST_REQUIRE_EQUAL(row[1].size(), sizes.size());
                Payment p;
                for (const auto& field : sizes) {
                    const auto hex = row[1][field.first].get_str();
                    BOOST_REQUIRE(IsHex(hex) && hex.size() == 2 * field.second);
                    p[field.first] = ParseHex(hex);
                }
                BOOST_CHECK_EQUAL(FirstFailure(p), "");
                payments.push_back(std::move(p));
            } else {
                BOOST_REQUIRE(i < fixed.size() + 40);
                BOOST_CHECK_MESSAGE(row.write() == Damage(payments, i - fixed.size() - 10).write(),
                                    "unexpected damage or first failure");
            }
        }
        ++i;
    }
    for (const auto& entry : expected) {
        BOOST_CHECK_MESSAGE(counts[entry.first] == entry.second, entry.first << " wrong row count");
    }
}

// Tests of the review. They go the other way: they take the inputs out of the
// table, and they mix and damage the stored payments in more ways.
namespace {
UniValue StoredTable()
{
    const auto& raw = json_tests::rust_answers;
    return read_json(std::string(std::begin(raw), std::end(raw)));
}

Bytes StoredBytes(const UniValue& row, size_t i, size_t size)
{
    const Bytes out = ParseHex(row[i].get_str());
    BOOST_REQUIRE_EQUAL(out.size(), size);
    return out;
}

std::vector<Payment> StoredPayments()
{
    std::vector<Payment> out;
    const UniValue table = StoredTable();
    for (const auto& row : table.getValues()) {
        if (row[0].get_str() != "payments") continue;
        Payment p;
        for (const auto& field : sizes) {
            p[field.first] = ParseHex(row[1][field.first].get_str());
            BOOST_REQUIRE_EQUAL(p[field.first].size(), field.second);
        }
        out.push_back(p);
    }
    BOOST_REQUIRE_EQUAL(out.size(), 10U);
    return out;
}

class Verifier
{
    std::unique_ptr<void, void (*)(void*)> ctx{librustzcash_sapling_verification_ctx_init(),
                                               librustzcash_sapling_verification_ctx_free};
public:
    bool Spend(const Payment& p)
    {
        return librustzcash_sapling_check_spend(ctx.get(), p.at("cv").data(), p.at("anchor").data(),
            p.at("mark").data(), p.at("rk").data(), p.at("spend_proof").data(),
            p.at("spend_sig").data(), p.at("sighash").data());
    }
    bool Output(const Payment& p, const std::string& k)
    {
        return librustzcash_sapling_check_output(ctx.get(), p.at("cv" + k).data(), p.at("cm" + k).data(),
            p.at("epk" + k).data(), p.at("proof" + k).data());
    }
    bool Final(const Payment& p, int64_t balance)
    {
        return librustzcash_sapling_final_check(ctx.get(), balance, p.at("binding_sig").data(), p.at("sighash").data());
    }
};

bool Valid(const Payment& p) { return FirstFailure(p).empty(); }
} // namespace

// Only functions that return true or false are called with bytes of the table.
BOOST_AUTO_TEST_CASE(review_stored_inputs_give_stored_answers)
{
    std::map<std::string, std::pair<int, int>> seen; // good, refused
    std::set<std::string> rows;
    int skipped = 0;
    const UniValue table = StoredTable();
    for (const auto& row : table.getValues()) {
        const std::string name = row[0].get_str();
        BOOST_CHECK_MESSAGE(rows.insert(row.write()).second, "row twice: " << name);
        Bytes out(32);
        bool ok;
        size_t at; // place of the bool in the row
        if (name == "check_diversifier") {
            at = 2;
            ok = librustzcash_check_diversifier(StoredBytes(row, 1, 11).data());
        } else if (name == "ivk_to_pkd") {
            at = 3;
            ok = librustzcash_ivk_to_pkd(StoredBytes(row, 1, 32).data(), StoredBytes(row, 2, 11).data(), out.data());
        } else if (name == "sapling_ka_agree") {
            at = 3;
            ok = librustzcash_sapling_ka_agree(StoredBytes(row, 1, 32).data(), StoredBytes(row, 2, 32).data(), out.data());
        } else if (name == "sapling_ka_derivepublic") {
            at = 3;
            ok = librustzcash_sapling_ka_derivepublic(StoredBytes(row, 1, 11).data(), StoredBytes(row, 2, 32).data(), out.data());
        } else if (name == "sapling_compute_cm") {
            at = 5;
            ok = librustzcash_sapling_compute_cm(StoredBytes(row, 1, 11).data(), StoredBytes(row, 2, 32).data(),
                ReadLE64(StoredBytes(row, 3, 8).data()), StoredBytes(row, 4, 32).data(), out.data());
        } else if (name == "sapling_compute_nf") {
            at = 8;
            ok = librustzcash_sapling_compute_nf(StoredBytes(row, 1, 11).data(), StoredBytes(row, 2, 32).data(),
                ReadLE64(StoredBytes(row, 3, 8).data()), StoredBytes(row, 4, 32).data(), StoredBytes(row, 5, 32).data(),
                StoredBytes(row, 6, 32).data(), ReadLE64(StoredBytes(row, 7, 8).data()), out.data());
        } else {
            if (name == "zip32_xfvk_address") skipped += row[2].get_str() != row[4].get_str();
            continue;
        }
        BOOST_CHECK_MESSAGE(ok == row[at].get_bool(), name << " gives another answer");
        if (name != "check_diversifier") {
            BOOST_CHECK_MESSAGE(row[at + 1].get_str() == (ok ? HexStr(out) : ""), name << " gives other bytes");
        }
        ++(ok ? seen[name].first : seen[name].second);
    }
    BOOST_CHECK_GT(skipped, 0);
    BOOST_CHECK_GE(seen["check_diversifier"].second, 10);
    seen.erase("check_diversifier");
    BOOST_CHECK_EQUAL(seen.size(), 5U);
    for (const auto& entry : seen) {
        BOOST_CHECK_MESSAGE(entry.second.first == 20 && entry.second.second == 5, entry.first << " row count");
    }
}

BOOST_AUTO_TEST_CASE(review_every_byte_of_a_payment_counts)
{
    const Payment good = StoredPayments()[0];
    BOOST_REQUIRE(Valid(good));
    int n = 0;
    for (const auto& field : good) {
        for (size_t i = 0; i < field.second.size(); ++i) {
            Payment p = good;
            p[field.first][i] ^= 1 << (n++ % 8);
            BOOST_CHECK_MESSAGE(!Valid(p), field.first << " byte " << i << " does not count");
        }
        for (const unsigned char fill : {0x00, 0xff}) {
            Payment p = good;
            p[field.first].assign(field.second.size(), fill);
            BOOST_CHECK_MESSAGE(!Valid(p), field.first << " filled with " << int(fill));
        }
    }
    BOOST_CHECK(Valid(good));
}

BOOST_AUTO_TEST_CASE(review_mixed_payments_are_refused)
{
    const auto all = StoredPayments();
    for (size_t i = 0; i < all.size(); ++i) {
        const Payment& a = all[i];
        const Payment& b = all[(i + 1) % all.size()];
        BOOST_CHECK(Valid(a));
        // each field alone out of another good payment
        for (const auto& field : b) {
            Payment p = a;
            p[field.first] = field.second;
            BOOST_CHECK_MESSAGE(!Valid(p), field.first << " taken from another payment");
        }
        // the parts of the two outputs exchanged
        for (const std::string part : {"cv", "cm", "epk", "proof"}) {
            Payment p = a;
            std::swap(p[part + "0"], p[part + "1"]);
            BOOST_CHECK_MESSAGE(!Valid(p), part << " of the other output");
        }
    }
}

BOOST_AUTO_TEST_CASE(review_sum_must_fit)
{
    for (const Payment& p : StoredPayments()) {
        const int64_t balance = ReadLE64(p.at("balance").data());
        BOOST_CHECK_GT(balance, 0);
        {
            // the order of the parts does not matter
            Verifier v;
            BOOST_CHECK(v.Output(p, "1") && v.Output(p, "0") && v.Spend(p));
            BOOST_CHECK(v.Final(p, balance));
            for (const int64_t wrong : {balance + 1, balance - 1, -balance, int64_t(0),
                                        std::numeric_limits<int64_t>::max(), std::numeric_limits<int64_t>::min()}) {
                BOOST_CHECK_MESSAGE(!v.Final(p, wrong), "balance " << wrong);
            }
        }
        {
            Verifier v; // nothing at all
            BOOST_CHECK(!v.Final(p, balance));
        }
        {
            Verifier v; // an output left out
            BOOST_CHECK(v.Spend(p) && v.Output(p, "0"));
            BOOST_CHECK(!v.Final(p, balance));
        }
        {
            Verifier v; // the spend counted twice
            BOOST_CHECK(v.Spend(p) && v.Spend(p) && v.Output(p, "0") && v.Output(p, "1"));
            BOOST_CHECK(!v.Final(p, balance));
        }
        {
            Verifier v; // no spend
            BOOST_CHECK(v.Output(p, "0") && v.Output(p, "1"));
            BOOST_CHECK(!v.Final(p, balance));
        }
    }
}

// The stored child keys must fit together: the child of the spending key, seen
// as a viewing key, is the child of the viewing key. The same for addresses.
BOOST_AUTO_TEST_CASE(review_stored_keys_fit_together)
{
    int children = 0, addresses = 0;
    std::map<std::string, std::string> views; // parent and index, child as a viewing key
    const UniValue table = StoredTable();
    for (const auto& row : table.getValues()) {
        const std::string name = row[0].get_str();
        const auto view = [](const Bytes& bytes) {
            libzcash::SaplingExtendedSpendingKey xsk;
            CDataStream(bytes, SER_NETWORK, PROTOCOL_VERSION) >> xsk;
            CDataStream out(SER_NETWORK, PROTOCOL_VERSION);
            out << xsk.ToXFVK();
            return HexStr(Bytes(out.begin(), out.end()));
        };
        if (name == "zip32_xsk_derive") {
            views[view(StoredBytes(row, 1, ZIP32_XSK_SIZE)) + row[2].get_str()] = view(StoredBytes(row, 3, ZIP32_XSK_SIZE));
        } else if (name == "zip32_xfvk_derive") {
            const auto it = views.find(row[1].get_str() + row[2].get_str());
            BOOST_REQUIRE_MESSAGE(it != views.end(), "no spending key for this viewing key");
            if (!row[3].get_bool()) continue;
            BOOST_CHECK_EQUAL(it->second, row[4].get_str());
            ++children;
        } else if (name == "zip32_xfvk_address") {
            libzcash::SaplingExtendedFullViewingKey xfvk;
            CDataStream(StoredBytes(row, 1, ZIP32_XFVK_SIZE), SER_NETWORK, PROTOCOL_VERSION) >> xfvk;
            const Bytes address = StoredBytes(row, 5, 43);
            const uint256 ivk = xfvk.fvk.in_viewing_key();
            Bytes pkd(32);
            BOOST_REQUIRE(librustzcash_ivk_to_pkd(ivk.begin(), address.data(), pkd.data()));
            BOOST_CHECK(std::equal(pkd.begin(), pkd.end(), address.begin() + 11));
            ++addresses;
        }
    }
    BOOST_CHECK_EQUAL(children, 10);
    BOOST_CHECK_EQUAL(addresses, 20);
}

// The same number written in a second way, and points of a small order.
BOOST_AUTO_TEST_CASE(review_other_spellings_are_refused)
{
    // The order of the Jubjub base field and the order of its prime subgroup.
    const auto field = UintToArith256(uint256S("73eda753299d7d483339d80809a1d80553bda402fffe5bfeffffffff00000001"));
    const auto group = UintToArith256(uint256S("0e7db4ea6533afa906673b0101343b00a6682093ccc81082d0970e5ed6f72cb7"));
    const auto bytes = [](const arith_uint256& n) {
        const uint256 u = ArithToUint256(n);
        return Bytes(u.begin(), u.end());
    };
    const std::vector<Bytes> points{
        bytes(1),         // the neutral point
        bytes(field - 1), // order 2
        bytes(0),         // order 4
        bytes(field + 1), // the neutral point, not reduced
    };
    for (const Payment& good : StoredPayments()) {
        BOOST_REQUIRE(Valid(good));
        const auto refusedPlus = [&](const std::string& name, size_t at, const arith_uint256& order) {
            Payment p = good;
            const auto start = p[name].begin() + at;
            const auto number = UintToArith256(uint256(Bytes(start, start + 32)));
            BOOST_REQUIRE(number < order);
            const Bytes other = bytes(number + order);
            std::copy(other.begin(), other.end(), start);
            BOOST_CHECK_MESSAGE(!Valid(p), name << " not reduced");
        };
        for (const std::string name : {"anchor", "cm0", "cm1"}) refusedPlus(name, 0, field);
        for (const std::string name : {"spend_sig", "binding_sig"}) refusedPlus(name, 32, group);
        for (const std::string name : {"cv", "rk", "cv0", "epk0", "cv1", "epk1"}) {
            for (const Bytes& point : points) {
                Payment p = good;
                p[name] = point;
                BOOST_CHECK_MESSAGE(!Valid(p), name << " with a point of a small order");
            }
        }
    }
}

// A node checks payments in several threads. No answer may depend on it.
BOOST_AUTO_TEST_CASE(review_threads_give_the_same_answers)
{
    const auto payments = StoredPayments();
    std::vector<std::string> first(4 * payments.size());
    std::vector<std::thread> threads;
    for (size_t t = 0; t < 4; ++t) {
        threads.emplace_back([&, t] {
            for (size_t i = 0; i < payments.size(); ++i) {
                Payment p = payments[i];
                if ((i + t) % 2) p["binding_sig"][0] ^= 1;
                first[t * payments.size() + i] = FirstFailure(p);
            }
        });
    }
    for (auto& thread : threads) thread.join();
    for (size_t t = 0; t < 4; ++t) {
        for (size_t i = 0; i < payments.size(); ++i) {
            BOOST_CHECK_EQUAL(first[t * payments.size() + i], (i + t) % 2 ? "final" : "");
        }
    }
}

// The stored scalars again with plain long division, without the Rust code.
BOOST_AUTO_TEST_CASE(review_scalars_by_plain_arithmetic)
{
    const auto group = UintToArith256(uint256S("0e7db4ea6533afa906673b0101343b00a6682093ccc81082d0970e5ed6f72cb7"));
    int n = 0;
    const UniValue table = StoredTable();
    for (const auto& row : table.getValues()) {
        if (row[0].get_str() != "to_scalar") continue;
        const Bytes wide = StoredBytes(row, 1, 64);
        arith_uint256 rest;
        for (int bit = 511; bit >= 0; --bit) {
            rest <<= 1;
            if (wide[bit / 8] >> (bit % 8) & 1) rest += 1;
            if (rest >= group) rest -= group;
        }
        BOOST_CHECK_EQUAL(HexStr(ArithToUint256(rest)), row[2].get_str());
        ++n;
    }
    BOOST_CHECK_EQUAL(n, 20);
}

// The receiver must find the secret that the sender stored, and the classes of
// the wallet must give the stored commitments and marks, or refuse as stored.
BOOST_AUTO_TEST_CASE(review_receiver_and_wallet_agree_with_the_table)
{
    int secrets = 0, commitments = 0, marks = 0, refused = 0;
    Bytes ivk, secret;
    const auto note = [](const UniValue& row) {
        diversifier_t d;
        const Bytes bytes = StoredBytes(row, 1, d.size());
        std::copy(bytes.begin(), bytes.end(), d.begin());
        return libzcash::SaplingNote(d, uint256(StoredBytes(row, 2, 32)), ReadLE64(StoredBytes(row, 3, 8).data()),
                                     uint256(StoredBytes(row, 4, 32)));
    };
    const UniValue table = StoredTable();
    for (const auto& row : table.getValues()) {
        const std::string name = row[0].get_str();
        if (name == "ivk_to_pkd") {
            ivk = StoredBytes(row, 1, 32);
        } else if (name == "sapling_ka_agree") {
            secret = row[3].get_bool() ? StoredBytes(row, 4, 32) : Bytes();
        } else if (name == "sapling_ka_derivepublic" && row[3].get_bool()) {
            Bytes found(32);
            BOOST_REQUIRE(librustzcash_sapling_ka_agree(StoredBytes(row, 4, 32).data(), ivk.data(), found.data()));
            BOOST_CHECK_EQUAL(HexStr(found), HexStr(secret));
            ++secrets;
        } else if (name == "sapling_compute_cm") {
            const auto cm = note(row).cmu();
            BOOST_CHECK_EQUAL(bool(cm), row[5].get_bool());
            BOOST_CHECK_EQUAL(cm ? HexStr(*cm) : "", row[6].get_str());
            ++(cm ? commitments : refused);
        } else if (name == "sapling_compute_nf") {
            const libzcash::SaplingFullViewingKey key(uint256(StoredBytes(row, 5, 32)), uint256(StoredBytes(row, 6, 32)), uint256());
            const auto mark = note(row).nullifier(key, ReadLE64(StoredBytes(row, 7, 8).data()));
            BOOST_CHECK_EQUAL(bool(mark), row[8].get_bool());
            BOOST_CHECK_EQUAL(mark ? HexStr(*mark) : "", row[9].get_str());
            ++(mark ? marks : refused);
        }
    }
    BOOST_CHECK_EQUAL(secrets, 20);
    BOOST_CHECK_EQUAL(commitments, 20);
    BOOST_CHECK_EQUAL(marks, 20);
    BOOST_CHECK_EQUAL(refused, 10);
}

BOOST_AUTO_TEST_SUITE_END()
