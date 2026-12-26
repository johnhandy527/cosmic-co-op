#include "disc_image.hpp"
#include "launcher.hpp"
#include "sha1.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <new>
#include <thread>
#include <vector>
#include <zstd.h>

// Trap hostile input allocations without actually exhausting the test machine.
void* operator new(std::size_t n) {
    if (n > (192u << 20)) throw std::bad_alloc();
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;
constexpr std::size_t kPayload = 0x304;
void be32(Bytes& b, std::size_t p, std::uint32_t v) {
    for (int i = 3; i >= 0; --i) { b[p + i] = v & 255; v >>= 8; }
}
void put(const fs::path& p, const Bytes& b) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    f.write(reinterpret_cast<const char*>(b.data()), b.size());
    if (!f) throw std::runtime_error("fixture write failed");
}
Bytes fixture() {
    Bytes b(kPayload + 0x7c00);
    const char magic[] = "RVZ\1";
    std::copy(magic, magic + 4, b.begin());
    be32(b, 0x0c, 0xdc);
    be32(b, 0x48, 2);
    be32(b, 0x48 + 0x0c, 0x8000);
    const std::string id = "SB4E01";
    std::copy(id.begin(), id.end(), b.begin() + 0x58);
    std::copy(id.begin(), id.end(), b.begin() + kPayload);
    be32(b, 0x48 + 0x90, 1);
    be32(b, 0x48 + 0x94, 48);
    be32(b, 0x48 + 0x9c, 0x180);
    be32(b, 0x180 + 20, 1); // one sector, one group
    be32(b, 0x180 + 28, 1);
    be32(b, 0x48 + 0xc4, 1);
    be32(b, 0x48 + 0xcc, 0x200);
    be32(b, 0x48 + 0xd0, 12);
    be32(b, 0x200, 0x300 / 4);
    be32(b, 0x204, 0x7c04); // empty aligned exception list, then one sector
    be32(b, kPayload + 0x420, 0x2600 / 4);
    be32(b, kPayload + 0x424, 0x2800 / 4);
    be32(b, kPayload + 0x428, 32 / 4);
    be32(b, kPayload + 0x2800, 0x01000000);
    be32(b, kPayload + 0x2808, 2);
    be32(b, kPayload + 0x2810, 0x2900 / 4);
    be32(b, kPayload + 0x2814, 7);
    const std::string name = "hello", data = "fixture";
    std::copy(name.begin(), name.end(), b.begin() + kPayload + 0x2818);
    std::copy(data.begin(), data.end(), b.begin() + kPayload + 0x2900);
    return b;
}

Bytes compressedFixture() {
    auto b = fixture();
    Bytes payload(2 + 0x7c00);
    std::copy(b.begin() + kPayload, b.end(), payload.begin() + 2);
    Bytes compressed(ZSTD_compressBound(payload.size()));
    const auto size = ZSTD_compress(compressed.data(), compressed.size(), payload.data(), payload.size(), 1);
    if (ZSTD_isError(size)) throw std::runtime_error("fixture compression failed");
    compressed.resize(size);
    be32(b, 0x48 + 4, 5);
    be32(b, 0x204, 0x80000000u | static_cast<std::uint32_t>(size));
    Bytes table(ZSTD_compressBound(12));
    const auto tableSize = ZSTD_compress(table.data(), table.size(), b.data() + 0x200, 12, 1);
    if (ZSTD_isError(tableSize)) throw std::runtime_error("fixture table compression failed");
    table.resize(tableSize);
    be32(b, 0x48 + 0xd0, static_cast<std::uint32_t>(tableSize));
    std::copy(table.begin(), table.end(), b.begin() + 0x200);
    b.resize(0x300 + compressed.size());
    std::copy(compressed.begin(), compressed.end(), b.begin() + 0x300);
    return b;
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const fs::path base = argv[1];
    fs::create_directories(base);
    int passed = 0, failed = 0;
    auto check = [&](const std::string& name, auto body) {
        try {
            if (!body()) throw std::runtime_error("condition false");
            ++passed;
            std::cout << "PASS " << name << '\n';
        } catch (const std::exception& e) {
            ++failed;
            std::cout << "FAIL " << name << ": " << e.what() << '\n';
        }
    };
    auto reject = [&](Bytes b) {
        static unsigned i = 0;
        const auto p = base / ("bad" + std::to_string(++i) + ".rvz");
        put(p, b);
        std::string err;
        return !g2c::extractRvz(p, base / ("badout" + std::to_string(i)), "SB4E01", "", {}, err) && !err.empty();
    };
    auto mutate = [&](std::size_t offset, std::uint32_t value) {
        auto b = fixture();
        be32(b, offset, value);
        return reject(std::move(b));
    };
    check("oversized disc header", [&] { return mutate(0xc, 0xffffffff); });
    check("oversized partition entry", [&] { return mutate(0x48 + 0x94, 0xffffffff); });
    check("oversized group count", [&] { return mutate(0x48 + 0xc4, 0xffffffff); });
    check("oversized stored group table", [&] { return mutate(0x48 + 0xd0, 0xffffffff); });
    check("oversized chunk", [&] { return mutate(0x48 + 0xc, 0x80000000); });
    check("oversized stored group", [&] { return mutate(0x204, 0x7fffffff); });
    check("oversized packed group", [&] {
        auto b = fixture();
        be32(b, 0x204, 0x80007c04);
        be32(b, 0x208, 0xffffffff);
        return reject(std::move(b));
    });
    check("combined group memory budget", [&] {
        auto b = fixture();
        constexpr std::uint32_t size = 80u << 20;
        be32(b, 0x204, 0x80000000u | size);
        be32(b, 0x208, size);
        const auto p = base / "combined-budget.rvz";
        put(p, b);
        fs::resize_file(p, 0x300ull + size); // sparse input, no large fixture allocation
        std::string err;
        return !g2c::extractRvz(p, base / "combined-budget", "", "", {}, err) &&
               err == "Damaged or oversized RVZ group";
    });
    check("oversized DOL section", [&] { return mutate(kPayload + 0x2600 + 0x90, 0xffffffff); });
    check("DOL beyond partition", [&] { return mutate(kPayload + 0x2600 + 0x90, 0x10000); });
    check("oversized FST", [&] { return mutate(kPayload + 0x428, 0xffffffff); });
    check("FST beyond partition", [&] { return mutate(kPayload + 0x428, 0x10000 / 4); });
    check("oversized apploader", [&] { return mutate(kPayload + 0x2440 + 0x14, 0xffffffff); });
    check("oversized file extent", [&] { return mutate(kPayload + 0x2814, 0xffffffff); });
    check("truncated RVZ header", [&] {
        auto b = fixture();
        b.resize(0x50);
        return reject(std::move(b));
    });
    check("partition group range", [&] { return mutate(0x180 + 24, 0xffffffff); });
    check("partition sector range", [&] { return mutate(0x180 + 20, 0xffffffff); });
    check("zero FST entries", [&] { return mutate(kPayload + 0x2808, 0); });
    check("unterminated FST name", [&] {
        auto b = fixture();
        std::fill(b.begin() + kPayload + 0x2818, b.begin() + kPayload + 0x2820, 'x');
        return reject(std::move(b));
    });
    const auto image = base / "synthetic.rvz";
    put(image, fixture());
    const Bytes dol(0x100);
    const std::string digest = g2c::sha1_hex(dol.data(), dol.size());
    check("synthetic RVZ extraction with digest", [&] {
        std::string err;
        return g2c::extractRvz(image, base / "extracted", "SB4E01", digest, {}, err) &&
               fs::file_size(base / "extracted/files/hello") == 7 &&
               g2c::sha1_of_file(base / "extracted/sys/main.dol") == digest;
    });
    check("synthetic Zstandard RVZ extraction", [&] {
        const auto compressed = base / "compressed.rvz";
        put(compressed, compressedFixture());
        std::string err;
        return g2c::extractRvz(compressed, base / "compressed", "SB4E01", digest, {}, err) &&
               fs::file_size(base / "compressed/files/hello") == 7;
    });
    check("synthetic packed literal extraction", [&] {
        auto b = fixture();
        const Bytes payload(b.begin() + kPayload, b.end());
        b.resize(0x308 + payload.size());
        std::copy(payload.begin(), payload.end(), b.begin() + 0x308);
        be32(b, 0x304, 0x7c00);
        be32(b, 0x204, 0x7c08);
        be32(b, 0x208, 0x7c04);
        const auto packed = base / "packed.rvz";
        put(packed, b);
        std::string err;
        return g2c::extractRvz(packed, base / "packed", "SB4E01", digest, {}, err) &&
               fs::file_size(base / "packed/files/hello") == 7;
    });
    check("file larger than streaming buffer", [&] {
        auto b = fixture();
        constexpr std::uint32_t size = (1u << 20) + 17;
        b.resize(kPayload + 36 * 0x7c00);
        be32(b, 0x48 + 0xc, 0x200000);
        be32(b, 0x180 + 20, 36);
        be32(b, 0x204, 4 + 36 * 0x7c00);
        be32(b, kPayload + 0x2814, size);
        std::fill(b.begin() + kPayload + 0x2900, b.begin() + kPayload + 0x2900 + size, 0x5a);
        const auto large = base / "large.rvz";
        put(large, b);
        std::string err;
        const Bytes expected(size, 0x5a);
        return g2c::extractRvz(large, base / "large", "SB4E01", digest, {}, err) &&
               fs::file_size(base / "large/files/hello") == size &&
               g2c::sha1_of_file(base / "large/files/hello") == g2c::sha1_hex(expected.data(), expected.size());
    });
    check("reader reuse resets cache and partition", [&] {
        g2c::RvzReader reader;
        std::string err;
        std::uint8_t byte = 0;
        return reader.open(image, err) && reader.selectPartition("SB4E01", err) &&
               reader.read(0, &byte, 1, err) && reader.open(image, err) &&
               !reader.read(0, &byte, 1, err) &&
               reader.selectPartition("SB4E01", err) &&
               reader.read(0x7c00, &byte, 0, err) && !reader.read(UINT64_MAX, &byte, 2, err);
    });
    check("incorrect digest writes nothing", [&] {
        std::string err;
        return !g2c::extractRvz(image, base / "wrong-digest", "SB4E01", std::string(40, '0'), {}, err) &&
               !fs::exists(base / "wrong-digest");
    });
    auto wait = [](g2c::GameDataImporter& importer) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (importer.busy() && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return importer.state();
    };
    // The runner changes ONLY the expected digest in its temporary header copy to
    // SHA-1(256 zero bytes). No proprietary game bytes or cryptographic workarounds.
    const auto dest = base / "imported";
    check("interrupted staging ignored on restart", [&] {
        put(base / "imported.importing/sys/main.dol", dol);
        fs::create_directories(base / "imported.importing/files");
        g2c::GameDataImporter importer(dest);
        return !importer.hasValidGameData();
    });
    check("folder import completes", [&] {
        g2c::GameDataImporter importer(dest);
        importer.start(base / "extracted");
        return wait(importer) == g2c::GameDataImporter::State::Done && importer.hasValidGameData();
    });
    check("files directory still required", [&] {
        fs::rename(dest / "files", dest / "files-away");
        const bool valid = g2c::GameDataImporter(dest).hasValidGameData();
        fs::rename(dest / "files-away", dest / "files");
        return !valid;
    });
    check("import same folder safely", [&] {
        g2c::GameDataImporter importer(dest);
        importer.start(dest);
        return wait(importer) == g2c::GameDataImporter::State::Done && importer.hasValidGameData();
    });
    check("RVZ import completes", [&] {
        fs::remove_all(dest);
        g2c::GameDataImporter importer(dest);
        importer.start(image);
        return wait(importer) == g2c::GameDataImporter::State::Done && importer.hasValidGameData();
    });
    check("RVZ failed overwrite preserves previous complete import", [&] {
        auto b = fixture();
        be32(b, kPayload + 0x2814, 0x10000);
        const auto bad = base / "late-failure.rvz";
        put(bad, b);
        bool failedSafely = false;
        {
            g2c::GameDataImporter importer(dest);
            importer.start(bad);
            failedSafely = wait(importer) == g2c::GameDataImporter::State::Failed && importer.hasValidGameData();
        } // Join the worker before asserting its asynchronous staging cleanup.
        return failedSafely && fs::file_size(dest / "files/hello") == 7 &&
               !fs::exists(base / "imported.importing");
    });
    check("manual folder remains compatible", [&] {
        const auto manual = base / "manual";
        put(manual / "sys/main.dol", dol);
        fs::create_directories(manual / "files");
        return g2c::GameDataImporter(manual).hasValidGameData();
    });
    check("empty files directory preserved", [&] {
        const auto source = base / "empty-source", target = base / "empty-target";
        put(source / "sys/main.dol", dol);
        fs::create_directories(source / "files");
        g2c::GameDataImporter importer(target);
        importer.start(source);
        return wait(importer) == g2c::GameDataImporter::State::Done && importer.hasValidGameData();
    });
    check("source symlink cannot escape staging", [&] {
        const auto source = base / "symlink-source", target = base / "deep/symlink-target";
        put(source / "sys/main.dol", dol);
        fs::create_directories(source / "files");
        put(base / "outside.txt", Bytes{1, 2, 3});
        fs::create_symlink(fs::absolute(base / "outside.txt"), source / "files/link");
        g2c::GameDataImporter importer(target);
        importer.start(source);
        return wait(importer) == g2c::GameDataImporter::State::Done && importer.hasValidGameData() &&
               fs::file_size(target / "files/link") == 3 && !fs::exists(base / "deep/outside.txt");
    });
    check("staging source cannot be erased by retry", [&] {
        const auto stage = base / "imported.importing";
        put(stage / "sys/main.dol", dol);
        fs::create_directories(stage / "files");
        g2c::GameDataImporter importer(dest);
        importer.start(stage);
        return wait(importer) == g2c::GameDataImporter::State::Failed &&
               fs::exists(stage / "sys/main.dol") && importer.hasValidGameData();
    });
    check("oversized existing DOL rejected before reading", [&] {
        const auto p = base / "huge.dol";
        put(p, Bytes{0});
        fs::resize_file(p, 1ull << 32);
        return g2c::sha1_of_file(p).empty();
    });
    std::cout << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
