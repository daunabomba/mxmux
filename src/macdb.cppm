module;
#include "types.h"
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <unordered_map>

export module macdb;

import logger;

export class MacDb {
public:
    enum class Result { New, Unchanged, Changed };

    static constexpr char const *DefaultPath = "/run/mxmux.mac";

    explicit MacDb(std::string filePath = DefaultPath) : path(std::move(filePath)) { init(); }
    ~MacDb() { if (file.is_open()) file.flush(); }

    MacDb(MacDb const &) = delete;
    MacDb &operator=(MacDb const &) = delete;

    bool contains(IpAddr const &ip) const { return table.contains(ip); }

    std::optional<MacAddress> get(IpAddr const &ip) const {
        auto it = table.find(ip);
        if (it == table.end()) return std::nullopt;
        return it->second;
    }

    std::size_t size() const { return table.size(); }

    std::unordered_map<IpAddr, MacAddress, IpAddrHash> const &entries() const { return table; }

    Result upsert(IpAddr const &ip, MacAddress const &mac) {
        auto it = table.find(ip);
        if (it != table.end() && it->second == mac) return Result::Unchanged;

        Result result = (it == table.end()) ? Result::New : Result::Changed;
        table[ip] = mac;
        writeRecord(ip, mac);
        return result;
    }

private:
    // Record layout: "<ip padded to 15>,<mac 17>\n"
    static constexpr std::size_t IpWidth = 15;
    static constexpr std::size_t MacWidth = 17;
    static constexpr std::size_t RecordWidth = IpWidth + 1 + MacWidth + 1;
    static constexpr std::streamoff RecordStep = static_cast<std::streamoff>(RecordWidth);

    static std::string makeRecord(IpAddr const &ip, MacAddress const &mac) {
        std::string ipStr = ip.to_string();
        std::string macStr = mac.to_string();
        if (ipStr.size() > IpWidth || macStr.size() != MacWidth) return {};
        ipStr.resize(IpWidth, ' ');
        return ipStr + ',' + macStr + '\n';
    }

    static std::string trim(std::string s) {
        auto b = s.find_first_not_of(' ');
        if (b == std::string::npos) return {};
        auto e = s.find_last_not_of(' ');
        return s.substr(b, e - b + 1);
    }

    void init() {
        std::error_code ec;
        if (!std::filesystem::exists(path, ec)) {
            std::ofstream create(path, std::ios::binary);
            if (!create) {
                logDebug("MacDb: cannot create " + path + ", running without persistence");
                return;
            }
        } else {
            std::filesystem::path p(path);
            auto size = std::filesystem::file_size(p, ec);
            if (!ec && size % RecordWidth != 0) {
                // drop a torn trailing record
                std::filesystem::resize_file(p, size - (size % RecordWidth), ec);
            }
        }

        file.open(path, std::ios::in | std::ios::out | std::ios::binary);
        if (!file) {
            logDebug("MacDb: cannot open " + path + ", running without persistence");
            return;
        }
        load();
    }

    void load() {
        std::string buf(RecordWidth, '\0');
        std::streamoff offset = 0;

        while (file.read(buf.data(), RecordWidth)) {
            bool valid = false;
            if (buf[IpWidth] == ',' && buf[RecordWidth - 1] == '\n') {
                auto ipAddr = IpAddr::fromString(trim(buf.substr(0, IpWidth)));
                auto macAddr = MacAddress::fromString(buf.substr(IpWidth + 1, MacWidth));
                if (ipAddr && macAddr) {
                    table[*ipAddr] = *macAddr;
                    offsets[*ipAddr] = offset;   // later records win
                    logDebug("MacDb: entry IP " + ipAddr->to_string() + " MAC " + macAddr->to_string() +
                             " at offset " + std::to_string(offset));
                    valid = true;
                }
            }
            if (!valid) {
                logDebug("MacDb: skipping invalid record at offset " + std::to_string(offset));
            }
            offset += RecordStep;
        }
        file.clear();   // clear EOF so seeks and writes work
        nextOffset = offset;
        logDebug("MacDb: loaded " + std::to_string(table.size()) + " entries from " + path);
    }

    void writeRecord(IpAddr const &ip, MacAddress const &mac) {
        if (!file.is_open()) return;
        std::string rec = makeRecord(ip, mac);
        if (rec.empty()) {
            logDebug("MacDb: record for " + ip.to_string() + " does not fit, not persisted");
            return;
        }

        std::streamoff pos;
        auto it = offsets.find(ip);
        if (it != offsets.end()) {
            pos = it->second;
        } else {
            pos = nextOffset;
            offsets[ip] = pos;
            nextOffset += RecordStep;
        }

        file.seekp(pos);
        file.write(rec.data(), static_cast<std::streamsize>(rec.size()));
        file.flush();
        if (!file) {
            logDebug("MacDb: write failed for " + ip.to_string());
            file.clear();
        } else {
            logDebug("MacDb: wrote IP " + ip.to_string() + " MAC " + mac.to_string() + " at offset " +
                     std::to_string(pos));
        }
    }

    std::string path;
    std::fstream file;
    std::streamoff nextOffset = 0;
    std::unordered_map<IpAddr, MacAddress, IpAddrHash> table;
    std::unordered_map<IpAddr, std::streamoff, IpAddrHash> offsets;
};
