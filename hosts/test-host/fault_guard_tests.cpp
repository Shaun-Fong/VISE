#include <vise/fault_guard.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

#if defined(_MSC_VER)
#  define VISE_TEST_NOINLINE __declspec(noinline)
#  define VISE_TEST_NO_UBSAN
#elif defined(__GNUC__) && !defined(__clang__)
#  define VISE_TEST_NOINLINE __attribute__((noinline, noipa))
#  define VISE_TEST_NO_UBSAN __attribute__((no_sanitize("undefined")))
#else
#  define VISE_TEST_NOINLINE __attribute__((noinline))
#  define VISE_TEST_NO_UBSAN __attribute__((no_sanitize("undefined")))
#endif

namespace {

using vise::core::FaultReport;
using vise::core::fault_access_dep;
using vise::core::fault_access_read;
using vise::core::fault_access_write;
using vise::core::fault_code_name;
using vise::core::fault_exception_name;
using vise::core::format_fault_report;
using vise::core::format_fault_report_into;
using vise::core::invoke_guarded;

#define CHECK(...)                                                                 \
    do {                                                                           \
        if (!(__VA_ARGS__)) {                                                      \
            std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #__VA_ARGS__); \
            return false;                                                          \
        }                                                                          \
    } while (false)

struct NormalState {
    int counter = 0;
    int delta = 0;
};

void normal_callback(void* user)
{
    auto* state = static_cast<NormalState*>(user);
    if (state)
        state->counter += state->delta;
}

bool test_normal_and_null_callbacks()
{
    NormalState state{10, 32};
    const FaultReport normal_report = invoke_guarded(normal_callback, &state);
    CHECK(!normal_report.faulted);
    CHECK(normal_report.exception_code == 0u);
    CHECK(normal_report.exception_address == 0u);
    CHECK(normal_report.fault_ip == 0u);
    CHECK(normal_report.fault_addr == 0u);
    CHECK(normal_report.access_type == 0u);
    CHECK(!normal_report.has_access_info);
    CHECK(normal_report.module_base == 0u);
    CHECK(normal_report.module_rva == 0u);
    CHECK(normal_report.module_name[0] == '\0');
    CHECK(state.counter == 42);
    CHECK(format_fault_report(normal_report) == "no_fault");

    const FaultReport null_report = invoke_guarded(nullptr, &state);
    CHECK(!null_report.faulted);
    CHECK(null_report.exception_code == 0u);
    CHECK(null_report.exception_address == 0u);
    CHECK(null_report.fault_ip == 0u);
    CHECK(null_report.fault_addr == 0u);
    CHECK(null_report.access_type == 0u);
    CHECK(!null_report.has_access_info);
    CHECK(null_report.module_base == 0u);
    CHECK(null_report.module_rva == 0u);
    CHECK(null_report.module_name[0] == '\0');
    CHECK(state.counter == 42);

    const FaultReport null_both = invoke_guarded(nullptr, nullptr);
    CHECK(!null_both.faulted);
    return true;
}

bool test_code_names_and_formatting()
{
    CHECK(std::string_view(fault_code_name(0xC0000005u)) == "access_violation");
    CHECK(std::string_view(fault_code_name(0xC0000094u)) == "int_divide_by_zero");
    CHECK(std::string_view(fault_code_name(0xC000001Du)) == "illegal_instruction");
    CHECK(std::string_view(fault_code_name(0xC00000FDu)) == "stack_overflow");
    CHECK(std::string_view(fault_code_name(0xC0000096u)) == "priv_instruction");
    CHECK(std::string_view(fault_code_name(0x12345678u)) == "unknown_exception");

    CHECK(std::string_view(fault_exception_name(0xC0000005u)) == "EXCEPTION_ACCESS_VIOLATION");
    CHECK(std::string_view(fault_exception_name(0xC0000094u)) == "EXCEPTION_INT_DIVIDE_BY_ZERO");
    CHECK(std::string_view(fault_exception_name(0xC000001Du)) == "EXCEPTION_ILLEGAL_INSTRUCTION");
    CHECK(std::string_view(fault_exception_name(0xC00000FDu)) == "EXCEPTION_STACK_OVERFLOW");
    CHECK(std::string_view(fault_exception_name(0xC0000096u)) == "EXCEPTION_PRIV_INSTRUCTION");
    CHECK(std::string_view(fault_exception_name(0x12345678u)) == "EXCEPTION_UNKNOWN");

    FaultReport synthetic_read{};
    synthetic_read.faulted = true;
    synthetic_read.exception_code = 0xC0000005u;
    synthetic_read.exception_address = 0x00007FF6000012A0ull;
    synthetic_read.fault_ip = 0x00007FF6000012A0ull;
    synthetic_read.fault_addr = 0u;
    synthetic_read.access_type = fault_access_read;
    synthetic_read.has_access_info = true;
    synthetic_read.module_base = 0x00007FF600000000ull;
    synthetic_read.module_rva = 0x12A0u;
    constexpr std::string_view tick_name = "fault-tick.asi";
    std::memcpy(synthetic_read.module_name.data(), tick_name.data(), tick_name.size());
    synthetic_read.module_name[tick_name.size()] = '\0';

    CHECK(format_fault_report(synthetic_read) ==
          "EXCEPTION_ACCESS_VIOLATION (0xC0000005) reading 0x0000000000000000 "
          "at fault-tick.asi+0x12A0 (ip=0x00007FF6000012A0)");

    FaultReport synthetic_write{};
    synthetic_write.faulted = true;
    synthetic_write.exception_code = 0xC0000005u;
    synthetic_write.exception_address = 0x00007FF600001234ull;
    synthetic_write.fault_ip = 0x00007FF600001234ull;
    synthetic_write.fault_addr = 0x00000000DEADBEEFull;
    synthetic_write.access_type = fault_access_write;
    synthetic_write.has_access_info = true;
    synthetic_write.module_base = 0x00007FF600000000ull;
    synthetic_write.module_rva = 0x1234u;
    constexpr std::string_view exe_name = "vise_fault_guard_tests.exe";
    std::memcpy(synthetic_write.module_name.data(), exe_name.data(), exe_name.size());
    synthetic_write.module_name[exe_name.size()] = '\0';

    CHECK(format_fault_report(synthetic_write) ==
          "EXCEPTION_ACCESS_VIOLATION (0xC0000005) writing 0x00000000DEADBEEF "
          "at vise_fault_guard_tests.exe+0x1234 (ip=0x00007FF600001234)");

    FaultReport synthetic_dep{};
    synthetic_dep.faulted = true;
    synthetic_dep.exception_code = 0xC0000005u;
    synthetic_dep.fault_addr = 0u;
    synthetic_dep.access_type = fault_access_dep;
    synthetic_dep.has_access_info = true;
    CHECK(format_fault_report(synthetic_dep) ==
          "EXCEPTION_ACCESS_VIOLATION (0xC0000005) executing (DEP) 0x0000000000000000 "
          "at 0x0000000000000000");

    FaultReport unresolved{};
    unresolved.faulted = true;
    unresolved.exception_code = 0xC000001Du;
    unresolved.exception_address = 0x00007FF60000ABCDull;
    CHECK(format_fault_report(unresolved) ==
          "EXCEPTION_ILLEGAL_INSTRUCTION (0xC000001D) at 0x00007FF60000ABCD");

    // Verify bounded stack-buffer formatting truncates safely and null-terminates.
    std::array<char, 24> tiny{};
    tiny.fill('X');
    const std::size_t tiny_len = format_fault_report_into(synthetic_read, tiny.data(), tiny.size());
    CHECK(tiny_len == tiny.size() - 1u);
    CHECK(tiny[tiny_len] == '\0');
    CHECK(std::string_view(tiny.data(), tiny_len) == "EXCEPTION_ACCESS_VIOLAT");
    CHECK(format_fault_report_into(synthetic_read, nullptr, 16u) == 0u);
    CHECK(format_fault_report_into(synthetic_read, tiny.data(), 0u) == 0u);
    return true;
}

#if (defined(_WIN32) && defined(_MSC_VER)) || defined(__linux__)

struct BadReadArgs {
    std::uintptr_t target_addr = 0u;
    volatile int sink = 0;
};

VISE_TEST_NOINLINE VISE_TEST_NO_UBSAN void trigger_bad_pointer_read(void* user)
{
    auto* args = static_cast<BadReadArgs*>(user);
    const volatile std::uintptr_t addr = args ? args->target_addr : 0u;
    const auto* bad_ptr = reinterpret_cast<const volatile int*>(addr);
    const int value = *bad_ptr;
    if (args)
        args->sink = value;
}

struct BadWriteArgs {
    std::uintptr_t target_addr = 0u;
    int value = 0x5A5A;
};

VISE_TEST_NOINLINE VISE_TEST_NO_UBSAN void trigger_bad_pointer_write(void* user)
{
    auto* args = static_cast<BadWriteArgs*>(user);
    const volatile std::uintptr_t addr = args ? args->target_addr : 0u;
    auto* bad_ptr = reinterpret_cast<volatile int*>(addr);
    *bad_ptr = args ? args->value : 0;
}

struct DivideArgs {
    volatile int numerator = 1;
    volatile int denominator = 0;
    volatile int result = 0;
};

VISE_TEST_NOINLINE VISE_TEST_NO_UBSAN void trigger_int_divide_by_zero(void* user)
{
    auto* args = static_cast<DivideArgs*>(user);
    const int lhs = args->numerator;
    const int rhs = args->denominator;
    args->result = lhs / rhs;
}

bool test_platform_hardware_fault_isolation()
{
    // 1. Null pointer read (0x0000000000000000).
    BadReadArgs null_args{0u, 0};
    const FaultReport av_report = invoke_guarded(trigger_bad_pointer_read, &null_args);
    CHECK(av_report.faulted);
    CHECK(av_report.exception_code == 0xC0000005u);
    CHECK(av_report.exception_address != 0u);
    CHECK(av_report.fault_ip != 0u);
    CHECK(av_report.fault_ip == av_report.exception_address);
    CHECK(av_report.has_access_info);
    CHECK(av_report.access_type == fault_access_read);
    CHECK(av_report.fault_addr == 0u);
    CHECK(av_report.module_base != 0u);
    CHECK(av_report.module_rva != 0u);
    CHECK(av_report.fault_ip == av_report.module_base + av_report.module_rva);
    CHECK(av_report.module_name[0] != '\0');
    CHECK(std::string_view(fault_code_name(av_report.exception_code)) == "access_violation");
    CHECK(std::string_view(fault_exception_name(av_report.exception_code)) ==
          "EXCEPTION_ACCESS_VIOLATION");

    const std::string av_text = format_fault_report(av_report);
    CHECK(av_text.find("EXCEPTION_ACCESS_VIOLATION") != std::string::npos);
    CHECK(av_text.find("0xC0000005") != std::string::npos);
    CHECK(av_text.find("reading 0x0000000000000000") != std::string::npos);
    CHECK(av_text.find(std::string(av_report.module_name.data()) + "+0x") != std::string::npos);
    CHECK(av_text.find("(ip=0x") != std::string::npos);

    // 2. Non-zero bad pointer read (exact target address preserved).
    constexpr std::uintptr_t bad_read_addr = 0x48u;
    BadReadArgs offset_read_args{bad_read_addr, 0};
    const FaultReport read_report = invoke_guarded(trigger_bad_pointer_read, &offset_read_args);
    CHECK(read_report.faulted);
    CHECK(read_report.exception_code == 0xC0000005u);
    CHECK(read_report.fault_ip != 0u);
    CHECK(read_report.has_access_info);
    CHECK(read_report.access_type == fault_access_read);
    CHECK(read_report.fault_addr == static_cast<std::uint64_t>(bad_read_addr));
    CHECK(read_report.module_base != 0u);
    CHECK(read_report.module_rva != 0u);
    CHECK(read_report.module_name[0] != '\0');

    const std::string read_text = format_fault_report(read_report);
    CHECK(read_text.find("EXCEPTION_ACCESS_VIOLATION") != std::string::npos);
    CHECK(read_text.find("reading 0x0000000000000048") != std::string::npos);
    CHECK(read_text.find(std::string(read_report.module_name.data()) + "+0x") !=
          std::string::npos);

    // 3. Bad pointer write (exact target address & write access type preserved).
    constexpr std::uintptr_t bad_write_addr = 0x80u;
    BadWriteArgs write_args{bad_write_addr, 0x1234};
    const FaultReport write_report = invoke_guarded(trigger_bad_pointer_write, &write_args);
    CHECK(write_report.faulted);
    CHECK(write_report.exception_code == 0xC0000005u);
    CHECK(write_report.fault_ip != 0u);
    CHECK(write_report.has_access_info);
    CHECK(write_report.fault_addr == static_cast<std::uint64_t>(bad_write_addr));
    CHECK(write_report.module_base != 0u);
    CHECK(write_report.module_rva != 0u);
    CHECK(write_report.module_name[0] != '\0');
#if defined(_WIN32) || defined(__x86_64__)
    CHECK(write_report.access_type == fault_access_write);
    const std::string write_text = format_fault_report(write_report);
    CHECK(write_text.find("EXCEPTION_ACCESS_VIOLATION") != std::string::npos);
    CHECK(write_text.find("writing 0x0000000000000080") != std::string::npos);
    CHECK(write_text.find(std::string(write_report.module_name.data()) + "+0x") !=
          std::string::npos);
#endif

    // 4. Integer divide by zero.
    DivideArgs div_args{1, 0, 0};
    const FaultReport div_report = invoke_guarded(trigger_int_divide_by_zero, &div_args);
    CHECK(div_report.faulted);
    CHECK(div_report.exception_code == 0xC0000094u);
    CHECK(div_report.exception_address != 0u);
    CHECK(div_report.fault_ip != 0u);
    CHECK(!div_report.has_access_info);
    CHECK(div_report.module_base != 0u);
    CHECK(div_report.module_rva != 0u);
    CHECK(div_report.fault_ip == div_report.module_base + div_report.module_rva);
    CHECK(div_report.module_name[0] != '\0');
    CHECK(std::string_view(fault_code_name(div_report.exception_code)) == "int_divide_by_zero");

    const std::string div_text = format_fault_report(div_report);
    CHECK(div_text.find("EXCEPTION_INT_DIVIDE_BY_ZERO") != std::string::npos);
    CHECK(div_text.find("0xC0000094") != std::string::npos);
    CHECK(div_text.find(std::string(div_report.module_name.data()) + "+0x") != std::string::npos);

    // 5. Host must remain healthy after all faults and execute follow-up callbacks cleanly.
    NormalState follow_up{100, 23};
    const FaultReport ok_report = invoke_guarded(normal_callback, &follow_up);
    CHECK(!ok_report.faulted);
    CHECK(ok_report.exception_code == 0u);
    CHECK(ok_report.fault_ip == 0u);
    CHECK(ok_report.fault_addr == 0u);
    CHECK(follow_up.counter == 123);
    return true;
}

#endif

} // namespace

int main()
{
    if (!test_normal_and_null_callbacks())
        return 1;
    if (!test_code_names_and_formatting())
        return 1;
#if (defined(_WIN32) && defined(_MSC_VER)) || defined(__linux__)
    if (!test_platform_hardware_fault_isolation())
        return 1;
#endif

    std::puts("VISE fault guard tests passed");
    return 0;
}
