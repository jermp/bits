#include "common.hpp"
#include "include/integer_codes.hpp"
#include "include/streaming_bit_vector.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <numeric>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace {

std::string make_filename() {
    static uint64_t counter = 0;
    return "streaming_bit_vector_test_" + std::to_string(++counter) + ".bin";
}

struct temp_file {
    explicit temp_file(std::string path) : path(std::move(path)) {}
    ~temp_file() { std::remove(path.c_str()); }
    std::string path;
};

void write_raw_file(std::string const& path, uint64_t num_bits, uint64_t num_words,
                    std::vector<uint64_t> const& payload, size_t prefix_bytes = 0) {
    std::ofstream out(path, std::ios::binary);
    REQUIRE(out.good());
    for (size_t i = 0; i < prefix_bytes; ++i) {
        char b = static_cast<char>(i + 1);
        out.write(&b, 1);
    }
    out.write(reinterpret_cast<char const*>(&num_bits), sizeof(uint64_t));
    out.write(reinterpret_cast<char const*>(&num_words), sizeof(uint64_t));
    if (!payload.empty()) {
        out.write(reinterpret_cast<char const*>(payload.data()),
                  static_cast<std::streamsize>(payload.size() * sizeof(uint64_t)));
    }
    REQUIRE(out.good());
}

void write_bv_file(std::string const& path, bit_vector const& bv, size_t prefix_bytes = 0) {
    std::vector<uint64_t> payload(bv.data().begin(), bv.data().end());
    write_raw_file(path, bv.num_bits(), static_cast<uint64_t>(payload.size()), payload,
                   prefix_bytes);
}

void write_short_file(std::string const& path, size_t size) {
    std::ofstream out(path, std::ios::binary);
    REQUIRE(out.good());
    std::vector<char> data(size, static_cast<char>(0x5a));
    if (!data.empty()) out.write(data.data(), static_cast<std::streamsize>(data.size()));
    REQUIRE(out.good());
}

bit_vector make_random_bv(uint64_t num_bits, uint64_t seed) {
    std::mt19937_64 rng(seed);
    bit_vector::builder builder;
    for (uint64_t i = 0; i < num_bits;) {
        const uint64_t len = std::min<uint64_t>(64, num_bits - i);
        uint64_t bits = rng();
        if (len < 64) bits &= (uint64_t(1) << len) - 1;
        builder.append_bits(bits, len);
        i += len;
    }
    bit_vector bv;
    builder.build(bv);
    return bv;
}

void require_same_bits(bit_vector const& got, bit_vector const& expected) {
    REQUIRE(got.num_bits() == expected.num_bits());
    for (uint64_t i = 0; i < expected.num_bits(); ++i) {
        REQUIRE_MESSAGE(got.get(i) == expected.get(i),
                        "bit mismatch at position " << i << " of " << expected.num_bits());
    }
}

void require_ctor_throws(std::string const& path, std::streamoff skip = 0,
                         size_t chunk_size_bytes = 64 * 1024 * 1024) {
    bool threw = false;
    try {
        streaming_bit_vector sbv(std::ifstream(path, std::ios::binary), skip, chunk_size_bytes);
    } catch (std::runtime_error const&) { threw = true; }
    REQUIRE(threw);
}

struct test_record {
    uint64_t query_id = 0;
    std::vector<uint32_t> colors;
};

std::vector<uint32_t> sample_colors(uint32_t num_colors, uint64_t size, std::mt19937_64& rng) {
    std::vector<uint32_t> colors(num_colors);
    std::iota(colors.begin(), colors.end(), 0);
    std::shuffle(colors.begin(), colors.end(), rng);
    colors.resize(static_cast<size_t>(size));
    std::sort(colors.begin(), colors.end());
    return colors;
}

std::vector<test_record> make_records(uint32_t num_colors, uint64_t num_random_records,
                                      uint64_t seed) {
    std::mt19937_64 rng(seed);
    std::vector<test_record> records;
    uint64_t query_id = 0;

    auto add_record = [&](std::vector<uint32_t> colors) {
        test_record rec;
        rec.query_id = query_id++;
        rec.colors = std::move(colors);
        records.push_back(std::move(rec));
    };

    const uint64_t sparse_limit = num_colors / 4;
    const uint64_t dense_limit = (3 * num_colors) / 4;
    std::vector<uint64_t> sizes = {0,
                                   1,
                                   2,
                                   sparse_limit > 0 ? sparse_limit - 1 : 0,
                                   sparse_limit,
                                   sparse_limit + 1,
                                   dense_limit > 0 ? dense_limit - 1 : 0,
                                   dense_limit,
                                   dense_limit + 1,
                                   num_colors - 1,
                                   num_colors};
    std::sort(sizes.begin(), sizes.end());
    sizes.erase(std::unique(sizes.begin(), sizes.end()), sizes.end());

    for (uint64_t size : sizes) {
        if (size > num_colors) continue;
        // first colors, last colors, and a random subset
        std::vector<uint32_t> first(static_cast<size_t>(size));
        std::iota(first.begin(), first.end(), 0);
        add_record(first);

        std::vector<uint32_t> last(static_cast<size_t>(size));
        for (uint64_t i = 0; i < size; ++i)
            last[static_cast<size_t>(i)] = static_cast<uint32_t>(num_colors - size + i);
        add_record(last);

        add_record(sample_colors(num_colors, size, rng));
    }

    // Bitmap records whose set bits fall on word boundaries and at the last color.
    for (uint64_t size : {sparse_limit, dense_limit > 0 ? dense_limit - 1 : 0}) {
        if (size == 0 || size > num_colors) continue;
        if (!(size >= sparse_limit && size < dense_limit)) continue;
        std::vector<uint32_t> colors;
        for (uint32_t c :
             {uint32_t(0), uint32_t(63), uint32_t(64), uint32_t(127), uint32_t(128), uint32_t(191),
              uint32_t(192), uint32_t(255), uint32_t(256), static_cast<uint32_t>(num_colors - 1)}) {
            if (c < num_colors) colors.push_back(c);
        }
        std::sort(colors.begin(), colors.end());
        colors.erase(std::unique(colors.begin(), colors.end()), colors.end());
        for (uint32_t c = 0; colors.size() < size && c < num_colors; ++c) {
            if (!std::binary_search(colors.begin(), colors.end(), c)) {
                colors.push_back(c);
                std::sort(colors.begin(), colors.end());
            }
        }
        add_record(colors);
    }

    std::uniform_int_distribution<uint64_t> size_distr(0, num_colors);
    for (uint64_t i = 0; i < num_random_records; ++i) {
        add_record(sample_colors(num_colors, size_distr(rng), rng));
    }
    return records;
}

bit_vector encode_records(std::vector<test_record> const& records, uint32_t num_colors) {
    bit_vector::builder builder;
    uint64_t prev_query_id = 0;
    for (auto const& rec : records) {
        util::write_delta(builder, rec.query_id - prev_query_id);
        prev_query_id = rec.query_id;

        const uint64_t cs_size = rec.colors.size();
        util::write_delta(builder, cs_size);

        if (cs_size == 0) {
            continue;
        } else if (cs_size < num_colors / 4) {
            util::write_delta(builder, rec.colors[0]);
            for (uint64_t i = 1; i < cs_size; ++i) {
                util::write_delta(builder, rec.colors[i] - rec.colors[i - 1] - 1);
            }
        } else if (cs_size < (3 * num_colors) / 4) {
            uint64_t idx = 0;
            for (uint32_t c = 0; c < num_colors; ++c) {
                const bool present = idx < cs_size && rec.colors[idx] == c;
                builder.push_back(present);
                if (present) ++idx;
            }
            assert(idx == cs_size);
        } else {
            std::vector<uint32_t> omitted;
            uint64_t idx = 0;
            for (uint32_t c = 0; c < num_colors; ++c) {
                if (idx < cs_size && rec.colors[idx] == c) {
                    ++idx;
                } else {
                    omitted.push_back(c);
                }
            }
            assert(idx == cs_size);
            assert(omitted.size() == num_colors - cs_size);
            uint64_t prev = 0;
            for (size_t i = 0; i < omitted.size(); ++i) {
                const uint64_t delta = i == 0 ? omitted[i] : omitted[i] - prev - 1;
                util::write_delta(builder, delta);
                prev = omitted[i];
            }
        }
    }
    bit_vector bv;
    builder.build(bv);
    return bv;
}

std::vector<test_record> decode_records(streaming_bit_vector::iterator& it, uint32_t num_colors) {
    std::vector<test_record> out;
    uint64_t prev_query_id = 0;
    while (!it.eof()) {
        const uint64_t qdelta = util::read_delta(it);
        const uint64_t cs_size = util::read_delta(it);

        test_record rec;
        rec.query_id = prev_query_id + qdelta;
        prev_query_id = rec.query_id;

        if (cs_size == 0) {
        } else if (cs_size < num_colors / 4) {
            uint32_t prev_val = static_cast<uint32_t>(util::read_delta(it));
            rec.colors.push_back(prev_val);
            for (uint64_t i = 1; i < cs_size; ++i) {
                const uint32_t val = static_cast<uint32_t>(util::read_delta(it) + prev_val + 1);
                rec.colors.push_back(val);
                prev_val = val;
            }
        } else if (cs_size < (3 * num_colors) / 4) {
            const uint64_t init_pos = it.position();
            for (uint64_t i = 0; i < cs_size; ++i) {
                rec.colors.push_back(static_cast<uint32_t>(it.next() - init_pos));
            }
            it.skip_to(init_pos + num_colors);
        } else {
            const uint64_t size = num_colors - cs_size;
            uint32_t curr = 0;
            uint32_t next = 0;
            for (uint64_t i = 0; i < size; ++i) {
                next += static_cast<uint32_t>(util::read_delta(it));
                while (curr < next) {
                    rec.colors.push_back(curr);
                    curr++;
                }
                curr = next + 1;
                ++next;
            }
            while (curr < num_colors) {
                rec.colors.push_back(curr);
                curr++;
            }
        }
        out.push_back(std::move(rec));
    }
    return out;
}

}  // namespace

TEST_CASE("streaming_bit_vector::take at word and chunk boundaries") {
    const uint64_t num_bits = 64 * 70 + 37;
    const bit_vector bv = make_random_bv(num_bits, 42);
    temp_file file(make_filename());
    write_bv_file(file.path, bv);

    const std::vector<uint64_t> lengths = {0, 1, 31, 32, 63, 64};
    for (size_t chunk_size_bytes : {size_t(1), size_t(8), size_t(24), size_t(1024)}) {
        streaming_bit_vector sbv(std::ifstream(file.path, std::ios::binary), 0, chunk_size_bytes);
        auto it = sbv.begin();

        for (uint64_t w = 0; w * 64 < num_bits; ++w) {
            const int64_t base = static_cast<int64_t>(w * 64);
            for (int64_t delta = -2; delta <= 2; ++delta) {
                const int64_t signed_pos = base + delta;
                if (signed_pos < 0 || static_cast<uint64_t>(signed_pos) > num_bits) continue;
                const uint64_t pos = static_cast<uint64_t>(signed_pos);
                for (uint64_t len : lengths) {
                    if (len > num_bits - pos) continue;
                    it.skip_to(pos);
                    const uint64_t got = it.take(len);
                    const uint64_t expected = len == 0 ? 0 : bv.get_bits(pos, len);
                    REQUIRE_MESSAGE(got == expected, "chunk=" << chunk_size_bytes << " pos=" << pos
                                                              << " len=" << len << " got=" << got
                                                              << " expected=" << expected);
                    REQUIRE(it.position() == pos + len);
                }
            }
        }

        // Exact end: take(0) is allowed.
        it.skip_to(num_bits);
        REQUIRE(it.eof());
        REQUIRE(it.take(0) == 0);
        REQUIRE(it.position() == num_bits);

        // Global skip_to outside the current window.
        it.skip_to(10);
        REQUIRE(it.position() == 10);
        REQUIRE(!it.eof());

        // Sequential mixed-length take across the whole payload.
        it.skip_to(0);
        const std::vector<uint64_t> pattern = {1, 7, 13, 31, 32, 63, 64};
        uint64_t pos = 0;
        size_t pi = 0;
        while (pos < num_bits) {
            uint64_t len = pattern[pi++ % pattern.size()];
            if (len > num_bits - pos) len = num_bits - pos;
            const uint64_t got = it.take(len);
            REQUIRE(got == bv.get_bits(pos, len));
            pos += len;
            REQUIRE(it.position() == pos);
        }
        REQUIRE(it.eof());
    }
}

TEST_CASE("streaming_bit_vector::read_delta and skip offsets") {
    std::vector<uint64_t> values = {0,
                                    1,
                                    2,
                                    3,
                                    4,
                                    5,
                                    7,
                                    8,
                                    15,
                                    16,
                                    31,
                                    32,
                                    63,
                                    64,
                                    65,
                                    127,
                                    128,
                                    255,
                                    256,
                                    1023,
                                    1024,
                                    65535,
                                    65536,
                                    (uint64_t(1) << 31) - 1,
                                    uint64_t(1) << 31,
                                    (uint64_t(1) << 32) - 1,
                                    uint64_t(1) << 32,
                                    (uint64_t(1) << 40) + 12345};
    std::mt19937_64 rng(7);
    for (int i = 0; i < 200; ++i) { values.push_back(rng() % (uint64_t(1) << 32)); }

    bit_vector::builder builder;
    for (uint64_t x : values) util::write_delta(builder, x);
    bit_vector bv;
    builder.build(bv);

    for (size_t prefix_bytes : {size_t(0), size_t(8), size_t(12)}) {
        temp_file file(make_filename());
        write_bv_file(file.path, bv, prefix_bytes);
        for (size_t chunk_size_bytes :
             {size_t(1), size_t(3), size_t(8), size_t(24), size_t(64), size_t(1024)}) {
            streaming_bit_vector sbv(std::ifstream(file.path, std::ios::binary),
                                     static_cast<std::streamoff>(prefix_bytes), chunk_size_bytes);
            auto it = sbv.begin();
            for (size_t i = 0; i < values.size(); ++i) {
                const uint64_t got = util::read_delta(it);
                REQUIRE_MESSAGE(got == values[i],
                                "prefix=" << prefix_bytes << " chunk=" << chunk_size_bytes << " i="
                                          << i << " got=" << got << " expected=" << values[i]);
            }
            REQUIRE(it.position() == bv.num_bits());
            REQUIRE(it.eof());
            REQUIRE_THROWS_AS(util::read_delta(it), std::runtime_error);
        }
    }
}

TEST_CASE("streaming_bit_vector::next, skip_zeros, position, skip_to") {
    const uint64_t num_bits = 1300;
    const std::vector<uint64_t> ones = {0,   1,   63,  64,  65,  127, 128, 190,  191,
                                        192, 255, 256, 511, 512, 700, 999, 1024, 1299};
    bit_vector::builder builder(num_bits, false);
    for (uint64_t p : ones) builder.set(p);
    // Set all padding bits beyond num_bits to 1: they must be ignored.
    builder.data().back() |= ~uint64_t(0) << (num_bits % 64);
    bit_vector bv;
    builder.build(bv);

    temp_file file(make_filename());
    write_bv_file(file.path, bv);

    for (size_t chunk_size_bytes : {size_t(1), size_t(8), size_t(24), size_t(1024)}) {
        streaming_bit_vector sbv(std::ifstream(file.path, std::ios::binary), 0, chunk_size_bytes);
        auto it = sbv.begin();

        REQUIRE(it.position() == 0);
        REQUIRE(!it.eof());
        for (uint64_t expected : ones) {
            const uint64_t got = it.next();
            REQUIRE_MESSAGE(got == expected, "chunk=" << chunk_size_bytes << " got=" << got
                                                      << " expected=" << expected);
            REQUIRE(it.position() == expected + 1);
        }
        REQUIRE(it.position() == num_bits);
        REQUIRE(it.eof());
        REQUIRE_THROWS_AS(it.next(), std::runtime_error);
        REQUIRE_THROWS_AS(it.skip_zeros(), std::runtime_error);

        it.skip_to(0);
        for (uint64_t expected : ones) {
            const uint64_t old_pos = it.position();
            const uint64_t skipped = it.skip_zeros();
            REQUIRE(skipped == expected - old_pos);
            REQUIRE(it.position() == expected + 1);
        }
        REQUIRE(it.eof());

        // Forward and backward skips across windows with global positions.
        it.skip_to(1024);
        REQUIRE(it.next() == 1024);
        it.skip_to(64);
        REQUIRE(it.next() == 64);
        it.skip_to(128);
        REQUIRE(it.next() == 128);
        it.skip_to(129);
        REQUIRE(it.next() == 190);
        it.skip_to(999);
        REQUIRE(it.next() == 999);
        it.skip_to(1000);
        REQUIRE(it.next() == 1024);
        it.skip_to(1025);
        REQUIRE(it.next() == 1299);
        it.skip_to(1300);
        REQUIRE(it.eof());
        REQUIRE(it.position() == num_bits);
        it.skip_to(1300);
        it.skip_to(0);
        REQUIRE(it.position() == 0);
    }

    // Padding-only set bits after num_bits must not be returned.
    {
        bit_vector::builder padding_builder(70, false);
        padding_builder.set(69);
        padding_builder.data()[1] |= ~uint64_t(0) << (70 % 64);
        bit_vector padding_bv;
        padding_builder.build(padding_bv);
        temp_file padding_file(make_filename());
        write_bv_file(padding_file.path, padding_bv);
        for (size_t chunk_size_bytes : {size_t(1), size_t(8)}) {
            streaming_bit_vector sbv(std::ifstream(padding_file.path, std::ios::binary), 0,
                                     chunk_size_bytes);
            auto it = sbv.begin();
            REQUIRE(it.next() == 69);
            REQUIRE_THROWS_AS(it.next(), std::runtime_error);
        }
    }

    // All-zero payload: no set bit exists.
    {
        bit_vector::builder zero_builder(100, false);
        bit_vector zero_bv;
        zero_builder.build(zero_bv);
        temp_file zero_file(make_filename());
        write_bv_file(zero_file.path, zero_bv);
        streaming_bit_vector sbv(std::ifstream(zero_file.path, std::ios::binary), 0, 8);
        auto it = sbv.begin();
        REQUIRE_THROWS_AS(it.next(), std::runtime_error);
        REQUIRE_THROWS_AS(it.skip_zeros(), std::runtime_error);
        REQUIRE(it.position() == 0);
    }
}

TEST_CASE("streaming_bit_vector::span") {
    const uint64_t num_bits = 5000;
    const bit_vector bv = make_random_bv(num_bits, 123);
    temp_file file(make_filename());
    write_bv_file(file.path, bv);

    const std::vector<uint64_t> pattern = {0, 1, 63, 64, 65, 130, 7, 257, 1000, 0, 64, 64, 333};
    for (size_t chunk_size_bytes :
         {size_t(1), size_t(2), size_t(3), size_t(4), size_t(8), size_t(16), size_t(24), size_t(32),
          size_t(64), size_t(128), size_t(1024)}) {
        streaming_bit_vector sbv(std::ifstream(file.path, std::ios::binary), 0, chunk_size_bytes);
        auto it = sbv.begin();

        // span of length 0 yields an empty bit_vector and does not advance.
        {
            bit_vector empty;
            it.span(empty, 0);
            REQUIRE(empty.num_bits() == 0);
            REQUIRE(it.position() == 0);
            REQUIRE(!it.eof());
        }

        uint64_t pos = 0;
        size_t pi = 0;
        while (!it.eof()) {
            uint64_t len = pattern[pi++ % pattern.size()];
            if (len > num_bits - pos) len = num_bits - pos;
            bit_vector out;
            it.span(out, len);
            REQUIRE(out.num_bits() == len);
            for (uint64_t i = 0; i < len; ++i) {
                REQUIRE_MESSAGE(out.get(i) == bv.get(pos + i),
                                "chunk=" << chunk_size_bytes << " pos=" << (pos + i));
            }
            pos += len;
            REQUIRE(it.position() == pos);
        }
        REQUIRE(pos == num_bits);
        REQUIRE(it.position() == num_bits);
        REQUIRE(it.eof());
    }
}

TEST_CASE("streaming_bit_vector::empty stream") {
    for (size_t prefix_bytes : {size_t(0), size_t(8)}) {
        temp_file file(make_filename());
        write_raw_file(file.path, 0, 0, {}, prefix_bytes);
        for (size_t chunk_size_bytes : {size_t(1), size_t(1024)}) {
            streaming_bit_vector sbv(std::ifstream(file.path, std::ios::binary),
                                     static_cast<std::streamoff>(prefix_bytes), chunk_size_bytes);
            auto it = sbv.begin();
            REQUIRE(it.eof());
            REQUIRE(it.position() == 0);
            it.skip_to(0);
            REQUIRE(it.position() == 0);
            REQUIRE(it.take(0) == 0);
            REQUIRE(it.position() == 0);
            REQUIRE_THROWS_AS(util::read_delta(it), std::runtime_error);
            REQUIRE_THROWS_AS(it.next(), std::runtime_error);
            REQUIRE_THROWS_AS(it.skip_zeros(), std::runtime_error);

            bit_vector bv;
            it.span(bv, 0);
            REQUIRE(bv.num_bits() == 0);

            uint64_t records = 0;
            while (!it.eof()) {
                util::read_delta(it);
                ++records;
            }
            REQUIRE(records == 0);
        }
    }
}

TEST_CASE("streaming_bit_vector::header and payload errors") {
    // Truncated headers.
    for (size_t size : {size_t(0), size_t(1), size_t(7), size_t(8), size_t(15)}) {
        temp_file file(make_filename());
        write_short_file(file.path, size);
        require_ctor_throws(file.path);
    }

    // Skip past the end of the file.
    {
        temp_file file(make_filename());
        write_raw_file(file.path, 0, 0, {});
        require_ctor_throws(file.path, 100);
    }

    // Inconsistent header: fewer words than needed for num_bits.
    {
        temp_file file(make_filename());
        write_raw_file(file.path, 128, 1, {0});
        require_ctor_throws(file.path);
        write_raw_file(file.path, 1, 0, {});
        require_ctor_throws(file.path);
        write_raw_file(file.path, 64, 0, {});
        require_ctor_throws(file.path);
    }

    // Extra trailing words beyond words_for(num_bits) are allowed and ignored.
    {
        const uint64_t word = 0x0123456789abcdefULL;
        temp_file file(make_filename());
        write_raw_file(file.path, 64, 2, {word, ~uint64_t(0)});
        streaming_bit_vector sbv(std::ifstream(file.path, std::ios::binary), 0, 8);
        auto it = sbv.begin();
        REQUIRE(!it.eof());
        REQUIRE(it.take(64) == word);
        REQUIRE(it.eof());
    }

    // Truncated payload: header claims two words, only one is present.
    // A one-word window succeeds on the first word and fails on the second;
    // a larger window requests both words at once and fails on the first read.
    {
        temp_file file(make_filename());
        write_raw_file(file.path, 128, 2, {0});
        streaming_bit_vector sbv(std::ifstream(file.path, std::ios::binary), 0, 8);
        auto it = sbv.begin();
        REQUIRE(it.take(64) == 0);
        REQUIRE_THROWS_AS(it.take(64), std::runtime_error);
    }
    {
        temp_file file(make_filename());
        write_raw_file(file.path, 128, 2, {0});
        streaming_bit_vector sbv(std::ifstream(file.path, std::ios::binary), 0, 64);
        auto it = sbv.begin();
        REQUIRE_THROWS_AS(it.take(64), std::runtime_error);
    }

    // Partial last word in the file.
    {
        temp_file file(make_filename());
        std::ofstream out(file.path, std::ios::binary);
        const uint64_t num_bits = 64;
        const uint64_t num_words = 1;
        out.write(reinterpret_cast<char const*>(&num_bits), sizeof(uint64_t));
        out.write(reinterpret_cast<char const*>(&num_words), sizeof(uint64_t));
        const uint32_t partial = 0x12345678;
        out.write(reinterpret_cast<char const*>(&partial), sizeof(partial));
        out.close();
        streaming_bit_vector sbv(std::ifstream(file.path, std::ios::binary), 0, 8);
        auto it = sbv.begin();
        REQUIRE_THROWS_AS(it.take(64), std::runtime_error);
    }
}

TEST_CASE("streaming_bit_vector::iterator API") {
    const uint64_t num_bits = 64 * 70 + 37;
    const bit_vector bv = make_random_bv(num_bits, 2024);
    temp_file file(make_filename());
    write_bv_file(file.path, bv);

    for (size_t chunk_size_bytes : {size_t(1), size_t(8), size_t(24), size_t(1024)}) {
        streaming_bit_vector sbv(std::ifstream(file.path, std::ios::binary), 0, chunk_size_bytes);
        REQUIRE(sbv.num_bits() == num_bits);

        auto it = sbv.begin();
        auto it2 = sbv.get_iterator_at(0);
        REQUIRE(it.position() == 0);
        REQUIRE(it2.position() == 0);

        // operator* and operator++
        for (uint64_t i = 0; i < 512; ++i) {
            REQUIRE(*it == (bv.get(i) != 0));
            ++it;
            REQUIRE(it.position() == i + 1);
        }

        // get/get_bits mirror bit_vector and do not move the top-level cursor.
        for (uint64_t pos : {uint64_t(0), uint64_t(1), uint64_t(63), uint64_t(64), uint64_t(65),
                             num_bits - 64, num_bits - 1}) {
            REQUIRE(sbv.get(pos) == bv.get(pos));
            for (uint64_t len : {uint64_t(0), uint64_t(1), uint64_t(31), uint64_t(32), uint64_t(63),
                                 uint64_t(64)}) {
                if (pos + len > num_bits) continue;
                REQUIRE(sbv.get_bits(pos, len) == bv.get_bits(pos, len));
            }
        }
        REQUIRE(sbv.get_bits(num_bits, 0) == 0);
        REQUIRE(it.position() == 512);

        // Sequential take across chunk boundaries through iterator::take.
        it.skip_to(0);
        uint64_t pos = 0;
        const std::vector<uint64_t> pattern = {1, 7, 13, 31, 32, 63, 64};
        size_t pi = 0;
        while (pos < num_bits) {
            uint64_t len = pattern[pi++ % pattern.size()];
            if (len > num_bits - pos) len = num_bits - pos;
            REQUIRE(it.take(len) == bv.get_bits(pos, len));
            pos += len;
            REQUIRE(it.position() == pos);
        }
        REQUIRE(it.eof());

        // Exact-end skip_to.
        it.skip_to(num_bits);
        REQUIRE(it.position() == num_bits);
        REQUIRE(it.eof());
        REQUIRE_THROWS_AS(it.next(), std::runtime_error);

        // Independent iterators sharing the streaming window.
        auto a = sbv.get_iterator_at(10);
        auto b = sbv.get_iterator_at(1000);
        REQUIRE(a.take(37) == bv.get_bits(10, 37));
        REQUIRE(b.take(53) == bv.get_bits(1000, 53));
        REQUIRE(a.position() == 47);
        REQUIRE(b.position() == 1053);
        REQUIRE(a.take(17) == bv.get_bits(47, 17));
        REQUIRE(b.position() == 1053);
    }
}

TEST_CASE("streaming_bit_vector::iterator scanning and util reuse") {
    const uint64_t num_bits = 2400;
    const std::vector<uint64_t> ones = {0,    1,    63,   64,   65,   127, 128, 190,
                                        191,  192,  255,  256,  511,  512, 700, 999,
                                        1024, 1299, 1300, 1500, 2000, 2399};
    bit_vector::builder builder(num_bits, false);
    for (uint64_t p : ones) builder.set(p);
    bit_vector sparse;
    builder.build(sparse);
    temp_file sparse_file(make_filename());
    write_bv_file(sparse_file.path, sparse);

    for (size_t chunk_size_bytes : {size_t(1), size_t(8), size_t(24), size_t(1024)}) {
        streaming_bit_vector sbv(std::ifstream(sparse_file.path, std::ios::binary), 0,
                                 chunk_size_bytes);
        auto it = sbv.begin();

        for (uint64_t expected : ones) {
            REQUIRE(it.next() == expected);
            REQUIRE(it.position() == expected + 1);
        }
        REQUIRE(it.eof());
        REQUIRE_THROWS_AS(it.next(), std::runtime_error);

        it.skip_to(0);
        for (uint64_t expected : ones) {
            const uint64_t old_pos = it.position();
            REQUIRE(it.skip_zeros() == expected - old_pos);
            REQUIRE(it.position() == expected + 1);
        }
        REQUIRE_THROWS_AS(it.skip_zeros(), std::runtime_error);

        for (size_t i = 0; i < ones.size(); ++i) {
            REQUIRE(it.prev(ones[i]) == ones[i]);
            if (i > 0) {
                if (ones[i] > ones[i - 1] + 1) { REQUIRE(it.prev(ones[i] - 1) == ones[i - 1]); }
                REQUIRE(it.prev(ones[i - 1]) == ones[i - 1]);
            }
        }
        REQUIRE(it.position() == ones.back() + 1);
    }

    // util::read_delta through streaming_bit_vector::iterator.
    const std::vector<uint64_t> values = {0,
                                          1,
                                          2,
                                          3,
                                          7,
                                          8,
                                          15,
                                          16,
                                          31,
                                          32,
                                          63,
                                          64,
                                          127,
                                          128,
                                          (uint64_t(1) << 31) - 1,
                                          uint64_t(1) << 31,
                                          (uint64_t(1) << 32) - 1,
                                          uint64_t(1) << 32,
                                          (uint64_t(1) << 40) + 123};
    bit_vector::builder delta_builder;
    for (uint64_t x : values) util::write_delta(delta_builder, x);
    bit_vector delta_bv;
    delta_builder.build(delta_bv);
    temp_file delta_file(make_filename());
    write_bv_file(delta_file.path, delta_bv);

    for (size_t chunk_size_bytes : {size_t(1), size_t(8), size_t(24), size_t(1024)}) {
        streaming_bit_vector sbv(std::ifstream(delta_file.path, std::ios::binary), 0,
                                 chunk_size_bytes);
        auto it = sbv.begin();
        for (size_t i = 0; i < values.size(); ++i) {
            const uint64_t got = util::read_delta(it);
            REQUIRE_MESSAGE(got == values[i],
                            "chunk=" << chunk_size_bytes << " i=" << i << " got=" << got);
        }
        REQUIRE(it.position() == delta_bv.num_bits());
        REQUIRE(it.eof());
        REQUIRE_THROWS_AS(util::read_delta(it), std::runtime_error);
    }
}

TEST_CASE("streaming_bit_vector::move") {
    const uint64_t num_bits = 1024;
    const bit_vector bv = make_random_bv(num_bits, 99);
    temp_file file(make_filename());
    write_bv_file(file.path, bv);

    streaming_bit_vector source(std::ifstream(file.path, std::ios::binary), 0, 24);
    {
        auto it = source.begin();
        REQUIRE(it.take(13) == bv.get_bits(0, 13));  // loads a window
    }
    streaming_bit_vector moved(std::move(source));
    auto moved_it = moved.begin();
    moved_it.skip_to(64);
    REQUIRE(moved_it.take(37) == bv.get_bits(64, 37));
    REQUIRE(moved_it.position() == 101);
    REQUIRE(moved.begin().take(13) == bv.get_bits(0, 13));

    streaming_bit_vector source2(std::ifstream(file.path, std::ios::binary), 0, 24);
    {
        auto it = source2.begin();
        REQUIRE(it.take(13) == bv.get_bits(0, 13));  // loads a window
    }
    streaming_bit_vector target(std::ifstream(file.path, std::ios::binary), 0, 24);
    target = std::move(source2);
    auto target_it = target.begin();
    target_it.skip_to(100);
    REQUIRE(target_it.take(13) == bv.get_bits(100, 13));
    REQUIRE(target_it.position() == 113);
    REQUIRE(target.begin().take(13) == bv.get_bits(0, 13));
}

TEST_CASE("streaming_bit_vector::decoder-shaped integration") {
    const std::vector<size_t> chunk_sizes = {1, 2, 3, 4, 8, 16, 24, 32, 64, 128, 1024};
    for (uint32_t num_colors : {uint32_t(37), uint32_t(300)}) {
        const uint64_t num_records = num_colors == 37 ? 3000 : 2000;
        const std::vector<test_record> records =
            make_records(num_colors, num_records, 0xC0FFEE + num_colors);
        const bit_vector encoded = encode_records(records, num_colors);

        temp_file file(make_filename());
        write_bv_file(file.path, encoded, 12);

        for (size_t chunk_size_bytes : chunk_sizes) {
            streaming_bit_vector sbv(std::ifstream(file.path, std::ios::binary), 12,
                                     chunk_size_bytes);
            auto it = sbv.begin();
            const std::vector<test_record> decoded = decode_records(it, num_colors);
            REQUIRE(it.position() == encoded.num_bits());
            REQUIRE(it.eof());
            REQUIRE(decoded.size() == records.size());
            for (size_t i = 0; i < records.size(); ++i) {
                REQUIRE_MESSAGE(decoded[i].query_id == records[i].query_id,
                                "num_colors=" << num_colors << " chunk=" << chunk_size_bytes
                                              << " record=" << i);
                REQUIRE_MESSAGE(decoded[i].colors == records[i].colors,
                                "num_colors=" << num_colors << " chunk=" << chunk_size_bytes
                                              << " record=" << i);
            }
        }
    }
}
