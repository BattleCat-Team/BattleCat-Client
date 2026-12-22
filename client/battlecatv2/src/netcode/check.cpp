// Runs the exchanges the server's tests wrote down (netcode::tests::traces) through this client's code and compares.
// Not part of the DLL. Build: cl /std:c++20 /O2 /EHsc /I src src\netcode\check.cpp src\netcode\format.cpp src\netcode\viewer.cpp
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include "netcode/viewer.h"

using namespace bc::Netcode;

int main(int argc, char** argv) {
    int failed = 0;
    for (int at = 1; at < argc; ++at) {
        std::ifstream file(argv[at], std::ios::binary);
        const Bytes trace((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        if (trace.empty()) { std::printf("%s: empty\n", argv[at]); ++failed; continue; }
        Viewer viewer({true, (trace[0] & 4) == 0, (trace[0] & 1) != 0, (trace[0] & 2) != 0});
        size_t place = 1, calls = 0;
        bool good = true;
        std::chrono::steady_clock::duration spent{};
        while (good && place < trace.size()) {
            const uint8_t kind = trace[place];
            uint64_t now;
            uint32_t size;
            std::memcpy(&now, &trace[place + 1], 8);
            std::memcpy(&size, &trace[place + 9], 4);
            const std::span<const uint8_t> input(&trace[place + 13], size);
            place += 13 + size;
            std::memcpy(&size, &trace[place], 4);
            const Bytes expected(trace.begin() + static_cast<ptrdiff_t>(place + 4), trace.begin() + static_cast<ptrdiff_t>(place + 4 + size));
            place += 4 + size;
            Bytes out;
            const auto start = std::chrono::steady_clock::now();
            switch (kind) {
                case 1: viewer.Control(input, now, out); break;
                case 2: viewer.Oversized(input, now); break;
                case 3: viewer.Datagram(input, now, out); break;
                case 4: viewer.Flush(now, out); break;
                case 5: {
                    std::optional<Message> batch = ReadBatch(input);
                    if (!batch) { std::printf("%s: call %zu: unreadable batch\n", argv[at], calls); good = false; break; }
                    bool ordered = false;
                    if (std::optional<Bytes> packet = viewer.Input(std::move(*batch), now, ordered)) {
                        out.push_back(ordered ? 1 : 0);
                        out.insert(out.end(), packet->begin(), packet->end());
                    }
                    break;
                }
                case 6: out = viewer.Answer(now).value_or(Bytes{}); break;
                default: good = false;
            }
            spent += std::chrono::steady_clock::now() - start;
            if (out != expected) {
                size_t same = 0;
                while (same < out.size() && same < expected.size() && out[same] == expected[same]) ++same;
                std::printf("%s: call %zu, kind %u: %zu bytes instead of %zu, different from byte %zu\n", argv[at], calls, kind, out.size(), expected.size(), same);
                good = false;
            }
            ++calls;
        }
        if (good) std::printf("%s: %zu calls the same, %.2f us each\n", argv[at], calls, std::chrono::duration<double, std::micro>(spent).count() / static_cast<double>(calls));
        failed += good ? 0 : 1;
    }
    return failed;
}
