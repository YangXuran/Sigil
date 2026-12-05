#include "storage/flipper_storage.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "rf/capture.h"
#include "rf/pulses.h"

namespace sigil::storage {
namespace {

namespace fs = std::filesystem;

std::string trim(const std::string& s)
{
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = s.find_last_not_of(" \t\r\n");
    return s.substr(first, last - first + 1);
}

const char* categoryFolderName(Category category)
{
    switch (category) {
        case Category::SubGhz:   return "subghz";
        case Category::Infrared: return "infrared";
        case Category::Nfc:      return "nfc";
        case Category::Nrf24:    return "nrf24";
    }
    return "misc";
}

const char* categoryExtension(Category category)
{
    switch (category) {
        case Category::SubGhz:   return ".sub";
        case Category::Infrared: return ".ir";
        case Category::Nfc:      return ".nfc";
        case Category::Nrf24:    return ".nrf";
    }
    return ".dat";
}

std::string sanitizeStem(const std::string& raw)
{
    std::string out;
    for (char c : raw) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-') {
            out.push_back(c);
        } else if (c == ' ' || c == '/') {
            out.push_back('_');
        }
    }
    return out.empty() ? "Signal" : out;
}

}  // namespace

std::string bytesToSpacedHex(const uint8_t* data, size_t len)
{
    std::string out;
    char buf[4];
    for (size_t i = 0; i < len; ++i) {
        if (i > 0) out.push_back(' ');
        std::snprintf(buf, sizeof buf, "%02X", data[i]);
        out += buf;
    }
    return out;
}

std::vector<uint8_t> parseSpacedHex(const std::string& text)
{
    std::vector<uint8_t> out;
    std::istringstream ss(text);
    std::string tok;
    while (ss >> tok) {
        if (tok == "??") {
            out.push_back(0x00);
            continue;
        }
        char* end = nullptr;
        const unsigned long v = std::strtoul(tok.c_str(), &end, 16);
        if (end != tok.c_str()) {
            out.push_back(static_cast<uint8_t>(v & 0xFFU));
        }
    }
    return out;
}

std::string dataRoot()
{
    if (const char* env = std::getenv("SIGIL_DATA_DIR")) {
        if (*env) return env;
    }
#if defined(__APPLE__)
    return "./saved";
#else
    if (const char* home = std::getenv("HOME")) {
        if (*home) return std::string(home) + "/sigil/saved";
    }
    return "/tmp/sigil/saved";
#endif
}

std::string categoryDir(Category category)
{
    const fs::path dir = fs::path(dataRoot()) / categoryFolderName(category);
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir.string();
}

std::string nextAutoPath(Category category, const std::string& prefix)
{
    const fs::path dir(categoryDir(category));
    const std::string stem = sanitizeStem(prefix);
    const std::string ext  = categoryExtension(category);
    for (int idx = 1; idx <= 999; ++idx) {
        char num[12];
        std::snprintf(num, sizeof num, "_%03d", idx);
        const fs::path candidate = dir / (stem + num + ext);
        if (!fs::exists(candidate)) return candidate.string();
    }
    return (dir / (stem + ext)).string();
}

bool deleteSaved(const std::string& path, std::string& error)
{
    std::error_code ec;
    if (!fs::remove(path, ec)) {
        error = ec ? ec.message() : ("file not found: " + path);
        return false;
    }
    return true;
}

bool saveSubGhz(const SubGhzRecord& record, const std::string& path, std::string& error)
{
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    std::ofstream out(path);
    if (!out) {
        error = "cannot write " + path;
        return false;
    }

    if (!record.raw && record.bits > 0 && record.protocol != "RAW") {
        out << "Filetype: Flipper SubGhz Key File\n";
        out << "Version: 1\n";
        out << "Frequency: " << record.frequency_hz << "\n";
        out << "Preset: FuriHalSubGhzPresetOok650Async\n";
        out << "Protocol: " << record.protocol << "\n";
        out << "Bit: " << record.bits << "\n";
        uint8_t key_bytes[8]{};
        for (int i = 0; i < 8; ++i) {
            key_bytes[7 - i] = static_cast<uint8_t>((record.key >> (i * 8)) & 0xFFU);
        }
        out << "Key: " << bytesToSpacedHex(key_bytes, 8) << "\n";
        out << "TE: " << (record.te_us ? record.te_us : 350U) << "\n";
    } else {
        if (record.pulses.empty()) {
            error = "RAW Sub-GHz signal has no pulses";
            return false;
        }
        out << "Filetype: Flipper SubGhz RAW File\n";
        out << "Version: 1\n";
        out << "Frequency: " << record.frequency_hz << "\n";
        out << "Preset: FuriHalSubGhzPresetOok650Async\n";
        out << "Protocol: RAW\n";
        for (size_t i = 0; i < record.pulses.size(); ++i) {
            if (i % 512 == 0) {
                if (i > 0) out << "\n";
                out << "RAW_Data:";
            }
            const auto& p = record.pulses[i];
            out << ' ' << (p.on ? "" : "-") << p.us;
        }
        out << "\n";
    }
    return out.good();
}

bool loadSubGhz(const std::string& path, SubGhzRecord& record, std::string& error)
{
    record = SubGhzRecord{};
    record.name = fs::path(path).stem().string();

    // Backward compatibility with legacy sigil-capture (.cap)
    if (fs::path(path).extension() == ".cap") {
        Capture cap;
        if (!loadCapture(path, cap, error)) return false;
        record.frequency_hz = cap.freq_hz ? cap.freq_hz : 433'920'000ULL;
        record.te_us        = cap.te_us ? cap.te_us : 350;
        record.protocol     = cap.protocol.empty() ? "RAW" : cap.protocol;
        record.bits         = cap.bits;
        record.key          = cap.value;
        record.pulses       = std::move(cap.pulses);
        record.raw          = (record.bits <= 0 || record.protocol == "RAW" || record.protocol == "unknown");
        return true;
    }

    std::ifstream in(path);
    if (!in) {
        error = "cannot read " + path;
        return false;
    }
    std::string header;
    if (!std::getline(in, header)) {
        error = "empty Sub-GHz file: " + path;
        return false;
    }
    const std::string h = trim(header);
    if (h.rfind("Filetype: Flipper SubGhz", 0) != 0) {
        error = path + " is not a Flipper SubGhz file";
        return false;
    }
    record.raw = (h.find("RAW") != std::string::npos);

    std::string line;
    while (std::getline(in, line)) {
        const std::string t = trim(line);
        if (t.empty() || t[0] == '#') continue;
        const auto colon = t.find(':');
        if (colon == std::string::npos) continue;
        const std::string k = trim(t.substr(0, colon));
        const std::string v = trim(t.substr(colon + 1));

        if (k == "Frequency") {
            record.frequency_hz = std::strtoull(v.c_str(), nullptr, 10);
        } else if (k == "Protocol") {
            record.protocol = v;
            if (v == "RAW") record.raw = true;
        } else if (k == "Bit") {
            record.bits = std::atoi(v.c_str());
        } else if (k == "TE") {
            record.te_us = static_cast<uint32_t>(std::strtoul(v.c_str(), nullptr, 10));
        } else if (k == "Key") {
            const auto bytes = parseSpacedHex(v);
            uint64_t val = 0;
            for (uint8_t b : bytes) val = (val << 8) | b;
            record.key = val;
        } else if (k == "RAW_Data") {
            std::istringstream ss(v);
            long dur = 0;
            while (ss >> dur) {
                if (dur == 0) continue;
                record.pulses.push_back({ dur > 0, static_cast<uint32_t>(std::labs(dur)) });
            }
        }
    }

    if (!record.raw && record.pulses.empty() && record.bits > 0) {
        record.pulses = pulses::encode(record.protocol, record.bits, record.key, record.te_us, 5);
    }
    if (record.pulses.empty()) {
        error = path + " produced no transmittable pulses";
        return false;
    }
    return true;
}

std::string describeSubGhz(const SubGhzRecord& record)
{
    char buf[96];
    const double mhz = record.frequency_hz / 1e6;
    if (!record.raw && record.bits > 0) {
        std::snprintf(buf, sizeof buf, "%.2fM %s %db 0x%llX",
                      mhz, record.protocol.c_str(), record.bits,
                      static_cast<unsigned long long>(record.key));
    } else {
        std::snprintf(buf, sizeof buf, "%.2fM RAW (%zu pulses)", mhz, record.pulses.size());
    }
    return buf;
}

bool saveNfc(const NfcRecord& record, const std::string& path, std::string& error)
{
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    std::ofstream out(path);
    if (!out) {
        error = "cannot write " + path;
        return false;
    }

    out << "Filetype: Flipper NFC device\n";
    out << "Version: 4\n";
    out << "Device type: " << record.device_type << "\n";
    out << "UID: " << bytesToSpacedHex(record.uid.data(), record.uid.size()) << "\n";
    uint8_t atqa_bytes[2] = {
        static_cast<uint8_t>((record.atqa >> 8) & 0xFFU),
        static_cast<uint8_t>(record.atqa & 0xFFU),
    };
    out << "ATQA: " << bytesToSpacedHex(atqa_bytes, 2) << "\n";
    out << "SAK: " << bytesToSpacedHex(&record.sak, 1) << "\n";

    if (record.device_type == "MIFARE Classic" && record.block_count > 0) {
        out << "Mifare Classic type: 1K\n";
        out << "Data format version: 2\n";
        for (size_t b = 0; b < record.block_count && b < record.blocks.size(); ++b) {
            out << "Block " << b << ": " << bytesToSpacedHex(record.blocks[b].data(), 16) << "\n";
        }
    } else if (!record.pages.empty()) {
        out << "Data format version: 2\n";
        out << "Pages total: " << record.pages.size() << "\n";
        for (size_t p = 0; p < record.pages.size(); ++p) {
            out << "Page " << p << ": " << bytesToSpacedHex(record.pages[p].data(), 4) << "\n";
        }
    }
    return out.good();
}

bool loadNfc(const std::string& path, NfcRecord& record, std::string& error)
{
    record = NfcRecord{};
    record.name = fs::path(path).stem().string();

    if (fs::path(path).extension() == ".mfd") {
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            error = "cannot read " + path;
            return false;
        }
        std::vector<uint8_t> raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (raw.size() != 1024) {
            error = path + " is not a 1024-byte MIFARE Classic 1K dump";
            return false;
        }
        record.device_type = "MIFARE Classic";
        record.uid.assign(raw.begin(), raw.begin() + 4);
        record.sak  = raw[5];
        record.atqa = static_cast<uint16_t>((static_cast<uint16_t>(raw[7]) << 8) | raw[6]);
        if (record.atqa == 0) record.atqa = 0x0004;
        if (record.sak == 0) record.sak = 0x08;
        record.block_count = 64;
        for (size_t b = 0; b < 64; ++b) {
            std::copy_n(raw.begin() + static_cast<std::ptrdiff_t>(b * 16), 16, record.blocks[b].begin());
        }
        // Legacy sigil .mfd dumps stored raw masked 00..00 in trailer Key A and put real keys in a sibling .json.
        const fs::path json_path = fs::path(path).replace_extension(".json");
        std::ifstream jin(json_path);
        if (jin) {
            std::string jline;
            while (std::getline(jin, jline)) {
                const auto s_pos = jline.find("\"sector\":");
                const auto k_pos = jline.find("\"key\": \"");
                if (s_pos != std::string::npos && k_pos != std::string::npos) {
                    const int sec = std::atoi(jline.c_str() + s_pos + 9);
                    const std::string khex = jline.substr(k_pos + 8, 12);
                    if (sec >= 0 && sec < 16 && khex.size() == 12) {
                        const uint64_t kval = std::strtoull(khex.c_str(), nullptr, 16);
                        auto& tr = record.blocks[static_cast<size_t>(sec * 4 + 3)];
                        for (size_t i = 0; i < 6; ++i) {
                            tr[i] = static_cast<uint8_t>((kval >> (40 - i * 8)) & 0xFFU);
                        }
                    }
                }
            }
        }
        return true;
    }

    std::ifstream in(path);
    if (!in) {
        error = "cannot read " + path;
        return false;
    }
    std::string header;
    if (!std::getline(in, header) || trim(header) != "Filetype: Flipper NFC device") {
        error = path + " is not a Flipper NFC file";
        return false;
    }

    std::string line;
    while (std::getline(in, line)) {
        const std::string t = trim(line);
        if (t.empty() || t[0] == '#') continue;
        const auto colon = t.find(':');
        if (colon == std::string::npos) continue;
        const std::string k = trim(t.substr(0, colon));
        const std::string v = trim(t.substr(colon + 1));

        if (k == "Device type") {
            record.device_type = v;
        } else if (k == "UID") {
            record.uid = parseSpacedHex(v);
        } else if (k == "ATQA") {
            const auto b = parseSpacedHex(v);
            if (b.size() >= 2) record.atqa = static_cast<uint16_t>((b[0] << 8) | b[1]);
        } else if (k == "SAK") {
            const auto b = parseSpacedHex(v);
            if (!b.empty()) record.sak = b[0];
        } else if (k.rfind("Block ", 0) == 0) {
            const int idx = std::atoi(k.c_str() + 6);
            const auto b  = parseSpacedHex(v);
            if (idx >= 0 && idx < 64 && b.size() == 16) {
                std::copy_n(b.begin(), 16, record.blocks[static_cast<size_t>(idx)].begin());
                record.block_count = std::max(record.block_count, static_cast<size_t>(idx + 1));
            }
        } else if (k.rfind("Page ", 0) == 0) {
            const int idx = std::atoi(k.c_str() + 5);
            const auto b  = parseSpacedHex(v);
            if (idx >= 0 && idx < 512 && b.size() >= 4) {
                if (record.pages.size() <= static_cast<size_t>(idx)) {
                    record.pages.resize(static_cast<size_t>(idx + 1));
                }
                std::copy_n(b.begin(), 4, record.pages[static_cast<size_t>(idx)].begin());
            }
        }
    }
    return !record.uid.empty();
}

std::string describeNfc(const NfcRecord& record)
{
    std::string uid;
    char hex[4];
    for (uint8_t b : record.uid) {
        std::snprintf(hex, sizeof hex, "%02X", b);
        uid += hex;
    }
    if (record.device_type == "MIFARE Classic") {
        return "MFC1K " + uid + " (" + std::to_string(record.block_count) + "/64)";
    }
    if (!record.pages.empty()) {
        return "NTAG " + uid + " (" + std::to_string(record.pages.size()) + "p)";
    }
    return record.device_type + " " + uid;
}

bool saveNrf24(const Nrf24Record& record, const std::string& path, std::string& error)
{
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    std::ofstream out(path);
    if (!out) {
        error = "cannot write " + path;
        return false;
    }
    out << "Filetype: Sigil nRF24 Packet\n";
    out << "Version: 1\n";
    out << "Channel: " << static_cast<unsigned>(record.channel) << "\n";
    out << "Rate: " << record.rate_kbps << "\n";
    out << "CRC: " << static_cast<unsigned>(record.crc_bytes) << "\n";
    out << "Address: " << bytesToSpacedHex(record.address.data(), record.address.size()) << "\n";
    out << "Payload: " << bytesToSpacedHex(record.payload.data(), record.payload.size()) << "\n";
    return out.good();
}

bool loadNrf24(const std::string& path, Nrf24Record& record, std::string& error)
{
    std::ifstream in(path);
    if (!in) {
        error = "cannot read " + path;
        return false;
    }
    std::string header;
    if (!std::getline(in, header) || trim(header) != "Filetype: Sigil nRF24 Packet") {
        error = path + " is not a Sigil nRF24 packet file";
        return false;
    }
    record = Nrf24Record{};
    record.name = fs::path(path).stem().string();
    std::string line;
    while (std::getline(in, line)) {
        const std::string t = trim(line);
        if (t.empty() || t[0] == '#') continue;
        const auto colon = t.find(':');
        if (colon == std::string::npos) continue;
        const std::string k = trim(t.substr(0, colon));
        const std::string v = trim(t.substr(colon + 1));
        if (k == "Channel") record.channel = static_cast<uint8_t>(std::atoi(v.c_str()));
        else if (k == "Rate") record.rate_kbps = std::atoi(v.c_str());
        else if (k == "CRC") record.crc_bytes = static_cast<uint8_t>(std::atoi(v.c_str()));
        else if (k == "Address") record.address = parseSpacedHex(v);
        else if (k == "Payload") record.payload = parseSpacedHex(v);
    }
    if (record.address.size() < 3 || record.payload.empty()) {
        error = path + " missing valid address or payload";
        return false;
    }
    return true;
}

std::string describeNrf24(const Nrf24Record& record)
{
    char buf[96];
    std::string addr;
    char hx[4];
    for (uint8_t b : record.address) {
        std::snprintf(hx, sizeof hx, "%02X", b);
        addr += hx;
    }
    const char* rate = (record.rate_kbps == 250) ? "250K" : (record.rate_kbps == 1000 ? "1M" : "2M");
    std::snprintf(buf, sizeof buf, "CH%u %s %s (%zuB)",
                  static_cast<unsigned>(record.channel), rate, addr.c_str(), record.payload.size());
    return buf;
}

std::vector<SavedEntry> listSaved(Category category)
{
    std::vector<SavedEntry> entries;
    std::vector<fs::path> search_dirs = { fs::path(categoryDir(category)) };

    // Include legacy dumps/ directory automatically for NFC so user's existing dumps show up.
    if (category == Category::Nfc) {
        if (fs::exists("./dumps")) search_dirs.emplace_back("./dumps");
        if (const char* home = std::getenv("HOME")) {
            const fs::path dev_dumps = fs::path(home) / "sigil" / "dumps";
            if (fs::exists(dev_dumps)) search_dirs.push_back(dev_dumps);
        }
    }

    std::vector<fs::path> files;
    for (const auto& dir : search_dirs) {
        std::error_code ec;
        if (!fs::exists(dir, ec)) continue;
        for (const auto& entry : fs::directory_iterator(dir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            const std::string ext = entry.path().extension().string();
            bool match = false;
            switch (category) {
                case Category::SubGhz:   match = (ext == ".sub" || ext == ".cap"); break;
                case Category::Infrared: match = (ext == ".ir"); break;
                case Category::Nfc:      match = (ext == ".nfc" || ext == ".mfd"); break;
                case Category::Nrf24:    match = (ext == ".nrf"); break;
            }
            if (match) files.push_back(entry.path());
        }
    }

    std::sort(files.begin(), files.end(), [](const fs::path& a, const fs::path& b) {
        std::error_code ec1, ec2;
        const auto ta = fs::last_write_time(a, ec1);
        const auto tb = fs::last_write_time(b, ec2);
        if (!ec1 && !ec2 && ta != tb) return ta > tb;
        return a.filename().string() < b.filename().string();
    });

    for (const auto& file : files) {
        SavedEntry item;
        item.name = file.stem().string();
        item.path = file.string();
        std::string err;
        switch (category) {
            case Category::SubGhz: {
                SubGhzRecord rec;
                if (loadSubGhz(item.path, rec, err)) item.summary = describeSubGhz(rec);
                break;
            }
            case Category::Infrared: {
                std::vector<ir::IrSignal> sigs;
                if (ir::loadFlipperIr(item.path, sigs, err) && !sigs.empty()) {
                    item.summary = ir::describe(sigs.front());
                }
                break;
            }
            case Category::Nfc: {
                NfcRecord rec;
                if (loadNfc(item.path, rec, err)) item.summary = describeNfc(rec);
                break;
            }
            case Category::Nrf24: {
                Nrf24Record rec;
                if (loadNrf24(item.path, rec, err)) item.summary = describeNrf24(rec);
                break;
            }
        }
        if (item.summary.empty()) item.summary = item.name;
        entries.push_back(std::move(item));
    }
    return entries;
}

}  // namespace sigil::storage
