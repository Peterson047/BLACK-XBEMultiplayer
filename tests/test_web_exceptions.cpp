// Compile and run with either -fexceptions or -fwasm-exceptions, MEMORY64 and pthreads.
#include <atomic>
#include <cassert>
#include <cstdint>
#include <exception>
#include <stdexcept>
#include <string>
#include <thread>

static_assert(sizeof(void*) == 8);
namespace {
std::atomic<unsigned> unwound{0};
struct Guard { ~Guard() { ++unwound; } };
struct Failure : std::runtime_error {
    uint64_t value;
    explicit Failure(uint64_t n) : std::runtime_error("guest dispatch failure"), value(n) {}
};
__attribute__((noinline)) void Throw(uint64_t value) { Guard guard; throw Failure(value); }
using Call = void(*)(uint64_t);
Call volatile dispatch = Throw;
__attribute__((noinline)) void Indirect(uint64_t value) {
    Guard guard;
    dispatch(value); // This is the kind of indirect call used by guest dispatch.
}
}
int main() {
    constexpr uint64_t payload = 0x10000005Aull;
    for (unsigned i=0;i<100;++i) {
        try { Indirect(payload+i); assert(false); }
        catch(const Failure& e) {
            assert(e.value==payload+i);
            assert(std::string(e.what())=="guest dispatch failure");
        }
    }
    assert(unwound==200);
    std::exception_ptr saved;
    std::thread worker([&] {
        try { Indirect(payload); }
        catch(...) { saved=std::current_exception(); }
    });
    worker.join();
    assert(saved && unwound==202);
    try { std::rethrow_exception(saved); assert(false); }
    catch(const std::runtime_error& e) { assert(std::string(e.what())=="guest dispatch failure"); }
    saved=nullptr;
    // Catch/rethrow must preserve dynamic type and the complete 64-bit payload.
    try {
        try { Indirect(payload); }
        catch(...) { throw; }
    } catch(const Failure& e) { assert(e.value==payload); }
    assert(unwound==204);
}
