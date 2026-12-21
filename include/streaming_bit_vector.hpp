#pragma once

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <fstream>
#include <stdexcept>
#include <utility>

#include "bit_vector.hpp"
#include "util.hpp"

namespace bits {

class streaming_bit_vector {
public:
    struct iterator {
        iterator() : m_sbv(nullptr), m_pos(0) {}

        iterator(streaming_bit_vector* sbv, uint64_t pos = 0) : m_sbv(sbv), m_pos(0) {
            assert(sbv != nullptr);
            skip_to(pos);
        }

        void skip_to(uint64_t pos) {
            assert(pos <= m_sbv->m_num_bits);
            m_pos = pos;
        }

        bool operator*() const { return m_sbv->get(m_pos) != 0; }

        void operator++() { ++m_pos; }

        uint64_t take(uint64_t l) {
            assert(l <= 64);
            if (l == 0) return 0;
            assert(m_pos <= m_sbv->m_num_bits && l <= m_sbv->m_num_bits - m_pos);

            m_sbv->ensure_iterator_at(m_pos);
            const uint64_t available = m_sbv->window_bits() - m_sbv->local_pos(m_pos);
            if (l <= available) {
                const uint64_t result = m_sbv->m_it.take(l);
                m_pos += l;
                return result;
            }

            // A window has at least 64 bits and l <= 64, so at most two windows are needed.
            const uint64_t first = m_sbv->m_it.take(available);
            m_pos += available;
            m_sbv->ensure_iterator_at(m_pos);
            const uint64_t second = m_sbv->m_it.take(l - available);
            m_pos += l - available;
            return first | (second << available);
        }

        uint64_t next() {
            const uint64_t found = find_next_set_bit();
            m_pos = found + 1;
            return found;
        }

        uint64_t prev(uint64_t pos) {
            assert(pos < m_sbv->m_num_bits);
            const uint64_t chunk_words = m_sbv->m_chunk_size_words;
            uint64_t word_idx = pos >> 6;
            uint64_t bit_idx = pos & 63;

            while (true) {
                const uint64_t start_word =
                    (word_idx >= chunk_words - 1) ? word_idx - (chunk_words - 1) : 0;
                m_sbv->load_window(start_word);
                const uint64_t local_word = word_idx - m_sbv->m_window_start_word;
                const uint64_t mask = ~uint64_t(0) >> (63 - bit_idx);

                for (uint64_t offset = 0; offset <= local_word; ++offset) {
                    const uint64_t j = local_word - offset;
                    uint64_t w = m_sbv->m_bv.data()[j];
                    if (offset == 0) w &= mask;
                    if (w != 0) { return m_sbv->window_start_bit() + (j << 6) + util::msbll(w); }
                }
                assert(start_word != 0);
                word_idx = start_word - 1;
                bit_idx = 63;
            }
        }

        uint64_t skip_zeros() {
            const uint64_t old_pos = m_pos;
            return next() - old_pos;
        }

        uint64_t position() const { return m_pos; }

        bool eof() const { return m_pos >= m_sbv->m_num_bits; }

        void span(bit_vector& bv, uint64_t len) {
            bit_vector::builder builder;
            while (len >= 64) {
                builder.append_bits(take(64), 64);
                len -= 64;
            }
            if (len > 0) builder.append_bits(take(len), len);
            builder.build(bv);
        }

    private:
        streaming_bit_vector* m_sbv;
        uint64_t m_pos;

        uint64_t find_next_set_bit() {
            for (uint64_t p = m_pos; p < m_sbv->m_num_bits;) {
                m_sbv->ensure_iterator_at(p);
                const uint64_t local_found = m_sbv->m_it.next();
                if (local_found < m_sbv->window_bits()) {
                    const uint64_t found = m_sbv->window_start_bit() + local_found;
                    if (found < m_sbv->m_num_bits) return found;
                    break;
                }
                // local_found is the sentinel bit: no 1 left in this window.
                p = m_sbv->window_end_bit();
            }
            throw std::runtime_error("bit vector out of range");
        }
    };

    // chunk_size_bytes defaults to 64MB for high-throughput block reads
    explicit streaming_bit_vector(std::ifstream&& stream, const std::streamoff skip = 0,
                                  size_t chunk_size_bytes = 64 * 1024 * 1024)
        : m_stream(std::move(stream))
        , m_chunk_size_words(std::max<size_t>(1, chunk_size_bytes / sizeof(uint64_t))) {
        m_stream.seekg(skip);
        m_stream.read(reinterpret_cast<char*>(&m_num_bits), sizeof(uint64_t));
        m_stream.read(reinterpret_cast<char*>(&m_num_words), sizeof(uint64_t));
        if (!m_stream) throw std::runtime_error("truncated bit-vector header");
        m_payload_offset = m_stream.tellg();
        if (m_payload_offset < 0)
            throw std::runtime_error("cannot determine bit-vector payload offset");
        if (m_num_words < m_num_bits / 64 + (m_num_bits % 64 != 0))
            throw std::runtime_error("inconsistent bit-vector header");
    }

    iterator begin() { return get_iterator_at(0); }

    iterator get_iterator_at(uint64_t pos) { return iterator(this, pos); }

    uint64_t num_bits() const { return m_num_bits; }

    uint64_t get(uint64_t pos) {
        assert(pos < m_num_bits);
        ensure_iterator_at(pos);
        return m_bv.get(local_pos(pos));
    }

    uint64_t get_bits(uint64_t pos, uint64_t len) { return get_iterator_at(pos).take(len); }

    uint64_t get_word64(uint64_t pos) {
        assert(pos < m_num_bits);
        return get_bits(pos, std::min<uint64_t>(64, m_num_bits - pos));
    }

private:
    uint64_t window_start_bit() const { return m_window_start_word << 6; }
    uint64_t window_bits() const { return m_window_words << 6; }
    uint64_t window_end_bit() const { return window_start_bit() + window_bits(); }
    uint64_t local_pos(uint64_t pos) const { return pos - window_start_bit(); }

    bool window_contains_word(uint64_t word_idx) const {
        return m_window_words != 0 && word_idx >= m_window_start_word &&
               word_idx - m_window_start_word < m_window_words;
    }

    void ensure_iterator_at(uint64_t pos) {
        const uint64_t word_idx = pos >> 6;
        assert(word_idx < m_num_words);
        if (!window_contains_word(word_idx)) load_window(word_idx);
        const uint64_t local = local_pos(pos);
        if (!m_it_valid || m_it.position() != local) {
            m_it = m_bv.get_iterator_at(local);
            m_it_valid = true;
        }
    }

    void load_window(const uint64_t start_word) {
        if (start_word >= m_num_words) {
            m_window_start_word = start_word;
            m_window_words = 0;
            m_bv = bit_vector();
            m_it = bit_vector::iterator();
            m_it_valid = false;
            return;
        }

        const uint64_t words_to_read =
            std::min<uint64_t>(m_chunk_size_words, m_num_words - start_word);
        const std::streamoff offset =
            m_payload_offset +
            static_cast<std::streamoff>(start_word) * static_cast<std::streamoff>(sizeof(uint64_t));

        bit_vector::builder builder;
        builder.data().resize(static_cast<size_t>(words_to_read) + 1);
        m_stream.clear();
        m_stream.seekg(offset);
        if (!m_stream) throw std::runtime_error("cannot seek in bit-vector payload");
        m_stream.read(reinterpret_cast<char*>(builder.data().data()),
                      static_cast<std::streamsize>(words_to_read * sizeof(uint64_t)));
        const uint64_t words_read = static_cast<uint64_t>(m_stream.gcount()) / sizeof(uint64_t);
        if (words_read != words_to_read) throw std::runtime_error("truncated bit-vector payload");
        // Sentinel bit at local position words_to_read * 64. It makes
        // bit_vector::iterator::next()/skip_zeros() stop at the window end
        // instead of reading past the window.
        builder.data()[static_cast<size_t>(words_to_read)] = uint64_t(1);
        builder.resize(words_to_read * 64 + 1, false);
        builder.build(m_bv);

        m_window_start_word = start_word;
        m_window_words = words_to_read;
        m_it_valid = false;
    }

    std::ifstream m_stream;
    size_t m_chunk_size_words;  // max(1, chunk_size_bytes / 8)
    bit_vector m_bv;            // current window (payload words + sentinel word)
    bit_vector::iterator m_it;  // iterator over m_bv at the current local position
    bool m_it_valid = false;
    std::streamoff m_payload_offset = 0;  // file offset of payload word 0
    uint64_t m_num_bits = 0;              // total logical bits
    uint64_t m_num_words = 0;             // total payload words
    uint64_t m_window_start_word = 0;     // absolute payload word index of word 0 in the window
    uint64_t m_window_words = 0;  // real payload words in the window (excludes the sentinel)
};

}  // namespace bits
