#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

// Simplified Chinese overlay for the VISE menu.
//
// The menu model (MenuPage/MenuRow) always stays in English so tests, filters
// and saved data keep matching the upstream tree; translation happens at draw
// time only. Enable it once the renderer has a CJK capable font loaded.
namespace vise_menu::zh {

bool enabled() noexcept;
void set_enabled(bool on) noexcept;

// Returns a pointer to a NUL terminated translation, or nullptr when the text
// has no translation (the caller then keeps drawing the English original).
// `scratch` receives rule generated strings and must outlive the pointer use.
const char* localize(std::string_view english, std::string& scratch);

// Owning convenience wrapper: returns the English text unchanged when there is
// no translation.
std::string localize_copy(std::string_view english);

// Code points / compact ImGui style (start,end) ranges used by the table.
void append_glyph_codepoints(std::vector<unsigned int>& out);
void append_glyph_ranges(std::vector<unsigned short>& out);

std::size_t entry_count() noexcept;

}  // namespace vise_menu::zh
