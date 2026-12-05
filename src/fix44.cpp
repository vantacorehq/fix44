#include "fix44.hpp"

#include <cctype>

namespace fix44 {
namespace {

void reject_value(const std::string& v) {
    for (unsigned char c : v) {
        if (c < 0x20 || c > 0x7e) {
            throw Error(Err::Value, "value");
        }
    }
}

std::string checksum_field(unsigned sum) {
    sum %= 256;
    std::string s = "10=";
    s.push_back(static_cast<char>('0' + sum / 100));
    s.push_back(static_cast<char>('0' + (sum / 10) % 10));
    s.push_back(static_cast<char>('0' + sum % 10));
    s.push_back(SOH);
    return s;
}

std::vector<std::string> split(std::string_view wire) {
    if (wire.empty() || wire.back() != SOH) {
        throw Error(Err::Format, "message must end with SOH");
    }
    std::vector<std::string> out;
    std::string cur;
    for (char c : wire) {
        if (c == SOH) {
            if (cur.empty()) {
                throw Error(Err::Format, "empty field");
            }
            if (out.size() >= MAX_FIELDS) {
                throw Error(Err::Length, "too many FIX fields");
            }
            out.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    return out;
}

const std::string* unique_find(const std::vector<Field>& fields, int tag) {
    const std::string* found = nullptr;
    for (const auto& field : fields) {
        if (field.tag != tag) {
            continue;
        }
        if (found != nullptr) {
            throw Error(Err::Format, "duplicate tag " + std::to_string(tag));
        }
        found = &field.value;
    }
    return found;
}

Field parse_field(const std::string& raw) {
    auto eq = raw.find('=');
    if (eq == std::string::npos || eq == 0) {
        throw Error(Err::Format, "tag");
    }
    if (raw[0] == '0' || eq > 6) {
        throw Error(Err::Format, "tag");
    }
    int tag = 0;
    for (size_t i = 0; i < eq; ++i) {
        if (!std::isdigit(static_cast<unsigned char>(raw[i]))) {
            throw Error(Err::Format, "tag");
        }
        tag = tag * 10 + (raw[i] - '0');
        if (tag > 100000) {
            throw Error(Err::Format, "tag");
        }
    }
    if (tag == 0) {
        throw Error(Err::Format, "tag");
    }
    std::string value = raw.substr(eq + 1);
    reject_value(value);
    return Field{tag, std::move(value)};
}

bool positive_int(const std::string& s) {
    if (s.empty() || s.size() > 18 || s[0] == '0') {
        return false;
    }
    for (char c : s) {
        if (!std::isdigit(static_cast<unsigned char>(c))) {
            return false;
        }
    }
    return true;
}

bool price_text(const std::string& s) {
    if (s.empty() || s.size() > 32 || s.front() == '.' || s.back() == '.') {
        return false;
    }
    bool dot = false;
    bool nonzero = false;
    for (char c : s) {
        if (c == '.') {
            if (dot) {
                return false;
            }
            dot = true;
        } else if (std::isdigit(static_cast<unsigned char>(c))) {
            if (c != '0') {
                nonzero = true;
            }
        } else {
            return false;
        }
    }
    if (!nonzero) {
        return false;
    }
    return !(s[0] == '0' && s.size() > 1 && s[1] != '.');
}

}  // namespace

std::string encode(const std::vector<Field>& body) {
    if (body.size() > MAX_FIELDS) {
        throw Error(Err::Length, "too many FIX fields");
    }
    std::string payload;
    payload.reserve(body.size() * 16);
    for (const auto& f : body) {
        if (f.tag == 8 || f.tag == 9 || f.tag == 10 || f.tag <= 0 || f.tag > 100000) {
            throw Error(Err::Format, "tag reserved or bad");
        }
        const std::size_t tag_bytes = std::to_string(f.tag).size();
        constexpr std::size_t framing_reserve = 64;
        if (payload.size() > MAX_MESSAGE_BYTES - framing_reserve
            || f.value.size() > MAX_MESSAGE_BYTES - framing_reserve - payload.size()
            || tag_bytes + 2 > MAX_MESSAGE_BYTES - framing_reserve - payload.size() - f.value.size()) {
            throw Error(Err::Length, "message too large");
        }
        reject_value(f.value);
        payload += std::to_string(f.tag);
        payload.push_back('=');
        payload += f.value;
        payload.push_back(SOH);
    }
    std::string msg = "8=FIX.4.4";
    msg.push_back(SOH);
    msg += "9=";
    msg += std::to_string(payload.size());
    msg.push_back(SOH);
    msg += payload;
    unsigned sum = 0;
    for (unsigned char c : msg) {
        sum += c;
    }
    msg += checksum_field(sum);
    return msg;
}

std::vector<Field> decode(std::string_view wire) {
    if (wire.size() > MAX_MESSAGE_BYTES) {
        throw Error(Err::Length, "message too large");
    }
    auto raw = split(wire);
    if (raw.size() < 3) {
        throw Error(Err::Format, "too short");
    }
    std::vector<Field> fields;
    fields.reserve(raw.size());
    for (const auto& r : raw) {
        fields.push_back(parse_field(r));
    }
    if (fields.front().tag != 8 || fields.front().value != "FIX.4.4") {
        throw Error(Err::Format, "BeginString");
    }
    if (fields[1].tag != 9) {
        throw Error(Err::Format, "BodyLength");
    }
    if (fields.back().tag != 10 || fields.back().value.size() != 3) {
        throw Error(Err::Format, "CheckSum");
    }
    for (size_t i = 2; i + 1 < fields.size(); ++i) {
        if (fields[i].tag == 8 || fields[i].tag == 9 || fields[i].tag == 10) {
            throw Error(Err::Format, "reserved framing tag in body");
        }
    }
    auto last = wire.rfind(SOH, wire.size() - 2);
    if (last == std::string_view::npos) {
        throw Error(Err::Format, "tail");
    }
    size_t check_at = last + 1;
    unsigned sum = 0;
    for (size_t i = 0; i < check_at; ++i) {
        sum += static_cast<unsigned char>(wire[i]);
    }
    sum %= 256;
    unsigned got = 0;
    for (char c : fields.back().value) {
        if (!std::isdigit(static_cast<unsigned char>(c))) {
            throw Error(Err::Checksum, "digits");
        }
        got = got * 10u + static_cast<unsigned>(c - '0');
    }
    if (got != sum) {
        throw Error(Err::Checksum, "mismatch");
    }
    auto second = wire.find(SOH);
    auto third = wire.find(SOH, second + 1);
    if (second == std::string_view::npos || third == std::string_view::npos) {
        throw Error(Err::Format, "header");
    }
    size_t body = check_at - (third + 1);
    if (fields[1].value != std::to_string(body)) {
        throw Error(Err::Length, "mismatch");
    }
    return fields;
}

const std::string* find(const std::vector<Field>& fields, int tag) {
    for (const auto& f : fields) {
        if (f.tag == tag) {
            return &f.value;
        }
    }
    return nullptr;
}

void require_header(const std::vector<Field>& fields) {
    auto need = [&](int tag) {
        auto* v = unique_find(fields, tag);
        if (v == nullptr || v->empty()) {
            throw Error(Err::Required, std::to_string(tag));
        }
        return v;
    };
    need(35);
    need(49);
    need(56);
    if (!positive_int(*need(34))) {
        throw Error(Err::Value, "MsgSeqNum");
    }
    need(52);
}

void require_new_order(const std::vector<Field>& fields) {
    require_header(fields);
    auto* mt = unique_find(fields, 35);
    if (mt == nullptr || *mt != "D") {
        throw Error(Err::Value, "MsgType");
    }
    auto need = [&](int tag) {
        auto* v = unique_find(fields, tag);
        if (v == nullptr || v->empty()) {
            throw Error(Err::Required, std::to_string(tag));
        }
        return *v;
    };
    auto id = need(11);
    if (id.size() > 64) {
        throw Error(Err::Value, "ClOrdID");
    }
    auto sym = need(55);
    if (sym.size() > 32) {
        throw Error(Err::Value, "Symbol");
    }
    for (char c : sym) {
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '_' || c == '-')) {
            throw Error(Err::Value, "Symbol");
        }
    }
    auto side = need(54);
    if (side != "1" && side != "2") {
        throw Error(Err::Value, "Side");
    }
    if (!positive_int(need(38))) {
        throw Error(Err::Value, "OrderQty");
    }
    auto typ = need(40);
    if (typ == "2") {
        if (!price_text(need(44))) {
            throw Error(Err::Value, "Price");
        }
    } else if (typ == "1") {
        if (unique_find(fields, 44) != nullptr) {
            throw Error(Err::Value, "market with price");
        }
    } else {
        throw Error(Err::Value, "OrdType");
    }
}

std::vector<Party> parties(const std::vector<Field>& fields) {
    size_t count_index = fields.size();
    for (size_t i = 0; i < fields.size(); ++i) {
        if (fields[i].tag == 453) {
            if (count_index != fields.size()) {
                throw Error(Err::Format, "duplicate NoPartyIDs");
            }
            count_index = i;
        }
    }

    auto is_party_component = [](int tag) {
        return tag == 448 || tag == 447 || tag == 452;
    };
    if (count_index == fields.size()) {
        for (const auto& field : fields) {
            if (is_party_component(field.tag)) {
                throw Error(Err::Format, "party fields without NoPartyIDs");
            }
        }
        return {};
    }

    const std::string& count = fields[count_index].value;
    if (count == "0") {
        for (size_t i = 0; i < fields.size(); ++i) {
            if (i != count_index && is_party_component(fields[i].tag)) {
                throw Error(Err::Format, "party fields with zero NoPartyIDs");
            }
        }
        return {};
    }
    if (!positive_int(count)) {
        throw Error(Err::Value, "NoPartyIDs");
    }
    size_t n = 0;
    for (char ch : count) {
        if (n > 102) {
            throw Error(Err::Value, "NoPartyIDs");
        }
        n = n * 10 + static_cast<size_t>(ch - '0');
        if (n > 1024) {
            throw Error(Err::Value, "NoPartyIDs");
        }
    }
    if (n > (fields.size() - (count_index + 1)) / 3) {
        throw Error(Err::Format, "party group short");
    }
    const size_t group_end = count_index + 1 + n * 3;
    for (size_t i = 0; i < fields.size(); ++i) {
        if ((i < count_index || i >= group_end) &&
            (fields[i].tag == 453 || is_party_component(fields[i].tag))) {
            throw Error(Err::Format, "orphan or duplicate party group field");
        }
    }

    std::vector<Party> out;
    out.reserve(n);
    for (size_t k = 0; k < n; ++k) {
        const auto& id = fields[count_index + 1 + k * 3];
        const auto& source = fields[count_index + 2 + k * 3];
        const auto& role = fields[count_index + 3 + k * 3];
        if (id.tag != 448 || source.tag != 447 || role.tag != 452) {
            throw Error(Err::Format, "party group");
        }
        if (id.value.empty() || source.value.size() != 1 || !positive_int(role.value)) {
            throw Error(Err::Value, "party");
        }
        int role_value = 0;
        for (char ch : role.value) {
            const int digit = ch - '0';
            if (role_value > (2147483647 - digit) / 10) {
                throw Error(Err::Value, "party");
            }
            role_value = role_value * 10 + digit;
        }
        out.push_back(Party{id.value, source.value[0], role_value});
    }
    return out;
}

}  // namespace fix44
