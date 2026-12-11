// read_game_file driven with a fake archive table laid out like the game's:
// empty slots between archives, names given as paths, an entry read in
// pieces, a failed read closing its handle once, and size limits.

#include <vise/game_files.hpp>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace vise::core;

#define CHECK(...)                                                                \
    do {                                                                          \
        if (!(__VA_ARGS__)) {                                                     \
            std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #__VA_ARGS__); \
            return false;                                                         \
        }                                                                         \
    } while (false)

struct FakeArchive {
    std::string name;
    std::map<std::string, std::vector<uint8_t>> files;
};

struct FakeHandle {
    const std::vector<uint8_t>* data = nullptr;
    std::size_t at = 0;
    bool open = false;
};

struct Fake {
    std::vector<FakeArchive*> slots; // nullptr = an empty slot
    std::vector<FakeHandle> handles;
    int64_t size_override = -1;
    int fail_read_at = 0; // 1-based read number that fails, 0 = never
    int reads = 0;
    int closes = 0;
    bool close_fails = false;
    int opens = 0;
    int32_t largest_read = 0;
    std::set<uint32_t> refused; // places open_index will not open
};

bool fake_at(void* user, uint32_t index, void** out)
{
    auto& fake = *static_cast<Fake*>(user);
    if (index >= fake.slots.size())
        return false;
    *out = fake.slots[index];
    return true;
}

const char* fake_name(void*, void* archive)
{
    return static_cast<FakeArchive*>(archive)->name.c_str();
}

int64_t fake_open(void* user, void* archive, const char* entry)
{
    auto& fake = *static_cast<Fake*>(user);
    auto& files = static_cast<FakeArchive*>(archive)->files;
    const auto found = files.find(entry);
    if (found == files.end())
        return -1;
    ++fake.opens;
    fake.handles.push_back({&found->second, 0u, true});
    return static_cast<int64_t>(fake.handles.size()); // 1-based handle
}

int64_t fake_size(void* user, void*, int64_t handle)
{
    auto& fake = *static_cast<Fake*>(user);
    if (fake.size_override >= 0)
        return fake.size_override;
    return static_cast<int64_t>(fake.handles[static_cast<std::size_t>(handle - 1)].data->size());
}

int32_t fake_read(void* user, void*, int64_t handle, void* buffer, int32_t count)
{
    auto& fake = *static_cast<Fake*>(user);
    ++fake.reads;
    if (count > fake.largest_read)
        fake.largest_read = count;
    if (fake.fail_read_at == fake.reads)
        return -1;
    auto& h = fake.handles[static_cast<std::size_t>(handle - 1)];
    const std::size_t left = h.data->size() - h.at;
    const std::size_t n = left < static_cast<std::size_t>(count) ? left : static_cast<std::size_t>(count);
    std::memcpy(buffer, h.data->data() + h.at, n);
    h.at += n;
    return static_cast<int32_t>(n);
}

bool fake_close(void* user, void*, int64_t handle)
{
    auto& fake = *static_cast<Fake*>(user);
    ++fake.closes;
    fake.handles[static_cast<std::size_t>(handle - 1)].open = false;
    return !fake.close_fails;
}

// Files by their place: the archive's files in name order.
int64_t fake_count(void*, void* archive)
{
    return static_cast<int64_t>(static_cast<FakeArchive*>(archive)->files.size());
}

int64_t fake_open_index(void* user, void* archive, uint32_t index)
{
    auto& fake = *static_cast<Fake*>(user);
    auto& files = static_cast<FakeArchive*>(archive)->files;
    if (index >= files.size() || fake.refused.count(index))
        return -1;
    auto it = files.begin();
    std::advance(it, index);
    ++fake.opens;
    fake.handles.push_back({&it->second, 0u, true});
    return static_cast<int64_t>(fake.handles.size());
}

std::vector<uint8_t> pattern(std::size_t n)
{
    std::vector<uint8_t> out(n);
    for (std::size_t i = 0; i < n; ++i)
        out[i] = static_cast<uint8_t>((i * 31u + 7u) & 0xFFu);
    return out;
}

struct World {
    FakeArchive data{"platform:/data.rpf", {}};
    FakeArchive fonts{"data/ui/scaleform/scaleform_fontlib.rpf", {}};
    Fake fake;
    GameArchiveCalls calls;

    World()
    {
        fonts.files["gfxfontlib_efigs.gfx"] = pattern(150000u);
        fake.slots = {nullptr, &data, nullptr, nullptr, &fonts, nullptr};
        calls.archive_at = &fake_at;
        calls.archive_name = &fake_name;
        calls.open = &fake_open;
        calls.size = &fake_size;
        calls.read = &fake_read;
        calls.close = &fake_close;
        calls.user = &fake;
    }
};

bool test_reads_a_file_in_pieces()
{
    World w;
    std::vector<uint8_t> out;
    std::string why;
    CHECK(read_game_file(w.calls, "scaleform_fontlib.rpf", "gfxfontlib_efigs.gfx", out, why));
    CHECK(out == pattern(150000u));
    CHECK(w.fake.reads >= 3);
    CHECK(w.fake.largest_read <= 65536);
    CHECK(w.fake.opens == 1);
    CHECK(w.fake.closes == 1);
    return true;
}

bool test_matches_case_and_slashes()
{
    World w;
    w.fonts.name = "DATA\\UI\\SCALEFORM\\Scaleform_FontLib.RPF";
    std::vector<uint8_t> out;
    std::string why;
    CHECK(read_game_file(w.calls, "scaleform_fontlib.rpf", "gfxfontlib_efigs.gfx", out, why));
    CHECK(out.size() == 150000u);
    // A longer name that only ends the same is not the archive.
    w.fonts.name = "data/ui/scaleform/my_scaleform_fontlib.rpf";
    CHECK(!read_game_file(w.calls, "scaleform_fontlib.rpf", "gfxfontlib_efigs.gfx", out, why));
    return true;
}

bool test_missing_entry_reports_reason()
{
    World w;
    std::vector<uint8_t> out;
    std::string why;
    CHECK(!read_game_file(w.calls, "scaleform_fontlib.rpf", "nope.gfx", out, why));
    CHECK(why.find("nope.gfx") != std::string::npos);
    CHECK(w.fake.closes == 0);
    why.clear();
    CHECK(!read_game_file(w.calls, "none.rpf", "gfxfontlib_efigs.gfx", out, why));
    CHECK(why.find("none.rpf") != std::string::npos);
    CHECK(w.fake.opens == 0);
    CHECK(out.empty());
    return true;
}

bool test_failed_read_closes_once()
{
    World w;
    w.fake.fail_read_at = 2;
    std::vector<uint8_t> out;
    std::string why;
    CHECK(!read_game_file(w.calls, "scaleform_fontlib.rpf", "gfxfontlib_efigs.gfx", out, why));
    CHECK(!why.empty());
    CHECK(w.fake.closes == 1);
    CHECK(out.empty());
    return true;
}

bool test_short_file_fails()
{
    World w;
    w.fake.size_override = 200000; // the reads run dry before the size
    std::vector<uint8_t> out;
    std::string why;
    CHECK(!read_game_file(w.calls, "scaleform_fontlib.rpf", "gfxfontlib_efigs.gfx", out, why));
    CHECK(w.fake.closes == 1);
    return true;
}

bool test_oversized_entry_is_refused()
{
    World w;
    w.fake.size_override = 17 * 1024 * 1024;
    std::vector<uint8_t> out;
    std::string why;
    CHECK(!read_game_file(w.calls, "scaleform_fontlib.rpf", "gfxfontlib_efigs.gfx", out, why));
    CHECK(w.fake.reads == 0);
    CHECK(w.fake.closes == 1);
    w.fake.size_override = 0;
    CHECK(!read_game_file(w.calls, "scaleform_fontlib.rpf", "gfxfontlib_efigs.gfx", out, why));
    CHECK(w.fake.closes == 2);
    return true;
}

bool test_calls_not_set_up()
{
    GameArchiveCalls none;
    std::vector<uint8_t> out;
    std::string why;
    CHECK(!read_game_file(none, "scaleform_fontlib.rpf", "gfxfontlib_efigs.gfx", out, why));
    CHECK(!why.empty());
    World w;
    CHECK(!read_game_file(w.calls, "", "gfxfontlib_efigs.gfx", out, why));
    CHECK(!read_game_file(w.calls, "scaleform_fontlib.rpf", "", out, why));
    return true;
}

} // namespace

bool test_lists_archives_by_word()
{
    World w;
    FakeArchive ui{"common.rpf/data/ui/Scaleform/scaleform_platform_xbsx.rpf", {}};
    FakeArchive other{"update.rpf", {}};
    w.fake.slots.push_back(&ui);
    w.fake.slots.push_back(&other);
    const std::string text = describe_game_archives(w.calls, {"scaleform", "font"});
    // every named archive is counted; those with a word are named, case ignored
    CHECK(text.find("4 open") != std::string::npos);
    CHECK(text.find("data/ui/scaleform/scaleform_fontlib.rpf") != std::string::npos);
    CHECK(text.find("scaleform_platform_xbsx.rpf") != std::string::npos);
    CHECK(text.find("update.rpf") == std::string::npos);
    CHECK(text.find("data.rpf") == std::string::npos || text.find("platform:/data.rpf") == std::string::npos);
    GameArchiveCalls none;
    CHECK(describe_game_archives(none, {"font"}).find("not available") != std::string::npos);
    return true;
}

std::vector<uint8_t> movie(char a, char b, char c, std::size_t n)
{
    std::vector<uint8_t> out = pattern(n);
    out[0] = static_cast<uint8_t>(a);
    out[1] = static_cast<uint8_t>(b);
    out[2] = static_cast<uint8_t>(c);
    return out;
}

// A file the game can't find by name is read by its place: the smallest
// Scaleform movie (GFX, CFX, FWS, CWS) among the archive's files.
bool test_reads_the_smallest_movie_by_place()
{
    World w;
    FakeArchive icons{"scaleform_platform_xbsx.rpf", {}};
    icons.files["a_hud.#td"] = movie('R', 'S', 'C', 200u); // smaller, not a movie
    icons.files["b_hud.gfx"] = movie('C', 'F', 'X', 9000u);
    icons.files["c_input_icons.gfx"] = movie('G', 'F', 'X', 3000u);
    icons.files["d_generic.gfx"] = movie('F', 'W', 'S', 5000u);
    icons.files["e_locked.gfx"] = movie('G', 'F', 'X', 100u); // the game won't open it
    w.fake.refused = {4u};
    w.calls.file_count = &fake_count;
    w.calls.open_index = &fake_open_index;
    std::vector<uint8_t> out;
    std::string reason;
    std::string seen;
    CHECK(read_smallest_movie(w.calls, &icons, out, reason, seen));
    CHECK(out == icons.files["c_input_icons.gfx"]);
    CHECK(seen.find("4: refused") != std::string::npos);
    CHECK(seen.find("2: 3000 GFX") != std::string::npos);
    CHECK(w.fake.opens == 5 && w.fake.closes == 5); // every handle closed
    return true;
}

bool test_no_movie_by_place()
{
    World w;
    FakeArchive textures{"scaleform_platform_xbsx.rpf", {}};
    textures.files["hud.#td"] = movie('R', 'S', 'C', 200u);
    std::vector<uint8_t> out;
    std::string reason;
    std::string seen;
    // calls that can't open by place
    CHECK(!read_smallest_movie(w.calls, &textures, out, reason, seen));
    CHECK(reason.find("by their place") != std::string::npos);
    w.calls.file_count = &fake_count;
    w.calls.open_index = &fake_open_index;
    CHECK(!read_smallest_movie(w.calls, &textures, out, reason, seen));
    CHECK(reason.find("no Scaleform movie among its 1 files") != std::string::npos);
    CHECK(out.empty() && w.fake.opens == w.fake.closes);
    return true;
}

// The atlas reader can't unpack CFX or CWS: a smaller compressed movie must
// not win over the uncompressed one.
bool test_compressed_movie_is_skipped()
{
    World w;
    FakeArchive fonts{"scaleform_fontlib.rpf", {}};
    fonts.files["a_packed.gfx"] = movie('C', 'F', 'X', 1000u);
    fonts.files["b_packed.swf"] = movie('C', 'W', 'S', 1500u);
    fonts.files["c_fontlib.gfx"] = movie('G', 'F', 'X', 5000u);
    w.calls.file_count = &fake_count;
    w.calls.open_index = &fake_open_index;
    std::vector<uint8_t> out;
    std::string reason;
    std::string seen;
    CHECK(read_smallest_movie(w.calls, &fonts, out, reason, seen));
    CHECK(out == fonts.files["c_fontlib.gfx"]);
    return true;
}

// A file read whole whose close fails is not a clean read.
bool test_unclosed_file_fails()
{
    World w;
    w.fake.close_fails = true;
    std::vector<uint8_t> out;
    std::string why;
    CHECK(!read_game_file(w.calls, "scaleform_fontlib.rpf", "gfxfontlib_efigs.gfx", out, why));
    CHECK(out.empty() && w.fake.closes == 1);
    CHECK(why.find("could not be closed") != std::string::npos);
    return true;
}

int main()
{
    struct Test {
        const char* name;
        bool (*fn)();
    };
    const Test tests[] = {
        {"reads_a_file_in_pieces", test_reads_a_file_in_pieces},
        {"matches_case_and_slashes", test_matches_case_and_slashes},
        {"missing_entry_reports_reason", test_missing_entry_reports_reason},
        {"failed_read_closes_once", test_failed_read_closes_once},
        {"short_file_fails", test_short_file_fails},
        {"oversized_entry_is_refused", test_oversized_entry_is_refused},
        {"calls_not_set_up", test_calls_not_set_up},
        {"lists_archives_by_word", test_lists_archives_by_word},
        {"reads_the_smallest_movie_by_place", test_reads_the_smallest_movie_by_place},
        {"no_movie_by_place", test_no_movie_by_place},
        {"compressed_movie_is_skipped", test_compressed_movie_is_skipped},
        {"unclosed_file_fails", test_unclosed_file_fails},
    };
    int failed = 0;
    for (const auto& test : tests) {
        const bool ok = test.fn();
        std::printf("%s: %s\n", test.name, ok ? "ok" : "FAILED");
        if (!ok)
            ++failed;
    }
    return failed == 0 ? 0 : 1;
}
