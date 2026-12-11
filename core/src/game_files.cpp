#include <vise/game_files.hpp>

#include <algorithm>
#include <cstring>

namespace vise::core {

namespace {

char lower(char c) noexcept
{
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

std::string_view base_name(std::string_view path) noexcept
{
    const auto cut = path.find_last_of("/\\");
    return cut == std::string_view::npos ? path : path.substr(cut + 1u);
}

bool same_name(std::string_view a, std::string_view b) noexcept
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (lower(a[i]) != lower(b[i]))
            return false;
    }
    return true;
}

constexpr int32_t piece_size = 64 * 1024;

bool holds(std::string_view text, std::string_view word) noexcept
{
    if (word.empty() || word.size() > text.size())
        return false;
    for (std::size_t at = 0; at + word.size() <= text.size(); ++at) {
        if (same_name(text.substr(at, word.size()), word))
            return true;
    }
    return false;
}

} // namespace

bool game_archive_is(std::string_view name, std::string_view wanted) noexcept
{
    return same_name(base_name(name), wanted);
}

bool game_name_holds(std::string_view text, std::string_view word) noexcept
{
    return holds(text, word);
}

// Reads a whole open file in pieces and closes it; `label` names it in `reason`.
static bool read_handle(const GameArchiveCalls& calls,
                        void* archive,
                        int64_t handle,
                        const std::string& label,
                        std::vector<uint8_t>& out,
                        std::string& reason,
                        uint64_t max_size)
{
    bool ok = false;
    const int64_t size = calls.size(calls.user, archive, handle);
    if (size <= 0) {
        reason = label + " is empty or its size could not be read";
    } else if (static_cast<uint64_t>(size) > max_size) {
        reason = label + " is larger than " + std::to_string(max_size) + " bytes";
    } else {
        try {
            out.resize(static_cast<std::size_t>(size));
            std::size_t at = 0;
            ok = true;
            while (at < out.size()) {
                const std::size_t left = out.size() - at;
                const int32_t want = static_cast<int32_t>(std::min<std::size_t>(left, piece_size));
                const int32_t got = calls.read(calls.user, archive, handle, out.data() + at, want);
                if (got <= 0 || got > want) {
                    reason = "reading " + label + " stopped at byte " + std::to_string(at) +
                             " of " + std::to_string(out.size());
                    ok = false;
                    break;
                }
                at += static_cast<std::size_t>(got);
            }
        } catch (...) {
            reason = "no memory for " + label;
            ok = false;
        }
    }
    // A file read whole but not closed is not a clean read: the archive calls
    // may be off from here on, and nothing should treat the bytes as final.
    if (!calls.close(calls.user, archive, handle) && ok) {
        reason = label + " was read but could not be closed";
        ok = false;
    }
    if (!ok)
        out.clear();
    return ok;
}

void* find_game_archive(const GameArchiveCalls& calls, std::string_view archive)
{
    if (!calls.archive_at || !calls.archive_name || archive.empty())
        return nullptr;
    for (uint32_t index = 0; index < game_archive_max_slots; ++index) {
        void* slot = nullptr;
        if (!calls.archive_at(calls.user, index, &slot))
            break;
        if (!slot)
            continue;
        const char* name = calls.archive_name(calls.user, slot);
        if (name && same_name(base_name(name), archive))
            return slot;
    }
    return nullptr;
}

bool read_game_file(const GameArchiveCalls& calls,
                    std::string_view archive,
                    std::string_view entry,
                    std::vector<uint8_t>& out,
                    std::string& reason,
                    uint64_t max_size)
{
    out.clear();
    if (!calls.archive_at || !calls.archive_name || !calls.open || !calls.size || !calls.read ||
        !calls.close) {
        reason = "game archives are not available on this build";
        return false;
    }
    if (archive.empty() || entry.empty()) {
        reason = "no archive or file name";
        return false;
    }

    void* found = nullptr;
    uint32_t seen = 0u;
    for (uint32_t index = 0; index < game_archive_max_slots; ++index) {
        void* slot = nullptr;
        if (!calls.archive_at(calls.user, index, &slot))
            break;
        if (!slot)
            continue;
        ++seen;
        const char* name = calls.archive_name(calls.user, slot);
        if (name && same_name(base_name(name), archive)) {
            found = slot;
            break;
        }
    }
    if (!found) {
        reason = "the game has no archive " + std::string(archive) + " open (looked at " +
                 std::to_string(seen) + ")";
        return false;
    }

    const std::string entry_text(entry);
    const int64_t handle = calls.open(calls.user, found, entry_text.c_str());
    if (handle < 0) {
        reason = std::string(archive) + " has no " + entry_text;
        return false;
    }

    return read_handle(calls, found, handle, entry_text, out, reason, max_size);
}

std::string describe_game_archives(const GameArchiveCalls& calls,
                                   std::initializer_list<std::string_view> words,
                                   std::size_t most)
{
    if (!calls.archive_at || !calls.archive_name)
        return "game archives are not available on this build";
    std::size_t named = 0u;
    std::vector<std::string> hits;
    std::size_t more = 0u;
    for (uint32_t index = 0; index < game_archive_max_slots; ++index) {
        void* slot = nullptr;
        if (!calls.archive_at(calls.user, index, &slot))
            break;
        if (!slot)
            continue;
        const char* name = calls.archive_name(calls.user, slot);
        if (!name)
            continue;
        ++named;
        const std::string_view text(name);
        bool hit = false;
        for (const auto word : words)
            hit = hit || holds(text, word);
        if (!hit)
            continue;
        if (hits.size() < most)
            hits.emplace_back(text);
        else
            ++more;
    }
    std::string line = std::to_string(named) + " open";
    std::string joined_words;
    for (const auto word : words) {
        if (!joined_words.empty())
            joined_words += '/';
        joined_words += word;
    }
    if (hits.empty())
        return line + "; none with " + joined_words;
    line += "; with " + joined_words + ": ";
    for (std::size_t i = 0; i < hits.size(); ++i)
        line += (i ? ", " : "") + hits[i];
    if (more)
        line += " and " + std::to_string(more) + " more";
    return line;
}

bool read_smallest_movie(const GameArchiveCalls& calls,
                         void* archive,
                         std::vector<uint8_t>& out,
                         std::string& reason,
                         std::string& seen,
                         uint64_t max_size)
{
    out.clear();
    seen.clear();
    if (!archive || !calls.file_count || !calls.open_index || !calls.size || !calls.read ||
        !calls.close) {
        reason = "files can't be opened by their place on this build";
        return false;
    }
    const int64_t count = calls.file_count(calls.user, archive);
    if (count <= 0 || count > 4096) {
        reason = "the archive's file list is empty or can't be read";
        return false;
    }
    int64_t best = -1;
    int64_t best_size = 0;
    for (int64_t index = 0; index < count; ++index) {
        if (!seen.empty())
            seen += ", ";
        seen += std::to_string(index) + ": ";
        const int64_t handle = calls.open_index(calls.user, archive, static_cast<uint32_t>(index));
        if (handle < 0) {
            seen += "refused";
            continue;
        }
        const int64_t size = calls.size(calls.user, archive, handle);
        uint8_t head[4] = {};
        const int32_t got = size >= 3 ? calls.read(calls.user, archive, handle, head, 4) : 0;
        (void)calls.close(calls.user, archive, handle);
        char sign[4] = {};
        for (int n = 0; n < 3; ++n)
            sign[n] = (head[n] >= 0x20u && head[n] < 0x7Fu) ? static_cast<char>(head[n]) : '?';
        seen += std::to_string(size) + " " + sign;
        // Uncompressed movies only (GFX, FWS): the atlas reader can't unpack
        // CFX or CWS, so a smaller compressed one must not win.
        const bool movie = got >= 3 && ((head[0] == 'G' && head[1] == 'F' && head[2] == 'X') ||
                                        (head[0] == 'F' && head[1] == 'W' && head[2] == 'S'));
        if (movie && size > 0 && static_cast<uint64_t>(size) <= max_size &&
            (best < 0 || size < best_size)) {
            best = index;
            best_size = size;
        }
    }
    if (best < 0) {
        reason = "no Scaleform movie among its " + std::to_string(count) + " files (" + seen + ")";
        return false;
    }
    const int64_t handle = calls.open_index(calls.user, archive, static_cast<uint32_t>(best));
    if (handle < 0) {
        reason = "file " + std::to_string(best) + " could not be opened again";
        return false;
    }
    return read_handle(calls, archive, handle, "file " + std::to_string(best), out, reason,
                       max_size);
}

} // namespace vise::core
