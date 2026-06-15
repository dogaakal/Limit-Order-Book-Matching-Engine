#include "lob/feed.hpp"

#include <cstdint>
#include <fstream>
#include <ios>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

// Implementation of the CSV feed parser / serializer declared in feed.hpp.
//
// The parser is deliberately hand-rolled: a comma splitter feeding direct
// digit-by-digit integer parsers. std::stringstream and std::stoull pull in
// locale and allocation machinery that dominate the cost of decoding tens of
// millions of tiny rows, so they are kept entirely off the parse path. The
// serializer is not on any timed path (it only runs in the generator), but uses
// the same digit-walking integer formatter to avoid locale-aware iostream
// number formatting and to keep the round-trip exact.

namespace lob {

namespace {

// Parse an unsigned base-10 integer from the whole of `s`. Returns false on an
// empty field or any non-digit character (no leading sign, no whitespace). No
// overflow checking: feed files are trusted, generated input.
bool parse_u64(std::string_view s, std::uint64_t& out) {
    if (s.empty()) {
        return false;
    }
    std::uint64_t v = 0;
    for (const char c : s) {
        if (c < '0' || c > '9') {
            return false;
        }
        v = v * 10 + static_cast<std::uint64_t>(c - '0');
    }
    out = v;
    return true;
}

// Parse a signed base-10 integer (optional leading '-') from the whole of `s`.
bool parse_i64(std::string_view s, std::int64_t& out) {
    if (s.empty()) {
        return false;
    }
    bool negative = false;
    std::size_t i = 0;
    if (s.front() == '-') {
        negative = true;
        i = 1;
        if (s.size() == 1) {
            return false;  // a lone '-'
        }
    }
    std::int64_t v = 0;
    for (; i < s.size(); ++i) {
        const char c = s[i];
        if (c < '0' || c > '9') {
            return false;
        }
        v = v * 10 + (c - '0');
    }
    out = negative ? -v : v;
    return true;
}

// Append the decimal form of an unsigned value to `s` without going through
// iostreams / locales. Writes digits into a small stack buffer back-to-front.
void append_u64(std::string& s, std::uint64_t v) {
    char buf[20];
    char* p = buf + sizeof(buf);
    do {
        *--p = static_cast<char>('0' + v % 10);
        v /= 10;
    } while (v != 0);
    s.append(p, static_cast<std::size_t>(buf + sizeof(buf) - p));
}

// Append the decimal form of a signed value (with '-' when negative).
void append_i64(std::string& s, std::int64_t v) {
    if (v < 0) {
        s.push_back('-');
        // Cast through unsigned so std::int64_t's most-negative value is safe.
        append_u64(s, static_cast<std::uint64_t>(~static_cast<std::uint64_t>(v) + 1));
    } else {
        append_u64(s, static_cast<std::uint64_t>(v));
    }
}

char action_char(FeedAction a) {
    switch (a) {
        case FeedAction::New:    return 'N';
        case FeedAction::Cancel: return 'C';
        case FeedAction::Modify: return 'M';
    }
    return '?';
}

char side_char(Side s) { return s == Side::Buy ? 'B' : 'S'; }
char type_char(OrderType t) { return t == OrderType::Limit ? 'L' : 'M'; }

char tif_char(TimeInForce t) {
    switch (t) {
        case TimeInForce::GTC: return 'G';
        case TimeInForce::IOC: return 'I';
        case TimeInForce::FOK: return 'F';
    }
    return '?';
}

}  // namespace

bool parse_feed_line(std::string_view line, FeedEvent& out) {
    if (!line.empty() && line.back() == '\r') {
        line.remove_suffix(1);  // tolerate CRLF line endings
    }
    if (line.empty()) {
        return false;
    }

    // Split into exactly eight comma-separated fields. The format is fixed-width
    // in columns, so anything other than eight is malformed.
    std::string_view fields[8];
    int n = 0;
    const char* p = line.data();
    const char* const end = p + line.size();
    while (true) {
        if (n >= 8) {
            return false;  // more than eight fields
        }
        const char* const field_start = p;
        while (p < end && *p != ',') {
            ++p;
        }
        fields[n++] = std::string_view(field_start, static_cast<std::size_t>(p - field_start));
        if (p >= end) {
            break;
        }
        ++p;  // step over the comma
    }
    if (n != 8) {
        return false;  // fewer than eight fields
    }

    FeedEvent ev;

    if (!parse_u64(fields[0], ev.seq)) {
        return false;
    }

    if (fields[1].size() != 1) {
        return false;
    }
    switch (fields[1].front()) {
        case 'N': ev.action = FeedAction::New;    break;
        case 'C': ev.action = FeedAction::Cancel; break;
        case 'M': ev.action = FeedAction::Modify; break;
        default:  return false;
    }

    if (!parse_u64(fields[2], ev.order_id)) {
        return false;
    }

    if (fields[3].size() != 1) {
        return false;
    }
    switch (fields[3].front()) {
        case 'B': ev.side = Side::Buy;  break;
        case 'S': ev.side = Side::Sell; break;
        default:  return false;
    }

    if (fields[4].size() != 1) {
        return false;
    }
    switch (fields[4].front()) {
        case 'L': ev.type = OrderType::Limit;  break;
        case 'M': ev.type = OrderType::Market; break;
        default:  return false;
    }

    if (!parse_i64(fields[5], ev.price)) {
        return false;
    }
    if (!parse_u64(fields[6], ev.qty)) {
        return false;
    }

    if (fields[7].size() != 1) {
        return false;
    }
    switch (fields[7].front()) {
        case 'G': ev.tif = TimeInForce::GTC; break;
        case 'I': ev.tif = TimeInForce::IOC; break;
        case 'F': ev.tif = TimeInForce::FOK; break;
        default:  return false;
    }

    out = ev;
    return true;
}

std::vector<FeedEvent> parse_feed(std::string_view text) {
    std::vector<FeedEvent> events;
    // Most rows are ~25-30 bytes; reserve to avoid repeated reallocation on the
    // big files this is built for.
    events.reserve(text.size() / 24 + 1);

    std::size_t pos = 0;
    std::uint64_t line_no = 0;
    while (pos < text.size()) {
        ++line_no;
        std::size_t nl = text.find('\n', pos);
        const std::size_t line_end = (nl == std::string_view::npos) ? text.size() : nl;
        std::string_view line = text.substr(pos, line_end - pos);
        pos = (nl == std::string_view::npos) ? text.size() : nl + 1;

        // Skip blank lines and comment/header lines.
        if (line.empty() || line.front() == '#' ||
            (line.size() == 1 && line.front() == '\r')) {
            continue;
        }

        FeedEvent ev;
        if (!parse_feed_line(line, ev)) {
            std::ostringstream msg;
            msg << "malformed feed line " << line_no << ": \"" << line << '"';
            throw std::runtime_error(msg.str());
        }
        events.push_back(ev);
    }
    return events;
}

std::vector<FeedEvent> load_feed_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("cannot open feed file: " + path);
    }
    // Slurp the whole file into one buffer, then parse from memory.
    std::string contents;
    in.seekg(0, std::ios::end);
    const std::streampos size = in.tellg();
    if (size > 0) {
        contents.resize(static_cast<std::size_t>(size));
        in.seekg(0, std::ios::beg);
        in.read(contents.data(), size);
    }
    return parse_feed(contents);
}

std::string to_csv(const FeedEvent& ev) {
    std::string s;
    s.reserve(40);
    append_u64(s, ev.seq);
    s.push_back(',');
    s.push_back(action_char(ev.action));
    s.push_back(',');
    append_u64(s, ev.order_id);
    s.push_back(',');
    s.push_back(side_char(ev.side));
    s.push_back(',');
    s.push_back(type_char(ev.type));
    s.push_back(',');
    append_i64(s, ev.price);
    s.push_back(',');
    append_u64(s, ev.qty);
    s.push_back(',');
    s.push_back(tif_char(ev.tif));
    return s;
}

void write_feed(const std::vector<FeedEvent>& events, std::ostream& out) {
    out << "#seq,action,order_id,side,type,price,qty,tif\n";

    // Accumulate into a reusable buffer and flush in ~1 MiB blocks: one ostream
    // write per block instead of per row keeps multi-million-row output fast.
    std::string buf;
    buf.reserve(1u << 20);
    for (const FeedEvent& ev : events) {
        append_u64(buf, ev.seq);
        buf.push_back(',');
        buf.push_back(action_char(ev.action));
        buf.push_back(',');
        append_u64(buf, ev.order_id);
        buf.push_back(',');
        buf.push_back(side_char(ev.side));
        buf.push_back(',');
        buf.push_back(type_char(ev.type));
        buf.push_back(',');
        append_i64(buf, ev.price);
        buf.push_back(',');
        append_u64(buf, ev.qty);
        buf.push_back(',');
        buf.push_back(tif_char(ev.tif));
        buf.push_back('\n');

        if (buf.size() >= (1u << 20)) {
            out.write(buf.data(), static_cast<std::streamsize>(buf.size()));
            buf.clear();
        }
    }
    if (!buf.empty()) {
        out.write(buf.data(), static_cast<std::streamsize>(buf.size()));
    }
}

}  // namespace lob
